/*
 * [retro3dfx 0.1.108-defer candidate] lever D's debug build (make
 * FXDF_CHECK=1, src/mesa/Makefile.mgw): every Glide entry the ICD imports is
 * wrapped, and a call that reaches Glide while the delay line holds calls is
 * counted. Never a shipping build: the release Makefile does not compile
 * this file.
 *
 * RETROGL_DEFER (fxdefer.h, fxtris.c) holds a draw's last calls and makes
 * them just before the ICD's next Glide call. The gate in fxdefer.h flushes
 * the line before every direct gr* call and the extension thunks before
 * every extension call; a call that bypasses both - a file that does not see
 * the gate, a function pointer kept somewhere the thunks do not reach - would
 * reach Glide ahead of the draws it follows. This file sees every such call
 * where it lands:
 *
 *   - the import table: at load, each glide3x.dll slot of this DLL's own
 *     import table is pointed at a trampoline that checks fxdf_n (calls held)
 *     and fxdf_flushing (the line making its own calls) and jumps on to the
 *     original entry, the arguments untouched (stdcall; EAX is scratch at a
 *     call);
 *   - the extension pointers: grGetProcAddress is itself an import, wrapped
 *     so that every pointer it hands back is a trampoline of the same kind,
 *     wherever the ICD keeps it (fxMesa->Glide, fxwindow.c's surface calls,
 *     fxtexman.c's partial-row download).
 *
 * fxdf_chk_report() (fxtris.c fxdf_log_totals, at context destroy) logs the
 * calls checked, the entries wrapped and every call made while calls were
 * held, by name. A clean run reads "0 made while calls were held".
 *
 * Copyright (c) 2026 the voodoo-cleanroom authors; MIT, as the ICD.
 */

#include <windows.h>
#include <stdio.h>     /* _snprintf */
#include <string.h>

