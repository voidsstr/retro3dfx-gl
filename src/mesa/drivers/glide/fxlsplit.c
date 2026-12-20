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
 * per vertex, a depth state the pieces cannot change (fxls_depth_plan), no
 * colour written (fxls_refusal). Then it copies each vertex's light vector and
 * wraps tnl's clip interpolation, so a vertex the frustum clip makes gets its
 * light vector - and the term of THAT vector, where 0.1.99 drew the chip's
 * interpolation of the two terms.
 *
 * Drawing. Triangles are gathered first, up to FXLS_SET_TRIS, their long edges
 * filed in an edge set (fxlsplit.h fxls_set; since revision 4 a set probes a
 * range sized to the draw and grows rather than fill early, fxls_room), and
 * decided when the set is
 * whole: an edge is cut only when the triangle across it is in the same set
 * and faces the same way (fxls_start_level), so the pieces cover exactly the
 * pixels the draw did, each once. A triangle with no edge to cut joins the
 * draw's own batch, pointers to its vertices as the fast path sends them; a
 * cut one is replaced by its pieces, in a second batch. Nothing is drawn under
 * the pieces: DOOM 3's DOT3 pass multiplies the destination alpha, so a pixel
 * drawn twice would be wrong. The pieces are drawn LEQUAL FXCF_SPLIT_BIAS
 * steps nearer with depth writes off where the draw tests EQUAL (DOOM 3's
 * interaction passes), the face binner's relax (fxcube.h). The gathered
 * triangles are decided and drawn - the draw's own batch first, then the
 * pieces, the order a multiply does not see - when the set fills, when the
 * draw goes on to points or lines (fxlsLeaveTriangles) and at the render
 * finish; a batch that fills on the way is drawn then.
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
#include "fxrlog.h"     /* rgl_log: the totals line */

/* the GrVertex layout fxlsplit.h reads (fxglidew.h, FX_PACKEDCOLOR) */
typedef char fxls_check_size[sizeof(GrVertex) == sizeof(fxls_vtx) ? 1 : -1];
typedef char fxls_check_x[offsetof(GrVertex, x) == FXLS_X * 4 ? 1 : -1];
typedef char fxls_check_y[offsetof(GrVertex, y) == FXLS_Y * 4 ? 1 : -1];
typedef char fxls_check_oow[offsetof(GrVertex, oow) == FXLS_OOW * 4 ? 1 : -1];
typedef char fxls_check_pargb[offsetof(GrVertex, pargb) == FXLS_PARGB * 4 ? 1 : -1];
typedef char fxls_check_pspec[offsetof(GrVertex, pspec) == FXLS_PSPEC * 4 ? 1 : -1];

int fxls_mode_cur = -1, fxls_known = 1;
static unsigned long fxls_draws;     /* draws cut where their light term needed it */
static unsigned long fxls_why[FXLS_WHY_N]; /* candidates drawn as 0.1.99 drew them, by fxls_refusal's reason */
static unsigned long fxls_noterms;   /* candidates without a normalisation-cube term per vertex (a constant light vector, another cube) */
static unsigned long fxls_tris;      /* triangles of the cut draws */
static unsigned long fxls_cut;       /* ... cut (replaced by their pieces) */
static unsigned long fxls_quick;     /* ... with no candidate edge: straight to the own batch */
static unsigned long fxls_shared;    /* candidate edges with the triangle across them in the same set: may be cut */
static unsigned long fxls_outline;   /* candidate edges without: left whole (fxls_start_level) */
static unsigned long fxls_sets;      /* edge sets decided */
static unsigned long fxls_grown;     /* sets grown a step on the way, to a range twice as big (fxls_room) */
static unsigned long fxls_pieces;    /* pieces drawn */
static unsigned long fxls_mids;      /* midpoint vertices made */
static unsigned long fxls_clipfix;   /* clip vertices given the term of their own light vector */
static unsigned long fxls_relaxed;   /* piece batches drawn LEQUAL FXCF_SPLIT_BIAS nearer, depth writes off */
static unsigned long fxls_lost;      /* triangles drawn at once as 0.1.99 drew them: the gather could not hold them (fxls_now) */

