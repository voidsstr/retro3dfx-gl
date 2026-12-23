/* fxaudit.c - [retro3dfx 0.1.106-pgo] which threads run ICD code? Host audit build only.
 *
 * This file is compiled only into the thread-audit build of the ICD
 * (pgo_build.sh mode "audit": every other source file is built with
 * -finstrument-functions, this one without, and with -DRETROGL_THREAD_AUDIT).
 * No shipping, training or profile-use build links it, and without the macro
 * it is empty.
 *
 * WHY: the training build counts with -fprofile-update=single (plain,
 * non-atomic increments). That is right only if no two threads run ICD code
 * at once. Mesa here is built without THREADS (one global current context),
 * so the ICD already assumes one rendering thread, but DOOM 3 and Serious
 * Sam have helper threads (sound, input, file I/O). This build measures the
 * claim instead of assuming it. gcc's -finstrument-functions calls
 * __cyg_profile_func_enter/exit around EVERY function of the ICD, whatever
 * reached it: an export, the ICD dispatch table DrvSetContext hands to
 * opengl32, a window procedure, DllMain.
 *
 * WHAT it records, per thread: function entries; "outer" entries (the
 * thread was not already inside the ICD: one per call from outside); the
 * deepest nesting; the distinct functions entered from outside (the first
 * AU_MAX_FNS, as offsets from the image base); and "overlap" entries (an
 * outer entry while another thread was inside the ICD). The overlaps are what
 * would make single-update counters race. Every AU_REPORT_EVERY swaps and at
 * DLL_PROCESS_DETACH the table is rewritten to
 * C:\pgo\thread_audit_<pid>.txt. The host maps the offsets to names with nm.
 */
#ifdef RETROGL_THREAD_AUDIT

#include <windows.h>
#include <stdio.h>

#define NI __attribute__((no_instrument_function))
#define AU_MAX_THREADS 64
#define AU_MAX_FNS 32
#define AU_REPORT_EVERY 300UL
#define AU_DIR "C:\\pgo"

extern IMAGE_DOS_HEADER __ImageBase;
extern void __stdcall fxMesaSwapBuffers(void);

typedef struct {
   DWORD tid;
   unsigned long long entries, outer, overlap;
   long depth, maxdepth;
   int nfn;
   DWORD fn_rva[AU_MAX_FNS];
   unsigned long long fn_hits[AU_MAX_FNS];
   unsigned long long fn_other;        /* outer entries of functions past the table */
} au_thread;

static au_thread au_t[AU_MAX_THREADS];
static volatile LONG au_n;             /* slots published */
static volatile LONG au_lock;
static volatile LONG au_inside;        /* threads with depth > 0 */
static volatile LONG au_lost;          /* threads that found the table full */
static unsigned long au_swaps;
static DWORD au_first_overlap[3];      /* entering tid, its function, threads inside */

void NI __cyg_profile_func_enter(void *fn, void *site);
void NI __cyg_profile_func_exit(void *fn, void *site);

static au_thread * NI
au_self(void)
{
   DWORD tid = GetCurrentThreadId();
   LONG i, n = au_n;
   for (i = 0; i < n; i++)
      if (au_t[i].tid == tid)
         return &au_t[i];
   while (InterlockedExchange(&au_lock, 1))
      Sleep(0);
   n = au_n;
   for (i = 0; i < n; i++)               /* inserted meanwhile? (cannot be: own tid) */
      if (au_t[i].tid == tid)
         break;
   if (i == n) {
      if (n == AU_MAX_THREADS) {
         InterlockedExchange(&au_lock, 0);
         InterlockedIncrement(&au_lost);
         return NULL;
      }
      au_t[n].tid = tid;
      InterlockedExchange(&au_n, n + 1);   /* publish after the tid is set */
   }
   InterlockedExchange(&au_lock, 0);
   return &au_t[i];
}

static void NI
au_report(const char *why)
{
   char path[MAX_PATH], exe[MAX_PATH];
   FILE *f;
   LONG i, n = au_n;
   int k;

   CreateDirectoryA(AU_DIR, NULL);
   sprintf(path, AU_DIR "\\thread_audit_%lu.txt", (unsigned long) GetCurrentProcessId());
   f = fopen(path, "w");
   if (!f)
      return;
   exe[0] = '\0';
   GetModuleFileNameA(NULL, exe, sizeof exe);
   exe[sizeof exe - 1] = '\0';
   fprintf(f, "thread audit (RETROGL_THREAD_AUDIT build) %s\n", why);
   fprintf(f, "exe %s\npid %lu\nimage_base %p\nswaps %lu\nthreads %ld\nlost_threads %ld\n",
           exe, (unsigned long) GetCurrentProcessId(), (void *) &__ImageBase,
           au_swaps, (long) n, (long) au_lost);
   fprintf(f, "first_overlap tid %lu fn_rva 0x%lx inside %lu\n",
           (unsigned long) au_first_overlap[0], (unsigned long) au_first_overlap[1],
           (unsigned long) au_first_overlap[2]);
   for (i = 0; i < n; i++) {
      au_thread *t = &au_t[i];
      fprintf(f, "thread %lu entries %llu outer %llu overlap %llu maxdepth %ld fns %d fn_other %llu\n",
              (unsigned long) t->tid, t->entries, t->outer, t->overlap, t->maxdepth,
              t->nfn, t->fn_other);
      for (k = 0; k < t->nfn; k++)
         fprintf(f, "  fn 0x%lx %llu\n", (unsigned long) t->fn_rva[k], t->fn_hits[k]);
   }
   fprintf(f, "end\n");
   fclose(f);
}

void NI
__cyg_profile_func_enter(void *fn, void *site)
{
   au_thread *t = au_self();
   (void) site;
   if (!t)
      return;
   t->entries++;
   if (t->depth++ == 0) {
      DWORD rva = (DWORD) ((char *) fn - (char *) &__ImageBase);
      int k;
      LONG inside = InterlockedIncrement(&au_inside);
      t->outer++;
      if (inside > 1) {
         if (t->overlap++ == 0 && !au_first_overlap[0]) {
            au_first_overlap[0] = t->tid;
            au_first_overlap[1] = rva;
            au_first_overlap[2] = (DWORD) inside;
         }
      }
      for (k = 0; k < t->nfn; k++)
         if (t->fn_rva[k] == rva)
            break;
      if (k < t->nfn)
         t->fn_hits[k]++;
      else if (t->nfn < AU_MAX_FNS) {
         t->fn_rva[t->nfn] = rva;
         t->fn_hits[t->nfn++] = 1;
      } else
         t->fn_other++;
   }
   if (t->depth > t->maxdepth)
      t->maxdepth = t->depth;
   if (fn == (void *) fxMesaSwapBuffers && ++au_swaps % AU_REPORT_EVERY == 0)
      au_report("periodic");
}

void NI
__cyg_profile_func_exit(void *fn, void *site)
{
   au_thread *t = au_self();
   (void) fn; (void) site;
   if (!t)
      return;
   if (--t->depth == 0)
      InterlockedDecrement(&au_inside);
}

static void NI __attribute__((destructor))
au_detach(void)
{
   au_report("detach");
}

#endif /* RETROGL_THREAD_AUDIT */
