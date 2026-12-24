/*
 * Mesa 3-D graphics library
 * Version:  4.0
 *
 * Copyright (C) 1999-2001  Brian Paul   All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * BRIAN PAUL BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
 * AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Authors:
 *    Keith Whitwell <keith@tungstengraphics.com>
 *    Daniel Borca <dborca@users.sourceforge.net>
 */

#include "glheader.h"

#ifdef FX

#include "imports.h"
#include "mtypes.h"
#include "macros.h"
#include "colormac.h"
#include "nvfragprog.h"

#include "swrast/swrast.h"
#include "swrast_setup/swrast_setup.h"
#include "tnl/t_context.h"
#include "tnl/t_pipeline.h"

#include "fxdrv.h"
#include "fxcull.h"        /* [retro3dfx 0.1.101 candidate] RETROGL_CULL */
#include "fxstrip.h"       /* [retro3dfx 0.1.102 candidate] RETROGL_STRIPS */


GLboolean fxMultipass_ColorSum (GLcontext *ctx, GLuint pass);


/***********************************************************************
 * [retro3dfx 0.1.108-defer candidate] RETROGL_DEFER=<bytes>: lever D's
 * delay line (fxdefer.h has the switch, the gate and the test knobs).
 *
 * A draw expected to send at least twice the budget (1,880 B at 940) holds
 * its last calls - at least <budget> bytes of expected packets - and they are
 * made just before the ICD's next Glide call, or at fxRunPipeline's entry,
 * whichever comes first. A held call is grDrawVertexArray(mode, count,
 * pointers) or grDrawTriangle(a, b, c): its pointers are copied into the
 * line's own array (never the batched function's static one, which the next
 * chunk rewrites), and they point into fxMesa->verts, which only the next
 * pipeline run's BuildVertices rewrites - except a clipped polygon's new
 * vertices, which the next clip rewrites (tnl/t_vb_cliptmp.h starts every
 * clip at VB->Count): those are copied aside here. Only render_index 0
 * holds: the offset, two-side, flat and unfilled templates change a vertex
 * in place around TRI and put it back.
 *
 * The line: each call enters it; the oldest is made as soon as the rest
 * still hold at least the budget. A list call of more triangles than that
 * needs is split: its head is made at once and only its tail is held.
 * Expected bytes = triangles x 3 x the layout's vertex size for a list or a
 * triangle (x 0.762 when Glide tests the faces: RtCW's survival rate,
 * interleave/README.md), vertices x vertex size for a strip or a fan (Glide
 * sends those whole).
 ***********************************************************************/
extern int fxstrip_min;    /* RETROGL_STRIPS, below */
extern void rgl_log_x(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* fxwgl.c */

int fxdf_n = 0;             /* calls held */
int fxdf_flushing = 0;      /* the line is making its own calls */
int fxdf_white = 0;         /* RETROGL_TEST_WHITE=1 */
int fxdf_wdepth = 0;        /* RETROGL_TEST_WDEPTH=1 */
int fxdf_budget = 0;        /* RETROGL_DEFER bytes, 0 = off */
int fxdf_draw_ok = 0;       /* this pipeline run may hold (fxRunPipeline) */
static int fxdf_known = 0;
static int fxdf_prof = 0;   /* FX_PROFILE set at the first context */
static const GrVertex *fxdf_cbeg, *fxdf_cend;   /* this run's clip-made vertices */

#define FXDF_SURV   762     /* survivors x1000 when Glide tests the faces */
#define FXDF_NCALL  256
#define FXDF_NPTR   4096
#define FXDF_NVTX   256
#define FXDF_MAXBUDGET 16384

typedef struct {
   int tri;                 /* 1 = grDrawTriangle, 0 = grDrawVertexArray */
   int mode;                /* GR_TRIANGLES, GR_TRIANGLE_STRIP or GR_TRIANGLE_FAN */
   int count;               /* vertices */
   int off;                 /* its first pointer in fxdf_ptr */
   int vbeg;                /* the copies in use when it entered */
   int bytes;               /* its expected packet bytes */
} fxdf_call_t;

static fxdf_call_t fxdf_call[FXDF_NCALL];
static int fxdf_c0;         /* the oldest held call */
static void *fxdf_ptr[FXDF_NPTR];
static int fxdf_p1;         /* pointers in use end here */
static GrVertex fxdf_vtx[FXDF_NVTX];
static int fxdf_v1;         /* copies in use end here */
static int fxdf_bytes;      /* expected bytes held */

/* the vertex layout Glide has, for the expected packet bytes */
static unsigned fxdf_lay;
static int fxdf_vsize = 8;

/* counters: this FX_PROFILE period, and since the process started */
unsigned long fxdf_site[FXDF_NKINDS], fxdf_site_t[FXDF_NKINDS];
unsigned long long fxdf_site_b[FXDF_NKINDS], fxdf_site_bt[FXDF_NKINDS];
unsigned long fxdf_nhold, fxdf_nhold_t, fxdf_ndrain, fxdf_ndrain_t, fxdf_nsplit, fxdf_nsplit_t;
unsigned long fxdf_nelig, fxdf_nelig_t, fxdf_ncopy, fxdf_ncopy_t;

void
fxdf_read_switches(void)
{
   const char *e;
   if (fxdf_known)
      return;
   fxdf_known = 1;
   e = getenv("RETROGL_DEFER");
   fxdf_budget = (e && *e) ? atoi(e) : 0;
   if (fxdf_budget < 0)
      fxdf_budget = 0;
   if (fxdf_budget > FXDF_MAXBUDGET)
      fxdf_budget = FXDF_MAXBUDGET;
   e = getenv("RETROGL_TEST_WDEPTH");
   fxdf_wdepth = (e && e[0] == '1' && e[1] == 0);
   e = getenv("RETROGL_TEST_WHITE");
   fxdf_white = (e && e[0] == '1' && e[1] == 0);
   fxdf_prof = getenv("FX_PROFILE") != NULL;
#if FX_TRAP_GLIDE
   /* the trace shim has no gate: nothing may be held, nothing rewritten */
   fxdf_budget = 0;
   fxdf_wdepth = 0;
   fxdf_white = 0;
#endif
}

/* a parameter's bytes in the packet (glide.h GR_PARAM_*) */
static int
fxdf_param_bytes(unsigned p, int *bit)
{
   switch (p) {
   case GR_PARAM_XY:      *bit = 0;  return 8;
   case GR_PARAM_Z:       *bit = 1;  return 4;
   case GR_PARAM_W:       *bit = 2;  return 4;
   case GR_PARAM_Q:       *bit = 3;  return 4;
   case GR_PARAM_FOG_EXT: *bit = 4;  return 4;
   case GR_PARAM_A:       *bit = 5;  return 4;
   case GR_PARAM_RGB:     *bit = 6;  return 12;
   case GR_PARAM_PARGB:   *bit = 7;  return 4;
   case GR_PARAM_ST0:     *bit = 8;  return 8;
   case GR_PARAM_ST1:     *bit = 9;  return 8;
   case GR_PARAM_ST2:     *bit = 10; return 8;
   case GR_PARAM_Q0:      *bit = 11; return 4;
   case GR_PARAM_Q1:      *bit = 12; return 4;
   case GR_PARAM_Q2:      *bit = 13; return 4;
   }
   *bit = -1;
   return 0;
}

static void
fxdf_layout_size(void)
{
   static const unsigned ps[] = {
      GR_PARAM_XY, GR_PARAM_Z, GR_PARAM_W, GR_PARAM_Q, GR_PARAM_FOG_EXT, GR_PARAM_A,
      GR_PARAM_RGB, GR_PARAM_PARGB, GR_PARAM_ST0, GR_PARAM_ST1, GR_PARAM_ST2,
      GR_PARAM_Q0, GR_PARAM_Q1, GR_PARAM_Q2
   };
   int i, b, s = 0;
   for (i = 0; i < (int) (sizeof(ps) / sizeof(ps[0])); i++) {
      const int n = fxdf_param_bytes(ps[i], &b);
      if (fxdf_lay & (1u << b))
         s += n;
   }
   if (!(fxdf_lay & 1u))
      s += 8;             /* XY is always sent */
   fxdf_vsize = s;
}

void
fxdf_layout_note(unsigned param, unsigned mode)
{
   int b;
   (void) fxdf_param_bytes(param, &b);
   if (b < 0)
      return;
   if (mode == GR_PARAM_ENABLE)
      fxdf_lay |= 1u << b;
   else
      fxdf_lay &= ~(1u << b);
   fxdf_layout_size();
}

void
fxdf_reset_note(unsigned what)
{
   if (what == GR_VERTEX_PARAMETER) {
      fxdf_lay = 0;
      fxdf_layout_size();
   }
}

/* make one held call (the parentheses keep the gate's macro away) */
static void
fxdf_make(const fxdf_call_t *c)
{
   fxdf_flushing = 1;
   if (c->tri)
      (grDrawTriangle)(fxdf_ptr[c->off], fxdf_ptr[c->off + 1], fxdf_ptr[c->off + 2]);
   else
      (grDrawVertexArray)(c->mode, c->count, &fxdf_ptr[c->off]);
   fxdf_flushing = 0;
}

static void
fxdf_reset(void)
{
   fxdf_n = 0;
   fxdf_c0 = 0;
   fxdf_p1 = 0;
   fxdf_v1 = 0;
   fxdf_bytes = 0;
}

/* make the oldest held call */
static void
fxdf_pop(void)
{
   const fxdf_call_t *c = &fxdf_call[fxdf_c0];
   fxdf_make(c);
   fxdf_bytes -= c->bytes;
   fxdf_c0++;
   if (--fxdf_n == 0)
      fxdf_reset();
}

static void
fxdf_make_all(void)
{
   while (fxdf_n)
      fxdf_pop();
}

/* the gate (fxdefer.h): something other than a held draw is about to reach
 * Glide, so everything held goes first, in order */
void
fxdf_flush_site(int kind)
{
   if (!fxdf_n || fxdf_flushing)
      return;
   if (kind < 0 || kind >= FXDF_NKINDS)
      kind = FXDF_K_STATE;
   fxdf_site[kind]++;
   fxdf_site_b[kind] += (unsigned) fxdf_bytes;
   fxdf_make_all();
}

/* move the live calls, pointers and copies to the front; a pointer to a
 * copy moves with it */
static void
fxdf_compact(void)
{
   int i, k, po, vo;
   if (!fxdf_n) {
      fxdf_reset();
      return;
   }
   po = fxdf_call[fxdf_c0].off;
   vo = fxdf_call[fxdf_c0].vbeg;
   if (po > 0) {
      memmove(fxdf_ptr, fxdf_ptr + po, (size_t) (fxdf_p1 - po) * sizeof(void *));
      fxdf_p1 -= po;
   }
   if (vo > 0) {
      const char *lo = (const char *) (fxdf_vtx + vo);
      const char *hi = (const char *) (fxdf_vtx + fxdf_v1);
      memmove(fxdf_vtx, fxdf_vtx + vo, (size_t) (fxdf_v1 - vo) * sizeof(GrVertex));
      for (k = 0; k < fxdf_p1; k++) {
         const char *v = (const char *) fxdf_ptr[k];
         if (v >= lo && v < hi)
            fxdf_ptr[k] = (void *) ((GrVertex *) fxdf_ptr[k] - vo);
      }
      fxdf_v1 -= vo;
   }
   for (i = 0; i < fxdf_n; i++) {
      fxdf_call[i] = fxdf_call[fxdf_c0 + i];
      fxdf_call[i].off -= po;
      fxdf_call[i].vbeg -= vo;
   }
   fxdf_c0 = 0;
}

static int
fxdf_fits(int np, int nv)
{
   return fxdf_c0 + fxdf_n < FXDF_NCALL && fxdf_p1 + np <= FXDF_NPTR
       && fxdf_v1 + nv <= FXDF_NVTX;
}

/* a vertex the next clip rewrites (made by this run's clipping) */
static int
fxdf_is_clipvert(const void *v)
{
   return fxdf_cbeg && (const char *) v >= (const char *) fxdf_cbeg
       && (const char *) v < (const char *) fxdf_cend;
}

/* hold a call; copy = its clip-made vertices go aside first */
static void
fxdf_push(int tri, int mode, int n, void *const *src, int bytes, int copy)
{
   fxdf_call_t *c;
   int i, nv = 0;
   if (copy)
      for (i = 0; i < n; i++)
         nv += fxdf_is_clipvert(src[i]);
   if (!fxdf_fits(n, nv)) {
      fxdf_compact();
      if (!fxdf_fits(n, nv)) {
         fxdf_flush_site(FXDF_K_FULL);
         if (!fxdf_fits(n, nv)) {   /* larger than the line: make it now */
            if (tri)
               (grDrawTriangle)(src[0], src[1], src[2]);
            else
               (grDrawVertexArray)(mode, n, (void *) src);
            return;
         }
      }
   }
   c = &fxdf_call[fxdf_c0 + fxdf_n];
   c->tri = tri;
   c->mode = mode;
   c->count = n;
   c->off = fxdf_p1;
   c->vbeg = fxdf_v1;
   c->bytes = bytes;
   for (i = 0; i < n; i++) {
      void *v = src[i];
      if (copy && fxdf_is_clipvert(v)) {
         fxdf_vtx[fxdf_v1] = *(const GrVertex *) v;
         v = &fxdf_vtx[fxdf_v1++];
         fxdf_ncopy++;
      }
      fxdf_ptr[fxdf_p1++] = v;
   }
   fxdf_n++;
   fxdf_bytes += bytes;
   fxdf_nhold++;
   /* the delay line: the oldest goes as soon as the rest hold the budget */
   while (fxdf_n >= 2 && fxdf_bytes - fxdf_call[fxdf_c0].bytes >= fxdf_budget) {
      fxdf_pop();
      fxdf_ndrain++;
   }
}

/* the survivors x1000 Glide's face test leaves of a list or a triangle */
static int
fxdf_surv(fxMesaContext fxMesa, int glide_tests)
{
   return (glide_tests && fxMesa->cullMode != GR_CULL_DISABLE) ? FXDF_SURV : 1000;
}

static int
fxdf_list_bytes(int tris, int s)
{
   return (int) ((long) tris * 3 * fxdf_vsize * s / 1000);
}

/* fx_render_triangles_elts_batched's calls; glide_tests = 0 when the ICD
 * dropped the back faces itself (RETROGL_CULL), so every triangle is sent */
static void
fxdf_hold_array(fxMesaContext fxMesa, int mode, int n, void **p, int glide_tests)
{
   if (mode == GR_TRIANGLES) {
      const int s = fxdf_surv(fxMesa, glide_tests);
      int per = 3 * fxdf_vsize * s / 1000;
      int t, tris = n / 3;
      if (per < 1)
         per = 1;
      t = (fxdf_budget + per - 1) / per;   /* the tail that holds the budget */
      if (tris > t) {
         const int head = (tris - t) * 3;
         fxdf_ndrain += (unsigned long) fxdf_n;
         fxdf_make_all();
         (grDrawVertexArray)(GR_TRIANGLES, head, p);
         fxdf_nsplit++;
         p += head;
         n -= head;
         tris = t;
      }
      fxdf_push(0, GR_TRIANGLES, n, p, fxdf_list_bytes(tris, s), 0);
   } else {
      fxdf_push(0, mode, n, p, n * fxdf_vsize, 0);
   }
}

/* the TRI macro (t_dd_tritmp.h at render_index 0) */
static void
fxdf_hold_tri(fxMesaContext fxMesa, GrVertex *a, GrVertex *b, GrVertex *c)
{
   void *p[3];
   p[0] = a;
   p[1] = b;
   p[2] = c;
   fxdf_push(1, GR_TRIANGLES, 3, p, fxdf_list_bytes(1, fxdf_surv(fxMesa, 1)), 1);
}

/* fxFastRenderClippedPoly: n <= 32 */
static void
fxdf_hold_poly(fxMesaContext fxMesa, void **p, int n)
{
   if (n == 3)
      fxdf_push(1, GR_TRIANGLES, 3, p, fxdf_list_bytes(1, fxdf_surv(fxMesa, 1)), 1);
   else
      fxdf_push(0, GR_TRIANGLE_FAN, n, p, n * fxdf_vsize, 1);
}

/* may this call be held: the run is eligible and the vertices are the
 * emitted ones, untouched (render_index 0) */
#define FXDF_HOLD_OK(fxMesa) (fxdf_draw_ok && (fxMesa)->render_index == 0)

/* decided once a pipeline run, in fxRunPipeline after the render state:
 * expected bytes of its GL_TRIANGLES primitives at least twice the budget */
static int
fxdf_eligible(GLcontext *ctx, fxMesaContext fxMesa)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct vertex_buffer *VB = &tnl->vb;
   const int s = ctx->Polygon.CullFlag ? FXDF_SURV : 1000;
   long tris = 0;
   GLuint i;
   if (fxMesa->fallback || ctx->RenderMode != GL_RENDER)
      return 0;
   if (tnl->Driver.Render.Multipass)          /* a second pass rebuilds the vertices */
      return 0;
   if (fxMesa->d3state != FXD3S_NONE || fxMesa->lsCandidate)
      return 0;
   for (i = 0; i < VB->PrimitiveCount; i++)
      if ((VB->Primitive[i].mode & PRIM_MODE_MASK) == GL_TRIANGLES)
         tris += VB->Primitive[i].count / 3;
   return (long) tris * 3 * fxdf_vsize * s / 1000 >= 2L * fxdf_budget;
}

