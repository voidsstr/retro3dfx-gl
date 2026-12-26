/* fxnvdraw.c - [retro3dfx 0.1.107-nv10 candidate] GL_NV_register_combiners,
 * stage S2 (voodoo-cleanroom/docs/research/doom3-v5/impl-nv10-design.md,
 * sections 5.1, 5.4, 5.5 and 7): the driver side of fxnvmatch.h - the
 * matcher's decision for each draw, the counts of the "nv10 totals" line and
 * RETROGL_NV10_TRACE.
 *
 * Copyright (c) 2026 the voodoo-cleanroom project. MIT licence, as the rest
 * of this driver (see the notice in fxdd.c).
 *
 * Nothing here runs unless RETROGL_NV10 names a mode: fxdd.c
 * fxDDInitExtensions calls fxnvInstall only where fxnv10_installs(), and the
 * two classification hooks are reached only under combiners, which only an
 * advertised extension can enable (fxnvNoteFallback also returns at once in a
 * context without the matcher). With RETROGL_NV10 unset, 0, off or an
 * unknown word the ICD is 0.1.105's: this file is linked in and never called.
 *
 * Per draw. fx_check_IsInHardware (fxdd.c) calls fxnvClassify in the place of
 * fxd3_classify while the combiners are on: the program's kind under the
 * colour mask (fxnvm_classify - the last decision while the state's serial
 * and the mask hold, else the structural cache, else the matcher) and why S2
 * draws it the way it does (fxnvm_targets: the units' targets). fxtris.c
 * fxCheckIsInHardware then tells fxnvNoteFallback which software-fallback
 * bits the check raised under combiners and whether they were converted
 * (section 5.5's soft): a check that returned before the NV block (the render
 * mode, the stencil) is classified there. S2 drew nothing new - S1's defined
 * fallback: a draw that writes R, G or B is dropped, any other is drawn
 * untextured with source alpha 0 (FXD3S_NV_ZERO). [S3] fxnvHwState then
 * decides the draw's state (fxnvhw.h fxnvh_state): P1, A and P3/P5 get
 * programs of their own (fxnvsetup.h), P2 0.1.105's DOT3 pass, and P4 and
 * any unknown program S1's rule still. [S4] In the flat mode P4 is drawn
 * with the true lobe (fxnvspec.h, fxnvs_state); in the other modes, and any
 * unknown program, S1's rule. Counts are per pipeline
 * run: fxnv_run wraps the TNL module's RunPipeline (fxtris.c fxRunPipeline),
 * so a draw the TNL module cuts into pieces counts once per piece.
 *
 * The trace, RETROGL_NV10_TRACE=<file> (format v1, documented in
 * voodoo-cleanroom/vcr-kmd/evidence/perf_1222/icdnv10s2/README.md). Read
 * here, once per process, and only where RETROGL_NV10 names a mode; the file
 * is written until RETROGL_NV10_TRACE_MB megabytes (default 256), then a T
 * line says it stopped. While it is open every context's Exec table carries
 * wrappers for the 13 entry points, glEnable/glDisable/glIsEnabled and the
 * four glGet forms (lines only for GL_REGISTER_COMBINERS_NV and the NV
 * parameters), glPopAttrib (a line when it changed the combiners) and glClear
 * (a K line for every clear, whatever its mask, and a flush - not a frame
 * mark by itself: DOOM 3 clears the stencil alone before each shadowed
 * light, and depth with stencil at the start of each view, of which a frame
 * may hold several); the Save table's getters too, which run at
 * once while a list is compiled. A call compiled into a display list is
 * traced when the list runs, in the form the list replays (fv or f for the
 * parameters). Every pipeline run gives a D line, after an S line when the
 * GL state the trace records changed and, under combiners, an N line when
 * the combiner state changed.
 */

#ifdef HAVE_CONFIG_H
#include "conf.h"
#endif

#if defined(FX)

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "glheader.h"
#include "context.h"
#include "imports.h"
#include "macros.h"
#include "mtypes.h"
#include "tnl/t_context.h"
#include "fxdrv.h"
#include "fxnvmatch.h"
#include "fxnvhw.h"      /* [S3] fxnvh_state: the state a kind is drawn with */
#include "fxnvspec.h"    /* [S4] fxnvs_state: P4 in the flat mode, and the others' */
#include "fxnvratio.h"   /* [S5] the ratio mode: its rule, its calls, the partner skip */
#include "fxrlog.h"

/* ---- the counts (process-wide, as S1's) ----------------------------------- */

static unsigned long nvd_draws;                  /* pipeline runs under combiners */
static unsigned long nvd_kind[FXNVM_NKINDS];
static unsigned long nvd_var[FXNVM_NVARIANTS];   /* COLOR draws by V */
static unsigned long nvd_why[FXNVM_NWHY];
static unsigned long nvd_zero, nvd_drop, nvd_rm, nvd_sw, nvd_odd, nvd_nomem;
static unsigned long nvd_prog[7];                /* [S3] drawn with a program: nvd_act's 6..11,
                                                    * [S4] and 12 */
static unsigned long nvd_soft, nvd_softdrop;     /* draws: a converted fallback */
static unsigned long nvd_lookups, nvd_misses;    /* the matcher's, destroyed contexts */
/* [retro3dfx 0.1.111-nv10memo candidate] RETROGL_NV10MEMO (fxnvmatch.h's
 * program memo), opt-in, read once; its counters over destroyed contexts */
static int nvd_memo_read, nvd_memo_on, nvd_memo_known;
static unsigned long nvd_memo_hits, nvd_memo_made, nvd_memo_stale;
static unsigned long nvd_cull;                   /* [S5] runs the ratio mode did not draw */
#define NVD_UNK 8
static unsigned int nvd_unk_hash[NVD_UNK];       /* the first 8 unknown programs */
static unsigned long nvd_unk_n[NVD_UNK];
static int nvd_unk_fill;
static unsigned long nvd_unk_other;              /* draws of later unknown programs */

static void (*nvd_prev)(GLcontext *ctx);         /* fxtris.c fxRunPipeline */

/* ---- the trace ------------------------------------------------------------ */

#define NVT_CAP_MB 256
static FILE *nvt_f;
static int nvt_read, nvt_cut;
static unsigned long nvt_seq, nvt_bytes, nvt_cap, nvt_drawno;
static const GLcontext *nvt_ctx[16];             /* context numbers, by address */
static int nvt_nctx;
static const GLcontext *nvt_last;                /* the context of the last line */
static char nvt_state[4096];                     /* the last S line's body */
static int nvt_state_ok;
static struct fxnv_state nvt_prog;               /* the last N line's state */
static int nvt_prog_ok;

/* a line's body, built before it is written */
struct nvt_s {
   char b[4096];
   int n;
};

static void nvt_add(struct nvt_s *s, const char *fmt, ...)
   __attribute__((format(printf, 2, 3)));

static void
nvt_add(struct nvt_s *s, const char *fmt, ...)
{
   va_list ap;
   int room = (int) sizeof(s->b) - s->n - 1, k;
   if (room <= 0)
      return;
   va_start(ap, fmt);
   k = _vsnprintf(s->b + s->n, (size_t) room, fmt, ap);
   va_end(ap);
   if (k < 0 || k > room)
      k = room;                                  /* cut: a line is never longer */
   s->n += k;
   s->b[s->n] = '\0';
}

static int
nvt_ctxno(const GLcontext *ctx)
{
   int i;
   for (i = 0; i < nvt_nctx; i++)
      if (nvt_ctx[i] == ctx)
         return i;
   if (nvt_nctx < 16)
      nvt_ctx[nvt_nctx++] = ctx;
   return nvt_nctx - 1;
}

static void
nvt_write(char tag, const char *body)
{
   int k;
   if (!nvt_f || nvt_cut)
      return;
   k = fprintf(nvt_f, "%c %lu %s\n", tag, nvt_seq++, body);
   if (k > 0)
      nvt_bytes += (unsigned long) k;
   if (nvt_bytes >= nvt_cap) {
      fprintf(nvt_f, "T %lu truncated: RETROGL_NV10_TRACE_MB=%lu reached, nothing after this "
              "line is traced\n", nvt_seq++, nvt_cap >> 20);
      fflush(nvt_f);
      nvt_cut = 1;
   }
}

/* every line names its context when it is not the last line's */
static void
nvt_put(const GLcontext *ctx, char tag, const char *body)
{
   if (!nvt_f || nvt_cut)
      return;
   if (ctx != nvt_last) {
      char b[64];
      nvt_last = ctx;
      nvt_state_ok = 0;
      nvt_prog_ok = 0;
      _snprintf(b, sizeof(b), "context %d", nvt_ctxno(ctx));
      b[sizeof(b) - 1] = '\0';
      nvt_write('X', b);
   }
   nvt_write(tag, body);
}

/* ---- names ------------------------------------------------------------------ */

static const struct { GLenum e; const char *n; } nvt_names[] = {
   { 0x8522, "GL_REGISTER_COMBINERS_NV" },
   { 0x8523, "GL_VARIABLE_A_NV" }, { 0x8524, "GL_VARIABLE_B_NV" },
   { 0x8525, "GL_VARIABLE_C_NV" }, { 0x8526, "GL_VARIABLE_D_NV" },
   { 0x8527, "GL_VARIABLE_E_NV" }, { 0x8528, "GL_VARIABLE_F_NV" },
   { 0x8529, "GL_VARIABLE_G_NV" },
   { 0x852A, "GL_CONSTANT_COLOR0_NV" }, { 0x852B, "GL_CONSTANT_COLOR1_NV" },
   { 0x852C, "GL_PRIMARY_COLOR_NV" }, { 0x852D, "GL_SECONDARY_COLOR_NV" },
   { 0x852E, "GL_SPARE0_NV" }, { 0x852F, "GL_SPARE1_NV" },
   { 0x8530, "GL_DISCARD_NV" }, { 0x8531, "GL_E_TIMES_F_NV" },
   { 0x8532, "GL_SPARE0_PLUS_SECONDARY_COLOR_NV" },
   { 0x8536, "GL_UNSIGNED_IDENTITY_NV" }, { 0x8537, "GL_UNSIGNED_INVERT_NV" },
   { 0x8538, "GL_EXPAND_NORMAL_NV" }, { 0x8539, "GL_EXPAND_NEGATE_NV" },
   { 0x853A, "GL_HALF_BIAS_NORMAL_NV" }, { 0x853B, "GL_HALF_BIAS_NEGATE_NV" },
   { 0x853C, "GL_SIGNED_IDENTITY_NV" }, { 0x853D, "GL_SIGNED_NEGATE_NV" },
   { 0x853E, "GL_SCALE_BY_TWO_NV" }, { 0x853F, "GL_SCALE_BY_FOUR_NV" },
   { 0x8540, "GL_SCALE_BY_ONE_HALF_NV" }, { 0x8541, "GL_BIAS_BY_NEGATIVE_ONE_HALF_NV" },
   { 0x8542, "GL_COMBINER_INPUT_NV" }, { 0x8543, "GL_COMBINER_MAPPING_NV" },
   { 0x8544, "GL_COMBINER_COMPONENT_USAGE_NV" }, { 0x8545, "GL_COMBINER_AB_DOT_PRODUCT_NV" },
   { 0x8546, "GL_COMBINER_CD_DOT_PRODUCT_NV" }, { 0x8547, "GL_COMBINER_MUX_SUM_NV" },
   { 0x8548, "GL_COMBINER_SCALE_NV" }, { 0x8549, "GL_COMBINER_BIAS_NV" },
   { 0x854A, "GL_COMBINER_AB_OUTPUT_NV" }, { 0x854B, "GL_COMBINER_CD_OUTPUT_NV" },
   { 0x854C, "GL_COMBINER_SUM_OUTPUT_NV" },
   { 0x854D, "GL_MAX_GENERAL_COMBINERS_NV" }, { 0x854E, "GL_NUM_GENERAL_COMBINERS_NV" },
   { 0x854F, "GL_COLOR_SUM_CLAMP_NV" },
   { 0x8550, "GL_COMBINER0_NV" }, { 0x8551, "GL_COMBINER1_NV" },
   { 0x8552, "GL_COMBINER2_NV" }, { 0x8553, "GL_COMBINER3_NV" },
   { 0x8554, "GL_COMBINER4_NV" }, { 0x8555, "GL_COMBINER5_NV" },
   { 0x8556, "GL_COMBINER6_NV" }, { 0x8557, "GL_COMBINER7_NV" },
   { 0x0B60, "GL_FOG" }, { 0x1905, "GL_BLUE" }, { 0x1906, "GL_ALPHA" }, { 0x1907, "GL_RGB" },
   { 0x84C0, "GL_TEXTURE0_ARB" }, { 0x84C1, "GL_TEXTURE1_ARB" },
   { 0x84C2, "GL_TEXTURE2_ARB" }, { 0x84C3, "GL_TEXTURE3_ARB" }
};

