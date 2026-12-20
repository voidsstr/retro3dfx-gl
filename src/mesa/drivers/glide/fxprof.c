/* fxprof.c - [retro3dfx] 0.1.67: an opt-in sampling profiler for the render
 * thread, because XP ships none and the Voodoo 5 6000 is CPU-bound.
 *
 * WHY: with four VSA-100s Quake II runs at the same ~215 fps at 640x480 and at
 * 320x240 on one chip - the card is waiting on the CPU. Which part of the
 * CPU (our Mesa T&L, the fx vertex emit, Glide's triangle setup, the game
 * itself) cannot be read off a frame rate, and guessing at it is how an
 * optimisation pass spends a day on the wrong function.
 *
 * HOW: RETROGL_PROF=<output path> in the game's environment. At the first
 * wglMakeCurrent the calling thread - the one that renders - becomes the
 * target, and a TIME_CRITICAL sampler thread suspends it every ~1 ms, reads
 * its EIP and resumes it. A sample counts only while wglSwapBuffers has run
 * in the last 100 ms, so level loading and menus stay out of the profile. At
 * process exit (cleangraphics, the atexit handler) the histogram is written
 * as "eip count allocation-base module-path" lines; our DLLs keep their
 * symbols, so scripts/benchmarks/icdprof.py names the functions on the host.
 *
 * SAFETY: while the target is suspended the sampler calls ONLY kernel entry
 * points (SuspendThread, GetThreadContext, ResumeThread, Sleep) and writes a
 * static table - no heap, no CRT, no loader lock - so it can never wait on a
 * lock the suspended thread holds. winmm's timeBeginPeriod is resolved with
 * LoadLibrary so the ICD gains no static import. Unset, none of this runs:
 * fxProfStart returns on the getenv and fxProfFrame is one store.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "fxrlog.h"

#define PROF_SLOTS   65536u        /* power of two; open addressing */
#define PROF_PROBES  64

static DWORD prof_eip[PROF_SLOTS];
static DWORD prof_cnt[PROF_SLOTS];
static volatile LONG prof_run;
static volatile DWORD prof_lastswap;
static DWORD prof_samples, prof_idle, prof_dropped;

/* [retro3dfx 0.1.101 candidate] RETROGL_PROF_FRAME=<ms> (1-1000): keep a
 * frame's samples only when that frame, swap to swap, took at most <ms>. The
 * 100 ms rule below counts a loading screen as busy, because it swaps every
 * few tens of milliseconds while the engine reads its files: RtCW's
 * "demo-only" profile held 4280 busy samples, about 8.5 s, for a 4.2 s demo,
 * and its 6.7 % in ntdll was most likely that file I/O (a thread in a
 * system call samples at ntdll's KiFastSystemCallRet) - retro-agent
 * vcr-kmd/evidence/perf_1219/rtcw. The sampler holds a frame's samples
 * until the render thread's next swap says how long the frame took. */
#define PROF_PEND 2048u            /* samples held for one frame */
#define PROF_DURS 1024u            /* frame lengths kept, by swap count */
static DWORD prof_frame_ms;        /* 0 = the 100 ms rule */
static volatile LONG prof_seq;     /* swaps so far */
static volatile DWORD prof_dur[PROF_DURS];   /* ms, by (swap count & mask) */
static LARGE_INTEGER prof_qpf, prof_prev;
static DWORD prof_pend[PROF_PEND];
static DWORD prof_frames_kept, prof_frames_long;
static HANDLE prof_target, prof_thread;
static char prof_path[MAX_PATH];

static void
prof_add(DWORD eip)
{
   DWORD h = (eip * 2654435761u) >> 16, i;
   for (i = 0; i < PROF_PROBES; i++) {
      DWORD k = (h + i) & (PROF_SLOTS - 1);
      if (prof_eip[k] == eip) { prof_cnt[k]++; return; }
      if (prof_eip[k] == 0)   { prof_eip[k] = eip; prof_cnt[k] = 1; return; }
   }
   prof_dropped++;
}

static DWORD WINAPI
prof_main(LPVOID unused)
{
   CONTEXT c;
   (void) unused;
   LONG cur = prof_seq;               /* the frame the held samples belong to */
   DWORD npend = 0;
   int over = 0;                      /* that frame outgrew the hold: it is long */
   while (prof_run) {
      Sleep(1);
      if (prof_frame_ms) {
         LONG s = prof_seq;
         if (s != cur) {
            /* frame `cur` ended at the swap that made it cur + 1 */
            if (!over && (DWORD) (s - cur) <= PROF_DURS
                && prof_dur[(DWORD) cur & (PROF_DURS - 1)] <= prof_frame_ms) {
               DWORD i;
               for (i = 0; i < npend; i++)
                  prof_add(prof_pend[i]);
               prof_samples += npend;
               prof_frames_kept++;
            } else {
               prof_idle += npend;
               prof_frames_long++;
            }
            npend = 0;
            over = 0;
            cur = s;
         }
         if (over || npend >= PROF_PEND) { over = 1; prof_idle++; continue; }
         if (SuspendThread(prof_target) == (DWORD) -1)
            break;
         c.ContextFlags = CONTEXT_CONTROL;
         if (GetThreadContext(prof_target, &c))
            prof_pend[npend++] = c.Eip;
         ResumeThread(prof_target);
         continue;
      }
      if (GetTickCount() - prof_lastswap > 100) { prof_idle++; continue; }
      if (SuspendThread(prof_target) == (DWORD) -1)
         break;                       /* the thread is gone */
      c.ContextFlags = CONTEXT_CONTROL;
      if (GetThreadContext(prof_target, &c)) {
         prof_add(c.Eip);
         prof_samples++;
      }
      ResumeThread(prof_target);
   }
   prof_idle += npend;                /* the last frame never ended */
   return 0;
}

