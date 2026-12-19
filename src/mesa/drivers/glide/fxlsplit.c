/* fxlsplit.c - [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT: the driver side of
 * fxlsplit.h (the decisions and the reasoning are there).
 *
 * Routing. fxtris.c fxDDChooseRenderState sends every triangle of a vertex-mode
 * DOT3 draw (FXD3S_DOT3 or FXD3S_DOT3V under RETROGL_DOT3=vertex) through tnl's
 * generic tables to fxls_tri here - unclipped triangles, quads and
 * frustum-clipped polygons alike - when its raster state is one the fast path
 * would draw (no fallback, not flat, unfilled, two-side lit or offset by the
 * template). Points and lines draw as before, after the pending triangles.
 *
 * The render start (fxvb.c fxCheckTexSizes, after fxsetup.c
 * fxd3PaletteForDraw has put the per-vertex terms in the colour array) decides
 * whether this draw is cut at all: DOOM 3's normalisation cube, a light vector
 * per vertex, no blending, and a depth state the pieces cannot change
 * (fxls_depth_plan). Then it copies each vertex's light vector and wraps tnl's
 * clip interpolation, so a vertex the frustum clip makes gets its light vector
 * - and the term of THAT vector, where 0.1.99 drew the chip's interpolation of
 * the two terms.
 *
 * Drawing. A triangle with no edge to cut joins the draw's own batch, pointers
 * to its vertices as the fast path sends them. A triangle that is cut joins it
 * too, WHOLE - an underlay - and its pieces go to a second batch drawn after
 * it: every pixel the pieces cover gets their term, and a pixel they miss (an
 * edge the triangle across it did not cut, where the chip's rounding of a
 * midpoint opens a gap) keeps the whole triangle's, i.e. 0.1.99's, never the
 * last light's. The pieces are drawn LEQUAL FXCF_SPLIT_BIAS steps nearer with
 * depth writes off where the draw tests EQUAL (DOOM 3's interaction passes),
 * the face binner's relax (fxcube.h). The batches are drawn - the draw's own
 * first, then the pieces - when one fills, when the draw goes on to points or
 * lines (fxlsLeaveTriangles) and at the render finish.
 */

#ifdef HAVE_CONFIG_H
#include "conf.h"
#endif

#if defined(FX)

#include <stddef.h>
#include "glheader.h"
#include "imports.h"
#include "mtypes.h"
#include "macros.h"
#include "tnl/t_context.h"
#include "tnl/t_pipeline.h"

#include "fxdrv.h"
#include "fxcube.h"     /* FXCF_SPLIT_BIAS */
#include "fxlsplit.h"

/* the GrVertex layout fxlsplit.h reads (fxglidew.h, FX_PACKEDCOLOR) */
typedef char fxls_check_size[sizeof(GrVertex) == sizeof(fxls_vtx) ? 1 : -1];
typedef char fxls_check_x[offsetof(GrVertex, x) == FXLS_X * 4 ? 1 : -1];
typedef char fxls_check_y[offsetof(GrVertex, y) == FXLS_Y * 4 ? 1 : -1];
typedef char fxls_check_oow[offsetof(GrVertex, oow) == FXLS_OOW * 4 ? 1 : -1];
typedef char fxls_check_pargb[offsetof(GrVertex, pargb) == FXLS_PARGB * 4 ? 1 : -1];
typedef char fxls_check_pspec[offsetof(GrVertex, pspec) == FXLS_PSPEC * 4 ? 1 : -1];

int fxls_mode_cur = -1, fxls_known = 1;
unsigned long fxls_draws;     /* draws cut where their light term needed it */
unsigned long fxls_whole;     /* candidates drawn as 0.1.99 drew them: their state (fxls_depth_plan, blend, alpha test, multipass) */
unsigned long fxls_noterms;   /* candidates without a normalisation-cube term per vertex (a constant light vector, another cube) */
unsigned long fxls_tris;      /* triangles of the cut draws */
unsigned long fxls_cut;       /* ... cut (drawn whole first, then their pieces) */
unsigned long fxls_pieces;    /* pieces drawn */
unsigned long fxls_mids;      /* midpoint vertices made */
unsigned long fxls_clipfix;   /* clip vertices given the term of their own light vector */
unsigned long fxls_relaxed;   /* piece batches drawn LEQUAL FXCF_SPLIT_BIAS nearer, depth writes off */
unsigned long fxls_lost;      /* triangles drawn as 0.1.99 drew them: a vertex beyond the arrays */