static const char *
nvt_name(GLenum e)
{
   unsigned int i;
   for (i = 0; i < sizeof(nvt_names) / sizeof(nvt_names[0]); i++)
      if (nvt_names[i].e == e)
         return nvt_names[i].n;
   return NULL;
}

/* the argument kinds: an enum, a register (0 is GL_ZERO), a scale or bias (0 is
 * GL_NONE), a boolean */
#define NVT_E 0
#define NVT_R 1
#define NVT_SB 2
#define NVT_B 3

static void
nvt_arg(struct nvt_s *s, int kind, GLenum e)
{
   const char *n;
   if (kind == NVT_B) {
      if (e == 0 || e == 1)
         nvt_add(s, " %s", e ? "GL_TRUE" : "GL_FALSE");
      else
         nvt_add(s, " %u", (unsigned) e);
      return;
   }
   if (e == 0 && kind == NVT_R) {
      nvt_add(s, " GL_ZERO");
      return;
   }
   if (e == 0 && kind == NVT_SB) {
      nvt_add(s, " GL_NONE");
      return;
   }
   n = nvt_name(e);
   if (n)
      nvt_add(s, " %s", n);
   else
      nvt_add(s, " 0x%04X", (unsigned) e);
}

/* how many values a parameter has: the two colours 4, anything else 1 */
static int
nvt_nvals(GLenum pname)
{
   return (pname == 0x852A || pname == 0x852B) ? 4 : 1;
}

/* the parameters Get*v and the combiner parameters answer for */
static int
nvt_nvpname(GLenum p)
{
   return p == 0x8522 || p == 0x852A || p == 0x852B || p == 0x854D || p == 0x854E
       || p == 0x854F;
}

/* the kind of the value a getter's pname gives (for the iv forms) */
static int
nvt_getkind(GLenum pname)
{
   switch (pname) {
   case 0x8542: case 0x854A: case 0x854B: case 0x854C:
      return NVT_R;
   case 0x8545: case 0x8546: case 0x8547:
      return NVT_B;
   case 0x8548: case 0x8549:
      return NVT_SB;
   default:
      return NVT_E;
   }
}

static void
nvt_err(struct nvt_s *s, GLenum e0, GLenum e1)
{
   const char *n = NULL;
   if (e0 != GL_NO_ERROR) {
      nvt_add(s, " err=?");
      return;
   }
   switch (e1) {
   case GL_NO_ERROR:          n = "GL_NO_ERROR"; break;
   case GL_INVALID_ENUM:      n = "GL_INVALID_ENUM"; break;
   case GL_INVALID_VALUE:     n = "GL_INVALID_VALUE"; break;
   case GL_INVALID_OPERATION: n = "GL_INVALID_OPERATION"; break;
   default: break;
   }
   if (n)
      nvt_add(s, " err=%s", n);
   else
      nvt_add(s, " err=0x%04X", (unsigned) e1);
}

/* "-> v" for a getter: its values when the call is known to have succeeded */
static int
nvt_known_ok(GLenum e0, GLenum e1)
{
   return e0 == GL_NO_ERROR && e1 == GL_NO_ERROR;
}

static void
nvt_arrow(struct nvt_s *s, GLenum e0, GLenum e1)
{
   nvt_add(s, " ->");
   if (e0 != GL_NO_ERROR)
      nvt_add(s, " ?");
   else if (e1 != GL_NO_ERROR)
      nvt_add(s, " -");
}

/* ---- the Exec wrappers (installed only while the trace is open) -------------- */

static struct {
   void (GLAPIENTRYP CombinerParameterfvNV)(GLenum, const GLfloat *);
   void (GLAPIENTRYP CombinerParameterfNV)(GLenum, GLfloat);
   void (GLAPIENTRYP CombinerParameterivNV)(GLenum, const GLint *);
   void (GLAPIENTRYP CombinerParameteriNV)(GLenum, GLint);
   void (GLAPIENTRYP CombinerInputNV)(GLenum, GLenum, GLenum, GLenum, GLenum, GLenum);
   void (GLAPIENTRYP CombinerOutputNV)(GLenum, GLenum, GLenum, GLenum, GLenum, GLenum, GLenum,
                                       GLboolean, GLboolean, GLboolean);
   void (GLAPIENTRYP FinalCombinerInputNV)(GLenum, GLenum, GLenum, GLenum);
   void (GLAPIENTRYP GetCombinerInputParameterfvNV)(GLenum, GLenum, GLenum, GLenum, GLfloat *);
   void (GLAPIENTRYP GetCombinerInputParameterivNV)(GLenum, GLenum, GLenum, GLenum, GLint *);
   void (GLAPIENTRYP GetCombinerOutputParameterfvNV)(GLenum, GLenum, GLenum, GLfloat *);
   void (GLAPIENTRYP GetCombinerOutputParameterivNV)(GLenum, GLenum, GLenum, GLint *);
   void (GLAPIENTRYP GetFinalCombinerInputParameterfvNV)(GLenum, GLenum, GLfloat *);
   void (GLAPIENTRYP GetFinalCombinerInputParameterivNV)(GLenum, GLenum, GLint *);
   void (GLAPIENTRYP Enable)(GLenum);
   void (GLAPIENTRYP Disable)(GLenum);
   GLboolean (GLAPIENTRYP IsEnabled)(GLenum);
   void (GLAPIENTRYP GetBooleanv)(GLenum, GLboolean *);
   void (GLAPIENTRYP GetIntegerv)(GLenum, GLint *);
   void (GLAPIENTRYP GetFloatv)(GLenum, GLfloat *);
   void (GLAPIENTRYP GetDoublev)(GLenum, GLdouble *);
   void (GLAPIENTRYP Clear)(GLbitfield);
   void (GLAPIENTRYP PopAttrib)(void);
} nvt_o;

/* before and after a traced call: the pending error and the combiner state */
#define NVT_PRE(ctx) \
   GLenum e0 = (ctx)->ErrorValue; \
   unsigned int s0 = (ctx)->NVCombine.serial; \
   struct nvt_s s; \
   s.n = 0; s.b[0] = '\0'
#define NVT_END(ctx) \
   nvt_err(&s, e0, (ctx)->ErrorValue); \
   nvt_add(&s, " chg=%d", (ctx)->NVCombine.serial != s0); \
   nvt_put(ctx, 'C', s.b)