/* fxMesaMakeCurrent, fxMesaDestroyContext, fxDDDestroyFxMesaContext */
void
fxdf_flush_ctx(void)
{
   if (fxdf_n)
      fxdf_flush_site(FXDF_K_CTX);
}

/* ---- the extension calls: thunks in fxMesa->Glide (via the config's
 * table, which every context copies) while DEFER or TEST_WHITE is on ---- */
#if !FX_TRAP_GLIDE
static GrCCUColor_t
fxdf_wx(GrCCUColor_t x)
{
   if (!fxdf_white)
      return x;
   if (x == GR_CMBX_ITRGB)
      return GR_CMBX_CONSTANT_COLOR;
   if (x == GR_CMBX_ITALPHA)
      return GR_CMBX_CONSTANT_ALPHA;
   return x;
}

/* a texture unit's combine has its own constant */
static GrTCCUColor_t
fxdf_wtx(GrTCCUColor_t x)
{
   if (!fxdf_white)
      return x;
   if (x == GR_CMBX_ITRGB)
      return GR_CMBX_TMU_CCOLOR;
   if (x == GR_CMBX_ITALPHA)
      return GR_CMBX_TMU_CALPHA;
   return x;
}

#define FXDF_TV(name, kind, params, args) \
   static void (FX_CALL *fxdf_r_##name) params; \
   static void FX_CALL fxdf_t_##name params { FXDF_GATE(kind); fxdf_r_##name args; }
#define FXDF_TR(rt, name, kind, params, args) \
   static rt (FX_CALL *fxdf_r_##name) params; \
   static rt FX_CALL fxdf_t_##name params { FXDF_GATE(kind); return fxdf_r_##name args; }

FXDF_TV(grSetNumPendingBuffers, FXDF_K_STATE, (FxI32 a), (a))
FXDF_TR(char *, grGetRegistryOrEnvironmentStringExt, FXDF_K_QUERY, (char *a), (a))
FXDF_TV(grGetGammaTableExt, FXDF_K_QUERY, (FxU32 a, FxU32 *b, FxU32 *c, FxU32 *d), (a, b, c, d))
FXDF_TV(grChromaRangeModeExt, FXDF_K_STATE, (GrChromakeyMode_t a), (a))
FXDF_TV(grChromaRangeExt, FXDF_K_STATE, (GrColor_t a, GrColor_t b, GrChromaRangeMode_t c), (a, b, c))
FXDF_TV(grTexChromaModeExt, FXDF_K_STATE, (GrChipID_t a, GrChromakeyMode_t b), (a, b))
FXDF_TV(grTexChromaRangeExt, FXDF_K_STATE, (GrChipID_t a, GrColor_t b, GrColor_t c, GrTexChromakeyMode_t d), (a, b, c, d))
FXDF_TV(grTexDownloadTableExt, FXDF_K_TEXDL, (GrChipID_t a, GrTexTable_t b, void *c), (a, b, c))
FXDF_TV(grTexDownloadTablePartialExt, FXDF_K_TEXDL, (GrChipID_t a, GrTexTable_t b, void *c, int d, int e), (a, b, c, d, e))
FXDF_TV(grTexNCCTableExt, FXDF_K_TEXDL, (GrChipID_t a, GrNCCTable_t b), (a, b))
FXDF_TV(grTextureBufferExt, FXDF_K_STATE, (GrChipID_t a, FxU32 b, GrLOD_t c, GrLOD_t d, GrAspectRatio_t e, GrTextureFormat_t f, FxU32 g), (a, b, c, d, e, f, g))
FXDF_TV(grTextureAuxBufferExt, FXDF_K_STATE, (GrChipID_t a, FxU32 b, GrLOD_t c, GrLOD_t d, GrAspectRatio_t e, GrTextureFormat_t f, FxU32 g), (a, b, c, d, e, f, g))
FXDF_TV(grAuxBufferExt, FXDF_K_STATE, (GrBuffer_t a), (a))
FXDF_TR(GrContext_t, grSstWinOpenExt, FXDF_K_CTX, (FxU32 a, GrScreenResolution_t b, GrScreenRefresh_t c, GrColorFormat_t d, GrOriginLocation_t e, GrPixelFormat_t f, int g, int h), (a, b, c, d, e, f, g, h))
FXDF_TV(grStencilFuncExt, FXDF_K_STATE, (GrCmpFnc_t a, GrStencil_t b, GrStencil_t c), (a, b, c))
FXDF_TV(grStencilMaskExt, FXDF_K_STATE, (GrStencil_t a), (a))
FXDF_TV(grStencilOpExt, FXDF_K_STATE, (GrStencilOp_t a, GrStencilOp_t b, GrStencilOp_t c), (a, b, c))
FXDF_TV(grLfbConstantStencilExt, FXDF_K_LFB, (GrStencil_t a), (a))
FXDF_TV(grBufferClearExt, FXDF_K_CLEAR, (GrColor_t a, GrAlpha_t b, FxU32 c, GrStencil_t d), (a, b, c, d))
FXDF_TV(grColorMaskExt, FXDF_K_STATE, (FxBool a, FxBool b, FxBool c, FxBool d), (a, b, c, d))
FXDF_TV(grAlphaBlendFunctionExt, FXDF_K_STATE, (GrAlphaBlendFnc_t a, GrAlphaBlendFnc_t b, GrAlphaBlendOp_t c, GrAlphaBlendFnc_t d, GrAlphaBlendFnc_t e, GrAlphaBlendOp_t f), (a, b, c, d, e, f))
FXDF_TV(grTBufferWriteMaskExt, FXDF_K_STATE, (FxU32 a), (a))
/* TEST_WHITE's extension calls: iterated colour and alpha become the constant */
FXDF_TV(grColorCombineExt, FXDF_K_STATE,
        (GrCCUColor_t a, GrCombineMode_t am, GrCCUColor_t b, GrCombineMode_t bm, GrCCUColor_t c, FxBool ci, GrCCUColor_t d, FxBool di, FxU32 sh, FxBool inv),
        (fxdf_wx(a), am, fxdf_wx(b), bm, fxdf_wx(c), ci, fxdf_wx(d), di, sh, inv))
FXDF_TV(grAlphaCombineExt, FXDF_K_STATE,
        (GrACUColor_t a, GrCombineMode_t am, GrACUColor_t b, GrCombineMode_t bm, GrACUColor_t c, FxBool ci, GrACUColor_t d, FxBool di, FxU32 sh, FxBool inv),
        (fxdf_wx(a), am, fxdf_wx(b), bm, fxdf_wx(c), ci, fxdf_wx(d), di, sh, inv))
FXDF_TV(grTexColorCombineExt, FXDF_K_STATE,
        (GrChipID_t t, GrTCCUColor_t a, GrCombineMode_t am, GrTCCUColor_t b, GrCombineMode_t bm, GrTCCUColor_t c, FxBool ci, GrTCCUColor_t d, FxBool di, FxU32 sh, FxBool inv),
        (t, fxdf_wtx(a), am, fxdf_wtx(b), bm, fxdf_wtx(c), ci, fxdf_wtx(d), di, sh, inv))
FXDF_TV(grTexAlphaCombineExt, FXDF_K_STATE,
        (GrChipID_t t, GrTACUColor_t a, GrCombineMode_t am, GrTACUColor_t b, GrCombineMode_t bm, GrTACUColor_t c, FxBool ci, GrTACUColor_t d, FxBool di, FxU32 sh, FxBool inv),
        (t, fxdf_wtx(a), am, fxdf_wtx(b), bm, fxdf_wtx(c), ci, fxdf_wtx(d), di, sh, inv))
FXDF_TV(grConstantColorValueExt, FXDF_K_STATE, (GrChipID_t t, GrColor_t v), (t, fxdf_wc(v)))

#undef FXDF_TV
#undef FXDF_TR

/* fxglidew.c, right after tdfx_hook_glide filled the board's table: every
 * gr* pointer in it gets its thunk (NULL ones stay NULL); with both switches
 * off nothing is touched */
void
fxdf_hook_ext(struct tdfx_glide *g)
{
   fxdf_read_switches();
   if (fxdf_budget <= 0 && !fxdf_white)
      return;
#define FXDF_HOOK(name) \
   if (g->name && g->name != fxdf_t_##name) { fxdf_r_##name = g->name; g->name = fxdf_t_##name; }
   FXDF_HOOK(grSetNumPendingBuffers);
   FXDF_HOOK(grGetRegistryOrEnvironmentStringExt);
   FXDF_HOOK(grGetGammaTableExt);
   FXDF_HOOK(grChromaRangeModeExt);
   FXDF_HOOK(grChromaRangeExt);
   FXDF_HOOK(grTexChromaModeExt);
   FXDF_HOOK(grTexChromaRangeExt);
   FXDF_HOOK(grTexDownloadTableExt);
   FXDF_HOOK(grTexDownloadTablePartialExt);
   FXDF_HOOK(grTexNCCTableExt);
   FXDF_HOOK(grTextureBufferExt);
   FXDF_HOOK(grTextureAuxBufferExt);
   FXDF_HOOK(grAuxBufferExt);
   FXDF_HOOK(grSstWinOpenExt);
   FXDF_HOOK(grStencilFuncExt);
   FXDF_HOOK(grStencilMaskExt);
   FXDF_HOOK(grStencilOpExt);
   FXDF_HOOK(grLfbConstantStencilExt);
   FXDF_HOOK(grBufferClearExt);
   FXDF_HOOK(grColorCombineExt);
   FXDF_HOOK(grAlphaCombineExt);
   FXDF_HOOK(grTexColorCombineExt);
   FXDF_HOOK(grTexAlphaCombineExt);
   FXDF_HOOK(grConstantColorValueExt);
   FXDF_HOOK(grColorMaskExt);
   FXDF_HOOK(grAlphaBlendFunctionExt);
   FXDF_HOOK(grTBufferWriteMaskExt);
#undef FXDF_HOOK
}
#else  /* FX_TRAP_GLIDE */
void
fxdf_hook_ext(struct tdfx_glide *g)
{
   (void) g;
}
#endif /* !FX_TRAP_GLIDE */

/* ---- FX_PROFILE: lever B's step-0 counters (interleave/README.md
 * "Build plan" 0) - counted only, nothing of B runs ---- */
unsigned long fxb0_runs, fxb0_elig, fxb0_elig_tris, fxb0_clipdraws, fxb0_clipped, fxb0_rejected;
unsigned long fxb0_verts;   /* its own count: fxapi.c's PROF line zeroes fxp_verts first */
unsigned long long fxb0_elig_bytes, fxb0_all_bytes, fxb0_vtx_cycles, fxb0_emit_cycles;

static __inline__ unsigned long long
fxdf_rdtsc(void)
{
   unsigned long lo, hi;
   __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
   return ((unsigned long long) hi << 32) | lo;
}

/* the vertex stage, timed (fxdd.c installs it under FX_PROFILE). Mesa's
 * stage starts as init_vertex_stage, which allocates its store and then
 * points stage->run at run_vertex_stage and runs that: the wrapper puts
 * itself back after any call that changed stage->run, and keeps the new
 * function as the one it times (the first build put itself in once, so the
 * first run took it out again and kcyc_vtx read 0 for the rest of the
 * context). The real function is kept per stage, one per live context. */
#define FXB0_NSTAGE 8
static struct {
   struct tnl_pipeline_stage *stage;
   GLboolean (*real)(GLcontext *, struct tnl_pipeline_stage *);
} fxb0_vs[FXB0_NSTAGE];

static GLboolean
fxb0_vtx_timed(GLcontext *ctx, struct tnl_pipeline_stage *stage)
{
   unsigned long long t0;
   GLboolean r;
   int k;
   for (k = 0; k < FXB0_NSTAGE && fxb0_vs[k].stage != stage; k++)
      ;
   if (k == FXB0_NSTAGE)              /* never: installed with its entry */
      return GL_TRUE;
   t0 = fxdf_rdtsc();
   r = fxb0_vs[k].real(ctx, stage);
   fxb0_vtx_cycles += fxdf_rdtsc() - t0;
   if (stage->run != fxb0_vtx_timed) {
      fxb0_vs[k].real = stage->run;
      stage->run = fxb0_vtx_timed;
   }
   return r;
}

void
fxb0_time_vertex_stage(GLcontext *ctx)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct tnl_pipeline_stage *s = &tnl->pipeline.stages[0];
   int k, free_k = -1;
   fxdf_read_switches();
   if (!fxdf_prof || tnl->pipeline.nr_stages < 1 || s->run != _tnl_vertex_transform_stage.run)
      return;
   for (k = 0; k < FXB0_NSTAGE; k++) {
      if (fxb0_vs[k].stage == s)
         break;
      if (!fxb0_vs[k].stage && free_k < 0)
         free_k = k;
   }
   if (k == FXB0_NSTAGE) {
      if (free_k < 0)
         return;                       /* more live contexts than entries: untimed */
      k = free_k;
   }
   fxb0_vs[k].stage = s;
   fxb0_vs[k].real = s->run;
   s->run = fxb0_vtx_timed;
}

/* fxdd.c fxDDDestroyFxMesaContext, before tnl's pipeline goes: the entry is
 * free for the next context (DOOM 3 makes nine in one run) */
void
fxb0_forget_vertex_stage(GLcontext *ctx)
{
   struct tnl_pipeline_stage *s = &TNL_CONTEXT(ctx)->pipeline.stages[0];
   int k;
   for (k = 0; k < FXB0_NSTAGE; k++)
      if (fxb0_vs[k].stage == s) {
         if (s->run == fxb0_vtx_timed)
            s->run = fxb0_vs[k].real;
         fxb0_vs[k].stage = NULL;
         fxb0_vs[k].real = NULL;
      }
}

/* fxBuildVertices's time (fxvb.c) */
void
fxb0_emit_add(unsigned long long cyc)
{
   fxb0_emit_cycles += cyc;
}

/* B's eligibility, as far as a counter can see it before the run (the
 * texture-size check is left out: it has a side effect; B's own store does
 * not exist) */
static int
fxb0_eligible(GLcontext *ctx, fxMesaContext fxMesa)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct vertex_buffer *VB = &tnl->vb;
   const GLuint si = fxMesa->SetupIndex;
   if (fxMesa->fallback || ctx->RenderMode != GL_RENDER)
      return 0;
   if ((si & ~(GLuint) (SETUP_TMU0 | SETUP_TMU1)) != (SETUP_XYZW | SETUP_RGBA))
      return 0;
   if ((si & SETUP_TMU1) && !(si & SETUP_TMU0))
      return 0;
   if (ctx->_NeedEyeCoords || ctx->VertexProgram._Enabled || ctx->Transform.ClipPlanesEnabled
       || !tnl->NeedNdcCoords)
      return 0;
   if (ctx->Light.Enabled || ctx->Texture._TexGenEnabled || ctx->Texture._TexMatEnabled)
      return 0;
   if (ctx->Fog.Enabled && ctx->Fog.FogCoordinateSource != GL_FRAGMENT_DEPTH_EXT)
      return 0;
   if (fxMesa->d3state != FXD3S_NONE || fxMesa->s2split || fxMesa->lsCandidate)
      return 0;
   if (!VB->Elts || VB->PrimitiveCount != 1
       || (VB->Primitive[0].mode & PRIM_MODE_MASK) != GL_TRIANGLES)
      return 0;
   if (fxMesa->render_index != 0 || tnl->Driver.Render.Multipass)
      return 0;
   if (fxstrip_min || tnl->reuse.armed)
      return 0;
   return VB->Primitive[0].count / 3 >= 24;
}

/* after the run: its triangles' expected bytes, and the clip test's verdicts */
static void
fxb0_count(GLcontext *ctx, int elig)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct vertex_buffer *VB = &tnl->vb;
   const int s = ctx->Polygon.CullFlag ? FXDF_SURV : 1000;
   unsigned long tris = 0, ltris = 0;
   unsigned long long bytes;
   GLuint i;
   fxb0_runs++;
   fxb0_verts += VB->Count;
   for (i = 0; i < VB->PrimitiveCount; i++) {
      const GLuint m = VB->Primitive[i].mode & PRIM_MODE_MASK, n = VB->Primitive[i].count;
      switch (m) {
      case GL_TRIANGLES:
         tris += n / 3;
         ltris += n / 3;
         break;
      case GL_TRIANGLE_STRIP: case GL_TRIANGLE_FAN: case GL_POLYGON:
         tris += n >= 3 ? n - 2 : 0;
         break;
      case GL_QUADS:
         tris += n / 4 * 2;
         break;
      case GL_QUAD_STRIP:
         tris += n >= 4 ? (n - 2) / 2 * 2 : 0;
         break;
      }
   }
   bytes = (unsigned long long) tris * 3 * fxdf_vsize * s / 1000;
   fxb0_all_bytes += bytes;
   if (VB->ClipOrMask) {
      fxb0_clipdraws++;
      if (VB->ClipMask) {
         for (i = 0; i < VB->PrimitiveCount; i++) {
            const GLuint st = VB->Primitive[i].start, n = VB->Primitive[i].count;
            GLuint j;
            if ((VB->Primitive[i].mode & PRIM_MODE_MASK) != GL_TRIANGLES)
               continue;
            for (j = st; j + 2 < st + n; j += 3) {
               const GLuint e0 = VB->Elts ? VB->Elts[j] : j;
               const GLuint e1 = VB->Elts ? VB->Elts[j + 1] : j + 1;
               const GLuint e2 = VB->Elts ? VB->Elts[j + 2] : j + 2;
               const GLubyte c1 = VB->ClipMask[e0], c2 = VB->ClipMask[e1], c3 = VB->ClipMask[e2];
               if (!(c1 | c2 | c3))
                  continue;
               if (c1 & c2 & c3 & (CLIP_ALL_BITS | CLIP_CULL_BIT))
                  fxb0_rejected++;
               else
                  fxb0_clipped++;
            }
         }
      }
   }
   if (elig) {
      fxb0_elig++;
      fxb0_elig_tris += ltris;
      fxb0_elig_bytes += bytes;
   }
}