#define FXLS_OWN_MAX   768        /* pointers in the draw's own batch: a multiple of 3 */
#define FXLS_PIECE_MAX 1536       /* pointers in the pieces' batch */
#define FXLS_POOL      1024       /* midpoint vertices */

static struct {
   GLboolean active;          /* this draw is cut */
   GLboolean relax;           /* its pieces LEQUAL + bias, depth writes off */
   GLboolean chipRelaxed;     /* the relax is on the chip now */
   tnl_interp_func next;      /* the clip interpolation wrapped, NULL when none */
} fxls;

static float (*fxls_l)[3];    /* each vertex's light vector */
static GLuint fxls_size;
static GrVertex *fxls_pool;
static GLuint fxls_pool_n;
static void *fxls_own[FXLS_OWN_MAX];
static GLuint fxls_own_n;
static void *fxls_pc[FXLS_PIECE_MAX];
static GLuint fxls_pc_n;

static GLboolean
fxls_arrays(GLuint size)
{
   if (size > fxls_size) {
      float (*l)[3] = (float (*)[3]) MALLOC(size * 3 * sizeof(float));
      if (!l)
         return GL_FALSE;
      if (fxls_l)
         FREE(fxls_l);
      fxls_l = l;
      fxls_size = size;
   }
   if (!fxls_pool) {
      fxls_pool = (GrVertex *) ALIGN_MALLOC(FXLS_POOL * sizeof(GrVertex), 32);
      if (!fxls_pool)
         return GL_FALSE;
   }
   return GL_TRUE;
}

void
fxlsFreeAll(void)
{
   if (fxls_l)
      FREE(fxls_l);
   fxls_l = NULL;
   fxls_size = 0;
   if (fxls_pool)
      ALIGN_FREE(fxls_pool);
   fxls_pool = NULL;
}

/* the chip's depth state for what is drawn: the draw's own, or the pieces'
 * relax - each change taking back only what the other changed, through the
 * driver's own setup functions (fxcube.c fxcf_chip_state) */
static void
fxls_chip(GLcontext *ctx, GLboolean relaxed)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (fxls.chipRelaxed == relaxed)
      return;
   if (relaxed) {
      grDepthBufferFunction(GR_CMP_LEQUAL);
      grDepthBiasLevel(fxMesa->zbiasLevel - FXCF_SPLIT_BIAS);
      grDepthMask(FXFALSE);
   }
   else {
      fxSetupDepthTest(ctx);
      grDepthBiasLevel(fxMesa->zbiasLevel);
   }
   fxls.chipRelaxed = relaxed;
}

/* both batches, the draw's own first; then the pool is free again */
static void
fxls_flush(GLcontext *ctx)
{
   if (fxls_own_n) {
      fxls_chip(ctx, GL_FALSE);
      grDrawVertexArray(GR_TRIANGLES, fxls_own_n, fxls_own);
      fxls_own_n = 0;
   }
   if (fxls_pc_n) {
      if (fxls.relax) {
         fxls_chip(ctx, GL_TRUE);
         fxls_relaxed++;
      }
      grDrawVertexArray(GR_TRIANGLES, fxls_pc_n, fxls_pc);
      fxls_pc_n = 0;
   }
   fxls_pool_n = 0;
   fxls_chip(ctx, GL_FALSE);
}

static __inline void
fxls_own3(GrVertex *a, GrVertex *b, GrVertex *c)
{
   fxls_own[fxls_own_n++] = a;
   fxls_own[fxls_own_n++] = b;
   fxls_own[fxls_own_n++] = c;
}

/* a node for vertex e */
static __inline void
fxls_node_of(fxMesaContext fxMesa, GLuint e, fxls_node *n)
{
   const GrVertex *v = fxMesa->verts + e;
   n->v = (const fxls_vtx *) v;
   n->l[0] = fxls_l[e][0];
   n->l[1] = fxls_l[e][1];
   n->l[2] = fxls_l[e][2];
   n->term = (float) v->pargb[3] * (1.0f / 255.0f);
}