static void GLAPIENTRY
nvt_CombinerParameterfvNV(GLenum pname, const GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   int i, n = nvt_nvals(pname);
   NVT_PRE(ctx);
   nvt_o.CombinerParameterfvNV(pname, params);
   nvt_add(&s, "CombinerParameterfvNV");
   nvt_arg(&s, NVT_E, pname);
   if (!params)
      nvt_add(&s, " NULL");
   else
      for (i = 0; i < n; i++)
         nvt_add(&s, "%c%.9g", i ? ',' : ' ', (double) params[i]);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_CombinerParameterfNV(GLenum pname, GLfloat param)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.CombinerParameterfNV(pname, param);
   nvt_add(&s, "CombinerParameterfNV");
   nvt_arg(&s, NVT_E, pname);
   nvt_add(&s, " %.9g", (double) param);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_CombinerParameterivNV(GLenum pname, const GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   int i, n = nvt_nvals(pname);
   NVT_PRE(ctx);
   nvt_o.CombinerParameterivNV(pname, params);
   nvt_add(&s, "CombinerParameterivNV");
   nvt_arg(&s, NVT_E, pname);
   if (!params)
      nvt_add(&s, " NULL");
   else
      for (i = 0; i < n; i++)
         nvt_add(&s, "%c%d", i ? ',' : ' ', (int) params[i]);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_CombinerParameteriNV(GLenum pname, GLint param)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.CombinerParameteriNV(pname, param);
   nvt_add(&s, "CombinerParameteriNV");
   nvt_arg(&s, NVT_E, pname);
   nvt_add(&s, " %d", (int) param);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_CombinerInputNV(GLenum stage, GLenum portion, GLenum variable, GLenum input,
                    GLenum mapping, GLenum usage)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.CombinerInputNV(stage, portion, variable, input, mapping, usage);
   nvt_add(&s, "CombinerInputNV");
   nvt_arg(&s, NVT_E, stage);
   nvt_arg(&s, NVT_E, portion);
   nvt_arg(&s, NVT_E, variable);
   nvt_arg(&s, NVT_R, input);
   nvt_arg(&s, NVT_E, mapping);
   nvt_arg(&s, NVT_E, usage);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_CombinerOutputNV(GLenum stage, GLenum portion, GLenum ab, GLenum cd, GLenum sum,
                     GLenum scale, GLenum bias, GLboolean abDot, GLboolean cdDot, GLboolean mux)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.CombinerOutputNV(stage, portion, ab, cd, sum, scale, bias, abDot, cdDot, mux);
   nvt_add(&s, "CombinerOutputNV");
   nvt_arg(&s, NVT_E, stage);
   nvt_arg(&s, NVT_E, portion);
   nvt_arg(&s, NVT_R, ab);
   nvt_arg(&s, NVT_R, cd);
   nvt_arg(&s, NVT_R, sum);
   nvt_arg(&s, NVT_SB, scale);
   nvt_arg(&s, NVT_SB, bias);
   nvt_arg(&s, NVT_B, abDot);
   nvt_arg(&s, NVT_B, cdDot);
   nvt_arg(&s, NVT_B, mux);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_FinalCombinerInputNV(GLenum variable, GLenum input, GLenum mapping, GLenum usage)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.FinalCombinerInputNV(variable, input, mapping, usage);
   nvt_add(&s, "FinalCombinerInputNV");
   nvt_arg(&s, NVT_E, variable);
   nvt_arg(&s, NVT_R, input);
   nvt_arg(&s, NVT_E, mapping);
   nvt_arg(&s, NVT_E, usage);
   NVT_END(ctx);
}

/* a getter's value: a float, or an int named by the pname's kind */
static void
nvt_fval(struct nvt_s *s, GLenum e0, GLenum e1, const GLfloat *p)
{
   nvt_arrow(s, e0, e1);
   if (nvt_known_ok(e0, e1))
      nvt_add(s, " %.9g", (double) p[0]);
}

static void
nvt_ival(struct nvt_s *s, GLenum e0, GLenum e1, GLenum pname, const GLint *p)
{
   nvt_arrow(s, e0, e1);
   if (nvt_known_ok(e0, e1))
      nvt_arg(s, nvt_getkind(pname), (GLenum) p[0]);
}

static void GLAPIENTRY
nvt_GetCombinerInputParameterfvNV(GLenum stage, GLenum portion, GLenum variable, GLenum pname,
                                  GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.GetCombinerInputParameterfvNV(stage, portion, variable, pname, params);
   nvt_add(&s, "GetCombinerInputParameterfvNV");
   nvt_arg(&s, NVT_E, stage);
   nvt_arg(&s, NVT_E, portion);
   nvt_arg(&s, NVT_E, variable);
   nvt_arg(&s, NVT_E, pname);
   nvt_fval(&s, e0, ctx->ErrorValue, params);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetCombinerInputParameterivNV(GLenum stage, GLenum portion, GLenum variable, GLenum pname,
                                  GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.GetCombinerInputParameterivNV(stage, portion, variable, pname, params);
   nvt_add(&s, "GetCombinerInputParameterivNV");
   nvt_arg(&s, NVT_E, stage);
   nvt_arg(&s, NVT_E, portion);
   nvt_arg(&s, NVT_E, variable);
   nvt_arg(&s, NVT_E, pname);
   nvt_ival(&s, e0, ctx->ErrorValue, pname, params);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetCombinerOutputParameterfvNV(GLenum stage, GLenum portion, GLenum pname, GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.GetCombinerOutputParameterfvNV(stage, portion, pname, params);
   nvt_add(&s, "GetCombinerOutputParameterfvNV");
   nvt_arg(&s, NVT_E, stage);
   nvt_arg(&s, NVT_E, portion);
   nvt_arg(&s, NVT_E, pname);
   nvt_fval(&s, e0, ctx->ErrorValue, params);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetCombinerOutputParameterivNV(GLenum stage, GLenum portion, GLenum pname, GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.GetCombinerOutputParameterivNV(stage, portion, pname, params);
   nvt_add(&s, "GetCombinerOutputParameterivNV");
   nvt_arg(&s, NVT_E, stage);
   nvt_arg(&s, NVT_E, portion);
   nvt_arg(&s, NVT_E, pname);
   nvt_ival(&s, e0, ctx->ErrorValue, pname, params);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetFinalCombinerInputParameterfvNV(GLenum variable, GLenum pname, GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.GetFinalCombinerInputParameterfvNV(variable, pname, params);
   nvt_add(&s, "GetFinalCombinerInputParameterfvNV");
   nvt_arg(&s, NVT_E, variable);
   nvt_arg(&s, NVT_E, pname);
   nvt_fval(&s, e0, ctx->ErrorValue, params);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetFinalCombinerInputParameterivNV(GLenum variable, GLenum pname, GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.GetFinalCombinerInputParameterivNV(variable, pname, params);
   nvt_add(&s, "GetFinalCombinerInputParameterivNV");
   nvt_arg(&s, NVT_E, variable);
   nvt_arg(&s, NVT_E, pname);
   nvt_ival(&s, e0, ctx->ErrorValue, pname, params);
   NVT_END(ctx);
}

/* glEnable/glDisable/glIsEnabled: a line for GL_REGISTER_COMBINERS_NV only */
static void GLAPIENTRY
nvt_Enable(GLenum cap)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.Enable(cap);
   if (cap != 0x8522)
      return;
   nvt_add(&s, "Enable GL_REGISTER_COMBINERS_NV");
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_Disable(GLenum cap)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.Disable(cap);
   if (cap != 0x8522)
      return;
   nvt_add(&s, "Disable GL_REGISTER_COMBINERS_NV");
   NVT_END(ctx);
}

static GLboolean GLAPIENTRY
nvt_IsEnabled(GLenum cap)
{
   GET_CURRENT_CONTEXT(ctx);
   GLboolean r;
   NVT_PRE(ctx);
   r = nvt_o.IsEnabled(cap);
   if (cap != 0x8522)
      return r;
   nvt_add(&s, "IsEnabled GL_REGISTER_COMBINERS_NV");
   nvt_arrow(&s, e0, ctx->ErrorValue);
   if (nvt_known_ok(e0, ctx->ErrorValue))
      nvt_arg(&s, NVT_B, r);
   NVT_END(ctx);
   return r;
}

/* glGet*v: a line for the NV parameters only (1 value, or 4 for a colour) */
static void GLAPIENTRY
nvt_GetBooleanv(GLenum pname, GLboolean *params)
{
   GET_CURRENT_CONTEXT(ctx);
   int i;
   NVT_PRE(ctx);
   nvt_o.GetBooleanv(pname, params);
   if (!nvt_nvpname(pname))
      return;
   nvt_add(&s, "GetBooleanv");
   nvt_arg(&s, NVT_E, pname);
   nvt_arrow(&s, e0, ctx->ErrorValue);
   if (nvt_known_ok(e0, ctx->ErrorValue))
      for (i = 0; i < nvt_nvals(pname); i++)
         nvt_add(&s, "%c%s", i ? ',' : ' ', params[i] == GL_TRUE ? "GL_TRUE"
                 : params[i] == GL_FALSE ? "GL_FALSE" : "?");
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetIntegerv(GLenum pname, GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   int i;
   NVT_PRE(ctx);
   nvt_o.GetIntegerv(pname, params);
   if (!nvt_nvpname(pname))
      return;
   nvt_add(&s, "GetIntegerv");
   nvt_arg(&s, NVT_E, pname);
   nvt_arrow(&s, e0, ctx->ErrorValue);
   if (nvt_known_ok(e0, ctx->ErrorValue))
      for (i = 0; i < nvt_nvals(pname); i++)
         nvt_add(&s, "%c%d", i ? ',' : ' ', (int) params[i]);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetFloatv(GLenum pname, GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   int i;
   NVT_PRE(ctx);
   nvt_o.GetFloatv(pname, params);
   if (!nvt_nvpname(pname))
      return;
   nvt_add(&s, "GetFloatv");
   nvt_arg(&s, NVT_E, pname);
   nvt_arrow(&s, e0, ctx->ErrorValue);
   if (nvt_known_ok(e0, ctx->ErrorValue))
      for (i = 0; i < nvt_nvals(pname); i++)
         nvt_add(&s, "%c%.9g", i ? ',' : ' ', (double) params[i]);
   NVT_END(ctx);
}

static void GLAPIENTRY
nvt_GetDoublev(GLenum pname, GLdouble *params)
{
   GET_CURRENT_CONTEXT(ctx);
   int i;
   NVT_PRE(ctx);
   nvt_o.GetDoublev(pname, params);
   if (!nvt_nvpname(pname))
      return;
   nvt_add(&s, "GetDoublev");
   nvt_arg(&s, NVT_E, pname);
   nvt_arrow(&s, e0, ctx->ErrorValue);
   if (nvt_known_ok(e0, ctx->ErrorValue))
      for (i = 0; i < nvt_nvals(pname); i++)
         nvt_add(&s, "%c%.17g", i ? ',' : ' ', params[i]);
   NVT_END(ctx);
}

/* glPopAttrib: a line only when it changed the combiner state */
static void GLAPIENTRY
nvt_PopAttrib(void)
{
   GET_CURRENT_CONTEXT(ctx);
   NVT_PRE(ctx);
   nvt_o.PopAttrib();
   if (ctx->NVCombine.serial == s0)
      return;
   nvt_add(&s, "PopAttrib");
   NVT_END(ctx);
}

/* glClear, whatever its mask: a K line, and the trace goes to the file. Not a
 * frame mark by itself (the README of the trace: a view starts at a clear
 * with the depth bit; a stencil-only clear is a shadowed light's) */
static void GLAPIENTRY
nvt_Clear(GLbitfield mask)
{
   GET_CURRENT_CONTEXT(ctx);
   char b[48];
   nvt_o.Clear(mask);
   _snprintf(b, sizeof(b), "Clear 0x%x", (unsigned) mask);
   b[sizeof(b) - 1] = '\0';
   nvt_put(ctx, 'K', b);
   if (nvt_f && !nvt_cut)
      fflush(nvt_f);
}

/* Wrap a slot. The originals are the same core functions in every context;
 * a slot that is already wrapped, or holds anything else, is left alone. */
#define NVT_WRAP(tab, slot) \
   do { \
      if ((tab)->slot != nvt_##slot) { \
         if (!nvt_o.slot) \
            nvt_o.slot = (tab)->slot; \
         if ((tab)->slot == nvt_o.slot) \
            (tab)->slot = nvt_##slot; \
      } \
   } while (0)
/* the Save table: only where it calls the same function at once (getters) */
#define NVT_WRAP_SAVE(tab, slot) \
   do { \
      if (nvt_o.slot && (tab)->slot == nvt_o.slot) \
         (tab)->slot = nvt_##slot; \
   } while (0)

static void
nvt_wrap(GLcontext *ctx)
{
   struct _glapi_table *x = ctx->Exec, *v = ctx->Save;
   NVT_WRAP(x, CombinerParameterfvNV);
   NVT_WRAP(x, CombinerParameterfNV);
   NVT_WRAP(x, CombinerParameterivNV);
   NVT_WRAP(x, CombinerParameteriNV);
   NVT_WRAP(x, CombinerInputNV);
   NVT_WRAP(x, CombinerOutputNV);
   NVT_WRAP(x, FinalCombinerInputNV);
   NVT_WRAP(x, GetCombinerInputParameterfvNV);
   NVT_WRAP(x, GetCombinerInputParameterivNV);
   NVT_WRAP(x, GetCombinerOutputParameterfvNV);
   NVT_WRAP(x, GetCombinerOutputParameterivNV);
   NVT_WRAP(x, GetFinalCombinerInputParameterfvNV);
   NVT_WRAP(x, GetFinalCombinerInputParameterivNV);
   NVT_WRAP(x, Enable);
   NVT_WRAP(x, Disable);
   NVT_WRAP(x, IsEnabled);
   NVT_WRAP(x, GetBooleanv);
   NVT_WRAP(x, GetIntegerv);
   NVT_WRAP(x, GetFloatv);
   NVT_WRAP(x, GetDoublev);
   NVT_WRAP(x, Clear);
   NVT_WRAP(x, PopAttrib);
   if (v && v != x) {
      NVT_WRAP_SAVE(v, GetCombinerInputParameterfvNV);
      NVT_WRAP_SAVE(v, GetCombinerInputParameterivNV);
      NVT_WRAP_SAVE(v, GetCombinerOutputParameterfvNV);
      NVT_WRAP_SAVE(v, GetCombinerOutputParameterivNV);
      NVT_WRAP_SAVE(v, GetFinalCombinerInputParameterfvNV);
      NVT_WRAP_SAVE(v, GetFinalCombinerInputParameterivNV);
      NVT_WRAP_SAVE(v, IsEnabled);
      NVT_WRAP_SAVE(v, GetBooleanv);
      NVT_WRAP_SAVE(v, GetIntegerv);
      NVT_WRAP_SAVE(v, GetFloatv);
      NVT_WRAP_SAVE(v, GetDoublev);
   }
}

/* ---- the S line: the GL state a draw is drawn with ------------------------------ */

static const char *
nvt_glname(GLenum e)
{
   switch (e) {
   case GL_ZERO: return "ZERO";
   case GL_ONE: return "ONE";
   case GL_SRC_COLOR: return "SRC_COLOR";
   case GL_ONE_MINUS_SRC_COLOR: return "ONE_MINUS_SRC_COLOR";
   case GL_SRC_ALPHA: return "SRC_ALPHA";
   case GL_ONE_MINUS_SRC_ALPHA: return "ONE_MINUS_SRC_ALPHA";
   case GL_DST_ALPHA: return "DST_ALPHA";
   case GL_ONE_MINUS_DST_ALPHA: return "ONE_MINUS_DST_ALPHA";
   case GL_DST_COLOR: return "DST_COLOR";
   case GL_ONE_MINUS_DST_COLOR: return "ONE_MINUS_DST_COLOR";
   case GL_SRC_ALPHA_SATURATE: return "SRC_ALPHA_SATURATE";
   case GL_FUNC_ADD: return "FUNC_ADD";
   case GL_FUNC_SUBTRACT: return "FUNC_SUBTRACT";
   case GL_FUNC_REVERSE_SUBTRACT: return "FUNC_REVERSE_SUBTRACT";
   case GL_MIN: return "MIN";
   case GL_MAX: return "MAX";
   case GL_NEVER: return "NEVER";
   case GL_LESS: return "LESS";
   case GL_EQUAL: return "EQUAL";
   case GL_LEQUAL: return "LEQUAL";
   case GL_GREATER: return "GREATER";
   case GL_NOTEQUAL: return "NOTEQUAL";
   case GL_GEQUAL: return "GEQUAL";
   case GL_ALWAYS: return "ALWAYS";
   case GL_KEEP: return "KEEP";
   case GL_REPLACE: return "REPLACE";
   case GL_INCR: return "INCR";
   case GL_DECR: return "DECR";
   case GL_INVERT: return "INVERT";
   case GL_INCR_WRAP_EXT: return "INCR_WRAP";
   case GL_DECR_WRAP_EXT: return "DECR_WRAP";
   case GL_FRONT: return "FRONT";
   case GL_BACK: return "BACK";
   case GL_FRONT_AND_BACK: return "FRONT_AND_BACK";
   case GL_MODULATE: return "MODULATE";
   case GL_DECAL: return "DECAL";
   case GL_BLEND: return "BLEND";
   case GL_ADD: return "ADD";
   case GL_COMBINE_EXT: return "COMBINE";
   case GL_FLOAT: return "FLOAT";
   case GL_UNSIGNED_BYTE: return "UNSIGNED_BYTE";
   case GL_BYTE: return "BYTE";
   case GL_SHORT: return "SHORT";
   case GL_UNSIGNED_SHORT: return "UNSIGNED_SHORT";
   case GL_INT: return "INT";
   case GL_UNSIGNED_INT: return "UNSIGNED_INT";
   case GL_DOUBLE: return "DOUBLE";
   default: return NULL;
   }
}

static void
nvt_gl(struct nvt_s *s, GLenum e)
{
   const char *n = nvt_glname(e);
   if (n)
      nvt_add(s, "%s", n);
   else
      nvt_add(s, "0x%04X", (unsigned) e);
}

static const char *
nvt_target(GLuint re)
{
   switch (re) {
   case 0: return "off";
   case TEXTURE_1D_BIT: return "1d";
   case TEXTURE_2D_BIT: return "2d";
   case TEXTURE_3D_BIT: return "3d";
   case TEXTURE_CUBE_BIT: return "cube";
   case TEXTURE_RECT_BIT: return "rect";
   default: return "other";
   }
}

static void
nvt_floats(struct nvt_s *s, const GLfloat *f, int n)
{
   int i;
   for (i = 0; i < n; i++)
      nvt_add(s, "%s%.9g", i ? "," : "", (double) f[i]);
}

static void
nvt_gen(struct nvt_s *s, int u, char c, GLuint bit, const struct gl_texture_unit *t,
        GLenum mode, const GLfloat *obj, const GLfloat *eye)
{
   if (!(t->TexGenEnabled & bit))
      return;
   nvt_add(s, " u%d.%c=", u, c);
   switch (mode) {
   case GL_OBJECT_LINEAR: nvt_add(s, "obj:"); nvt_floats(s, obj, 4); break;
   case GL_EYE_LINEAR:    nvt_add(s, "eye:"); nvt_floats(s, eye, 4); break;
   case GL_SPHERE_MAP:    nvt_add(s, "sph"); break;
   case GL_REFLECTION_MAP_NV: nvt_add(s, "refl"); break;
   case GL_NORMAL_MAP_NV: nvt_add(s, "nrm"); break;
   default: nvt_add(s, "0x%04X", (unsigned) mode); break;
   }
}

static void
nvt_array(struct nvt_s *s, const char *name, const struct gl_client_array *a)
{
   if (!a->Enabled) {
      nvt_add(s, " %s=off", name);
      return;
   }
   nvt_add(s, " %s=on,%d,", name, (int) a->Size);
   nvt_gl(s, a->Type);
   nvt_add(s, ",%d,%d", (int) a->Stride, (int) a->StrideB);
}

static void
nvt_state_line(const GLcontext *ctx, struct nvt_s *s)
{
   const GLubyte *m = ctx->Color.ColorMask;
   int u, f;
   nvt_add(s, "blend=%s,", ctx->Color.BlendEnabled ? "on" : "off");
   nvt_gl(s, ctx->Color.BlendSrcRGB); nvt_add(s, ",");
   nvt_gl(s, ctx->Color.BlendDstRGB); nvt_add(s, ",");
   nvt_gl(s, ctx->Color.BlendSrcA); nvt_add(s, ",");
   nvt_gl(s, ctx->Color.BlendDstA); nvt_add(s, ",");
   nvt_gl(s, ctx->Color.BlendEquationRGB);
   nvt_add(s, " mask=%c%c%c%c", m[RCOMP] ? 'r' : '-', m[GCOMP] ? 'g' : '-',
           m[BCOMP] ? 'b' : '-', m[ACOMP] ? 'a' : '-');
   nvt_add(s, " depth=%s,", ctx->Depth.Test ? "on" : "off");
   nvt_gl(s, ctx->Depth.Func);
   nvt_add(s, ",%d", ctx->Depth.Mask ? 1 : 0);
   for (f = 0; f < (ctx->Stencil.TestTwoSide ? 2 : 1); f++) {
      nvt_add(s, " %s=%s,", f ? "stencil.back" : "stencil", ctx->Stencil.Enabled ? "on" : "off");
      nvt_gl(s, ctx->Stencil.Function[f]);
      nvt_add(s, ",%u,0x%x,0x%x,", (unsigned) ctx->Stencil.Ref[f],
              (unsigned) ctx->Stencil.ValueMask[f], (unsigned) ctx->Stencil.WriteMask[f]);
      nvt_gl(s, ctx->Stencil.FailFunc[f]); nvt_add(s, ",");
      nvt_gl(s, ctx->Stencil.ZFailFunc[f]); nvt_add(s, ",");
      nvt_gl(s, ctx->Stencil.ZPassFunc[f]);
   }
   nvt_add(s, " twoside=%d", ctx->Stencil.TestTwoSide ? 1 : 0);
   nvt_add(s, " alpha=%s,", ctx->Color.AlphaEnabled ? "on" : "off");
   nvt_gl(s, ctx->Color.AlphaFunc);
   nvt_add(s, ",%.9g", (double) ctx->Color.AlphaRef);
   nvt_add(s, " cull=%s,", ctx->Polygon.CullFlag ? "on" : "off");
   nvt_gl(s, ctx->Polygon.CullFaceMode);
   for (u = 0; u < 2; u++) {
      const struct gl_texture_unit *t = &ctx->Texture.Unit[u];
      nvt_add(s, " u%d=%s,", u, nvt_target(t->_ReallyEnabled));
      nvt_gl(s, t->EnvMode);
      nvt_gen(s, u, 's', S_BIT, t, t->GenModeS, t->ObjectPlaneS, t->EyePlaneS);
      nvt_gen(s, u, 't', T_BIT, t, t->GenModeT, t->ObjectPlaneT, t->EyePlaneT);
      nvt_gen(s, u, 'r', R_BIT, t, t->GenModeR, t->ObjectPlaneR, t->EyePlaneR);
      nvt_gen(s, u, 'q', Q_BIT, t, t->GenModeQ, t->ObjectPlaneQ, t->EyePlaneQ);
      if (ctx->Texture._TexMatEnabled & ENABLE_TEXMAT(u)) {
         nvt_add(s, " u%d.mat=", u);
         nvt_floats(s, ctx->TextureMatrixStack[u].Top->m, 16);
      }
   }
   nvt_array(s, "tc0", &ctx->Array.TexCoord[0]);
   nvt_array(s, "tc1", &ctx->Array.TexCoord[1]);
   nvt_array(s, "col", &ctx->Array.Color);
   nvt_add(s, " cur.col=");
   nvt_floats(s, ctx->Current.Attrib[VERT_ATTRIB_COLOR0], 4);
   nvt_add(s, " cur.tc0=");
   nvt_floats(s, ctx->Current.Attrib[VERT_ATTRIB_TEX0], 4);
   nvt_add(s, " cur.tc1=");
   nvt_floats(s, ctx->Current.Attrib[VERT_ATTRIB_TEX0 + 1], 4);
}

/* ---- the N line: the combiner state a draw under combiners sees --------------- */

static void
nvt_input(struct nvt_s *s, const char *sep, const struct fxnv_input *i)
{
   struct nvt_s t;
   t.n = 0;
   t.b[0] = '\0';
   nvt_arg(&t, NVT_R, i->input);
   nvt_arg(&t, NVT_E, i->mapping);
   nvt_arg(&t, NVT_E, i->usage);
   /* " A B C" -> "A/B/C" */
   {
      char *p;
      for (p = t.b; *p; p++)
         if (*p == ' ')
            *p = '/';
   }
   nvt_add(s, "%s%s", sep, t.b + 1);
}

static void
nvt_prog_line(const struct fxnv_state *v, struct nvt_s *s)
{
   int g, p, k;
   nvt_add(s, "num=%d clamp=%u c0=", v->numGeneral, v->colorSumClamp);
   nvt_floats(s, v->c0, 4);
   nvt_add(s, " c1=");
   nvt_floats(s, v->c1, 4);
   for (g = 0; g < FXNV_MAX_GENERAL; g++)
      for (p = 0; p < 2; p++) {
         const struct fxnv_portion *o = &v->stage[g][p];
         struct nvt_s t;
         nvt_add(s, " s%d%s=", g, p ? "a" : "rgb");
         for (k = 0; k < 4; k++)
            nvt_input(s, k ? ";" : "", &o->in[k]);
         t.n = 0;
         t.b[0] = '\0';
         nvt_arg(&t, NVT_R, o->ab);
         nvt_arg(&t, NVT_R, o->cd);
         nvt_arg(&t, NVT_R, o->sum);
         nvt_arg(&t, NVT_SB, o->scale);
         nvt_arg(&t, NVT_SB, o->bias);
         nvt_arg(&t, NVT_B, o->abDot);
         nvt_arg(&t, NVT_B, o->cdDot);
         nvt_arg(&t, NVT_B, o->muxSum);
         {
            char *q;
            for (q = t.b; *q; q++)
               if (*q == ' ')
                  *q = ',';
         }
         nvt_add(s, ";%s", t.b + 1);
      }
   nvt_add(s, " fin=");
   for (k = 0; k < 7; k++)
      nvt_input(s, k ? ";" : "", &v->fin[k]);
}

/* ---- per draw ----------------------------------------------------------------- */

static void
nvd_unknown(unsigned int h)
{
   int i;
   for (i = 0; i < nvd_unk_fill; i++)
      if (nvd_unk_hash[i] == h) {
         nvd_unk_n[i]++;
         return;
      }
   if (nvd_unk_fill < NVD_UNK) {
      nvd_unk_hash[nvd_unk_fill] = h;
      nvd_unk_n[nvd_unk_fill++] = 1;
   }
   else
      nvd_unk_other++;
}

/* what happened to the draw: drawn with source alpha 0, dropped, feedback or
 * select, software (never under combiners), drawn (combiners off), a state
 * no draw under combiners takes; [S3] drawn with a program of the card's: P1,
 * A (the bump map paletted), A (unpaletted), P3/P5, P2 (0.1.105's DOT3 pass),
 * P2 per vertex (its DOT3V); [S4] P4 with the flat mode's lobe */
#define NVD_ZERO 0
#define NVD_DROP 1
#define NVD_RM 2
#define NVD_SW 3
#define NVD_HW 4
#define NVD_ODD 5
#define NVD_P1 6
#define NVD_A 7
#define NVD_AV 8
#define NVD_P35 9
#define NVD_P2 10
#define NVD_P2V 11
#define NVD_P4 12
#define NVD_CULL 13   /* [S5] the ratio mode: a culled P4, a skipped P5 (fxnvratio.h) */

static int
nvd_act(GLcontext *ctx, fxMesaContext fxMesa)
{
   if (fxMesa->fallback & FX_FALLBACK_RENDER_MODE)
      return NVD_RM;
   if (fxMesa->fallback)
      return NVD_SW;
   switch (fxMesa->d3state) {
   case FXD3S_SKIP:       return fxMesa->d3why == FXD3_WHY_NV_CULL ? NVD_CULL : NVD_DROP;
   case FXD3S_NV_ZERO:    return NVD_ZERO;
   case FXD3S_NV_FALLOFF: return NVD_P1;
   case FXD3S_NV_AMB:     return NVD_A;
   case FXD3S_NV_AMBV:    return NVD_AV;
   case FXD3S_NV_COLOR:   return NVD_P35;
   case FXD3S_NV_SPEC:    return NVD_P4;
   default:               break;
   }
   /* P2 is the DOT3 pass under combiners (combiners off, a DOT3 draw is
    * the ARB path's: "hw") */
   if (ctx->NVCombine.enabled && fxMesa->d3state == FXD3S_DOT3)
      return NVD_P2;
   if (ctx->NVCombine.enabled && fxMesa->d3state == FXD3S_DOT3V)
      return NVD_P2V;
   return NVD_HW;
}

static const char *const nvd_actname[] = { "zero", "drop", "rm", "sw", "hw", "?",
                                           "p1", "a", "av", "p35", "p2", "p2v", "p4",
                                           "cull" };

static void
nvd_count(fxMesaContext fxMesa, int act)
{
   const struct fxnvm_ctx *c = fxMesa->nvm;
   nvd_draws++;
   if (!c) {
      nvd_nomem++;
      return;
   }
   if (c->kind >= 0 && c->kind < FXNVM_NKINDS)
      nvd_kind[c->kind]++;
   if (c->kind == FXNVM_COLOR && c->variant >= 0 && c->variant < FXNVM_NVARIANTS)
      nvd_var[c->variant]++;
   if (c->why >= 0 && c->why < FXNVM_NWHY)
      nvd_why[c->why]++;
   if (c->kind == FXNVM_UNKNOWN)
      nvd_unknown(c->hash);
   switch (act) {
   case NVD_ZERO: nvd_zero++; break;
   case NVD_DROP: nvd_drop++; break;
   case NVD_CULL: nvd_cull++; break;
   case NVD_RM:   nvd_rm++; break;
   case NVD_SW:   nvd_sw++; break;
   case NVD_P1: case NVD_A: case NVD_AV: case NVD_P35: case NVD_P2: case NVD_P2V:
   case NVD_P4:
      nvd_prog[act - NVD_P1]++;
      break;
   default:       nvd_odd++; break;
   }
   if (c->soft) {
      nvd_soft++;
      if (act == NVD_DROP)
         nvd_softdrop++;
   }
}

static void
nvt_draw(GLcontext *ctx, fxMesaContext fxMesa, int nv, int act)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   const struct fxnvm_ctx *c = fxMesa->nvm;
   const GLubyte *m = ctx->Color.ColorMask;
   struct nvt_s s;
   GLuint i, count = 0;

   s.n = 0;
   s.b[0] = '\0';
   nvt_state_line(ctx, &s);
   if (ctx != nvt_last || !nvt_state_ok || strcmp(s.b, nvt_state)) {
      nvt_put(ctx, 'S', s.b);
      memcpy(nvt_state, s.b, (size_t) s.n + 1);
      nvt_state_ok = 1;
   }
   if (nv && (!nvt_prog_ok || !fxnv_same(&nvt_prog, &ctx->NVCombine))) {
      s.n = 0;
      s.b[0] = '\0';
      nvt_prog_line(&ctx->NVCombine, &s);
      nvt_put(ctx, 'N', s.b);
      nvt_prog = ctx->NVCombine;
      nvt_prog_ok = 1;
   }
   if (tnl->vb.Primitive)
      for (i = 0; i < tnl->vb.PrimitiveCount; i++)
         count += tnl->vb.Primitive[i].count;
   s.n = 0;
   s.b[0] = '\0';
   nvt_add(&s, "n=%lu nv=%d", nvt_drawno++, nv);
   if (nv && c)
      nvt_add(&s, " kind=%s var=%s why=%s act=%s key=%08x raw=0x%x soft=%d look=%lu miss=%lu",
              fxnvm_kind_name(c->kind),
              c->kind == FXNVM_COLOR ? fxnvm_variant_name(c->variant) : "-",
              fxnvm_why_name(c->why), nvd_actname[act], c->hash, c->raw, c->soft,
              c->lookups, c->misses);
   else
      nvt_add(&s, " kind=- var=- why=- act=%s key=- raw=- soft=- look=- miss=-",
              nvd_actname[act]);
   nvt_add(&s, " fb=0x%x d3=%d mask=%c%c%c%c serial=%u prims=%u count=%u verts=%u",
           fxMesa->fallback, (int) fxMesa->d3state,
           m[RCOMP] ? 'r' : '-', m[GCOMP] ? 'g' : '-', m[BCOMP] ? 'b' : '-',
           m[ACOMP] ? 'a' : '-', ctx->NVCombine.serial,
           (unsigned) tnl->vb.PrimitiveCount, (unsigned) count, (unsigned) tnl->vb.Count);
   nvt_put(ctx, 'D', s.b);
}

/* tnl->Driver.RunPipeline, where RETROGL_NV10 is advertised or traced */
static void
fxnv_run(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   const unsigned long tinted = fxd3_tinted;
   int nv, act;
   nvd_prev(ctx);
   /* [S4 review] a P4 draw set TMU0's scale to the lobe's (fxnvsetup.h
    * fxnvSpecRenderStart): back to what it was */
   if (fxMesa->nvP4Put)
      fxnvSpecDrawn(ctx);
   nv = ctx->NVCombine.enabled != 0;
   /* [S3] a P2 under combiners reads no primary colour (its combine is
    * MODULATE by white, fxnvsetup.h fxnv_p2_comb): the render start counted
    * a tinted one as ARB's (fxsetup.c fxd3PaletteForDraw) - moved here, so
    * the ARB path does no new work */
   if (nv && fxd3_tinted != tinted) {
      fxnv_p2tint += fxd3_tinted - tinted;
      fxd3_tinted = tinted;
   }
   if (!nv && !nvt_f)
      return;
   act = nvd_act(ctx, fxMesa);
   if (nv) {
      if (act == NVD_HW)
         act = NVD_ODD;                          /* under combiners: never (S3: P2 is p2/p2v) */
      nvd_count(fxMesa, act);
   }
   if (nvt_f && !nvt_cut)
      nvt_draw(ctx, fxMesa, nv, act);
}

/* ---- the hooks ---------------------------------------------------------------- */

static int
nvd_target(const GLcontext *ctx, int u)
{
   switch (ctx->Texture.Unit[u]._ReallyEnabled) {
   case 0: return FXNVM_T_OFF;
   case TEXTURE_2D_BIT: return FXNVM_T_2D;
   case TEXTURE_CUBE_BIT: return FXNVM_T_CUBE;
   default: return FXNVM_T_OTHER;
   }
}

/* fxdd.c fx_check_IsInHardware, under combiners, in the place of fxd3_classify */
void
fxnvClassify(GLcontext *ctx)
{
   struct fxnvm_ctx *c = FX_CONTEXT(ctx)->nvm;
   const GLubyte *m = ctx->Color.ColorMask;
   unsigned int mask;
   if (!c)
      return;
   mask = (m[RCOMP] ? FXNVM_MASK_R : 0u) | (m[GCOMP] ? FXNVM_MASK_G : 0u)
        | (m[BCOMP] ? FXNVM_MASK_B : 0u) | (m[ACOMP] ? FXNVM_MASK_A : 0u);
   fxnvm_classify(c, &ctx->NVCombine, mask);
   c->why = fxnvm_targets(c->kind, nvd_target(ctx, 0), nvd_target(ctx, 1));
   c->raw = 0;
   c->soft = 0;
}

/* [S3] whether unit u's texture is paletted, as fxdd.c fxd3_classify asks it
 * (its base image's format) */
static int
nvd_paletted(const GLcontext *ctx, int u)
{
   const struct gl_texture_object *t = ctx->Texture.Unit[u]._Current;
   const struct gl_texture_image *img;
   if (!t || t->BaseLevel < 0 || t->BaseLevel >= MAX_TEXTURE_LEVELS)
      return 0;
   img = t->Image[0][t->BaseLevel];
   return img && img->Format == GL_COLOR_INDEX;
}

/* [S3] fxdd.c fx_check_IsInHardware, under combiners, after fxnvClassify: the
 * draw's state (fxnvhw.h fxnvh_state) - a program of the card's, P2 through
 * 0.1.105's DOT3 pass, or S1's rule - with the reason in *why when it is
 * FXD3S_SKIP. A changed combiner state also sets the texture state up again:
 * a constant (C0, C1) or a variant changes no d3state, and the setup is what
 * reads them (fxnvsetup.h). */
GLuint
fxnvHwState(GLcontext *ctx, GLuint *why)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   const struct fxnvm_ctx *c = fxMesa->nvm;
   const GLubyte *m = ctx->Color.ColorMask;
   struct fxnvh_in in;
   unsigned int w;
   int st;

   in.kind = c ? c->kind : FXNVM_UNKNOWN;        /* no matcher: S1's rule */
   in.why = c ? c->why : FXNVM_WHY_FORM;
   in.cmbext = fxMesa->HaveCmbExt != 0;
   in.two_tmus = fxMesa->haveTwoTMUs != 0;
   in.u0_pal = nvd_paletted(ctx, 0);
   in.u1_pal = nvd_paletted(ctx, 1);
   in.shared = fxMesa->haveGlobalPaletteTexture != 0;
   in.d3mode = fxd3_mode_cur;
   in.rgb = fxnv_s1_fallback(m[RCOMP], m[GCOMP], m[BCOMP]) == FXNV_S1_DROP;
   /* [S4] P4 in the flat mode (fxnvspec.h); [S5] and in the ratio mode
    * (fxnvratio.h fxnvr_p4_rule); every other state fxnvhw.h's */
   st = fxnvs_state(&in, fxnvr_p4_rule(fxnv10_mode_cur), &w);
   *why = w;
   if (ctx->NVCombine.serial != fxMesa->nvSerial) {
      fxMesa->nvSerial = ctx->NVCombine.serial;
      fxMesa->new_state |= FX_NEW_TEXTURING;
   }
   /* [S5] the ratio mode: a culled P4, or a P5 of the culled call, is not
    * drawn (fxnvsetup.h fxnvRatioRun) */
   if (fxMesa->nvr && fxnvRatioRun(ctx, (GLuint) st)) {
      *why = FXD3_WHY_NV_CULL;
      return FXD3S_SKIP;
   }
   return (GLuint) st;
}

/* [S3] fxvb.c fxChooseVertexState: the units an NV state's vertices carry;
 * [S5] a P4 the ratio mode set up with the ratio carries both (the lobe's
 * coordinates from unit 1 on TMU0, the bump map's from unit 0 on TMU1) */
GLuint
fxnvEmitUnits(GLcontext *ctx, GLuint st, GLuint enabled)
{
   const struct fxnvr_ctx *r = FX_CONTEXT(ctx)->nvr;
   if (st == FXD3S_NV_SPEC && r && r->setmap == FXNVR_MAP_RATIO)
      return enabled & 3u;
   return fxnvs_emit_units((int) st, enabled);
}

/* fxtris.c fxCheckIsInHardware, under combiners: the bits the check raised
 * (raw) and whether S1's rule converted them (act != 0: section 5.5's soft). A
 * check that returned before the NV block (the render mode, the stencil)
 * left d3state FXD3S_NONE: the draw is classified here. */
void
fxnvNoteFallback(GLcontext *ctx, GLuint raw, int act)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct fxnvm_ctx *c = fxMesa->nvm;
   if (!c)
      return;
   if (fxMesa->d3state == FXD3S_NONE)
      fxnvClassify(ctx);
   c->raw = raw;
   c->soft = act != 0;
   if (act)
      c->why = FXNVM_WHY_SOFT;
}

/* ---- [S5] the ratio mode (RETROGL_NV10=ratio; fxnvratio.h, fxnvsetup.h) ------------
 *
 * Installed only where the extension is advertised in the ratio mode
 * (fxnvRatioInit): every other mode, and the ARB path, reach none of it.
 *  - glDrawElements / glDrawRangeElements are recorded (fxnvratio.h struct
 *    fxnvr_call) while they are drawn, so a P4's decision reads the whole
 *    call - its index list, and unit 1's array as it was at the call: the
 *    TNL module re-points the arrays while it draws. Wrapped in the TNL
 *    module's vertex format (what the dispatch swaps in) and in the dispatch
 *    where it is already there; the vertices stored before a call are drawn
 *    before it is recorded, and a small call's own (the TNL module draws one
 *    through the immediate interface) before it ends.
 *  - the texel facts (fxnvsetup.h fxnvr_tex_get) are taken again after every
 *    image specification of the texture, and freed with its driver data.
 *  - the pipeline run (fxnvr_run, around fxnv_run): the check that decides
 *    a run is forced where its answer can differ with no GL state change - a
 *    P4 of a call not yet decided, the run after a run that was not drawn, a
 *    colour run while the partner skip is armed; after the run, TMU1's scale
 *    goes back and the partner skip ends at a run that wrote alpha. A clear
 *    that writes alpha ends it too. */

static void (GLAPIENTRYP nvr_de_o)(GLenum, GLsizei, GLenum, const GLvoid *);
static void (GLAPIENTRYP nvr_dre_o)(GLenum, GLuint, GLuint, GLsizei, GLenum, const GLvoid *);
static void (*nvr_ti2d_o)(GLcontext *, GLenum, GLint, GLint, GLint, GLint, GLint, GLenum,
                          GLenum, const GLvoid *, const struct gl_pixelstore_attrib *,
                          struct gl_texture_object *, struct gl_texture_image *);
static void (*nvr_tsi2d_o)(GLcontext *, GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum,
                           GLenum, const GLvoid *, const struct gl_pixelstore_attrib *,
                           struct gl_texture_object *, struct gl_texture_image *);
static void (*nvr_cti2d_o)(GLcontext *, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLsizei,
                           const GLvoid *, struct gl_texture_object *,
                           struct gl_texture_image *);
static void (*nvr_ctsi2d_o)(GLcontext *, GLenum, GLint, GLint, GLint, GLsizei, GLint, GLenum,
                            GLsizei, const GLvoid *, struct gl_texture_object *,
                            struct gl_texture_image *);
static void (*nvr_del_o)(GLcontext *, struct gl_texture_object *);
static void (*nvr_clear_o)(GLcontext *, GLbitfield, GLboolean, GLint, GLint, GLint, GLint);

static int
nvr_tsize(GLenum type)
{
   return type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2
        : type == GL_UNSIGNED_INT ? 4 : 0;
}

/* an array's first element, through its buffer object (NULL: a buffer with
 * no store, or the offset past it); *limit its bytes from there (0: client
 * memory) */
static const GLubyte *
nvr_array(const struct gl_client_array *a, unsigned long *limit)
{
   const struct gl_buffer_object *b = a->BufferObj;
   *limit = 0;
   if (b && b->Name) {
      const unsigned long off = (unsigned long) a->Ptr;
      if (!b->Data || off >= (unsigned long) b->Size)
         return NULL;
      *limit = (unsigned long) b->Size - off;
      return (const GLubyte *) b->Data + off;
   }
   return (const GLubyte *) a->Ptr;
}

/* the call recorded (1) - under combiners, outside glBegin/glEnd, an index
 * list it can read (the element buffer's bounds as Mesa checks them) - else
 * 0 and the call is drawn as it is */
static int
nvr_begin(GLcontext *ctx, struct fxnvr_ctx *r, GLsizei count, GLenum type,
          const GLvoid *indices)
{
   const struct gl_buffer_object *eb = ctx->Array.ElementArrayBufferObj;
   const struct gl_client_array *t1 = &ctx->Array.TexCoord[1];
   const int ts = nvr_tsize(type);
   struct fxnvr_call *c = &r->call;
   const GLubyte *idx = (const GLubyte *) indices;
   unsigned long lim;

   if (c->active || !ctx->NVCombine.enabled || !ts || count <= 0
       || ctx->Driver.CurrentExecPrimitive != PRIM_OUTSIDE_BEGIN_END)
      return 0;
   if (eb && eb->Name) {
      const unsigned long off = (unsigned long) indices;
      if (!eb->Data || off > (unsigned long) eb->Size
          || (unsigned long) count > ((unsigned long) eb->Size - off) / (unsigned long) ts)
         return 0;
      idx = (const GLubyte *) eb->Data + off;
   }
   if (!idx)
      return 0;
   FLUSH_VERTICES(ctx, 0);
   if (++r->seq == 0)
      r->seq = 1;
   c->seq = r->seq;
   c->idx = idx;
   c->tsize = ts;
   c->count = (unsigned int) count;
   c->key.v = nvr_array(&ctx->Array.Vertex, &lim);
   c->key.vstride = (int) ctx->Array.Vertex.StrideB;
   c->key.idx = idx;
   c->key.type = (int) type;
   c->key.count = (int) count;
   c->h = NULL;
   c->hstride = 0;
   c->hlimit = 0;
   c->hsize = t1->Enabled ? (int) t1->Size : 0;
   if (t1->Enabled && t1->Size >= 3 && t1->Type == GL_FLOAT && t1->StrideB > 0) {
      c->h = nvr_array(t1, &c->hlimit);
      c->hstride = (unsigned int) t1->StrideB;
   }
   c->active = 1;
   return 1;
}

static void
nvr_end(GLcontext *ctx, struct fxnvr_ctx *r)
{
   FLUSH_VERTICES(ctx, 0);
   r->call.active = 0;
}

static void GLAPIENTRY
nvr_DrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
   GET_CURRENT_CONTEXT(ctx);
   struct fxnvr_ctx *r = FX_CONTEXT(ctx)->nvr;
   if (r && nvr_begin(ctx, r, count, type, indices)) {
      nvr_de_o(mode, count, type, indices);
      nvr_end(ctx, r);
   }
   else
      nvr_de_o(mode, count, type, indices);
}

static void GLAPIENTRY
nvr_DrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                      const GLvoid *indices)
{
   GET_CURRENT_CONTEXT(ctx);
   struct fxnvr_ctx *r = FX_CONTEXT(ctx)->nvr;
   if (r && nvr_begin(ctx, r, count, type, indices)) {
      nvr_dre_o(mode, start, end, count, type, indices);
      nvr_end(ctx, r);
   }
   else
      nvr_dre_o(mode, start, end, count, type, indices);
}

/* a texture's texel facts, stale after an image specification */
static void
nvr_stale(struct gl_texture_object *t)
{
   if (t && t->DriverData) {
      struct fxnvr_tex *x = (struct fxnvr_tex *) fxTMGetTexInfo(t)->nvrTex;
      if (x)
         x->valid = 0;
   }
}

static void
nvr_TexImage2D(GLcontext *ctx, GLenum target, GLint level, GLint internalFormat, GLint width,
               GLint height, GLint border, GLenum format, GLenum type, const GLvoid *pixels,
               const struct gl_pixelstore_attrib *packing, struct gl_texture_object *t,
               struct gl_texture_image *img)
{
   nvr_ti2d_o(ctx, target, level, internalFormat, width, height, border, format, type, pixels,
              packing, t, img);
   nvr_stale(t);
}

static void
nvr_TexSubImage2D(GLcontext *ctx, GLenum target, GLint level, GLint x, GLint y, GLsizei width,
                  GLsizei height, GLenum format, GLenum type, const GLvoid *pixels,
                  const struct gl_pixelstore_attrib *packing, struct gl_texture_object *t,
                  struct gl_texture_image *img)
{
   nvr_tsi2d_o(ctx, target, level, x, y, width, height, format, type, pixels, packing, t, img);
   nvr_stale(t);
}

static void
nvr_CompressedTexImage2D(GLcontext *ctx, GLenum target, GLint level, GLint internalFormat,
                         GLsizei width, GLsizei height, GLint border, GLsizei size,
                         const GLvoid *data, struct gl_texture_object *t,
                         struct gl_texture_image *img)
{
   nvr_cti2d_o(ctx, target, level, internalFormat, width, height, border, size, data, t, img);
   nvr_stale(t);
}

static void
nvr_CompressedTexSubImage2D(GLcontext *ctx, GLenum target, GLint level, GLint x, GLint y,
                            GLsizei width, GLint height, GLenum format, GLsizei size,
                            const GLvoid *data, struct gl_texture_object *t,
                            struct gl_texture_image *img)
{
   nvr_ctsi2d_o(ctx, target, level, x, y, width, height, format, size, data, t, img);
   nvr_stale(t);
}

/* the facts go with the driver data (this hook needs no context state: the
 * shared state is freed after fxnvDestroy) */
static void
nvr_DeleteTexture(GLcontext *ctx, struct gl_texture_object *t)
{
   if (t && t->DriverData) {
      tfxTexInfo *ti = fxTMGetTexInfo(t);
      if (ti->nvrTex) {
         FREE(ti->nvrTex);
         ti->nvrTex = NULL;
      }
   }
   nvr_del_o(ctx, t);
}

static void
nvr_Clear(GLcontext *ctx, GLbitfield mask, GLboolean all, GLint x, GLint y, GLint w, GLint h)
{
   struct fxnvr_ctx *r = FX_CONTEXT(ctx)->nvr;
   if (r && r->skip.armed && ctx->Color.ColorMask[ACOMP]
       && (mask & ~(GLbitfield) (DD_DEPTH_BIT | DD_STENCIL_BIT | DD_ACCUM_BIT))) {
      r->skip.armed = 0;
      fxnvr_n[FXNVR_C_DISARM]++;
   }
   nvr_clear_o(ctx, mask, all, x, y, w, h);
}

/* tnl->Driver.RunPipeline in the ratio mode */
static void
fxnvr_run(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct fxnvr_ctx *r = fxMesa->nvr;
   int drawn;

   if (!r) {
      fxnv_run(ctx);
      return;
   }
   r->inrun = 1;
   r->culled = 0;
   r->skipped = 0;
   if (ctx->NVCombine.enabled && !(fxMesa->new_gl_state & _FX_NEW_IS_IN_HARDWARE)) {
      const GLuint st = fxMesa->d3state;
      const unsigned long want = r->call.active ? r->call.seq : 0ul;
      if ((st == FXD3S_NV_SPEC && (!r->decided || r->dseq != want))
          || (st == FXD3S_SKIP && fxMesa->d3why == FXD3_WHY_NV_CULL)
          || (st == FXD3S_NV_COLOR && r->skip.armed))
         fxMesa->new_gl_state |= _NEW_HINT;   /* fxtris.c fxRunPipeline: the check */
   }
   fxnv_run(ctx);
   fxnvRatioDrawn(ctx);
   drawn = !(fxMesa->d3state == FXD3S_SKIP && !fxMesa->fallback);
   if (r->skip.armed) {
      fxnvr_skip_after(&r->skip, r->culled, r->skipped,
                       drawn && ctx->RenderMode == GL_RENDER && ctx->Color.ColorMask[ACOMP]);
      if (!r->skip.armed)
         fxnvr_n[FXNVR_C_DISARM]++;
   }
   r->inrun = 0;
}

#define NVR_HOOK(slot, o, fn) do { \
      if (!(o)) \
         (o) = (slot); \
      if ((slot) == (o)) \
         (slot) = (fn); \
   } while (0)

/* the ratio mode's hooks on ctx->Driver: fxdd.c fxSetupDDPointers assigns
 * every one of these slots again - at fxMesaMakeCurrent, after fxnvInstall
 * ran at the context's creation - and calls this at its end when the ratio
 * mode is on, so the hooks hold across a make-current (NVR_HOOK keeps the
 * first original and replaces only that) */
void
fxnvRatioHooks(GLcontext *ctx)
{
   NVR_HOOK(ctx->Driver.TexImage2D, nvr_ti2d_o, nvr_TexImage2D);
   NVR_HOOK(ctx->Driver.TexSubImage2D, nvr_tsi2d_o, nvr_TexSubImage2D);
   NVR_HOOK(ctx->Driver.CompressedTexImage2D, nvr_cti2d_o, nvr_CompressedTexImage2D);
   NVR_HOOK(ctx->Driver.CompressedTexSubImage2D, nvr_ctsi2d_o, nvr_CompressedTexSubImage2D);
   NVR_HOOK(ctx->Driver.DeleteTexture, nvr_del_o, nvr_DeleteTexture);
   NVR_HOOK(ctx->Driver.Clear, nvr_clear_o, nvr_Clear);
}

/* fxnvInstall, the ratio mode: the context's state and every hook above. No
 * memory: P4 is drawn as the flat mode draws it (fxnvsetup.h), and said so */
static void
fxnvRatioInit(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct fxnvr_ctx *r;

   if (fxMesa->nvr)
      return;
   r = (struct fxnvr_ctx *) CALLOC(sizeof(struct fxnvr_ctx));
   if (!r) {
      rgl_log("nv10: no memory for the ratio mode (%u bytes) - P4 is drawn with the flat "
              "mode's lobe", (unsigned) sizeof(struct fxnvr_ctx));
      return;
   }
   r->setreq = r->setmap = FXNVR_MAP_NONE;
   r->setlobe = r->setshift = r->setcls = r->setwhy = -1;
   fxMesa->nvr = r;
   if (tnl->Driver.RunPipeline == fxnv_run)
      tnl->Driver.RunPipeline = fxnvr_run;
   NVR_HOOK(tnl->exec_vtxfmt.DrawElements, nvr_de_o, nvr_DrawElements);
   NVR_HOOK(tnl->exec_vtxfmt.DrawRangeElements, nvr_dre_o, nvr_DrawRangeElements);
   if (ctx->Exec->DrawElements == nvr_de_o)
      ctx->Exec->DrawElements = nvr_DrawElements;
   if (ctx->Exec->DrawRangeElements == nvr_dre_o)
      ctx->Exec->DrawRangeElements = nvr_DrawRangeElements;
   fxnvRatioHooks(ctx);
   rgl_log("nv10: ratio mode - P4 by its call (H0 over the index list, the cull, the "
           "partner skip, the ratio x2 / x4, the effective lobe's classes; fxnvratio.h)");
}

/* fxdd.c fxDDInitExtensions, where fxnv10_installs(): the matcher (where the
 * extension is advertised), the per-draw counts and the trace */
void
fxnvInstall(GLcontext *ctx, int advertised)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);

   if (!nvt_read) {
      const char *p = getenv("RETROGL_NV10_TRACE");
      nvt_read = 1;
      if (p && *p) {
         const char *mb = getenv("RETROGL_NV10_TRACE_MB");
         long n = mb ? strtol(mb, NULL, 10) : 0;
         nvt_cap = (unsigned long) (n > 0 && n <= 4000 ? n : NVT_CAP_MB) << 20;
         nvt_f = fopen(p, "w");
         if (nvt_f) {
            nvt_bytes = (unsigned long) fprintf(nvt_f, "# retrogl nv10 trace v1 - exe %s, "
                                                "RETROGL_NV10=%s, at most %lu MB "
                                                "(icdnv10s2/README.md)\n",
                                                fxnv10_exe_name(fxwgl_exe_path()),
                                                fxnv10_mode_name(fxnv10_mode_cur),
                                                nvt_cap >> 20);
            rgl_log("nv10: RETROGL_NV10_TRACE=%s - every combiner call and every draw is "
                    "traced (format v1), at most %lu MB", p, nvt_cap >> 20);
         }
         else
            rgl_log("nv10: RETROGL_NV10_TRACE=%s could not be opened for writing - NO TRACE", p);
      }
   }
   if (!nvd_memo_read) {
      nvd_memo_on = fxdm_offon(getenv("RETROGL_NV10MEMO"), &nvd_memo_known) == FXDM_ON;
      nvd_memo_read = 1;
   }
   if (advertised && !fxMesa->nvm) {
      fxMesa->nvm = (struct fxnvm_ctx *) CALLOC(sizeof(struct fxnvm_ctx));
      if (!fxMesa->nvm)
         rgl_log("nv10: no memory for the matcher (%u bytes) - draws under combiners take "
                 "S1's rule and are counted only as draws", (unsigned) sizeof(struct fxnvm_ctx));
      else {
         fxMesa->nvm->memo_on = nvd_memo_on;
         /* [0.1.111-nv10memo] */
         rgl_log("nv10 memo: RETROGL_NV10MEMO=%d%s (fxnvmatch.h) - %s", nvd_memo_on,
                 nvd_memo_known ? "" : " [unknown value: 0 applies]",
                 nvd_memo_on ? "a draw whose combiner program (constants aside) and colour "
                               "mask equal one of the last 16 classified takes that one's "
                               "answer while its cache entry still holds the key; the key is "
                               "not rebuilt"
                             : "every classify whose serial moved builds and hashes the key "
                               "(0.1.108-int)");
      }
   }
   if (advertised || nvt_f) {
      if (!nvd_prev)
         nvd_prev = tnl->Driver.RunPipeline;
      if (tnl->Driver.RunPipeline == nvd_prev)
         tnl->Driver.RunPipeline = fxnv_run;
   }
   if (advertised && fxnv10_mode_cur == FXNV_RATIO)   /* [S5] */
      fxnvRatioInit(ctx);
   if (nvt_f) {
      char b[96];
      nvt_wrap(ctx);
      _snprintf(b, sizeof(b), "install context %d advertised %d", nvt_ctxno(ctx),
                advertised ? 1 : 0);
      b[sizeof(b) - 1] = '\0';
      nvt_write('X', b);
      nvt_last = NULL;
   }
}