/* fxapi.c fxMesaSwapBuffers, every 100 frames under FX_PROFILE */
void
fxdf_prof_report(unsigned long frames)
{
   unsigned long defer = 0, nk[FXDF_NKINDS];
   unsigned long long held = 0;
   int k;
   for (k = 0; k < FXDF_NKINDS; k++) {
      nk[k] = fxdf_site[k] / 100;
      defer += fxdf_site[k];
      held += fxdf_site_b[k];
      fxdf_site_t[k] += fxdf_site[k];
      fxdf_site_bt[k] += fxdf_site_b[k];
      fxdf_site[k] = 0;
      fxdf_site_b[k] = 0;
   }
   if (fxdf_budget > 0)
      rgl_log_x("DEFER f=%lu budget=%d defer/f=%lu heldB/f=%lu holds/f=%lu drained/f=%lu "
                "splits/f=%lu elig/f=%lu copies/f=%lu flush/f: pipe=%lu state=%lu draw=%lu "
                "clear=%lu swap=%lu lfb=%lu texdl=%lu flush=%lu ctx=%lu query=%lu full=%lu",
                frames, fxdf_budget, defer / 100, (unsigned long) (held / 100),
                fxdf_nhold / 100, fxdf_ndrain / 100, fxdf_nsplit / 100, fxdf_nelig / 100,
                fxdf_ncopy / 100, nk[FXDF_K_PIPE], nk[FXDF_K_STATE], nk[FXDF_K_DRAW],
                nk[FXDF_K_CLEAR], nk[FXDF_K_SWAP], nk[FXDF_K_LFB], nk[FXDF_K_TEXDL],
                nk[FXDF_K_FLUSH], nk[FXDF_K_CTX], nk[FXDF_K_QUERY], nk[FXDF_K_FULL]);
   fxdf_nhold_t += fxdf_nhold;
   fxdf_ndrain_t += fxdf_ndrain;
   fxdf_nsplit_t += fxdf_nsplit;
   fxdf_nelig_t += fxdf_nelig;
   fxdf_ncopy_t += fxdf_ncopy;
   fxdf_nhold = fxdf_ndrain = fxdf_nsplit = fxdf_nelig = fxdf_ncopy = 0;
   rgl_log_x("B0 f=%lu runs/f=%lu elig/f=%lu eligKB/f=%lu allKB/f=%lu tris/elig=%lu "
             "clipdraws/f=%lu clipped/f=%lu rejected/f=%lu kcyc_vtx/f=%lu kcyc_emit/f=%lu "
             "verts/f=%lu VSZ=%d",
             frames, fxb0_runs / 100, fxb0_elig / 100,
             (unsigned long) (fxb0_elig_bytes / 100 / 1024),
             (unsigned long) (fxb0_all_bytes / 100 / 1024),
             fxb0_elig ? fxb0_elig_tris / fxb0_elig : 0UL,
             fxb0_clipdraws / 100, fxb0_clipped / 100, fxb0_rejected / 100,
             (unsigned long) (fxb0_vtx_cycles / 100 / 1000),
             (unsigned long) (fxb0_emit_cycles / 100 / 1000),
             fxb0_verts / 100, fxdf_vsize);
   fxb0_runs = fxb0_elig = fxb0_elig_tris = fxb0_clipdraws = fxb0_clipped = fxb0_rejected = 0;
   fxb0_verts = 0;
   fxb0_elig_bytes = fxb0_all_bytes = fxb0_vtx_cycles = fxb0_emit_cycles = 0;
}

/* fxapi.c fxMesaDestroyContext: the totals, when the switch is on */
void
fxdf_log_totals(void)
{
   unsigned long t[FXDF_NKINDS], defer = 0;
   unsigned long long held = 0;
   int k;
   if (fxdf_budget <= 0)
      return;
   for (k = 0; k < FXDF_NKINDS; k++) {
      t[k] = fxdf_site_t[k] + fxdf_site[k];
      defer += t[k];
      held += fxdf_site_bt[k] + fxdf_site_b[k];
   }
   rgl_log_x("RETROGL_DEFER=%d totals: deferrals %lu (%lu KB held), holds %lu, drained %lu, "
             "splits %lu, eligible runs %lu, copied vertices %lu; flushes by site: pipe %lu "
             "state %lu draw %lu clear %lu swap %lu lfb %lu texdl %lu flush %lu ctx %lu "
             "query %lu full %lu",
             fxdf_budget, defer, (unsigned long) (held >> 10),
             fxdf_nhold_t + fxdf_nhold, fxdf_ndrain_t + fxdf_ndrain,
             fxdf_nsplit_t + fxdf_nsplit, fxdf_nelig_t + fxdf_nelig, fxdf_ncopy_t + fxdf_ncopy,
             t[FXDF_K_PIPE], t[FXDF_K_STATE], t[FXDF_K_DRAW], t[FXDF_K_CLEAR], t[FXDF_K_SWAP],
             t[FXDF_K_LFB], t[FXDF_K_TEXDL], t[FXDF_K_FLUSH], t[FXDF_K_CTX], t[FXDF_K_QUERY],
             t[FXDF_K_FULL]);
#if FXDF_CHECK
   {
      extern void fxdf_chk_report(void);   /* fxdfchk.c: the debug build's check */
      fxdf_chk_report();
   }
#endif
}



/*
 * Subpixel offsets to adjust Mesa's (true) window coordinates to
 * Glide coordinates.  We need these to ensure precise rasterization.
 * Otherwise, we'll fail a bunch of conformance tests.
 */
#define TRI_X_OFFSET    ( 0.0F)
#define TRI_Y_OFFSET    ( 0.0F)
#define LINE_X_OFFSET   ( 0.0F)
#define LINE_Y_OFFSET   ( 0.125F)
#define PNT_X_OFFSET    ( 0.375F)
#define PNT_Y_OFFSET    ( 0.375F)

static void fxRasterPrimitive( GLcontext *ctx, GLenum prim );
static void fxRenderPrimitive( GLcontext *ctx, GLenum prim );

static const GLenum reduced_prim[GL_POLYGON+1] = {
   GL_POINTS,
   GL_LINES,
   GL_LINES,
   GL_LINES,
   GL_TRIANGLES,
   GL_TRIANGLES,
   GL_TRIANGLES,
   GL_TRIANGLES,
   GL_TRIANGLES,
   GL_TRIANGLES
};

/***********************************************************************
 *          Macros for t_dd_tritmp.h to draw basic primitives          *
 ***********************************************************************/

/* [0.1.108-defer candidate] RETROGL_DEFER: a triangle of an eligible run at
 * render_index 0 enters the delay line (fxdf_hold_tri) */
#define TRI( a, b, c )				\
do {						\
   if (DO_FALLBACK)				\
      fxMesa->draw_tri( fxMesa, a, b, c );	\
   else if (FXDF_HOLD_OK(fxMesa))		\
      fxdf_hold_tri( fxMesa, a, b, c );	\
   else						\
      grDrawTriangle( a, b, c );	\
} while (0)					\

#define QUAD( a, b, c, d )			\
do {						\
   if (DO_FALLBACK) {				\
      fxMesa->draw_tri( fxMesa, a, b, d );	\
      fxMesa->draw_tri( fxMesa, b, c, d );	\
   } else {					\
      GrVertex *_v_[4];				\
      _v_[0] = d;				\
      _v_[1] = a;				\
      _v_[2] = b;				\
      _v_[3] = c;				\
      grDrawVertexArray(GR_TRIANGLE_FAN, 4, _v_);\
      /*grDrawTriangle( a, b, d );*/		\
      /*grDrawTriangle( b, c, d );*/		\
   }						\
} while (0)