static void
fxls_tri(GLcontext *ctx, GLuint e0, GLuint e1, GLuint e2)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *v = fxMesa->verts;
   static const int lev0[3] = { 0, 0, 0 };
   fxls_node n0, n1, n2;

   if (fxls_own_n + 3 > FXLS_OWN_MAX || fxls_pc_n + FXLS_TRI_PTRS > FXLS_PIECE_MAX
       || fxls_pool_n + FXLS_TRI_MIDS > FXLS_POOL)
      fxls_flush(ctx);
   if (!fxls.active || e0 >= fxls_size || e1 >= fxls_size || e2 >= fxls_size) {
      if (fxls.active)
         fxls_lost++;
      fxls_own3(v + e0, v + e1, v + e2);
      return;
   }
   fxls_tris++;
   fxls_node_of(fxMesa, e0, &n0);
   fxls_node_of(fxMesa, e1, &n1);
   fxls_node_of(fxMesa, e2, &n2);
   /* the whole triangle in the draw's own batch either way: unsplit, it is
    * the triangle; split, the underlay its pieces are drawn over */
   fxls_own3(v + e0, v + e1, v + e2);
   {
      fxls_sink s;
      int made;
      s.pool = (fxls_vtx *) fxls_pool;
      s.pool_n = fxls_pool_n;
      s.out = fxls_pc;
      s.out_n = fxls_pc_n;
      made = fxls_split(&n0, &n1, &n2, lev0, 1, &s);
      if (made) {
         fxls_cut++;
         fxls_pieces += made;
         fxls_mids += s.pool_n - fxls_pool_n;
         fxls_pool_n = s.pool_n;
         fxls_pc_n = s.out_n;
      }
   }
}

static void
fxls_triangle(GLcontext *ctx, GLuint e0, GLuint e1, GLuint e2)
{
   fxls_tri(ctx, e0, e1, e2);
}

/* a quad as the fx path draws it: the fan (v3, v0, v1, v2) */
static void
fxls_quad(GLcontext *ctx, GLuint e0, GLuint e1, GLuint e2, GLuint e3)
{
   fxls_tri(ctx, e3, e0, e1);
   fxls_tri(ctx, e3, e1, e2);
}

/* a frustum-clipped polygon as fxFastRenderClippedPoly draws it: a fan */
static void
fxls_clipped_poly(GLcontext *ctx, const GLuint *elts, GLuint n)
{
   GLuint i;
   for (i = 2; i < n; i++)
      fxls_tri(ctx, elts[0], elts[i - 1], elts[i]);
}

/* the clip interpolation, wrapped: a vertex the frustum clip makes gets its
 * light vector the way Mesa's INTERP_4F makes its clip coordinates - exact,
 * the light vector being linear in clip space - and the term of that vector */
static void
fxls_interp(GLcontext *ctx, GLfloat t, GLuint dst, GLuint out, GLuint in,
            GLboolean force_boundary)
{
   fxls.next(ctx, t, dst, out, in, force_boundary);
   if (fxls.active && dst < fxls_size && out < fxls_size && in < fxls_size) {
      fxMesaContext fxMesa = FX_CONTEXT(ctx);
      int c;
      for (c = 0; c < 3; c++)
         fxls_l[dst][c] = fxls_l[out][c] + t * (fxls_l[in][c] - fxls_l[out][c]);
      fxMesa->verts[dst].pargb[3] = fxls_pack(fxls_term(fxls_l[dst][0], fxls_l[dst][1],
                                                        fxls_l[dst][2]));
      fxls_clipfix++;
   }
}

/* fxtris.c fxDDChooseRenderState: the triangles of a vertex-mode DOT3 draw to
 * fxls_tri; points and lines as index 0 draws them */
void
fxlsInstallRender(GLcontext *ctx,
                  void (*points)(GLcontext *ctx, GLuint first, GLuint last),
                  void (*line)(GLcontext *ctx, GLuint v1, GLuint v2))
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);

   tnl->Driver.Render.Points = points;
   tnl->Driver.Render.Line = line;
   tnl->Driver.Render.ClippedLine = line;
   tnl->Driver.Render.Triangle = fxls_triangle;
   tnl->Driver.Render.Quad = fxls_quad;
   tnl->Driver.Render.PrimTabVerts = _tnl_render_tab_verts;
   tnl->Driver.Render.PrimTabElts = _tnl_render_tab_elts;
   tnl->Driver.Render.ClippedPolygon = fxls_clipped_poly;
}