#define FXLS_OWN_MAX   768        /* pointers in the draw's own batch: a multiple of 3 */
#define FXLS_PIECE_MAX 1536       /* pointers in the pieces' batch */
#define FXLS_POOL      1024       /* midpoint vertices */
#define FXLS_CV_MAX    1024       /* clip vertices held for one set */
#define FXLS_CV_BASE   16384u     /* the gather index of the first: above every VB index */
#define FXLS_POLY_MAX  32         /* vertices of a clipped polygon gathered (Mesa's most: 25) */
/* every gather index fits an edge key's 15 bits (fxlsplit.h fxls_edge_key) */
typedef char fxls_check_keys[FXLS_CV_BASE + FXLS_CV_MAX <= FXLS_MAX_VERTS ? 1 : -1];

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
static GLuint fxls_pend[FXLS_SET_TRIS][3];   /* the triangles gathered, as gather indices */
static unsigned char fxls_pend_c[FXLS_SET_TRIS];  /* ... their candidate edges (fxls_cands) */
static unsigned char fxls_pend_f[FXLS_SET_TRIS];  /* ... and facing */
static GLuint fxls_pend_n;
static fxls_set fxls_edges;                  /* their candidate edges */
/* the range the next set begins at: sized to the draw's triangles at its
 * start (fxlsRenderStart), raised when a set of the draw had to grow */
static unsigned int fxls_draw_bits = FXLS_SET_BITS;
/* Clip vertices copied out of the VB as their polygon arrives: Mesa's clipper
 * makes each clipped primitive's new vertices from VB->Count again
 * (t_vb_cliptmp.h, LastClipped = Count), so a triangle gathered with the slot
 * itself would be drawn with the next primitive's vertex. A gather index below
 * FXLS_CV_BASE is a VB vertex, the rest one of these. */