#define LINE( v0, v1 )				\
do {						\
   if (DO_FALLBACK)				\
      fxMesa->draw_line( fxMesa, v0, v1 );	\
   else {					\
      v0->x += LINE_X_OFFSET - TRI_X_OFFSET;	\
      v0->y += LINE_Y_OFFSET - TRI_Y_OFFSET;	\
      v1->x += LINE_X_OFFSET - TRI_X_OFFSET;	\
      v1->y += LINE_Y_OFFSET - TRI_Y_OFFSET;	\
      grDrawLine( v0, v1 );	\
      v0->x -= LINE_X_OFFSET - TRI_X_OFFSET;	\
      v0->y -= LINE_Y_OFFSET - TRI_Y_OFFSET;	\
      v1->x -= LINE_X_OFFSET - TRI_X_OFFSET;	\
      v1->y -= LINE_Y_OFFSET - TRI_Y_OFFSET;	\
   }						\
} while (0)

#define POINT( v0 )				\
do {						\
   if (DO_FALLBACK)				\
      fxMesa->draw_point( fxMesa, v0 );		\
   else {					\
      v0->x += PNT_X_OFFSET - TRI_X_OFFSET;	\
      v0->y += PNT_Y_OFFSET - TRI_Y_OFFSET;	\
      grDrawPoint( v0 );		\
      v0->x -= PNT_X_OFFSET - TRI_X_OFFSET;	\
      v0->y -= PNT_Y_OFFSET - TRI_Y_OFFSET;	\
   }						\
} while (0)


/***********************************************************************
 *              Fallback to swrast for basic primitives                *
 ***********************************************************************/

/* Build an SWvertex from a hardware vertex. 
 *
 * This code is hit only when a mix of accelerated and unaccelerated
 * primitives are being drawn, and only for the unaccelerated
 * primitives.  
 */
static void 
fx_translate_vertex( GLcontext *ctx, const GrVertex *src, SWvertex *dst)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLuint ts0 = fxMesa->tmu_source[0];
   GLuint ts1 = fxMesa->tmu_source[1];
   GLfloat w = 1.0F / src->oow;

   dst->win[0] = src->x;
   dst->win[1] = src->y;
   dst->win[2] = src->ooz;
   dst->win[3] = src->oow;

#if FX_PACKEDCOLOR
   dst->color[0] = src->pargb[2];
   dst->color[1] = src->pargb[1];
   dst->color[2] = src->pargb[0];
   dst->color[3] = src->pargb[3];

   dst->specular[0] = src->pspec[2];
   dst->specular[1] = src->pspec[1];
   dst->specular[2] = src->pspec[0];
#else  /* !FX_PACKEDCOLOR */
   dst->color[0] = src->r;
   dst->color[1] = src->g;
   dst->color[2] = src->b;
   dst->color[3] = src->a;

   dst->specular[0] = src->r1;
   dst->specular[1] = src->g1;
   dst->specular[2] = src->g1;
#endif /* !FX_PACKEDCOLOR */

   dst->texcoord[ts0][0] = fxMesa->inv_s0scale * src->tmuvtx[0].sow * w;
   dst->texcoord[ts0][1] = fxMesa->inv_t0scale * src->tmuvtx[0].tow * w;

   if (fxMesa->stw_hint_state & GR_STWHINT_W_DIFF_TMU0)
      dst->texcoord[ts0][3] = src->tmuvtx[0].oow * w;
   else
      dst->texcoord[ts0][3] = 1.0F;

   if (fxMesa->SetupIndex & SETUP_TMU1) {
      dst->texcoord[ts1][0] = fxMesa->inv_s1scale * src->tmuvtx[1].sow * w;
      dst->texcoord[ts1][1] = fxMesa->inv_t1scale * src->tmuvtx[1].tow * w;

      if (fxMesa->stw_hint_state & GR_STWHINT_W_DIFF_TMU1)
	 dst->texcoord[ts1][3] = src->tmuvtx[1].oow * w;
      else
	 dst->texcoord[ts1][3] = 1.0F;
   }

   dst->pointSize = src->psize;
}


static void 
fx_fallback_tri( fxMesaContext fxMesa, 
		   GrVertex *v0, 
		   GrVertex *v1, 
		   GrVertex *v2 )
{
   GLcontext *ctx = fxMesa->glCtx;
   SWvertex v[3];

   fx_translate_vertex( ctx, v0, &v[0] );
   fx_translate_vertex( ctx, v1, &v[1] );
   fx_translate_vertex( ctx, v2, &v[2] );
   _swrast_Triangle( ctx, &v[0], &v[1], &v[2] );
}


static void 
fx_fallback_line( fxMesaContext fxMesa,
		    GrVertex *v0,
		    GrVertex *v1 )
{
   GLcontext *ctx = fxMesa->glCtx;
   SWvertex v[2];
   fx_translate_vertex( ctx, v0, &v[0] );
   fx_translate_vertex( ctx, v1, &v[1] );
   _swrast_Line( ctx, &v[0], &v[1] );
}


static void 
fx_fallback_point( fxMesaContext fxMesa, 
		     GrVertex *v0 )
{
   GLcontext *ctx = fxMesa->glCtx;
   SWvertex v[1];
   fx_translate_vertex( ctx, v0, &v[0] );
   _swrast_Point( ctx, &v[0] );
}

/***********************************************************************
 *                 Functions to draw basic primitives                  *
 ***********************************************************************/
#if 0 /**/
static void fx_print_vertex( GLcontext *ctx, const GrVertex *v )
{
 fprintf(stderr, "fx_print_vertex:\n");

 fprintf(stderr, "\tvertex at %p\n", (void *) v);

 fprintf(stderr, "\tx %f y %f z %f oow %f\n", v->x, v->y, v->ooz, v->oow);
#if FX_PACKEDCOLOR
 fprintf(stderr, "\tr %d g %d b %d a %d\n", v->pargb[2], v->pargb[1], v->pargb[0], v->pargb[3]);
#else  /* !FX_PACKEDCOLOR */
 fprintf(stderr, "\tr %f g %f b %f a %f\n", v->r, v->g, v->b, v->a);
#endif /* !FX_PACKEDCOLOR */
   
 fprintf(stderr, "\n");
}
#endif /**/

#define DO_FALLBACK 0

/* Need to do clip loop at each triangle when mixing swrast and hw
 * rendering.  These functions are only used when mixed-mode rendering
 * is occurring.
 */
static void fx_draw_triangle( fxMesaContext fxMesa,
				GrVertex *v0,
				GrVertex *v1,
				GrVertex *v2 )
{
   BEGIN_CLIP_LOOP();
   TRI( v0, v1, v2 );
   END_CLIP_LOOP();
}

static void fx_draw_line( fxMesaContext fxMesa,
			    GrVertex *v0,
			    GrVertex *v1 )
{
   /* No support for wide lines (avoid wide/aa line fallback).
    */
   BEGIN_CLIP_LOOP();
   LINE(v0, v1);
   END_CLIP_LOOP();
}

static void fx_draw_point( fxMesaContext fxMesa,
			     GrVertex *v0 )
{
   /* No support for wide points.
    */
   BEGIN_CLIP_LOOP();
   POINT( v0 );
   END_CLIP_LOOP();
}

#ifndef M_2PI
#define M_2PI 6.28318530717958647692528676655901
#endif
#define __GL_COSF cos
#define __GL_SINF sin
static void fx_draw_point_sprite ( fxMesaContext fxMesa,
				   GrVertex *v0, GLfloat psize )
{
 const GLcontext *ctx = fxMesa->glCtx;

 GLfloat radius;
 GrVertex _v_[4];
 GLuint ts0 = fxMesa->tmu_source[0];
 GLuint ts1 = fxMesa->tmu_source[1];
 GLfloat w = v0->oow;
 GLfloat u0scale = fxMesa->s0scale * w;
 GLfloat v0scale = fxMesa->t0scale * w;
 GLfloat u1scale = fxMesa->s1scale * w;
 GLfloat v1scale = fxMesa->t1scale * w;

 radius = psize / 2.0F;
 _v_[0] = *v0;
 _v_[1] = *v0;
 _v_[2] = *v0;
 _v_[3] = *v0;
 /* CLIP_LOOP ?!? */
 /* point coverage? */
 /* we don't care about culling here (see fxSetupCull) */

 if (ctx->Point.SpriteOrigin == GL_UPPER_LEFT) {
    _v_[0].x -= radius;
    _v_[0].y += radius;
    _v_[1].x += radius;
    _v_[1].y += radius;
    _v_[2].x += radius;
    _v_[2].y -= radius;
    _v_[3].x -= radius;
    _v_[3].y -= radius;
 } else {
    _v_[0].x -= radius;
    _v_[0].y -= radius;
    _v_[1].x += radius;
    _v_[1].y -= radius;
    _v_[2].x += radius;
    _v_[2].y += radius;
    _v_[3].x -= radius;
    _v_[3].y += radius;
 }

 if (ctx->Point.CoordReplace[ts0]) {
    _v_[0].tmuvtx[0].sow = 0;
    _v_[0].tmuvtx[0].tow = 0;
    _v_[1].tmuvtx[0].sow = u0scale;
    _v_[1].tmuvtx[0].tow = 0;
    _v_[2].tmuvtx[0].sow = u0scale;
    _v_[2].tmuvtx[0].tow = v0scale;
    _v_[3].tmuvtx[0].sow = 0;
    _v_[3].tmuvtx[0].tow = v0scale;
 }
 if (ctx->Point.CoordReplace[ts1]) {
    _v_[0].tmuvtx[1].sow = 0;
    _v_[0].tmuvtx[1].tow = 0;
    _v_[1].tmuvtx[1].sow = u1scale;
    _v_[1].tmuvtx[1].tow = 0;
    _v_[2].tmuvtx[1].sow = u1scale;
    _v_[2].tmuvtx[1].tow = v1scale;
    _v_[3].tmuvtx[1].sow = 0;
    _v_[3].tmuvtx[1].tow = v1scale;
 }

 grDrawVertexArrayContiguous(GR_TRIANGLE_FAN, 4, _v_, sizeof(GrVertex));
}

static void fx_draw_point_wide ( fxMesaContext fxMesa,
			         GrVertex *v0 )
{
 GLint i, n;
 GLfloat ang, radius, oon;
 GrVertex vtxB, vtxC;
 GrVertex *_v_[3];

 const GLcontext *ctx = fxMesa->glCtx;
 const GLfloat psize = (ctx->_TriangleCaps & DD_POINT_ATTEN)
                       ? CLAMP(v0->psize, ctx->Point.MinSize, ctx->Point.MaxSize)
                       : ctx->Point._Size; /* clamped */

 if (ctx->Point.PointSprite) {
    fx_draw_point_sprite(fxMesa, v0, psize);
    return;
 }

 _v_[0] = v0;
 _v_[1] = &vtxB;
 _v_[2] = &vtxC;

 radius = psize / 2.0F;
 n = IROUND(psize * 2); /* radius x 4 */
 if (n < 4) n = 4;
 oon = 1.0F / (GLfloat)n;

 /* CLIP_LOOP ?!? */
 /* point coverage? */
 /* we don't care about culling here (see fxSetupCull) */

 vtxB = *v0;
 vtxC = *v0;

 vtxB.x += radius;
 ang = M_2PI * oon;
 vtxC.x += radius * __GL_COSF(ang);
 vtxC.y += radius * __GL_SINF(ang);
 grDrawVertexArray(GR_TRIANGLE_FAN, 3, _v_);
 for (i = 2; i <= n; i++) {
     ang = M_2PI * i * oon;
     vtxC.x = v0->x + radius * __GL_COSF(ang);
     vtxC.y = v0->y + radius * __GL_SINF(ang);
     grDrawVertexArray(GR_TRIANGLE_FAN_CONTINUE, 1, &_v_[2]);
 }
}

static void fx_render_pw_verts( GLcontext *ctx,
				GLuint start,
				GLuint count,
				GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   (void) flags;

   fxRenderPrimitive( ctx, GL_POINTS );

   for ( ; start < count ; start++)
      fx_draw_point_wide(fxMesa, fxVB + start);
}

static void fx_render_pw_elts ( GLcontext *ctx,
				GLuint start,
				GLuint count,
				GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   const GLuint * const elt = TNL_CONTEXT(ctx)->vb.Elts;
   (void) flags;

   fxRenderPrimitive( ctx, GL_POINTS );

   for ( ; start < count ; start++)
      fx_draw_point_wide(fxMesa, fxVB + elt[start]);
}

static void fx_draw_point_wide_aa ( fxMesaContext fxMesa,
			            GrVertex *v0 )
{
 GLint i, n;
 GLfloat ang, radius, oon;
 GrVertex vtxB, vtxC;

 const GLcontext *ctx = fxMesa->glCtx;
 const GLfloat psize = (ctx->_TriangleCaps & DD_POINT_ATTEN)
                       ? CLAMP(v0->psize, ctx->Point.MinSize, ctx->Point.MaxSize)
                       : ctx->Point._Size; /* clamped */

 if (ctx->Point.PointSprite) {
    fx_draw_point_sprite(fxMesa, v0, psize);
    return;
 }

 radius = psize / 2.0F;
 n = IROUND(psize * 2); /* radius x 4 */
 if (n < 4) n = 4;
 oon = 1.0F / (GLfloat)n;

 /* CLIP_LOOP ?!? */
 /* point coverage? */
 /* we don't care about culling here (see fxSetupCull) */

 vtxB = *v0;
 vtxC = *v0;

 vtxB.x += radius;
 for (i = 1; i <= n; i++) {
     ang = M_2PI * i * oon;
     vtxC.x = v0->x + radius * __GL_COSF(ang);
     vtxC.y = v0->y + radius * __GL_SINF(ang);
     grAADrawTriangle( v0, &vtxB, &vtxC, FXFALSE, FXTRUE, FXFALSE);
     /*grDrawTriangle( v0, &vtxB, &vtxC);*/
     vtxB.x = vtxC.x;
     vtxB.y = vtxC.y;
 }
}
#undef __GLCOSF
#undef __GLSINF
#undef M_2PI

#undef DO_FALLBACK


#define FX_UNFILLED_BIT    0x1
#define FX_OFFSET_BIT	   0x2
#define FX_TWOSIDE_BIT     0x4
#define FX_FLAT_BIT        0x8
#define FX_FALLBACK_BIT    0x10
#define FX_MAX_TRIFUNC     0x20

static struct {
   tnl_points_func	points;
   tnl_line_func	line;
   tnl_triangle_func	triangle;
   tnl_quad_func	quad;
} rast_tab[FX_MAX_TRIFUNC];