/* fxapi.c fxMesaDestroyContext, where fxnv10_installs(): the totals (where
 * the extension was advertised), the matcher's memory, the trace to the file */
void
fxnvDestroy(fxMesaContext fxMesa)
{
   struct fxnvm_ctx *c = fxMesa->nvm;
   if (c) {
      nvd_lookups += c->lookups;
      nvd_misses += c->misses;
      nvd_memo_hits += c->memo_hits;
      nvd_memo_made += c->memo_made;
      nvd_memo_stale += c->memo_stale;
   }
   if (fxnv10_adv) {
      struct nvt_s u;
      int i;
      u.n = 0;
      u.b[0] = '\0';
      if (!nvd_unk_fill)
         nvt_add(&u, "none");
      for (i = 0; i < nvd_unk_fill; i++)
         nvt_add(&u, "%s%08x x%lu", i ? ", " : "", nvd_unk_hash[i], nvd_unk_n[i]);
      if (nvd_unk_other)
         nvt_add(&u, " (+%lu draw(s) of later ones)", nvd_unk_other);
      rgl_log("nv10 totals: RETROGL_NV10=%s (S4: P1, P2, A, P3/P5 and, in the flat mode, P4 "
              "drawn by programs of their own - the next two lines; unknown programs, and P4 "
              "in the other modes, by S1's rule) - %lu draw(s) "
              "under combiners: falloff %lu, bump_l %lu, spec "
              "%lu, amb %lu, color %lu (modulate %lu, inverse %lu, ignore %lu), unknown %lu; "
              "why: s2 %lu, form %lu, unit0 %lu, unit1 %lu, soft %lu; drawn with source alpha 0 "
              "%lu, dropped %lu, feedback/select %lu, to software %lu (must be 0), other %lu "
              "(must be 0), unclassified %lu; unknown programs (first 8): %s; classifier: %lu "
              "lookup(s), %lu miss(es); soft %lu (draws with a software-fallback bit under "
              "combiners, converted, never taken; %lu of those dropped; %lu conversion(s)); "
              "S1's counters: %lu check(s) ending in source alpha 0, %lu draw(s) dropped by "
              "S1's colour-mask rule (they write R, G or B, whatever their kind), %lu dropped "
              "after a software-fallback bit",
              fxnv10_mode_name(fxnv10_mode_cur), nvd_draws,
              nvd_kind[FXNVM_FALLOFF], nvd_kind[FXNVM_BUMP_L], nvd_kind[FXNVM_SPEC],
              nvd_kind[FXNVM_AMB], nvd_kind[FXNVM_COLOR], nvd_var[FXNVM_V_MODULATE],
              nvd_var[FXNVM_V_INVERSE], nvd_var[FXNVM_V_IGNORE], nvd_kind[FXNVM_UNKNOWN],
              nvd_why[FXNVM_WHY_S2], nvd_why[FXNVM_WHY_FORM], nvd_why[FXNVM_WHY_UNIT0],
              nvd_why[FXNVM_WHY_UNIT1], nvd_why[FXNVM_WHY_SOFT],
              nvd_zero, nvd_drop, nvd_rm, nvd_sw, nvd_odd, nvd_nomem, u.b,
              nvd_lookups, nvd_misses, nvd_soft, nvd_softdrop, fxnv_soft,
              fxnv_zero, fxnv_unknown, fxnv_softdrop);
      /* [0.1.111-nv10memo] fxnvmatch.h's program memo (0 of N when off) */
      rgl_log("nv10 memo totals: RETROGL_NV10MEMO=%d - %lu of the classifier's %lu lookup(s) "
              "answered by the program memo (no key built), %lu memo(s) made, %lu found stale "
              "(their cache entry rewritten since)",
              nvd_memo_on, nvd_memo_hits, nvd_lookups, nvd_memo_made, nvd_memo_stale);
      /* [S3] fxnvhw.h's programs, and the palette owner (fxnvsetup.h, fxsetup.c) */
      rgl_log("nv10 programs: drawn p1 %lu, a %lu, a unpaletted %lu, p3/p5 %lu, p2 %lu, p2 per "
              "vertex %lu; texture setups p1 %lu, a %lu, a unpaletted %lu, p3/p5 %lu, p2 %lu; "
              "A's table sent %lu, kept %lu; DOT3 setups that found an NV table %lu (a P2's "
              "or an ARB draw's: each sends at its render start), DOT3 render starts with no "
              "light: after an NV table %lu (sent the last DOT3 key), P2 ones in the vertex "
              "mode %lu (drawn white); P2 draws whose primary colour is not white %lu (P2 "
              "reads none)",
              nvd_prog[0], nvd_prog[1], nvd_prog[2], nvd_prog[3], nvd_prog[4], nvd_prog[5],
              fxnv_setups[0], fxnv_setups[1], fxnv_setups[2], fxnv_setups[3], fxnv_setups[4],
              fxnv_amb_sent, fxnv_amb_kept, fxnv_p2_defer, fxnv_p2_nolight, fxnv_p2_white_n,
              fxnv_p2tint);
      /* [S4] P4 in the flat mode (fxnvspec.h, fxnvsetup.h) */
      rgl_log("nv10 p4: drawn %lu (the flat mode's true lobe); texture setups %lu; lobe tables "
              "made %lu; lobe downloads into TMU0 %lu (the first, and each after an eviction); "
              "setups that left it outside TMU0 %lu (must be 0); render starts %lu, of those at "
              "the table's zero corner (source alpha 0): unit 1 not the normalisation cube %lu, "
              "fewer than 3 coordinates %lu, no table %lu; render starts with no TMU0 scale %lu",
              nvd_prog[6], fxnv_p4_setups, fxnv_p4_built, fxnv_p4_loads, fxnv_p4_tmu1,
              fxnv_p4_starts, fxnv_p4_fb[FXNVS_FB_NOTNORM], fxnv_p4_fb[FXNVS_FB_SIZE],
              fxnv_p4_fb[FXNVS_FB_NOTABLE], fxnv_p4_noscale);
      /* [S5] the ratio mode (fxnvratio.h, fxnvsetup.h, above) */
      if (fxnv10_mode_cur == FXNV_RATIO) {
         const unsigned long *n = fxnvr_n;
         rgl_log("nv10 ratio: P4 render starts (the p4 line's drawn is every mapping's) - "
                 "the ratio x2 by lobe (31.4/45/60/75 degrees) %lu/%lu/%lu/%lu, x4 (75 degrees) "
                 "%lu; the effective lobe by class (10/20/30/40 degrees) %lu/%lu/%lu/%lu, of "
                 "those incoherent %lu, H0 beyond 75 degrees %lu, unpaletted %lu, one TMU %lu; "
                 "_flat's true lobe %lu; the zero corner %lu; no table %lu. Not drawn: culled "
                 "calls %lu, culled runs %lu, P5 runs skipped %lu (%lu run(s) in all, the cull "
                 "counts %lu and %lu); skips ended by an alpha writer %lu; colour runs while "
                 "armed with no recorded call %lu (drawn). Decisions from the call %lu (indices "
                 "%lu, vertices %lu), with a zero, Inf or NaN H %lu, spanning too much %lu; "
                 "from the texture alone %lu; later runs of a decided call %lu. G tables sent "
                 "%lu, kept %lu; class tables made %lu; texture scans %lu; ratio setups with "
                 "the textures on the wrong TMUs %lu (must be 0), with a bump map not P_8 %lu; "
                 "P4 setups outside a draw %lu",
                 n[FXNVR_C_RATIO2], n[FXNVR_C_RATIO2 + 1], n[FXNVR_C_RATIO2 + 2],
                 n[FXNVR_C_RATIO2 + 3], n[FXNVR_C_RATIO4], n[FXNVR_C_EFF], n[FXNVR_C_EFF + 1],
                 n[FXNVR_C_EFF + 2], n[FXNVR_C_EFF + 3], n[FXNVR_C_EFFWHY + FXNVR_EFF_INCOH],
                 n[FXNVR_C_EFFWHY + FXNVR_EFF_FAR], n[FXNVR_C_EFFWHY + FXNVR_EFF_UNPAL],
                 n[FXNVR_C_EFFWHY + FXNVR_EFF_ONE], n[FXNVR_C_FLAT], n[FXNVR_C_ZERO],
                 n[FXNVR_C_NOTAB], n[FXNVR_C_CULLCALL], n[FXNVR_C_CULLRUN], n[FXNVR_C_SKIP],
                 n[FXNVR_C_CULLRUN] + n[FXNVR_C_SKIP], nvd_cull, fxnv_culled,
                 n[FXNVR_C_DISARM], n[FXNVR_C_NOKEY], n[FXNVR_C_CALLS], n[FXNVR_C_IDX],
                 n[FXNVR_C_VTX], n[FXNVR_C_BADH], n[FXNVR_C_BIG], n[FXNVR_C_RUNS],
                 n[FXNVR_C_REUSE], n[FXNVR_C_GSENT], n[FXNVR_C_GKEPT], n[FXNVR_C_CLASS],
                 n[FXNVR_C_SCANS], n[FXNVR_C_PLACE], n[FXNVR_C_NOTP8], n[FXNVR_C_OUTRUN]);
      }
   }
   if (c) {
      FREE(c);
      fxMesa->nvm = NULL;
   }
   /* [S4] the lobes (the shared texture list is still whole here); [S5] the
    * ratio mode's class tables and state */
   if (fxMesa->glCtx) {
      fxnvSpecFree(fxMesa->glCtx);
      fxnvRatioFree(fxMesa->glCtx);
   }
   if (nvt_f && !nvt_cut) {
      char b[64];
      _snprintf(b, sizeof(b), "destroy context %d", nvt_ctxno(fxMesa->glCtx));
      b[sizeof(b) - 1] = '\0';
      nvt_write('X', b);
      nvt_last = NULL;
      fflush(nvt_f);
   }
}

#else

/*
 * Need this to provide at least one external definition.
 */
extern int gl_fx_dummy_function_nvdraw(void);
int
gl_fx_dummy_function_nvdraw(void)
{
   return 0;
}

#endif /* FX */