static GrVertex *fxls_cv;
static float (*fxls_cvl)[3];
static GLuint fxls_cv_n;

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
   if (!fxls_cv) {
      fxls_cv = (GrVertex *) ALIGN_MALLOC(FXLS_CV_MAX * sizeof(GrVertex), 32);
      if (!fxls_cv)
         return GL_FALSE;
   }
   if (!fxls_cvl) {
      fxls_cvl = (float (*)[3]) MALLOC(FXLS_CV_MAX * 3 * sizeof(float));
      if (!fxls_cvl)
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
   if (fxls_cv)
      ALIGN_FREE(fxls_cv);
   fxls_cv = NULL;
   if (fxls_cvl)
      FREE(fxls_cvl);
   fxls_cvl = NULL;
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
fxls_draw(GLcontext *ctx)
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

/* the vertex and the light vector at gather index g */
static __inline GrVertex *
fxls_vert(fxMesaContext fxMesa, GLuint g)
{
   return g >= FXLS_CV_BASE ? fxls_cv + (g - FXLS_CV_BASE) : fxMesa->verts + g;
}

static __inline const float *
fxls_lvec(GLuint g)
{
   return g >= FXLS_CV_BASE ? fxls_cvl[g - FXLS_CV_BASE] : fxls_l[g];
}

/* the light vector and term of the node of gather index g, its v set */
static __inline void
fxls_node_l(GLuint g, fxls_node *n)
{
   const float *l = fxls_lvec(g);
   n->l[0] = l[0];
   n->l[1] = l[1];
   n->l[2] = l[2];
   n->term = (float) ((const GrVertex *) n->v)->pargb[3] * (1.0f / 255.0f);
}

/* a node for gather index g */
static __inline void
fxls_node_of(fxMesaContext fxMesa, GLuint g, fxls_node *n)
{
   n->v = (const fxls_vtx *) fxls_vert(fxMesa, g);
   fxls_node_l(g, n);
}

/* decides every gathered triangle against the set they made, and starts the
 * next set */
static void
fxls_decide(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLuint t;

   if (fxls_pend_n)
      fxls_sets++;
   for (t = 0; t < fxls_pend_n; t++) {
      const GLuint *e = fxls_pend[t];
      const int cands = fxls_pend_c[t];
      fxls_node n0, n1, n2;
      const fxls_node *n[3];
      fxls_sink s;
      int lev[3], made, k;
      float tm[3];

      if (fxls_own_n + 3 > FXLS_OWN_MAX || fxls_pc_n + FXLS_TRI_PTRS > FXLS_PIECE_MAX
          || fxls_pool_n + FXLS_TRI_MIDS > FXLS_POOL)
         fxls_draw(ctx);
      fxls_node_of(fxMesa, e[0], &n0);
      fxls_node_of(fxMesa, e[1], &n1);
      fxls_node_of(fxMesa, e[2], &n2);
      n[0] = &n0;
      n[1] = &n1;
      n[2] = &n2;
      fxls_start_levels_tm(&fxls_edges, e, n, fxls_pend_f[t], cands, lev, tm);
      for (k = 0; k < 3; k++)
         if ((cands >> k) & 1) {
            if (lev[k] == 0)
               fxls_shared++;
            else
               fxls_outline++;
         }
      s.pool = (fxls_vtx *) fxls_pool;
      s.pool_n = fxls_pool_n;
      s.out = fxls_pc;
      s.out_n = fxls_pc_n;
      made = fxls_split_tm(&n0, &n1, &n2, lev, 1, tm, &s);
      if (made) {
         fxls_cut++;
         fxls_pieces += made;
         fxls_mids += s.pool_n - fxls_pool_n;
         fxls_pool_n = s.pool_n;
         fxls_pc_n = s.out_n;
      }
      else
         fxls_own3(fxls_vert(fxMesa, e[0]), fxls_vert(fxMesa, e[1]), fxls_vert(fxMesa, e[2]));
   }
   fxls_pend_n = 0;
}

/* everything gathered, decided and drawn; the held clip vertices are free */
static void
fxls_flush(GLcontext *ctx)
{
   fxls_decide(ctx);
   fxls_draw(ctx);
   fxls_cv_n = 0;
}

/* a triangle drawn now as 0.1.99 drew it, under the draw's own depth state:
 * for one the gather cannot hold (never expected - counted) */
static void
fxls_now(GLcontext *ctx, GrVertex *a, GrVertex *b, GrVertex *c)
{
   void *p[3];

   fxls_lost++;
   fxls_chip(ctx, GL_FALSE);
   p[0] = a;
   p[1] = b;
   p[2] = c;
   grDrawVertexArray(GR_TRIANGLES, 3, p);
}

/* room in the set for k more gathered triangles, growing it to make room
 * (fxls_set_grow keeps everything filed): GL_FALSE only at the largest
 * range, where revision 3 drew the set first too - so the sets, and the cuts,
 * are revision 3's whatever range a set began at. With nothing gathered the
 * next set's range is raised instead, for a clipped fan bigger than it. */
static GLboolean
fxls_room(GLuint k)
{
   int grown;

   if (!fxls_pend_n) {
      const unsigned int b = fxls_set_bits_for(k);
      if (b > fxls_draw_bits)
         fxls_draw_bits = b;
      return k <= (1u << (fxls_draw_bits - 3)) ? GL_TRUE : GL_FALSE;
   }
   grown = fxls_set_room(&fxls_edges, fxls_pend_n, k);
   if (grown > 0) {
      fxls_grown += (unsigned long) grown;
      fxls_draw_bits = fxls_edges.bits;
   }
   return grown >= 0 ? GL_TRUE : GL_FALSE;
}

/* gathers the triangle at gather indices (g0, g1, g2), the set having room.
 * One with no candidate edge (fxlsplit.h fxls_cands) - most of them, and
 * every one with no long edge, which is asked first, from positions alone -
 * goes straight to the own batch: nobody cuts it, and it changes no other
 * triangle's cut. Nor does one of no area (facing -1). */
static void
fxls_gather(GLcontext *ctx, GLuint g0, GLuint g1, GLuint g2)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   fxls_node n0, n1, n2;
   int cands, facing;

   fxls_tris++;
   n0.v = (const fxls_vtx *) fxls_vert(fxMesa, g0);
   n1.v = (const fxls_vtx *) fxls_vert(fxMesa, g1);
   n2.v = (const fxls_vtx *) fxls_vert(fxMesa, g2);
   cands = fxls_longs(&n0, &n1, &n2);
   if (cands) {
      fxls_node_l(g0, &n0);
      fxls_node_l(g1, &n1);
      fxls_node_l(g2, &n2);
      cands = fxls_cands_of(&n0, &n1, &n2, cands);
   }
   facing = cands ? fxls_facing(n0.v, n1.v, n2.v) : -1;
   if (facing < 0) {
      if (fxls_own_n + 3 > FXLS_OWN_MAX)
         fxls_draw(ctx);    /* outside a decide only the own batch holds anything */
      fxls_own3((GrVertex *) n0.v, (GrVertex *) n1.v, (GrVertex *) n2.v);
      fxls_quick++;
      return;
   }
   if (fxls_pend_n == 0)
      fxls_set_begin(&fxls_edges, fxls_draw_bits);
   fxls_pend[fxls_pend_n][0] = g0;
   fxls_pend[fxls_pend_n][1] = g1;
   fxls_pend[fxls_pend_n][2] = g2;
   fxls_pend_c[fxls_pend_n] = (unsigned char) cands;
   fxls_pend_f[fxls_pend_n] = (unsigned char) facing;
   fxls_pend_n++;
   fxls_set_file_cands(&fxls_edges, g0, g1, g2, &n0, &n1, &n2, facing, cands);
}