#define DO_FALLBACK (IND & FX_FALLBACK_BIT)
#define DO_OFFSET   (IND & FX_OFFSET_BIT)
#define DO_UNFILLED (IND & FX_UNFILLED_BIT)
#define DO_TWOSIDE  (IND & FX_TWOSIDE_BIT)
#define DO_FLAT     (IND & FX_FLAT_BIT)
#define DO_TRI       1
#define DO_QUAD      1
#define DO_LINE      1
#define DO_POINTS    1
#define DO_FULL_QUAD 1

#define HAVE_RGBA   1
#define HAVE_SPEC   1
#define HAVE_HW_FLATSHADE 0
#define HAVE_BACK_COLORS  0
#define VERTEX GrVertex
#define TAB rast_tab

#define DEPTH_SCALE 1.0
#define UNFILLED_TRI unfilled_tri
#define UNFILLED_QUAD unfilled_quad
#define VERT_X(_v) _v->x
#define VERT_Y(_v) _v->y
#define VERT_Z(_v) _v->ooz
#define GET_VERTEX(e) (fxMesa->verts + e)

#ifdef USE_IEEE
#define AREA_IS_CCW( a ) (((fi_type *)&(a))->i < 0)
#else
#define AREA_IS_CCW( a ) (a < 0)
#endif


#if FX_PACKEDCOLOR
#define VERT_SET_RGBA( dst, f )			\
do {						\
   UNCLAMPED_FLOAT_TO_UBYTE(dst->pargb[2], f[0]);\
   UNCLAMPED_FLOAT_TO_UBYTE(dst->pargb[1], f[1]);\
   UNCLAMPED_FLOAT_TO_UBYTE(dst->pargb[0], f[2]);\
   UNCLAMPED_FLOAT_TO_UBYTE(dst->pargb[3], f[3]);\
} while (0)

#define VERT_COPY_RGBA( v0, v1 ) 		\
   *(GLuint *)&v0->pargb = *(GLuint *)&v1->pargb

#define VERT_SAVE_RGBA( idx )  			\
   *(GLuint *)&color[idx] = *(GLuint *)&v[idx]->pargb

#define VERT_RESTORE_RGBA( idx )		\
   *(GLuint *)&v[idx]->pargb = *(GLuint *)&color[idx]


#define VERT_SET_SPEC( dst, f )			\
do {						\
   UNCLAMPED_FLOAT_TO_UBYTE(dst->pspec[2], f[0]);\
   UNCLAMPED_FLOAT_TO_UBYTE(dst->pspec[1], f[1]);\
   UNCLAMPED_FLOAT_TO_UBYTE(dst->pspec[0], f[2]);\
} while (0)

#define VERT_COPY_SPEC( v0, v1 ) 		\
   *(GLuint *)&v0->pspec = *(GLuint *)&v1->pspec

#define VERT_SAVE_SPEC( idx )  			\
   *(GLuint *)&spec[idx] = *(GLuint *)&v[idx]->pspec

#define VERT_RESTORE_SPEC( idx )		\
   *(GLuint *)&v[idx]->pspec = *(GLuint *)&spec[idx]


#define LOCAL_VARS(n)				\
   fxMesaContext fxMesa = FX_CONTEXT(ctx);	\
   GLubyte color[n][4], spec[n][4];		\
   (void) color; (void) spec;
#else  /* !FX_PACKEDCOLOR */
#define VERT_SET_RGBA( dst, f )	\
do {				\
   CNORM(dst->r, f[0]);		\
   CNORM(dst->g, f[1]);		\
   CNORM(dst->b, f[2]);		\
   CNORM(dst->a, f[3]);		\
} while (0)

#define VERT_COPY_RGBA( v0, v1 ) 		\
do {						\
   *(GLuint *)&v0->r = *(GLuint *)&v1->r;	\
   *(GLuint *)&v0->g = *(GLuint *)&v1->g;	\
   *(GLuint *)&v0->b = *(GLuint *)&v1->b;	\
   *(GLuint *)&v0->a = *(GLuint *)&v1->a;	\
} while (0)

#define VERT_SAVE_RGBA( idx )  			\
do {						\
   *(GLuint *)&color[idx][0] = *(GLuint *)&v[idx]->r;\
   *(GLuint *)&color[idx][1] = *(GLuint *)&v[idx]->g;\
   *(GLuint *)&color[idx][2] = *(GLuint *)&v[idx]->b;\
   *(GLuint *)&color[idx][3] = *(GLuint *)&v[idx]->a;\
} while (0)

#define VERT_RESTORE_RGBA( idx )		\
do {						\
   *(GLuint *)&v[idx]->r = *(GLuint *)&color[idx][0];\
   *(GLuint *)&v[idx]->g = *(GLuint *)&color[idx][1];\
   *(GLuint *)&v[idx]->b = *(GLuint *)&color[idx][2];\
   *(GLuint *)&v[idx]->a = *(GLuint *)&color[idx][3];\
} while (0)


#define VERT_SET_SPEC( dst, f )	\
do {				\
   CNORM(dst->r1, f[0]);	\
   CNORM(dst->g1, f[1]);	\
   CNORM(dst->b1, f[2]);	\
} while (0)

#define VERT_COPY_SPEC( v0, v1 ) 		\
do {						\
   *(GLuint *)&v0->r1 = *(GLuint *)&v1->r1;	\
   *(GLuint *)&v0->g1 = *(GLuint *)&v1->g1;	\
   *(GLuint *)&v0->b1 = *(GLuint *)&v1->b1;	\
} while (0)

#define VERT_SAVE_SPEC( idx )  			\
do {						\
   *(GLuint *)&spec[idx][0] = *(GLuint *)&v[idx]->r1;\
   *(GLuint *)&spec[idx][1] = *(GLuint *)&v[idx]->g1;\
   *(GLuint *)&spec[idx][2] = *(GLuint *)&v[idx]->b1;\
} while (0)

#define VERT_RESTORE_SPEC( idx )		\
do {						\
   *(GLuint *)&v[idx]->r1 = *(GLuint *)&spec[idx][0];\
   *(GLuint *)&v[idx]->g1 = *(GLuint *)&spec[idx][1];\
   *(GLuint *)&v[idx]->b1 = *(GLuint *)&spec[idx][2];\
} while (0)


#define LOCAL_VARS(n)				\
   fxMesaContext fxMesa = FX_CONTEXT(ctx);	\
   GLuint color[n][4], spec[n][4];		\
   (void) color; (void) spec;
#endif /* !FX_PACKEDCOLOR */



/***********************************************************************
 *            Functions to draw basic unfilled primitives              *
 ***********************************************************************/

#define RASTERIZE(x) if (fxMesa->raster_primitive != reduced_prim[x]) \
                        fxRasterPrimitive( ctx, reduced_prim[x] )
#define RENDER_PRIMITIVE fxMesa->render_primitive
#define IND FX_FALLBACK_BIT
#define TAG(x) x
#include "tnl_dd/t_dd_unfilled.h"
#undef IND

/***********************************************************************
 *                 Functions to draw GL primitives                     *
 ***********************************************************************/

#define IND (0)
#define TAG(x) x
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT)
#define TAG(x) x##_offset
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT)
#define TAG(x) x##_twoside
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT)
#define TAG(x) x##_twoside_offset
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_UNFILLED_BIT)
#define TAG(x) x##_unfilled
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT|FX_UNFILLED_BIT)
#define TAG(x) x##_offset_unfilled
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_UNFILLED_BIT)
#define TAG(x) x##_twoside_unfilled
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT|FX_UNFILLED_BIT)
#define TAG(x) x##_twoside_offset_unfilled
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_FALLBACK_BIT)
#define TAG(x) x##_fallback
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT|FX_FALLBACK_BIT)
#define TAG(x) x##_offset_fallback
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_FALLBACK_BIT)
#define TAG(x) x##_twoside_fallback
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT|FX_FALLBACK_BIT)
#define TAG(x) x##_twoside_offset_fallback
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_UNFILLED_BIT|FX_FALLBACK_BIT)
#define TAG(x) x##_unfilled_fallback
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT|FX_UNFILLED_BIT|FX_FALLBACK_BIT)
#define TAG(x) x##_offset_unfilled_fallback
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_UNFILLED_BIT|FX_FALLBACK_BIT)
#define TAG(x) x##_twoside_unfilled_fallback
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT|FX_UNFILLED_BIT| \
	     FX_FALLBACK_BIT)
#define TAG(x) x##_twoside_offset_unfilled_fallback
#include "tnl_dd/t_dd_tritmp.h"


/* Fx doesn't support provoking-vertex flat-shading?
 */
#define IND (FX_FLAT_BIT)
#define TAG(x) x##_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT|FX_FLAT_BIT)
#define TAG(x) x##_offset_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_offset_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_UNFILLED_BIT|FX_FLAT_BIT)
#define TAG(x) x##_unfilled_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT|FX_UNFILLED_BIT|FX_FLAT_BIT)
#define TAG(x) x##_offset_unfilled_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_UNFILLED_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_unfilled_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT|FX_UNFILLED_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_offset_unfilled_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT|FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_offset_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT|FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_offset_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_UNFILLED_BIT|FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_unfilled_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_OFFSET_BIT|FX_UNFILLED_BIT|FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_offset_unfilled_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_UNFILLED_BIT|FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_unfilled_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"

#define IND (FX_TWOSIDE_BIT|FX_OFFSET_BIT|FX_UNFILLED_BIT| \
	     FX_FALLBACK_BIT|FX_FLAT_BIT)
#define TAG(x) x##_twoside_offset_unfilled_fallback_flat
#include "tnl_dd/t_dd_tritmp.h"


static void init_rast_tab( void )
{
   init();
   init_offset();
   init_twoside();
   init_twoside_offset();
   init_unfilled();
   init_offset_unfilled();
   init_twoside_unfilled();
   init_twoside_offset_unfilled();
   init_fallback();
   init_offset_fallback();
   init_twoside_fallback();
   init_twoside_offset_fallback();
   init_unfilled_fallback();
   init_offset_unfilled_fallback();
   init_twoside_unfilled_fallback();
   init_twoside_offset_unfilled_fallback();

   init_flat();
   init_offset_flat();
   init_twoside_flat();
   init_twoside_offset_flat();
   init_unfilled_flat();
   init_offset_unfilled_flat();
   init_twoside_unfilled_flat();
   init_twoside_offset_unfilled_flat();
   init_fallback_flat();
   init_offset_fallback_flat();
   init_twoside_fallback_flat();
   init_twoside_offset_fallback_flat();
   init_unfilled_fallback_flat();
   init_offset_unfilled_fallback_flat();
   init_twoside_unfilled_fallback_flat();
   init_twoside_offset_unfilled_fallback_flat();
}


/**********************************************************************/
/*                 Render whole begin/end objects                     */
/**********************************************************************/


/* Accelerate vertex buffer rendering when renderindex == 0 and
 * there is no clipping.
 */
#define INIT(x) fxRenderPrimitive( ctx, x )

static void fx_render_vb_points( GLcontext *ctx,
				 GLuint start,
				 GLuint count,
				 GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   GLint i;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_points\n");
   }

   INIT(GL_POINTS);

   /* Adjust point coords */
   for (i = start; i < count; i++) {
      fxVB[i].x += PNT_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y += PNT_Y_OFFSET - TRI_Y_OFFSET;
   }

   grDrawVertexArrayContiguous( GR_POINTS, count-start,
                                fxVB + start, sizeof(GrVertex));
   /* restore point coords */
   for (i = start; i < count; i++) {
      fxVB[i].x -= PNT_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y -= PNT_Y_OFFSET - TRI_Y_OFFSET;
   }
}

static void fx_render_vb_line_strip( GLcontext *ctx,
				     GLuint start,
				     GLuint count,
				     GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   GLint i;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_line_strip\n");
   }

   INIT(GL_LINE_STRIP);

   /* adjust line coords */
   for (i = start; i < count; i++) {
      fxVB[i].x += LINE_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y += LINE_Y_OFFSET - TRI_Y_OFFSET;
   }

   grDrawVertexArrayContiguous( GR_LINE_STRIP, count-start,
                                fxVB + start, sizeof(GrVertex));

   /* restore line coords */
   for (i = start; i < count; i++) {
      fxVB[i].x -= LINE_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y -= LINE_Y_OFFSET - TRI_Y_OFFSET;
   }
}

static void fx_render_vb_line_loop( GLcontext *ctx,
				    GLuint start,
				    GLuint count,
				    GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   GLint i;
   GLint j = start;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_line_loop\n");
   }

   INIT(GL_LINE_LOOP);

   if (!(flags & PRIM_BEGIN)) {
      j++;
   }

   /* adjust line coords */
   for (i = start; i < count; i++) {
      fxVB[i].x += LINE_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y += LINE_Y_OFFSET - TRI_Y_OFFSET;
   }

   grDrawVertexArrayContiguous( GR_LINE_STRIP, count-j,
                                fxVB + j, sizeof(GrVertex));

   if (flags & PRIM_END) 
      grDrawLine( fxVB + (count - 1),
                  fxVB + start );

   /* restore line coords */
   for (i = start; i < count; i++) {
      fxVB[i].x -= LINE_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y -= LINE_Y_OFFSET - TRI_Y_OFFSET;
   }
}

static void fx_render_vb_lines( GLcontext *ctx,
				GLuint start,
				GLuint count,
				GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   GLint i;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_lines\n");
   }

   INIT(GL_LINES);

   /* adjust line coords */
   for (i = start; i < count; i++) {
      fxVB[i].x += LINE_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y += LINE_Y_OFFSET - TRI_Y_OFFSET;
   }

   grDrawVertexArrayContiguous( GR_LINES, count-start,
                                fxVB + start, sizeof(GrVertex));

   /* restore line coords */
   for (i = start; i < count; i++) {
      fxVB[i].x -= LINE_X_OFFSET - TRI_X_OFFSET;
      fxVB[i].y -= LINE_Y_OFFSET - TRI_Y_OFFSET;
   }
}

static void fx_render_vb_triangles( GLcontext *ctx,
				    GLuint start,
				    GLuint count,
				    GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   GLuint j;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_triangles\n");
   }

   INIT(GL_TRIANGLES);

   /* [retro3dfx] one FIFO-batched Glide call instead of one grDrawTriangle
    * DLL call per triangle (same pattern the strip path below already uses). */
   j = (count - start) / 3 * 3;
   if (j)
      grDrawVertexArrayContiguous( GR_TRIANGLES, j,
                                   fxVB + start, sizeof(GrVertex));
}