void
fxProfStart(void)
{
   const char *p;
   DWORD tid;
   if (prof_thread || !(p = getenv("RETROGL_PROF")) || !*p)
      return;
   lstrcpynA(prof_path, p, sizeof(prof_path));
   if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                        &prof_target, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                        THREAD_QUERY_INFORMATION, FALSE, 0)) {
      rgl_log("fxprof: DuplicateHandle failed (%lu) - no profile", GetLastError());
      return;
   }
   {  /* 1 ms Sleep needs the 1 ms timer; most id engines already set it */
      HMODULE w = LoadLibraryA("winmm.dll");
      FARPROC f = w ? GetProcAddress(w, "timeBeginPeriod") : NULL;
      if (f) ((UINT (WINAPI *)(UINT)) f)(1);
   }
   prof_lastswap = GetTickCount() - 1000;
   {  /* [retro3dfx 0.1.101 candidate] RETROGL_PROF_FRAME */
      const char *fr = getenv("RETROGL_PROF_FRAME");
      long ms = fr ? strtol(fr, NULL, 10) : 0;
      if (ms > 0 && ms <= 1000 && QueryPerformanceFrequency(&prof_qpf)
          && prof_qpf.QuadPart > 0) {
         QueryPerformanceCounter(&prof_prev);
         prof_frame_ms = (DWORD) ms;
      }
   }
   prof_run = 1;
   prof_thread = CreateThread(NULL, 0, prof_main, NULL, 0, &tid);
   if (!prof_thread) {
      prof_run = 0;
      rgl_log("fxprof: CreateThread failed (%lu) - no profile", GetLastError());
      return;
   }
   SetThreadPriority(prof_thread, THREAD_PRIORITY_TIME_CRITICAL);
   rgl_log("fxprof: sampling render thread %lu -> %s (%s)",
           (unsigned long) GetCurrentThreadId(), prof_path,
           prof_frame_ms ? "frames up to RETROGL_PROF_FRAME ms" : "a swap in the last 100 ms");
}

void
fxProfFrame(void)
{
   prof_lastswap = GetTickCount();
   if (prof_frame_ms) {   /* 0 unless RETROGL_PROF and RETROGL_PROF_FRAME are set */
      LARGE_INTEGER now;
      LONG s = prof_seq;
      LONGLONG d;
      QueryPerformanceCounter(&now);
      d = ((now.QuadPart - prof_prev.QuadPart) * 1000) / prof_qpf.QuadPart;
      prof_dur[(DWORD) s & (PROF_DURS - 1)] = d > 0xFFFFFFF ? 0xFFFFFFFu : (DWORD) d;
      prof_prev = now;
      InterlockedIncrement((LONG *) &prof_seq);   /* publishes the length above */
   }
}

void
fxProfStop(void)
{
   FILE *f;
   DWORD k, n = 0;
   if (!prof_thread)
      return;
   prof_run = 0;
   WaitForSingleObject(prof_thread, 500);
   CloseHandle(prof_thread);
   prof_thread = NULL;
   f = fopen(prof_path, "w");
   if (!f) {
      rgl_log("fxprof: cannot write %s", prof_path);
      return;
   }
   fprintf(f, "# retrogl fxprof v1 samples=%lu idle=%lu dropped=%lu frame_ms=%lu"
              " frames_kept=%lu frames_long=%lu\n",
           (unsigned long) prof_samples, (unsigned long) prof_idle,
           (unsigned long) prof_dropped, (unsigned long) prof_frame_ms,
           (unsigned long) prof_frames_kept, (unsigned long) prof_frames_long);
   for (k = 0; k < PROF_SLOTS; k++) {
      MEMORY_BASIC_INFORMATION mbi;
      char mod[MAX_PATH];
      if (!prof_eip[k])
         continue;
      mod[0] = '\0';
      if (VirtualQuery((LPCVOID) prof_eip[k], &mbi, sizeof(mbi)) && mbi.AllocationBase)
         GetModuleFileNameA((HMODULE) mbi.AllocationBase, mod, sizeof(mod));
      else
         mbi.AllocationBase = NULL;
      fprintf(f, "%08lx %lu %08lx %s\n", (unsigned long) prof_eip[k],
              (unsigned long) prof_cnt[k], (unsigned long) mbi.AllocationBase,
              mod[0] ? mod : "?");
      n++;
   }
   fclose(f);
   rgl_log("fxprof: wrote %lu addresses, %lu samples -> %s",
           (unsigned long) n, (unsigned long) prof_samples, prof_path);
}