/* a triangle of VB vertices - unclipped, or half of a quad */
static void
fxls_tri(GLcontext *ctx, GLuint e0, GLuint e1, GLuint e2)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (!fxls.active || e0 >= fxls_size || e1 >= fxls_size || e2 >= fxls_size) {
      fxls_now(ctx, fxMesa->verts + e0, fxMesa->verts + e1, fxMesa->verts + e2);
      return;
   }
   if (!fxls_room(1))
      fxls_flush(ctx);
   fxls_gather(ctx, e0, e1, e2);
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

/* a frustum-clipped polygon as fxFastRenderClippedPoly draws it: a fan. Its
 * new vertices are copied out now (fxls_cv), the whole fan into one set. */
static void
fxls_clipped_poly(GLcontext *ctx, const GLuint *elts, GLuint n)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   const GLuint count = TNL_CONTEXT(ctx)->vb.Count;
   GLuint g[FXLS_POLY_MAX], i, fresh = 0;

   if (n < 3)
      return;
   for (i = 0; i < n; i++)
      if (elts[i] >= count)
         fresh++;
   if (!fxls.active || n > FXLS_POLY_MAX || fresh > FXLS_CV_MAX) {
      for (i = 2; i < n; i++)
         fxls_now(ctx, fxMesa->verts + elts[0], fxMesa->verts + elts[i - 1],
                  fxMesa->verts + elts[i]);
      return;
   }
   for (i = 0; i < n; i++)
      if (elts[i] >= fxls_size) {
         for (i = 2; i < n; i++)
            fxls_now(ctx, fxMesa->verts + elts[0], fxMesa->verts + elts[i - 1],
                     fxMesa->verts + elts[i]);
         return;
      }
   if (!fxls_room(n - 2) || fxls_cv_n + fresh > FXLS_CV_MAX) {
      fxls_flush(ctx);
      (void) fxls_room(n - 2);     /* the next set's range, for a fan bigger than it */
   }
   for (i = 0; i < n; i++) {
      if (elts[i] < count) {
         g[i] = elts[i];
         continue;
      }
      fxls_cv[fxls_cv_n] = fxMesa->verts[elts[i]];
      fxls_cvl[fxls_cv_n][0] = fxls_l[elts[i]][0];
      fxls_cvl[fxls_cv_n][1] = fxls_l[elts[i]][1];
      fxls_cvl[fxls_cv_n][2] = fxls_l[elts[i]][2];
      g[i] = FXLS_CV_BASE + fxls_cv_n++;
   }
   for (i = 2; i < n; i++)
      fxls_gather(ctx, g[0], g[i - 1], g[i]);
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