/* fxtris.c fxlsTryRender, from fxvb.c fxCheckTexSizes: the render start of a
 * candidate (fxDDChooseRenderState), after the projective switch there - the
 * clip interpolation wrapped is the one this draw uses - and after
 * fxd3PaletteForDraw set its terms (fxd3_vterms_norm: a normalisation-cube
 * term per vertex in its colour array). GL_TRUE when this draw is cut: its
 * light vectors are copied and the clip interpolation wrapped, and fxtris.c
 * gives it the light split's tables. */
GLboolean
fxlsRenderStart(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct vertex_buffer *VB = &tnl->vb;
   const GLvector4f *tc = VB->TexCoordPtr[1];
   GLuint i, count = VB->Count;

   fxls.active = GL_FALSE;
   fxls.chipRelaxed = GL_FALSE;
   fxls.next = NULL;
   fxls_own_n = fxls_pc_n = fxls_pool_n = 0;
   if (fxMesa->d3state != FXD3S_DOT3 && fxMesa->d3state != FXD3S_DOT3V)
      return GL_FALSE;
   if (!fxd3_vterms_norm || !tc || !tc->data || tc->size < 3 || !tc->stride) {
      fxls_noterms++;
      return GL_FALSE;
   }
   {
      const int ztest = ctx->Depth.Test && fxMesa->haveZBuffer;
      const int swrite = ctx->Stencil.Enabled && ctx->Stencil.WriteMask[0]
                      && (ctx->Stencil.FailFunc[0] != GL_KEEP || ctx->Stencil.ZFailFunc[0] != GL_KEEP
                          || ctx->Stencil.ZPassFunc[0] != GL_KEEP);
      const int plan = fxls_depth_plan(ztest, ctx->Depth.Mask, ctx->Depth.Func, swrite);
      const int wrgb = ctx->Color.ColorMask[RCOMP] || ctx->Color.ColorMask[GCOMP]
                    || ctx->Color.ColorMask[BCOMP];
      /* the whole triangle and its pieces both write the pixels they share:
       * only the last write may count (no blend that reads the destination,
       * no alpha test - a piece it refused would leave the whole triangle's
       * value); one walk of the vertices (a multipass draw changes its state
       * between walks, with the batches still held) */
      if (plan == FXLS_NO || fxMesa->s2split || tnl->Driver.Render.Multipass
          || ctx->Color.AlphaEnabled
          || !fxls_overwrites(ctx->Color.BlendEnabled, ctx->Color.BlendEquationRGB,
                              ctx->Color.BlendEquationA, ctx->Color.BlendSrcRGB,
                              ctx->Color.BlendDstRGB, ctx->Color.BlendSrcA, ctx->Color.BlendDstA,
                              wrgb, ctx->Color.ColorMask[ACOMP] != 0)) {
         fxls_whole++;
         return GL_FALSE;
      }
      fxls.relax = plan == FXLS_RELAX && ztest ? GL_TRUE : GL_FALSE;
   }
   if (!fxls_arrays(VB->Size) || tnl->Driver.Render.Interp == fxls_interp) {
      fxls_whole++;
      return GL_FALSE;
   }
   for (i = 0; i < count; i++) {
      const GLfloat *p = (const GLfloat *) ((const GLubyte *) tc->data + i * tc->stride);
      fxls_l[i][0] = p[0];
      fxls_l[i][1] = p[1];
      fxls_l[i][2] = p[2];
   }
   fxls.next = tnl->Driver.Render.Interp;
   tnl->Driver.Render.Interp = fxls_interp;
   fxls.active = GL_TRUE;
   fxls_draws++;
   return GL_TRUE;
}

/* fxtris.c fxRasterPrimitive: the draw goes on from triangles to points or
 * lines - the triangles are drawn now, under their own cull mode and bias */
void
fxlsLeaveTriangles(GLcontext *ctx)
{
   fxls_flush(ctx);
}

/* fxtris.c fxRenderFinish */
void
fxlsRenderFinish(GLcontext *ctx)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);

   fxls_flush(ctx);
   if (fxls.next) {
      tnl->Driver.Render.Interp = fxls.next;
      fxls.next = NULL;
   }
   fxls.active = GL_FALSE;
}

#else

/*
 * Need this to provide at least one external definition.
 */
extern int gl_fx_dummy_function_lsplit(void);
int
gl_fx_dummy_function_lsplit(void)
{
   return 0;
}

#endif /* FX */