static void fx_render_vb_tri_strip( GLcontext *ctx,
				    GLuint start,
				    GLuint count,
				    GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_tri_strip\n");
   }

   INIT(GL_TRIANGLE_STRIP);

   /* no GR_TRIANGLE_STRIP_CONTINUE?!? */

   grDrawVertexArrayContiguous( GR_TRIANGLE_STRIP, count-start,
                                fxVB + start, sizeof(GrVertex));
}


static void fx_render_vb_tri_fan( GLcontext *ctx,
				  GLuint start,
				  GLuint count,
				  GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_tri_fan\n");
   }

   INIT(GL_TRIANGLE_FAN);

   grDrawVertexArrayContiguous( GR_TRIANGLE_FAN, count-start,
                                fxVB + start, sizeof(GrVertex) );
}

static void fx_render_vb_quads( GLcontext *ctx,
				GLuint start,
				GLuint count,
				GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   GLuint i;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_quads\n");
   }

   INIT(GL_QUADS);

   for (i = start + 3 ; i < count ; i += 4 ) {
#define VERT(x) (fxVB + (x))
      GrVertex *_v_[4];
      _v_[0] = VERT(i);
      _v_[1] = VERT(i-3);
      _v_[2] = VERT(i-2);
      _v_[3] = VERT(i-1);
      grDrawVertexArray(GR_TRIANGLE_FAN, 4, _v_);
      /*grDrawTriangle( VERT(i-3), VERT(i-2), VERT(i) );*/
      /*grDrawTriangle( VERT(i-2), VERT(i-1), VERT(i) );*/
#undef VERT
   }
}

static void fx_render_vb_quad_strip( GLcontext *ctx,
				     GLuint start,
				     GLuint count,
				     GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_quad_strip\n");
   }

   INIT(GL_QUAD_STRIP);

   count -= (count-start)&1;

   grDrawVertexArrayContiguous( GR_TRIANGLE_STRIP,
                                count-start, fxVB + start, sizeof(GrVertex));
}

static void fx_render_vb_poly( GLcontext *ctx,
				GLuint start,
				GLuint count,
				GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *fxVB = fxMesa->verts;
   (void) flags;

   if (TDFX_DEBUG & VERBOSE_VARRAY) {
      fprintf(stderr, "fx_render_vb_poly\n");
   }

   INIT(GL_POLYGON);

   grDrawVertexArrayContiguous( GR_POLYGON, count-start,
                                fxVB + start, sizeof(GrVertex));
}

static void fx_render_vb_noop( GLcontext *ctx,
				 GLuint start,
				 GLuint count,
				 GLuint flags )
{
   (void) (ctx && start && count && flags);
}

static void (*fx_render_tab_verts[GL_POLYGON+2])(GLcontext *,
						   GLuint,
						   GLuint,
						   GLuint) = 
{
   fx_render_vb_points,
   fx_render_vb_lines,
   fx_render_vb_line_loop,
   fx_render_vb_line_strip,
   fx_render_vb_triangles,
   fx_render_vb_tri_strip,
   fx_render_vb_tri_fan,
   fx_render_vb_quads,
   fx_render_vb_quad_strip,
   fx_render_vb_poly,
   fx_render_vb_noop,
};
#undef INIT


/**********************************************************************/
/*            Render whole (indexed) begin/end objects                */
/**********************************************************************/


#define VERT(x) (vertptr + x)

#define RENDER_POINTS( start, count )		\
   for ( ; start < count ; start++)		\
      grDrawPoint( VERT(ELT(start)) );

#define RENDER_LINE( v0, v1 ) \
   grDrawLine( VERT(v0), VERT(v1) )

#define RENDER_TRI( v0, v1, v2 )  \
   grDrawTriangle( VERT(v0), VERT(v1), VERT(v2) )

#define RENDER_QUAD( v0, v1, v2, v3 ) \
   do {	\
      GrVertex *_v_[4];	\
      _v_[0] = VERT(v3);\
      _v_[1] = VERT(v0);\
      _v_[2] = VERT(v1);\
      _v_[3] = VERT(v2);\
      grDrawVertexArray(GR_TRIANGLE_FAN, 4, _v_);\
      /*grDrawTriangle( VERT(v0), VERT(v1), VERT(v3) );*/\
      /*grDrawTriangle( VERT(v1), VERT(v2), VERT(v3) );*/\
   } while (0)

#define INIT(x) fxRenderPrimitive( ctx, x )

#undef LOCAL_VARS
#define LOCAL_VARS						\
    fxMesaContext fxMesa = FX_CONTEXT(ctx);			\
    GrVertex *vertptr = fxMesa->verts;		\
    const GLuint * const elt = TNL_CONTEXT(ctx)->vb.Elts;	\
    (void) elt;

#define RESET_STIPPLE 
#define RESET_OCCLUSION 
#define PRESERVE_VB_DEFS

/* Elts, no clipping.
 */
#undef ELT
#undef TAG
#define TAG(x) fx_##x##_elts
#define ELT(x) elt[x]
#include "tnl_dd/t_dd_rendertmp.h"

/* Verts, no clipping.
 */
#undef ELT
#undef TAG
#define TAG(x) fx_##x##_verts
#define ELT(x) x
/*#include "tnl_dd/t_dd_rendertmp.h"*/ /* we have fx_render_vb_* now */



/* [retro3dfx] batched indexed triangles: build a pointer array and make ONE
 * grDrawVertexArray(GR_TRIANGLES, ...) call per chunk instead of one
 * grDrawTriangle DLL call per triangle. Q3's world surfaces come through
 * here (glDrawElements/GL_TRIANGLES under compiled vertex arrays). */
#define FX_ELT_CHUNK 768   /* verts per chunk; multiple of 3 */
/* [retro3dfx 0.1.101 candidate] RETROGL_CULL=1 (fxcull.h): a back face is
 * dropped here when Glide would drop it and the sign is beyond doubt. Read once
 * per context (fxsetup.c); the counts go to C:\retrogl.log at exit. */
int fxcull_on = 0, fxcull_known = 1;
int fxtri_mode_cur = 0, fxtri_known = 1;   /* [retro3dfx 0.1.101 candidate] fxtrilin.h, read in fxsetup.c */
unsigned long fxcull_tris, fxcull_dropped;
/* [retro3dfx 0.1.102 candidate] RETROGL_STRIPS (fxstrip.h): a list whose
 * triangles chain is sent as Glide strips. fxstrip_min = the shortest chain
 * sent as a strip, 0 = off; read once per context (fxsetup.c); the counts go
 * to C:\retrogl.log at exit. */
int fxstrip_min = 0, fxstrip_known = 1;
unsigned long fxstrip_tris, fxstrip_stripped, fxstrip_strips, fxstrip_lists;
/* [retro3dfx 0.1.103 candidate] RETROGL_UBCOLOR (fxubcol.h): read once per
 * process (fxsetup.c fxDoom3ReadSwitches); tnl's counters go to the log at
 * context destruction (fxapi.c) */
int fxubcol_on = 0, fxubcol_known = 1;

static void fx_render_triangles_elts_batched( GLcontext *ctx, GLuint start,
                                              GLuint count, GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *vertptr = fxMesa->verts;
   const GLuint * const elt = TNL_CONTEXT(ctx)->vb.Elts;
   static void *ptrs[FX_ELT_CHUNK];
   GLuint j = start;
   GLuint end = start + (count - start) / 3 * 3;
   int cm, hold;
   (void) flags;

   fxRenderPrimitive( ctx, GL_TRIANGLES );
   /* after fxRenderPrimitive: fxRasterPrimitive -> fxSetupCull has set the
    * mode Glide is about to use */
   cm = fxcull_on ? (int) fxMesa->cullMode : FXCULL_DISABLE;
   /* [0.1.108-defer candidate] RETROGL_DEFER: an eligible run's calls enter
    * the delay line, which copies their pointers out of ptrs[] */
   hold = FXDF_HOLD_OK(fxMesa);

   while (j < end) {
      GLuint n = (end - j > FX_ELT_CHUNK) ? FX_ELT_CHUNK : (end - j);
      GLuint i;
      if (fxstrip_min && cm == FXCULL_DISABLE) {
         /* [retro3dfx 0.1.102 candidate] RETROGL_STRIPS: the chunk as runs of
          * strips and lists, in its own order (fxstrip.h). This table is only
          * installed for smooth shading (fxDDChooseRenderState index 0), so a
          * strip's rotated triangles draw as the list's would; Glide culls a
          * strip in the chip, with the ping-pong the GL strip rule needs */
         static unsigned sidx[FX_ELT_CHUNK];
         static fxstrip_run sruns[FX_ELT_CHUNK / 3];
         int nidx, nr, r, o = 0;
         nr = fxstrip_build(elt + j, (int) (n / 3), fxstrip_min, FX_ELT_CHUNK,
                            sidx, &nidx, sruns);
         for (r = 0; r < nr; r++) {
            const int c = sruns[r].strip ? sruns[r].count : 3 * sruns[r].count;
            int k;
            for (k = 0; k < c; k++)
               ptrs[k] = vertptr + sidx[o + k];
            if (sruns[r].strip) {
               if (hold)   /* [0.1.108-defer candidate] */
                  fxdf_hold_array(fxMesa, GR_TRIANGLE_STRIP, c, ptrs, 1);
               else
                  grDrawVertexArray(GR_TRIANGLE_STRIP, c, ptrs);
               fxstrip_strips++;
               fxstrip_stripped += c - 2;
            } else {
               if (hold)
                  fxdf_hold_array(fxMesa, GR_TRIANGLES, c, ptrs, 1);
               else
                  grDrawVertexArray(GR_TRIANGLES, c, ptrs);
               fxstrip_lists++;
            }
            o += c;
         }
         fxstrip_tris += n / 3;
      } else if (cm == FXCULL_DISABLE) {
         for (i = 0; i < n; i++)
            ptrs[i] = vertptr + elt[j + i];
         if (hold)
            fxdf_hold_array(fxMesa, GR_TRIANGLES, (int) n, ptrs, 1);
         else
            grDrawVertexArray(GR_TRIANGLES, n, ptrs);
      } else {
         GLuint k = 0;
         for (i = 0; i < n; i += 3) {
            GrVertex *a = vertptr + elt[j + i];
            GrVertex *b = vertptr + elt[j + i + 1];
            GrVertex *c = vertptr + elt[j + i + 2];
            if (fxcull_drop(&a->x, &b->x, &c->x, cm)) {
               fxcull_dropped++;
               continue;
            }
            ptrs[k++] = a; ptrs[k++] = b; ptrs[k++] = c;
         }
         fxcull_tris += n / 3;
         if (k) {
            if (hold)   /* the ICD tested the faces: every one sent is drawn */
               fxdf_hold_array(fxMesa, GR_TRIANGLES, (int) k, ptrs, 0);
            else
               grDrawVertexArray(GR_TRIANGLES, k, ptrs);
         }
      }
      j += n;
   }
}


/**********************************************************************/
/*                   Render clipped primitives                        */
/**********************************************************************/



static void fxRenderClippedPoly( GLcontext *ctx, const GLuint *elts,
				   GLuint n )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct vertex_buffer *VB = &tnl->vb;
   GLuint prim = fxMesa->render_primitive;

   /* Render the new vertices as an unclipped polygon. 
    */
   {
      GLuint *tmp = VB->Elts;
      VB->Elts = (GLuint *)elts;
      tnl->Driver.Render.PrimTabElts[GL_POLYGON]( ctx, 0, n, 
						  PRIM_BEGIN|PRIM_END );
      VB->Elts = tmp;
   }

   /* Restore the render primitive
    */
   if (prim != GL_POLYGON)
      tnl->Driver.Render.PrimitiveNotify( ctx, prim );
}


static void fxFastRenderClippedPoly( GLcontext *ctx, const GLuint *elts, 
				       GLuint n )
{
   int i;
   fxMesaContext fxMesa = FX_CONTEXT( ctx );
   GrVertex *vertptr = fxMesa->verts;
   /* [0.1.108-defer candidate] RETROGL_DEFER: held, with its clip-made
    * vertices copied aside (the next clip writes over them) */
   if (n <= 32 && FXDF_HOLD_OK(fxMesa)) {
      void *p[32];
      for (i = 0 ; i < (int) n ; i++)
         p[i] = VERT(elts[i]);
      fxdf_hold_poly(fxMesa, p, (int) n);
      return;
   }
   if (n == 3) {
      grDrawTriangle( VERT(elts[0]), VERT(elts[1]), VERT(elts[2]) );
   } else if (n <= 32) {
      GrVertex *newvptr[32];
      for (i = 0 ; i < n ; i++) {
         newvptr[i] = VERT(elts[i]);
      }
      grDrawVertexArray(GR_TRIANGLE_FAN, n, newvptr);
   } else {
      const GrVertex *start = VERT(elts[0]);
      for (i = 2 ; i < n ; i++) {
         grDrawTriangle( start, VERT(elts[i-1]), VERT(elts[i]) );
      }
   }
}

/**********************************************************************/
/*                    Choose render functions                         */
/**********************************************************************/


#define POINT_FALLBACK (DD_POINT_SMOOTH)
#define LINE_FALLBACK (DD_LINE_STIPPLE)
#define TRI_FALLBACK (DD_TRI_SMOOTH | DD_TRI_STIPPLE)
#define ANY_FALLBACK_FLAGS (POINT_FALLBACK | LINE_FALLBACK | TRI_FALLBACK)
#define ANY_RASTER_FLAGS (DD_FLATSHADE | DD_TRI_LIGHT_TWOSIDE | DD_TRI_OFFSET \
			  | DD_TRI_UNFILLED)