/* the triangles the draw's primitives make before any clipping - what its
 * sets begin sized to (a clipped fan that makes more grows its set) */
static GLuint
fxls_draw_tris(const struct vertex_buffer *VB)
{
   GLuint i, t = 0;

   for (i = 0; i < VB->PrimitiveCount && t < FXLS_SET_TRIS; i++) {
      const GLuint n = VB->Primitive[i].count;
      switch (VB->Primitive[i].mode & PRIM_MODE_MASK) {
      case GL_POINTS: case GL_LINES: case GL_LINE_LOOP: case GL_LINE_STRIP:
         break;
      case GL_TRIANGLES:
         t += n / 3;
         break;
      case GL_QUADS:
         t += (n / 4) * 2;
         break;
      default:          /* strips, fans, quad strips, polygons: at most n - 2 */
         t += n > 2 ? n - 2 : 0;
         break;
      }
   }
   return t;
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
   fxls_own_n = fxls_pc_n = fxls_pool_n = fxls_pend_n = fxls_cv_n = 0;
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
      /* one walk of the vertices (a multipass draw changes its state between
       * walks, with the gathered triangles still held) */
      const int why = fxls_refusal(fxMesa->s2split || tnl->Driver.Render.Multipass != NULL,
                                   plan, wrgb, ctx->Color.AlphaEnabled);
      if (why != FXLS_WHY_CUT) {
         fxls_why[why]++;
         return GL_FALSE;
      }
      fxls.relax = plan == FXLS_RELAX && ztest ? GL_TRUE : GL_FALSE;
   }
   if (VB->Size > FXLS_CV_BASE || !fxls_arrays(VB->Size)
       || tnl->Driver.Render.Interp == fxls_interp) {
      fxls_why[FXLS_WHY_ARRAYS]++;
      return GL_FALSE;
   }
   fxls_draw_bits = fxls_set_bits_for(fxls_draw_tris(VB));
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

/* fxapi.c, at context destruction: what the light split did, every reason a
 * candidate was drawn as 0.1.99 drew it counted on its own */
void
fxlsLogTotals(void)
{
   rgl_log("lightsplit totals: RETROGL_LIGHTSPLIT=1 (revision 4) - %lu vertex-mode DOT3 draw(s) cut where "
           "their light term needed it; drawn as 0.1.99 drew them: %lu walked twice (two-sided "
           "stencil, colour sum), %lu for a stencil write or a depth test the pieces could "
           "change, %lu writing colour, %lu alpha-tested, %lu whose light vectors could not be "
           "held, %lu without a normalisation-cube term per vertex; %lu triangle(s), %lu with no "
           "candidate edge drawn at once, the rest in %lu edge set(s) (%lu growth(s) to a bigger range on the way), candidate edges %lu "
           "shared and %lu outline (left whole), %lu triangle(s) cut "
           "into %lu piece(s) with %lu midpoint vertices, nothing drawn under them; %lu piece "
           "batch(es) drawn LEQUAL %d steps nearer with depth writes off (GL_EQUAL, GL_LEQUAL); "
           "%lu clip vertex(es) given the term of their own light vector; %lu triangle(s) drawn "
           "at once as 0.1.99 did (the gather could not hold them)",
           fxls_draws, fxls_why[FXLS_WHY_WALKS], fxls_why[FXLS_WHY_DEPTH],
           fxls_why[FXLS_WHY_RGB], fxls_why[FXLS_WHY_ATEST], fxls_why[FXLS_WHY_ARRAYS],
           fxls_noterms, fxls_tris, fxls_quick, fxls_sets, fxls_grown, fxls_shared, fxls_outline, fxls_cut,
           fxls_pieces, fxls_mids, fxls_relaxed, FXCF_SPLIT_BIAS, fxls_clipfix, fxls_lost);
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
