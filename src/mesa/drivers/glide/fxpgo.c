/* fxpgo.c - [retro3dfx 0.1.106-pgo] the profile-training hook. Gen build only.
 *
 * This file is compiled only into the instrumented (-fprofile-generate)
 * training build of the ICD, and only with -DRETROGL_PGO_GEN. No other build
 * links it, and without the macro it is empty. Its driver is
 * vcr-kmd/evidence/perf_1223/icd0106pgo/pgo_build.sh (mode "gen").
 *
 * WHY: libgcov writes the profile (the .gcda files) from a destructor at
 * process exit. A game that is killed (TerminateProcess: a watchdog, a hung
 * quit, DOOM 3 under Wine) runs no destructor, and the whole run's counts
 * would be lost. So the training build dumps every RETROGL_PGO_EVERY swaps
 * (the process environment, read once; default 600). __gcov_dump() MERGES
 * the counts into the .gcda files (it adds them to what is there), and
 * __gcov_reset() zeroes the counters in memory and re-arms the next dump, so
 * no count is written twice. A kill loses at most the last RETROGL_PGO_EVERY
 * frames. At DLL_PROCESS_DETACH (FreeLibrary or ExitProcess) the destructor
 * below dumps once more. Proven under Wine 8, gcc 13 mingw libgcov, in
 * perf_1223/icd0106pgo/libgcov_semantics/.
 *
 * HOW it sees a frame without changing any function the profile describes:
 * the gen build links with -Wl,--wrap=grBufferSwap@4. The ICD makes exactly
 * one grBufferSwap call per frame (fxMesaSwapBuffers, fxapi.c, on every swap
 * path: wglSwapBuffers, wglSwapLayerBuffers, DrvSwapBuffers,
 * DrvSwapLayerBuffers, SwapBuffers). That call reaches __wrap_grBufferSwap
 * here, which calls the real Glide entry and then counts the frame. Every
 * file the profile-use build compiles is the same file the instrumented build
 * compiled, so no function's CFG checksum can differ (a hook placed inside
 * wglSwapBuffers or DllMain would change theirs, and -fprofile-use would
 * reject those two functions with a coverage mismatch).
 *
 * WHERE the profile goes: -fprofile-generate=C:/pgo
 * -fprofile-prefix-path=<the build's src/mesa>, so main/context.c dumps to
 * C:\pgo\main#context.gcda, and libgcov creates C:\pgo itself. Several titles
 * trained one after another merge into the same files. C:\pgo\pgo_status.txt
 * gets one line at the first swap, one per dump and one at detach, so a
 * training run can be checked from the box without reading the .gcda files.
 *
 * THREADS: the gen build uses -fprofile-update=single (non-atomic counters).
 * Mesa here is built without THREADS: one global current context, so the
 * ICD serves one rendering thread by design. The status line records any
 * swap from a thread other than the first swapping thread
 * (other_thread_swaps), and the host audit build (fxaudit.c) measures whether
 * any other thread runs ICD code at all.
 */
#ifdef RETROGL_PGO_GEN

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void __gcov_dump(void);
extern void __gcov_reset(void);

/* -Wl,--wrap=grBufferSwap@4: the ICD's reference to _grBufferSwap@4 is bound
 * to ___wrap_grBufferSwap@4 below, and ___real_grBufferSwap@4 to Glide's. */
void __stdcall __real_grBufferSwap(unsigned int swap_interval);
void __stdcall __wrap_grBufferSwap(unsigned int swap_interval);

#define PGO_DIR    "C:\\pgo"
#define PGO_STATUS PGO_DIR "\\pgo_status.txt"
#define PGO_EVERY_DEFAULT 600UL

static unsigned long pgo_every;            /* 0 = not read yet */
static unsigned long pgo_swaps;            /* this process */
static unsigned long pgo_dumps;            /* periodic dumps, this process */
static unsigned long pgo_other_tid_swaps;  /* swaps not from pgo_tid */
static DWORD pgo_tid;                      /* the first thread that swapped */
static DWORD pgo_t0;

static void
pgo_status(const char *what)
{
   char exe[MAX_PATH];
   const char *base;
   FILE *f;

   CreateDirectoryA(PGO_DIR, NULL);        /* fails harmlessly when it exists */
   f = fopen(PGO_STATUS, "a");
   if (!f)
      return;
   exe[0] = '\0';
   GetModuleFileNameA(NULL, exe, sizeof exe);
   exe[sizeof exe - 1] = '\0';
   base = strrchr(exe, '\\');
   base = base ? base + 1 : exe;
   fprintf(f, "pid %lu %s: %s - swap %lu, dumps %lu, every %lu, "
           "first-swap tid %lu, other_thread_swaps %lu, %lu ms\n",
           (unsigned long) GetCurrentProcessId(), base, what, pgo_swaps,
           pgo_dumps, pgo_every, (unsigned long) pgo_tid,
           pgo_other_tid_swaps,
           pgo_t0 ? (unsigned long) (GetTickCount() - pgo_t0) : 0UL);
   fflush(f);
   fclose(f);
}

void __stdcall
__wrap_grBufferSwap(unsigned int swap_interval)
{
   DWORD tid;

   __real_grBufferSwap(swap_interval);
   tid = GetCurrentThreadId();
   if (!pgo_every) {
      const char *e = getenv("RETROGL_PGO_EVERY");
      long v = e ? atol(e) : 0;
      pgo_every = v > 0 ? (unsigned long) v : PGO_EVERY_DEFAULT;
      pgo_tid = tid;
      pgo_t0 = GetTickCount();
      pgo_status("first swap (instrumented build, RETROGL_PGO_GEN)");
   }
   if (tid != pgo_tid)
      pgo_other_tid_swaps++;
   if (++pgo_swaps % pgo_every == 0) {
      __gcov_dump();        /* merge this interval into C:\pgo\*.gcda */
      __gcov_reset();       /* zero the counters, re-arm the dump */
      pgo_dumps++;
      pgo_status("dump+reset");
   }
}

/* Runs at DLL_PROCESS_DETACH (the mingw DLL CRT runs the destructor table
 * after DllMain's own PROCESS_DETACH): FreeLibrary and ExitProcess.
 * libgcov's own per-file exit hook dumps too; whichever runs first writes,
 * and the other finds the dump done (gcov_root.dumped) and writes nothing. */
static void __attribute__((destructor))
pgo_detach(void)
{
   __gcov_dump();
   pgo_status("detach dump");
}

#endif /* RETROGL_PGO_GEN */