void fxDDChooseRenderState(GLcontext *ctx)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLuint flags = ctx->_TriangleCaps;
   GLuint index = 0;

   /* [retro3dfx 0.1.93] RETROGL_ZBIAS (fxdoom3.h fxzb_applies): a constant
    * polygon offset - glPolygonOffset(0, units), every one DOOM 3 sets - is
    * the chip's own depth bias, so the draw keeps the batched path instead of
    * Mesa's per-triangle offset template (which divides by each triangle's
    * area only to multiply the slope by a factor of 0). One unit is one depth
    * step, as Mesa's software offset adds (MRD 1.0).
    * [0.1.94] Not for stippled/smooth polygons (TRI_FALLBACK: swrast draws
    * them through the LFB, which the bias never reaches - they keep the
    * template), not where Glide's bias is x256 (a 16-bit context promoted by
    * FX_GLIDE_BPP=32: fxzb_exact, counted), and the level reaches triangles
    * only (fxSetupZBias, again at every raster primitive change). */
   {
      long zlevel = 0;
      GLboolean zb = GL_FALSE;
      if ((flags & DD_TRI_OFFSET) && fxzb_mode_cur == FXDM_ON
          && fxzb_applies(ctx->Polygon.OffsetFactor, ctx->Polygon.OffsetUnits,
                          ctx->Polygon.OffsetFill, ctx->Polygon.OffsetLine,
                          ctx->Polygon.OffsetPoint,
                          (flags & DD_TRI_UNFILLED) != 0,
                          (flags & TRI_FALLBACK) != 0, &zlevel)) {
         if (fxMesa->zbiasExact) {
            zb = GL_TRUE;
            flags &= ~DD_TRI_OFFSET;
            fxzb_states++;
         }
         else
            fxzb_inexact++;
      }
      fxMesa->zbiasOn = zb;
      fxMesa->zbiasWant = zb ? (FxI32) zlevel : 0;
      fxSetupZBias(ctx);
   }

   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face (fxcube.c): every triangle of a
    * face draw - unclipped, quad or frustum-clipped - goes through tnl's
    * generic tables to the face binner, which draws them per face at the
    * render finish. One it cannot take (flat shading, two-sided lighting, an
    * offset the chip's depth bias did not take, unfilled, stippled or smooth
    * polygons) is dropped before T&L (fxRunPipeline, counted). */
   fxMesa->lsCandidate = GL_FALSE;   /* [0.1.100] RETROGL_LIGHTSPLIT: decided below */
   if (fxMesa->d3state == FXD3S_CUBE) {
      fxMesa->cfRasterOK = !(flags & (TRI_FALLBACK | ANY_RASTER_FLAGS));
      if (fxMesa->cfRasterOK) {
         fxcfInstallRender(ctx);
         fxMesa->render_index = FX_CUBE_BIT;
         return;
      }
   }

   /* [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT (fxlsplit.c): a vertex-mode DOT3
    * state - DOOM 3's bump pass - in a raster state the fast path draws (index
    * 0, set below) is a candidate. Its render start decides, per draw, whether
    * it is cut where the chip would interpolate its per-vertex light term
    * badly; a draw that is goes through tnl's generic tables to the light
    * split (fxlsTryRender) and comes back to these at its render finish, any
    * other is drawn by these tables as 0.1.99 drew it. */
   fxMesa->lsCandidate = (fxMesa->d3state == FXD3S_DOT3 || fxMesa->d3state == FXD3S_DOT3V)
                      && fxd3_mode_cur == FXD3_VERTEX && fxls_mode_cur == FXDM_ON
                      && !(flags & (ANY_FALLBACK_FLAGS | ANY_RASTER_FLAGS
                                    | DD_POINT_SIZE | DD_POINT_ATTEN));

   if (flags & (ANY_FALLBACK_FLAGS|ANY_RASTER_FLAGS)) {
      if (flags & ANY_RASTER_FLAGS) {
	 if (flags & DD_TRI_LIGHT_TWOSIDE)    index |= FX_TWOSIDE_BIT;
	 if (flags & DD_TRI_OFFSET)	      index |= FX_OFFSET_BIT;
	 if (flags & DD_TRI_UNFILLED)	      index |= FX_UNFILLED_BIT;
	 if (flags & DD_FLATSHADE)	      index |= FX_FLAT_BIT;
      }

      fxMesa->draw_point = fx_draw_point;
      fxMesa->draw_line = fx_draw_line;
      fxMesa->draw_tri = fx_draw_triangle;

      /* Hook in fallbacks for specific primitives. */
      if (flags & (POINT_FALLBACK|
		   LINE_FALLBACK|
		   TRI_FALLBACK))
      {
         if (fxMesa->verbose) {
            fprintf(stderr, "Voodoo ! fallback (%x), raster (%x)\n",
                            flags & ANY_FALLBACK_FLAGS, flags & ANY_RASTER_FLAGS);
         }

	 if (flags & POINT_FALLBACK)
	    fxMesa->draw_point = fx_fallback_point;

	 if (flags & LINE_FALLBACK)
	    fxMesa->draw_line = fx_fallback_line;

	 if (flags & TRI_FALLBACK)
	    fxMesa->draw_tri = fx_fallback_tri;

	 index |= FX_FALLBACK_BIT;
      }
   }

   tnl->Driver.Render.Points = rast_tab[index].points;
   tnl->Driver.Render.Line = rast_tab[index].line;
   tnl->Driver.Render.ClippedLine = rast_tab[index].line;
   tnl->Driver.Render.Triangle = rast_tab[index].triangle;
   tnl->Driver.Render.Quad = rast_tab[index].quad;

   if (index == 0) {
      tnl->Driver.Render.PrimTabVerts = fx_render_tab_verts;
      tnl->Driver.Render.PrimTabElts = fx_render_tab_elts;
      tnl->Driver.Render.ClippedPolygon = fxFastRenderClippedPoly;
   } else {
      tnl->Driver.Render.PrimTabVerts = _tnl_render_tab_verts;
      tnl->Driver.Render.PrimTabElts = _tnl_render_tab_elts;
      tnl->Driver.Render.ClippedPolygon = fxRenderClippedPoly;
   }

   fxMesa->render_index = index;

   /* [dBorca] Hack alert: more a trick than a real plug-in!!! */
   if (flags & (DD_POINT_SIZE | DD_POINT_ATTEN)) {
      /* We need to set the point primitive to go through "rast_tab",
       * to make sure "POINT" calls "fxMesa->draw_point" instead of
       * "grDrawPoint". We can achieve this by using FX_FALLBACK_BIT
       * (not really a total rasterization fallback, so we don't alter
       * "fxMesa->render_index"). If we get here with DD_POINT_SMOOTH,
       * we're done, cos we've already set _tnl_render_tab_{verts|elts}
       * above. Otherwise, the T&L engine can optimize point rendering
       * by using fx_render_tab_{verts|elts} hence the extra work.
       */
      if (flags & DD_POINT_SMOOTH) {
         fxMesa->draw_point = fx_draw_point_wide_aa;
      } else {
         fxMesa->draw_point = fx_draw_point_wide;
         fx_render_tab_verts[0] = fx_render_pw_verts;
         fx_render_tab_elts[0] = fx_render_pw_elts;
      }
      tnl->Driver.Render.Points = rast_tab[index|FX_FALLBACK_BIT].points;
   } else {
      fx_render_tab_verts[0] = fx_render_vb_points;
      fx_render_tab_elts[0] = fx_render_points_elts;
   }
}


/**********************************************************************/
/*                Runtime render state and callbacks                  */
/**********************************************************************/

static void fxRunPipeline( GLcontext *ctx )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLuint new_gl_state = fxMesa->new_gl_state;

   /* [0.1.108-defer candidate] RETROGL_DEFER: what the last draw held goes
    * now, before this draw's vertex work writes the store it points into */
   if (fxdf_n)
      fxdf_flush_site(FXDF_K_PIPE);

   if (TDFX_DEBUG & VERBOSE_PIPELINE) {
      fprintf(stderr, "fxRunPipeline()\n");
   }

#if 0
   /* Recalculate fog table on projection matrix changes.  This used to
    * be triggered by the NearFar callback.
    */
   if (new_gl_state & _NEW_PROJECTION)
      fxMesa->new_state |= FX_NEW_FOG;
#endif

   if (new_gl_state & _FX_NEW_IS_IN_HARDWARE)
      fxCheckIsInHardware(ctx);

   /* [retro3dfx 0.1.93] fxdoom3.h: a draw the card cannot do with a cube map
    * or DOT3 - or one RETROGL_DOT3=skip drops - ends here, before T&L, so it
    * costs no transform either (the vertices are simply not drawn).
    * [0.1.94] Decided right after the classification (fx_check_IsInHardware
    * sets d3state), BEFORE fxSetupFXUnits: until then a dropped draw still
    * had its texture units set up - its normal map downloaded when it was not
    * resident and stamped as just used, which ranks it above the textures
    * that ARE drawn when the texture manager evicts - and its combine, blend
    * and render state chosen and sent (0.1.93 audit). fxMesa->new_gl_state
    * and new_state are left as they are, so the next draw that is drawn sets
    * all of it up from the state it is drawn with; a clear, bitmap or pixel
    * path calls fxSetupFXUnits itself. */
   if (fxMesa->d3state == FXD3S_SKIP && !fxMesa->fallback) {
      if (fxMesa->d3why == 1)
         fxd3_skipped++;
      else if (fxMesa->d3why == 2)
         fxd3_nopal++;
      else if (fxMesa->d3why == FXD3_WHY_D3_UNSERVED)
         fxd3_unserved++;   /* [0.1.94] fxdoom3.h fxd3_state_served */
      else if (fxMesa->d3why == FXD3_WHY_CF_NOTREADY)   /* [0.1.94] RETROGL_CUBEMAP=face */
         fxcf_notready++;
      else if (fxMesa->d3why == FXD3_WHY_CF_SOFT)
         fxcf_soft++;
      else if (fxMesa->d3why == FXD3_WHY_CF_PALETTE)
         fxcf_paletted++;
      else if (fxMesa->d3why >= FXD3_WHY_NV_UNKNOWN) {   /* [0.1.107-nv10] fxnv10.h */
         if (fxMesa->d3why == FXD3_WHY_NV_UNKNOWN)
            fxnv_unknown++;
         else if (fxMesa->d3why == FXD3_WHY_NV_SOFT)
            fxnv_softdrop++;
         else   /* [S5] FXD3_WHY_NV_CULL (fxnvratio.h): RETROGL_NV10=ratio only */
            fxnv_culled++;
      }
      else
         fxcm_skipped++;
      return;
   }

   if (fxMesa->new_state)
      fxSetupFXUnits(ctx);

   if (!fxMesa->fallback) {
      if (new_gl_state & _FX_NEW_RENDERSTATE)
         fxDDChooseRenderState(ctx);

      if (new_gl_state & _FX_NEW_SETUP_FUNCTION)
         fxChooseVertexState(ctx);
   }

   if (new_gl_state & _NEW_TEXTURE) {
      struct gl_texture_unit *t0 = &ctx->Texture.Unit[fxMesa->tmu_source[0]];
      struct gl_texture_unit *t1 = &ctx->Texture.Unit[fxMesa->tmu_source[1]];

      if (t0->_Current && FX_TEXTURE_DATA(t0)) {
         fxMesa->s0scale = FX_TEXTURE_DATA(t0)->sScale;
         fxMesa->t0scale = FX_TEXTURE_DATA(t0)->tScale;
         fxMesa->inv_s0scale = 1.0F / fxMesa->s0scale;
         fxMesa->inv_t0scale = 1.0F / fxMesa->t0scale;
      }

      if (t1->_Current && FX_TEXTURE_DATA(t1)) {
         fxMesa->s1scale = FX_TEXTURE_DATA(t1)->sScale;
         fxMesa->t1scale = FX_TEXTURE_DATA(t1)->tScale;
         fxMesa->inv_s1scale = 1.0F / fxMesa->s1scale;
         fxMesa->inv_t1scale = 1.0F / fxMesa->t1scale;
      }
   }

   fxMesa->new_gl_state = 0;

   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: a face draw the binner cannot
    * take (fxDDChooseRenderState) ends here as well */
   if (fxMesa->d3state == FXD3S_CUBE && !fxMesa->fallback && !fxMesa->cfRasterOK) {
      fxcf_noraster++;
      return;
   }

   /* [retro3dfx 0.1.103 candidate] RETROGL_UBCOLOR (fxubcol.h): whether only
    * the emit reads this draw's colours, from the state just validated above;
    * _tnl_run_pipeline makes the float copy of a deferred byte array unless
    * this says so, and clears it */
   if (TNL_CONTEXT(ctx)->vb.ColorUB) {
      fxubcol_facts f;
      f.on = fxubcol_on;
      f.packed = FX_PACKEDCOLOR;
      f.fallback = fxMesa->fallback != 0;
      f.lighting = ctx->Light.Enabled;
      f.vprogram = ctx->VertexProgram._Enabled;
      f.render = ctx->RenderMode == GL_RENDER;
      f.d3state = (int) fxMesa->d3state;
      TNL_CONTEXT(ctx)->ColorUBAccept = fxubcol_accept(&f) ? GL_TRUE : GL_FALSE;
   }

   /* [retro3dfx] FX_PROFILE=1: the multitexture cost is flat against
    * resolution and is NOT per-surface state (only 2 setup calls/frame), so
    * time the TNL pipeline itself and count the vertices going through it. */
   {
      extern int fxp_enabled;
      extern unsigned long fxp_pipeline_runs, fxp_verts;
      extern unsigned long long fxp_pipeline_cycles;
      int b0elig = 0;
      /* [0.1.108-defer candidate] RETROGL_DEFER: may this run hold its
       * last calls (fxdf_eligible) - and which of its vertices a clip
       * makes, to be copied aside if a clipped polygon is held */
      if (fxdf_budget > 0) {
         struct vertex_buffer *VB = &TNL_CONTEXT(ctx)->vb;
         fxdf_draw_ok = fxdf_eligible(ctx, fxMesa);
         fxdf_nelig += fxdf_draw_ok ? 1 : 0;
         fxdf_cbeg = fxMesa->verts + VB->Count;
         fxdf_cend = fxMesa->verts + VB->Size;
      }
      if (fxp_enabled > 0) {
         unsigned long lo0, hi0, lo1, hi1;
         b0elig = fxb0_eligible(ctx, fxMesa);   /* [0.1.108-defer candidate] B's step 0 */
         __asm__ __volatile__("rdtsc" : "=a"(lo0), "=d"(hi0));
         _tnl_run_pipeline( ctx );
         __asm__ __volatile__("rdtsc" : "=a"(lo1), "=d"(hi1));
         fxp_pipeline_cycles += (((unsigned long long)hi1 << 32) | lo1)
                              - (((unsigned long long)hi0 << 32) | lo0);
         fxp_pipeline_runs++;
         fxp_verts += TNL_CONTEXT(ctx)->vb.Count;
      } else {
         _tnl_run_pipeline( ctx );
      }
      fxdf_draw_ok = 0;
      if (fxp_enabled > 0)
         fxb0_count(ctx, b0elig);
   }
}



/* Always called between RenderStart and RenderFinish --> We already
 * hold the lock.
 */