extern int fxdf_n, fxdf_flushing;
extern void rgl_log_x(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* fxwgl.c */

#define FXDF_CHK_NSLOT 256

void *fxdf_chk_orig[FXDF_CHK_NSLOT];
const char *fxdf_chk_name[FXDF_CHK_NSLOT];
unsigned long fxdf_chk_by[FXDF_CHK_NSLOT];
unsigned long fxdf_chk_calls;      /* calls through a trampoline */
unsigned long fxdf_chk_viol;       /* of them, made while calls were held */
int fxdf_chk_first = -1;           /* the first such call's slot */
static int fxdf_chk_nslot;         /* slots in use */
static int fxdf_chk_nimp;          /* of them, import-table slots */
static int fxdf_chk_installed;
static int fxdf_chk_gpa = -1;      /* grGetProcAddress's slot */
static char fxdf_chk_names[FXDF_CHK_NSLOT][48];

/* the trampolines: slot i is the 16-byte block at fxdf_chk_t0 + 16 * i, a
 * "call common"; common takes the slot from the return address it pops (the
 * stack is then as the caller left it), counts the call, checks the line and
 * jumps to the original entry */
#define FXDF_T1   ".balign 16\n call _fxdf_chk_common\n"
#define FXDF_T4   FXDF_T1 FXDF_T1 FXDF_T1 FXDF_T1
#define FXDF_T16  FXDF_T4 FXDF_T4 FXDF_T4 FXDF_T4
#define FXDF_T64  FXDF_T16 FXDF_T16 FXDF_T16 FXDF_T16
__asm__(
   ".text\n"
   ".balign 16\n"
   ".globl _fxdf_chk_t0\n"
   "_fxdf_chk_t0:\n"
   FXDF_T64 FXDF_T64 FXDF_T64 FXDF_T64          /* 256 = FXDF_CHK_NSLOT */
   ".balign 16\n"
   "_fxdf_chk_common:\n"
   " popl %eax\n"
   " subl $_fxdf_chk_t0+5, %eax\n"
   " shrl $4, %eax\n"
   " incl _fxdf_chk_calls\n"
   " cmpl $0, _fxdf_n\n"
   " je 1f\n"
   " cmpl $0, _fxdf_flushing\n"
   " jne 1f\n"
   " incl _fxdf_chk_viol\n"
   " incl _fxdf_chk_by(,%eax,4)\n"
   " cmpl $-1, _fxdf_chk_first\n"
   " jne 1f\n"
   " movl %eax, _fxdf_chk_first\n"
   "1:\n"
   " jmp *_fxdf_chk_orig(,%eax,4)\n"
);
extern char fxdf_chk_t0[];

static void *
fxdf_chk_tramp(int i)
{
   return fxdf_chk_t0 + 16 * i;
}

typedef void *(__stdcall *fxdf_gpa_t)(char *);

/* grGetProcAddress: the pointer it hands back gets a trampoline of its own */
static void * __stdcall
fxdf_chk_getproc(char *name)
{
   void *p;
   int i;
   fxdf_chk_calls++;
   if (fxdf_n && !fxdf_flushing) {
      fxdf_chk_viol++;
      fxdf_chk_by[fxdf_chk_gpa]++;
      if (fxdf_chk_first < 0)
         fxdf_chk_first = fxdf_chk_gpa;
   }
   p = ((fxdf_gpa_t) fxdf_chk_orig[fxdf_chk_gpa])(name);
   if (!p || !name)
      return p;
   for (i = fxdf_chk_nimp; i < fxdf_chk_nslot; i++)   /* asked before */
      if (fxdf_chk_orig[i] == p)
         return fxdf_chk_tramp(i);
   if (fxdf_chk_nslot >= FXDF_CHK_NSLOT)
      return p;                                       /* table full: unwrapped, reported */
   i = fxdf_chk_nslot++;
   fxdf_chk_orig[i] = p;
   strncpy(fxdf_chk_names[i], name, sizeof(fxdf_chk_names[i]) - 1);
   fxdf_chk_name[i] = fxdf_chk_names[i];
   return fxdf_chk_tramp(i);
}

static int
fxdf_chk_is(const char *a, const char *b)
{
   return _stricmp(a, b) == 0;
}

/* point this DLL's glide3x.dll import slots at the trampolines */
static void
fxdf_chk_install(void)
{
   MEMORY_BASIC_INFORMATION mi;
   const unsigned char *m;
   const IMAGE_DOS_HEADER *dos;
   const IMAGE_NT_HEADERS *nt;
   const IMAGE_DATA_DIRECTORY *dd;
   const IMAGE_IMPORT_DESCRIPTOR *d;
   if (fxdf_chk_installed)
      return;
   fxdf_chk_installed = 1;
   if (!VirtualQuery((void *) fxdf_chk_install, &mi, sizeof(mi)))
      return;
   m = (const unsigned char *) mi.AllocationBase;
   dos = (const IMAGE_DOS_HEADER *) m;
   nt = (const IMAGE_NT_HEADERS *) (m + dos->e_lfanew);
   dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
   if (!dd->VirtualAddress)
      return;
   for (d = (const IMAGE_IMPORT_DESCRIPTOR *) (m + dd->VirtualAddress); d->Name; d++) {
      const IMAGE_THUNK_DATA *names;
      IMAGE_THUNK_DATA *iat;
      if (!fxdf_chk_is((const char *) (m + d->Name), "glide3x.dll"))
         continue;
      names = (const IMAGE_THUNK_DATA *) (m + (d->OriginalFirstThunk ? d->OriginalFirstThunk
                                                                    : d->FirstThunk));
      iat = (IMAGE_THUNK_DATA *) (m + d->FirstThunk);
      for (; iat->u1.Function && fxdf_chk_nslot < FXDF_CHK_NSLOT; iat++, names++) {
         const int i = fxdf_chk_nslot++;
         const char *nm = "(ordinal)";
         DWORD old;
         if (!(names->u1.Ordinal & IMAGE_ORDINAL_FLAG))
            nm = (const char *) ((const IMAGE_IMPORT_BY_NAME *) (m + names->u1.AddressOfData))->Name;
         fxdf_chk_orig[i] = (void *) iat->u1.Function;
         fxdf_chk_name[i] = nm;
         if (!VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &old))
            continue;
         if (strstr(nm, "grGetProcAddress")) {
            fxdf_chk_gpa = i;
            iat->u1.Function = (DWORD) (void *) fxdf_chk_getproc;
         } else
            iat->u1.Function = (DWORD) fxdf_chk_tramp(i);
         VirtualProtect(&iat->u1.Function, sizeof(void *), old, &old);
      }
   }
   fxdf_chk_nimp = fxdf_chk_nslot;
}

__attribute__((constructor)) static void
fxdf_chk_init(void)
{
   fxdf_chk_install();
}

void
fxdf_chk_report(void)
{
   int i, shown = 0;
   char by[512];
   size_t o = 0;
   by[0] = 0;
   for (i = 0; i < fxdf_chk_nslot && shown < 12; i++)
      if (fxdf_chk_by[i]) {
         int k = _snprintf(by + o, sizeof(by) - o, " %s x%lu", fxdf_chk_name[i] ? fxdf_chk_name[i]
                           : "?", fxdf_chk_by[i]);
         if (k < 0 || (size_t) k >= sizeof(by) - o)
            break;
         o += (size_t) k;
         shown++;
      }
   rgl_log_x("RETROGL_DEFER check (FXDF_CHECK debug build): %s; %d glide3x import(s) and %d "
             "extension pointer(s) wrapped, %lu Glide call(s) checked, %lu made while calls "
             "were held%s%s%s",
             fxdf_chk_nimp ? "installed" : "NOT INSTALLED - nothing was checked",
             fxdf_chk_nimp, fxdf_chk_nslot - fxdf_chk_nimp, fxdf_chk_calls, fxdf_chk_viol,
             fxdf_chk_viol ? " (first: " : "",
             fxdf_chk_viol ? (fxdf_chk_name[fxdf_chk_first] ? fxdf_chk_name[fxdf_chk_first] : "?")
                           : "",
             fxdf_chk_viol ? ")" : "");
   if (fxdf_chk_viol)
      rgl_log_x("RETROGL_DEFER check: by entry:%s", by);
}