/* [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT: the render tables of index 0, as
 * fxDDChooseRenderState sets them (its DD_POINT_SIZE hack never applies: a
 * candidate has no point size or attenuation) */
static void fx_tabs_index0( GLcontext *ctx )
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);

   tnl->Driver.Render.Points = rast_tab[0].points;
   tnl->Driver.Render.Line = rast_tab[0].line;
   tnl->Driver.Render.ClippedLine = rast_tab[0].line;
   tnl->Driver.Render.Triangle = rast_tab[0].triangle;
   tnl->Driver.Render.Quad = rast_tab[0].quad;
   tnl->Driver.Render.PrimTabVerts = fx_render_tab_verts;
   tnl->Driver.Render.PrimTabElts = fx_render_tab_elts;
   tnl->Driver.Render.ClippedPolygon = fxFastRenderClippedPoly;
}

/* fxvb.c fxCheckTexSizes, a candidate's render start (before run_render reads
 * the tables): the light split's tables for this draw if it is cut */
void fxlsTryRender( GLcontext *ctx )
{
   fxMesaContext fxMesa = FX_CONTEXT( ctx );

   if (fxlsRenderStart( ctx )) {
      fxlsInstallRender( ctx, rast_tab[0].points, rast_tab[0].line );
      fxMesa->render_index |= FX_LSPLIT_BIT;
   }
}

static void fxRasterPrimitive( GLcontext *ctx, GLenum prim )
{
   fxMesaContext fxMesa = FX_CONTEXT( ctx );

   /* [retro3dfx 0.1.94 review] RETROGL_CUBEMAP=face: the face binner holds
    * triangles it draws later; when the draw goes on to points or lines they
    * are drawn now, under the triangles' cull mode and depth bias, before the
    * calls below program the new primitive's (fxcube.c fxcfLeaveTriangles) */
   if ((fxMesa->render_index & FX_CUBE_BIT)
       && fxMesa->raster_primitive == GL_TRIANGLES && prim != GL_TRIANGLES)
      fxcfLeaveTriangles( ctx );
   /* [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT: the same for the light split's
    * batches (fxlsplit.c fxlsLeaveTriangles) */
   if ((fxMesa->render_index & FX_LSPLIT_BIT)
       && fxMesa->raster_primitive == GL_TRIANGLES && prim != GL_TRIANGLES)
      fxlsLeaveTriangles( ctx );

   fxMesa->raster_primitive = prim;

   fxSetupCull(ctx);
   /* [retro3dfx 0.1.94] per raster primitive, as the cull mode above: the
    * depth bias offsets triangles only (RETROGL_ZBIAS, GL offsets polygons),
    * and inside a two-sided stencil split a point or a line takes the front
    * stencil state once (fxdoom3.h fxzb_level_for, fxs2_prim_face) */
   fxSetupZBias(ctx);
   if (fxMesa->s2pass == 1 || fxMesa->s2pass == 3)
      fxs2ProgramForPrim(ctx);
}



/* Determine the rasterized primitive when not drawing unfilled 
 * polygons.
 */
static void fxRenderPrimitive( GLcontext *ctx, GLenum prim )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLuint rprim = reduced_prim[prim];

   fxMesa->render_primitive = prim;

   if (rprim == GL_TRIANGLES && (ctx->_TriangleCaps & DD_TRI_UNFILLED))
      return;
       
   if (fxMesa->raster_primitive != rprim) {
      fxRasterPrimitive( ctx, rprim );
   }
}

static void fxRenderFinish( GLcontext *ctx )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: the binned faces (fxcube.c) */
   if (fxMesa->render_index & FX_CUBE_BIT)
      fxcfRenderFinish( ctx );
   /* [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT: the batches, the chip's own
    * depth state back, the clip interpolation unwrapped (fxlsplit.c) - then
    * the tables fxDDChooseRenderState chose (index 0) for the next draw */
   if (fxMesa->render_index & FX_LSPLIT_BIT) {
      fxlsRenderFinish( ctx );
      fx_tabs_index0( ctx );
      fxMesa->render_index &= ~FX_LSPLIT_BIT;
   }
   if (fxMesa->render_index & FX_FALLBACK_BIT)
      _swrast_flush( ctx );
}



/**********************************************************************/
/*               Manage total rasterization fallbacks                 */
/**********************************************************************/

static const char *fallbackStrings[] = {
   "3D/Rect/Cube Texture map",
   "glDrawBuffer(GL_FRONT_AND_BACK)",
   "Separate specular color",
   "glEnable/Disable(GL_STENCIL_TEST)",
   "glRenderMode(selection or feedback)",
   "glLogicOp()",
   "Texture env mode",
   "Texture border",
   "glColorMask",
   "blend mode",
   "multitex"
};


static const char *getFallbackString(GLuint bit)
{
   int i = 0;
   while (bit > 1) {
      i++;
      bit >>= 1;
   }
   return fallbackStrings[i];
}


void fxCheckIsInHardware( GLcontext *ctx )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   GLuint oldfallback = fxMesa->fallback;
   GLuint oldd3 = fxMesa->d3state;     /* [retro3dfx 0.1.94] */
   GLuint newfallback = fx_check_IsInHardware( ctx );

   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: a face draw that needs software
    * for another reason is dropped before T&L instead - swrast would sample a
    * cube whose levels live in the hidden face textures (fxcube.c) */
   if (newfallback && fxMesa->d3state == FXD3S_CUBE) {
      fxMesa->d3state = FXD3S_SKIP;
      fxMesa->d3why = FXD3_WHY_CF_SOFT;
      newfallback = 0;
   }
   /* [retro3dfx 0.1.107-nv10 candidate] GL_NV_register_combiners (fxnv10.h
    * fxnv_s1_convert): swrast has no combiners, so a software-fallback bit
    * left under them (all but the render-mode one, which draws no fragments)
    * is converted, never taken: the draw is dropped if it writes R, G or B,
    * else drawn with source alpha 0. Counted as soft, which must read 0 in
    * DOOM 3; the states drawn with source alpha 0 are counted here too. */
   else if (ctx->NVCombine.enabled) {
      const int act = fxnv_s1_convert(newfallback, FX_FALLBACK_RENDER_MODE,
                                      ctx->Color.ColorMask[RCOMP],
                                      ctx->Color.ColorMask[GCOMP],
                                      ctx->Color.ColorMask[BCOMP]);
      fxnvNoteFallback(ctx, newfallback, act);   /* S2: the bits, and soft (fxnvdraw.c) */
      if (act == FXNV_S1_DROP) {
         fxMesa->d3state = FXD3S_SKIP;
         fxMesa->d3why = FXD3_WHY_NV_SOFT;
         fxMesa->s2split = GL_FALSE;
      }
      else if (act == FXNV_S1_ZERO)
         fxMesa->d3state = FXD3S_NV_ZERO;
      if (act) {
         newfallback = 0;
         fxnv_soft++;
      }
      if (fxMesa->d3state == FXD3S_NV_ZERO)
         fxnv_zero++;
      /* [S3] a state change with no vertex-setup bit (fxvb.c) */
      if (!newfallback && !oldfallback && fxMesa->d3state != oldd3
          && fxMesa->d3state != FXD3S_SKIP)
         fxnvVertexUnits(ctx);
   }
   fxMesa->fallback = newfallback;

   /* [retro3dfx 0.1.94] the texture setup follows the DOT3 state itself
    * (fxdoom3.h fxd3_resetup): it reads d3state (the untextured combine of a
    * per-vertex DOT3 draw, the DOT3 palette and its paletted source, the
    * alpha shift), but a cube bind, a cube face upload, a cube
    * glTexParameter or a glDeleteTextures of a bound cube change d3state
    * through hooks that return early for cube targets, so 0.1.93 drew the
    * next draw on the previous state's setup (the 0.1.93 audit). fxRunPipeline
    * runs the setup after this call, so the same draw gets it. */
   if (fxd3_resetup(oldd3, fxMesa->d3state, (fxMesa->new_state & FX_NEW_TEXTURING) != 0)) {
      fxMesa->new_state |= FX_NEW_TEXTURING;
      fxd3_resetups++;
   }

   if (newfallback) {
      if (oldfallback == 0) {
         if (fxMesa->verbose) {
            fprintf(stderr, "Voodoo ! enter SW 0x%08x %s\n", newfallback, getFallbackString(newfallback));
         }
	 _swsetup_Wakeup( ctx );
      }
   }
   else {
      if (oldfallback) {
	 _swrast_flush( ctx );
	 tnl->Driver.Render.Start = fxCheckTexSizes;
	 tnl->Driver.Render.Finish = fxRenderFinish;
	 tnl->Driver.Render.PrimitiveNotify = fxRenderPrimitive;
	 tnl->Driver.Render.ClippedPolygon = _tnl_RenderClippedPolygon; 
	 tnl->Driver.Render.ClippedLine = _tnl_RenderClippedLine;
	 tnl->Driver.Render.PrimTabVerts = _tnl_render_tab_verts;
	 tnl->Driver.Render.PrimTabElts = _tnl_render_tab_elts;
	 tnl->Driver.Render.ResetLineStipple = _swrast_ResetLineStipple;
	 tnl->Driver.Render.BuildVertices = fxBuildVertices;
	 fxChooseVertexState(ctx);
	 fxDDChooseRenderState(ctx);
         if (fxMesa->verbose) {
            fprintf(stderr, "Voodoo ! leave SW 0x%08x %s\n", oldfallback, getFallbackString(oldfallback));
         }
      }
      /* [retro3dfx 0.1.93] a two-sided stencil draw walks its vertices twice
       * (fxsetup.c fxs2Begin / fxMultipass_TwoSide); fx_check_IsInHardware
       * sends a state needing both multipasses to software */
      tnl->Driver.Render.Multipass = (HAVE_SPEC && NEED_SECONDARY_COLOR(ctx)) ? fxMultipass_ColorSum
                                   : fxMesa->s2split ? fxMultipass_TwoSide : NULL;
   }
}

void fxDDInitTriFuncs( GLcontext *ctx )
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   static int firsttime = 1;

   if (firsttime) {
      init_rast_tab();
      /* [retro3dfx] swap in the batched indexed-triangle renderer (one
       * grDrawVertexArray call per chunk vs one DLL call per triangle). */
      fx_render_tab_elts[GL_TRIANGLES] = fx_render_triangles_elts_batched;
      firsttime = 0;
   }

   tnl->Driver.RunPipeline = fxRunPipeline;
   tnl->Driver.Render.Start = fxCheckTexSizes;
   tnl->Driver.Render.Finish = fxRenderFinish;
   tnl->Driver.Render.PrimitiveNotify = fxRenderPrimitive;
   tnl->Driver.Render.ClippedPolygon = _tnl_RenderClippedPolygon; 
   tnl->Driver.Render.ClippedLine = _tnl_RenderClippedLine;
   tnl->Driver.Render.PrimTabVerts = _tnl_render_tab_verts;
   tnl->Driver.Render.PrimTabElts = _tnl_render_tab_elts;
   tnl->Driver.Render.ResetLineStipple = _swrast_ResetLineStipple;
   tnl->Driver.Render.BuildVertices = fxBuildVertices;
   tnl->Driver.Render.Multipass = NULL;
#if 0 /**/
   (void) fx_print_vertex;
#endif /**/
}


/* [dBorca] Hack alert:
 * doesn't work with blending.
 * XXX todo - need to take care of stencil.
 */
GLboolean fxMultipass_ColorSum (GLcontext *ctx, GLuint pass)
{
 fxMesaContext fxMesa = FX_CONTEXT(ctx);

 static int t0 = 0;
 static int t1 = 0;

 switch (pass) {
        case 1: /* first pass: the TEXTURED triangles are drawn */
             /* save per-pass data */
             fxMesa->restoreUnitsState = fxMesa->unitsState;
             /* turn off texturing */
             t0 = ctx->Texture.Unit[0]._ReallyEnabled;
             t1 = ctx->Texture.Unit[1]._ReallyEnabled;
             ctx->Texture.Unit[0]._ReallyEnabled = 0;
             ctx->Texture.Unit[1]._ReallyEnabled = 0;
             /* SUM the colors */
             fxDDBlendEquationSeparate(ctx, GL_FUNC_ADD, GL_FUNC_ADD);
             fxDDBlendFuncSeparate(ctx, GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
             fxDDEnable(ctx, GL_BLEND, GL_TRUE);
             /* make sure we draw only where we want to */
             if (ctx->Depth.Mask) {
                switch (ctx->Depth.Func) {
                       case GL_NEVER:
                       case GL_ALWAYS:
                       break;
                default:
                       fxDDDepthFunc( ctx, GL_EQUAL );
                       break;
                }
                fxDDDepthMask( ctx, GL_FALSE );
             }
             /* switch to secondary colors */
#if FX_PACKEDCOLOR
             grVertexLayout(GR_PARAM_PARGB, GR_VERTEX_PSPEC_OFFSET << 2, GR_PARAM_ENABLE);
#else  /* !FX_PACKEDCOLOR */
             grVertexLayout(GR_PARAM_RGB, GR_VERTEX_SPEC_OFFSET << 2, GR_PARAM_ENABLE);
#endif /* !FX_PACKEDCOLOR */
             /* don't advertise new state */
             fxMesa->new_state = 0;
             break;
        case 2: /* 2nd pass (last): the secondary color is summed over texture */
             /* restore original state */
             fxMesa->unitsState = fxMesa->restoreUnitsState;
             /* restore texturing */
             ctx->Texture.Unit[0]._ReallyEnabled = t0;
             ctx->Texture.Unit[1]._ReallyEnabled = t1;
             /* revert to primary colors */
#if FX_PACKEDCOLOR
             grVertexLayout(GR_PARAM_PARGB, GR_VERTEX_PARGB_OFFSET << 2, GR_PARAM_ENABLE);
#else  /* !FX_PACKEDCOLOR */
             grVertexLayout(GR_PARAM_RGB, GR_VERTEX_RGB_OFFSET << 2, GR_PARAM_ENABLE);
#endif /* !FX_PACKEDCOLOR */
             break;
        default:
             assert(0); /* NOTREACHED */
 }

 /* update HW state */
 fxSetupBlend(ctx);
 fxSetupDepthTest(ctx);
 fxSetupTexture(ctx);

 return (pass == 1);
}


#else


/*
 * Need this to provide at least one external definition.
 */

extern int gl_fx_dummy_function_tris(void);
int
gl_fx_dummy_function_tris(void)
{
   return 0;
}

#endif /* FX */
