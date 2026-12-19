/* fxlsplit.h - [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT: DOOM 3's per-vertex
 * light term, split where Glide's linear interpolation of it misses.
 *
 * In RETROGL_DOT3=vertex (fxsetup.c fxd3PaletteForDraw) a DOT3 draw's light
 * term - the flat normal's dot with the normalised light vector, max(0, z/|L|)
 * on DOOM 3's normalisation cube (fxd3pal.h fxd3p_norm_term) - is computed at
 * each vertex and put in the iterated alpha, which the chip interpolates
 * linearly across the triangle. GL computes it per pixel from the light vector
 * interpolated first. On a big triangle near a light the two part: under a
 * light above the middle of a wall the corners see it at a grazing angle and
 * the middle head on, so the middle comes out dark (a host model,
 * retro-agent tests/native/test_d3_lightterm_split.c: 0.73 of the reference
 * over the lit area); with the light close to one corner the far side comes
 * out bright (up to 1.40).
 *
 * The fix cuts such triangles at their edge midpoints and gives each new
 * vertex the term of the light vector THERE, up to FXLS_DEPTH times. The
 * decision is made per EDGE from that edge's two vertices alone, so the two
 * triangles that share an edge cut it alike, at the same point, with the same
 * bits: no T-junction, no crack. A cut edge's halves are decided again one
 * level down; an edge that was not cut never is (same inputs).
 *
 * An edge is cut when it is at least FXLS_MIN_LEN2 long (squared pixels) and
 * either its two terms differ by more than FXLS_SPREAD, or the term at its
 * midpoint differs from their mean - what the chip draws there - by more than
 * FXLS_RISE.
 *
 * Everything here is Win32-free and Glide-free (a vertex is 16 words, the
 * GrVertex layout of fxglidew.h with FX_PACKEDCOLOR; fxlsplit.c checks the
 * layout at compile time), so the host test includes this header as it is.
 */
#ifndef FXLSPLIT_H
#define FXLSPLIT_H

#include <math.h>

#define FXLS_DEPTH    2        /* levels of edge halving */
#define FXLS_MIN_LEN2 64.0f    /* an edge shorter than 8 px stays whole */
#define FXLS_SPREAD   0.25f    /* the two terms along the edge differ by more */
#define FXLS_RISE     0.05f    /* the midpoint's term is off the drawn mean by more */

/* RETROGL_LIGHTSPLIT is read with fxdoom3.h fxdm_onoff (default on) in fxsetup.c */

/* a draw's depth plan (fxls_depth_plan) */
#define FXLS_NO     0   /* drawn whole: the pieces' depth could change the result */
#define FXLS_PLAIN  1   /* split; the pieces under the draw's own depth state */
#define FXLS_RELAX  2   /* split; the pieces LEQUAL FXCF_SPLIT_BIAS nearer, depth writes off */

/* the GL enums the plan and the blend test read (GL/gl.h) */
#define FXLS_GL_EQUAL   0x0202u
#define FXLS_GL_LEQUAL  0x0203u
#define FXLS_GL_ALWAYS  0x0207u
#define FXLS_GL_ZERO                     0x0000u
#define FXLS_GL_ONE                      0x0001u
#define FXLS_GL_SRC_COLOR                0x0300u
#define FXLS_GL_ONE_MINUS_SRC_COLOR      0x0301u
#define FXLS_GL_SRC_ALPHA                0x0302u
#define FXLS_GL_ONE_MINUS_SRC_ALPHA      0x0303u
#define FXLS_GL_CONSTANT_COLOR           0x8001u
#define FXLS_GL_ONE_MINUS_CONSTANT_COLOR 0x8002u
#define FXLS_GL_CONSTANT_ALPHA           0x8003u
#define FXLS_GL_ONE_MINUS_CONSTANT_ALPHA 0x8004u
#define FXLS_GL_FUNC_ADD                 0x8006u

/* a GrVertex as 16 words (fxglidew.h, FX_PACKEDCOLOR): x, y, ooz, oow, the
 * packed B G R A colour, the two TMUs' sow/tow/oow, fog, the packed specular,
 * the point size, two words of padding */
#define FXLS_X      0
#define FXLS_Y      1
#define FXLS_OOW    3
#define FXLS_PARGB  4
#define FXLS_PSPEC  12
#define FXLS_WORDS  16
typedef union {
   float f[FXLS_WORDS];
   unsigned char b[FXLS_WORDS * 4];
} fxls_vtx;

/* a vertex of a triangle being cut: its GrVertex, its light vector (the cube
 * unit's s, t, r - unnormalised, as tnl left it) and the term the chip draws
 * at it (the alpha byte / 255) */
typedef struct {
   const fxls_vtx *v;
   float l[3];
   float term;
} fxls_node;

/* the triangles a cut makes: corners 0, 1, 2; 3 = mid(0,1), 4 = mid(1,2),
 * 5 = mid(2,0). Indexed by the mask of cut edges (bit 0 = edge 0-1, bit 1 =
 * edge 1-2, bit 2 = edge 2-0). Every piece keeps the triangle's winding, so
 * culling treats it as the triangle. */
static const unsigned char fxls_pattern[8][4][3] = {
   { {0, 1, 2} },                                        /* 0: none */
   { {0, 3, 2}, {3, 1, 2} },                             /* 1: 0-1 */
   { {0, 1, 4}, {0, 4, 2} },                             /* 2: 1-2 */
   { {3, 1, 4}, {0, 3, 4}, {0, 4, 2} },                  /* 3: 0-1, 1-2 */
   { {0, 1, 5}, {5, 1, 2} },                             /* 4: 2-0 */
   { {0, 3, 5}, {3, 1, 2}, {3, 2, 5} },                  /* 5: 0-1, 2-0 */
   { {5, 4, 2}, {0, 1, 4}, {0, 4, 5} },                  /* 6: 1-2, 2-0 */
   { {0, 3, 5}, {3, 1, 4}, {5, 4, 2}, {3, 4, 5} },       /* 7: all three */
};
static const unsigned char fxls_npieces[8] = { 1, 2, 2, 3, 2, 3, 3, 4 };

/* which edge of the parent each piece edge lies on (0..2), or 3 for an edge
 * inside the parent - a piece edge k joins its corners k and k+1 */
static __inline int
fxls_piece_edge(int a, int b)
{
   /* corner/midpoint slot -> the parent edges it lies on, as a bit set */
   static const unsigned char on[6] = { 5, 3, 6, 1, 2, 4 };
   int common = on[a] & on[b];
   if (common & 1) return 0;
   if (common & 2) return 1;
   if (common & 4) return 2;
   return 3;
}

/* the term the vertex mode draws at light vector (x, y, z): fxd3pal.h
 * fxd3p_norm_term's expression, repeated so this header stands alone (the
 * host test asserts the two agree) */
static __inline float
fxls_term(float x, float y, float z)
{
   float l2 = x * x + y * y + z * z;
   if (z > 0.0f && l2 > 1e-12f)
      return z / (float) sqrt((double) l2);
   return 0.0f;
}

/* a term as the alpha byte: fxvbtmp.h fx_pack_ub's rounding */
static __inline unsigned char
fxls_pack(float t)
{
   t = t * 255.0f + 0.5f;
   if (t > 255.0f) t = 255.0f;
   if (t < 0.0f) t = 0.0f;
   return (unsigned char) (int) t;
}

/* the light vector at an edge's screen midpoint: perspective-correct, from
 * each end weighted by its 1/w. Symmetric in a and b bit for bit (IEEE
 * addition commutes), so both triangles of an edge get the same vector. */
static __inline void
fxls_mid_l(const float la[3], float wa, const float lb[3], float wb, float lm[3])
{
   const float s = wa + wb;
   int c;
   if (s > 0.0f) {
      for (c = 0; c < 3; c++)
         lm[c] = (la[c] * wa + lb[c] * wb) / s;
   }
   else {
      for (c = 0; c < 3; c++)
         lm[c] = (la[c] + lb[c]) * 0.5f;
   }
}

/* Whether the edge (a, b) at halving level `level` may be cut at all: a level
 * left and at least FXLS_MIN_LEN2 long. Cheap - no square root - so it runs
 * first; most triangles of a frame fail it on all three edges. */
static __inline int
fxls_edge_long(const fxls_node *a, const fxls_node *b, int level)
{
   float dx, dy;

   if (level >= FXLS_DEPTH)
      return 0;
   dx = b->v->f[FXLS_X] - a->v->f[FXLS_X];
   dy = b->v->f[FXLS_Y] - a->v->f[FXLS_Y];
   return dx * dx + dy * dy >= FXLS_MIN_LEN2;
}

/* Whether the chip's linear term along a long edge is off: its two terms
 * differ by more than FXLS_SPREAD, or tm, the term at its midpoint, is more
 * than FXLS_RISE from their mean. */
static __inline int
fxls_edge_off(const fxls_node *a, const fxls_node *b, float tm)
{
   float s = a->term - b->term, d = tm - 0.5f * (a->term + b->term);

   if (s < 0.0f) s = -s;
   if (d < 0.0f) d = -d;
   return s > FXLS_SPREAD || d > FXLS_RISE;
}

/* the two together: whether the edge (a, b) at `level` is cut, tm the term at
 * its midpoint (fxls_term of fxls_mid_l). Symmetric in a and b. */
static __inline int
fxls_edge_cut(const fxls_node *a, const fxls_node *b, float tm, int level)
{
   return fxls_edge_long(a, b, level) && fxls_edge_off(a, b, tm);
}

/* The halving level of a piece's edge from slot sa to slot sb (fxls_pattern):
 * on a parent edge that was cut, one level down from it; on a parent edge that
 * was not, FXLS_DEPTH - it is never cut (its two vertices decided that already,
 * and decide it alike in the triangle across it); inside the parent,
 * `inner`. */
static __inline int
fxls_piece_level(int sa, int sb, int mask, const int lev[3], int inner)
{
   int e = fxls_piece_edge(sa, sb);
   if (e == 3)
      return inner;
   return (mask >> e) & 1 ? lev[e] + 1 : FXLS_DEPTH;
}

/* The vertex at an edge's screen midpoint: every screen-linear word the mean
 * of the two (position, depth, 1/w, each TMU's s/w, t/w, q/w, fog), the
 * colour bytes rounded to the mean, and the alpha the term tm - the light
 * vector there, not the chip's interpolation. Symmetric in a and b. */
static __inline void
fxls_mid_vertex(const fxls_vtx *a, const fxls_vtx *b, float tm, fxls_vtx *m)
{
   int k;

   for (k = 0; k < FXLS_WORDS; k++)
      m->f[k] = (a->f[k] + b->f[k]) * 0.5f;
   for (k = 0; k < 4; k++) {
      m->b[FXLS_PARGB * 4 + k] = (unsigned char)
         ((a->b[FXLS_PARGB * 4 + k] + b->b[FXLS_PARGB * 4 + k] + 1) >> 1);
      m->b[FXLS_PSPEC * 4 + k] = (unsigned char)
         ((a->b[FXLS_PSPEC * 4 + k] + b->b[FXLS_PSPEC * 4 + k] + 1) >> 1);
   }
   m->b[FXLS_PARGB * 4 + 3] = fxls_pack(tm);   /* B, G, R, A: the alpha is byte 3 */
}

/* 1 when a source blend factor does not read the destination */
static __inline int
fxls_src_factor_ok(unsigned int f)
{
   switch (f) {
   case FXLS_GL_ZERO: case FXLS_GL_ONE:
   case FXLS_GL_SRC_COLOR: case FXLS_GL_ONE_MINUS_SRC_COLOR:
   case FXLS_GL_SRC_ALPHA: case FXLS_GL_ONE_MINUS_SRC_ALPHA:
   case FXLS_GL_CONSTANT_COLOR: case FXLS_GL_ONE_MINUS_CONSTANT_COLOR:
   case FXLS_GL_CONSTANT_ALPHA: case FXLS_GL_ONE_MINUS_CONSTANT_ALPHA:
      return 1;
   }
   return 0;
}

/* Whether a pixel drawn twice - the whole triangle, then a piece over it -
 * ends as it would drawn once by the piece: blending off, or a blend that
 * ignores the destination in every channel the draw writes (FUNC_ADD, the
 * destination factor ZERO, a source factor that does not read it). DOOM 3
 * keeps GL_BLEND on and draws its DOT3 pass ONE, ZERO, so the enable alone
 * would refuse every draw. */
static __inline int
fxls_overwrites(int blend, unsigned int eq_rgb, unsigned int eq_a,
                unsigned int src_rgb, unsigned int dst_rgb,
                unsigned int src_a, unsigned int dst_a, int write_rgb, int write_a)
{
   if (!blend)
      return 1;
   if (write_rgb && (eq_rgb != FXLS_GL_FUNC_ADD || dst_rgb != FXLS_GL_ZERO
                     || !fxls_src_factor_ok(src_rgb)))
      return 0;
   if (write_a && (eq_a != FXLS_GL_FUNC_ADD || dst_a != FXLS_GL_ZERO
                   || !fxls_src_factor_ok(src_a)))
      return 0;
   return 1;
}

/* A draw's depth plan: whether its triangles may be cut, and how the pieces'
 * depth is drawn. The chip sets up a piece's depth plane from new vertices, so
 * it can miss the depth an earlier pass of the same surface stored (fxcube.h
 * FXCF_SPLIT_BIAS). Under GL_EQUAL, and GL_LEQUAL without depth writes - DOOM
 * 3's interaction passes - a piece is drawn LEQUAL that many steps nearer with
 * depth writes off, as the face binner draws its split pieces. A draw that
 * writes depth under any other test, or writes the stencil (a piece could pass
 * where the triangle would not), is drawn whole. */
static __inline int
fxls_depth_plan(int depth_test, int depth_mask, unsigned depth_func, int stencil_writes)
{
   if (stencil_writes)
      return FXLS_NO;
   if (!depth_test || depth_func == FXLS_GL_ALWAYS)
      return FXLS_PLAIN;
   if (depth_func == FXLS_GL_EQUAL)
      return FXLS_RELAX;
   if (depth_func == FXLS_GL_LEQUAL && !depth_mask)
      return FXLS_RELAX;
   return FXLS_NO;
}

/* The most one triangle can make: 3 + 4 x 3 midpoint vertices (two children
 * that share an interior edge each make its midpoint - bit-identical copies,
 * fxls_mid_vertex being symmetric), 16 pieces. */
#define FXLS_TRI_MIDS 15
#define FXLS_TRI_PTRS 48

/* Where a cut puts what it makes: the midpoint vertices in pool, three
 * pointers a piece in out (as grDrawVertexArray takes them). The caller leaves
 * room for one triangle (FXLS_TRI_MIDS, FXLS_TRI_PTRS) before each call. */
typedef struct {
   fxls_vtx *pool;
   unsigned int pool_n;
   void **out;
   unsigned int out_n;
} fxls_sink;

/* Cuts the triangle (n0, n1, n2), its edges at halving levels lev[] (0, 0, 0
 * for a triangle as drawn), and puts its pieces in s. top: this is the
 * triangle as drawn, so an uncut one makes no piece (it is drawn as it is).
 * Returns the number of pieces made - 0 at the top when nothing was cut. Each
 * edge is decided from its own two vertices and its level alone
 * (fxls_edge_cut), so the triangle across it decides it alike. */
static int
fxls_split(const fxls_node *n0, const fxls_node *n1, const fxls_node *n2,
           const int lev[3], int top, fxls_sink *s)
{
   const fxls_node *slot[6];
   fxls_node mid[3];
   int mask = 0, k, inner = 0, made = 0;

   slot[0] = n0;
   slot[1] = n1;
   slot[2] = n2;
   for (k = 0; k < 3; k++) {
      const fxls_node *a = slot[k], *b = slot[k == 2 ? 0 : k + 1];
      float lm[3], tm;
      fxls_vtx *m;

      if (!fxls_edge_long(a, b, lev[k]))
         continue;
      fxls_mid_l(a->l, a->v->f[FXLS_OOW], b->l, b->v->f[FXLS_OOW], lm);
      tm = fxls_term(lm[0], lm[1], lm[2]);
      if (!fxls_edge_off(a, b, tm))
         continue;
      m = s->pool + s->pool_n++;
      fxls_mid_vertex(a->v, b->v, tm, m);
      mid[k].v = m;
      mid[k].l[0] = lm[0];
      mid[k].l[1] = lm[1];
      mid[k].l[2] = lm[2];
      mid[k].term = (float) m->b[FXLS_PARGB * 4 + 3] * (1.0f / 255.0f);
      mask |= 1 << k;
      if (lev[k] + 1 > inner)
         inner = lev[k] + 1;
   }
   if (!mask) {
      if (top)
         return 0;
      s->out[s->out_n++] = (void *) n0->v;
      s->out[s->out_n++] = (void *) n1->v;
      s->out[s->out_n++] = (void *) n2->v;
      return 1;
   }
   slot[3] = &mid[0];
   slot[4] = &mid[1];
   slot[5] = &mid[2];
   for (k = 0; k < fxls_npieces[mask]; k++) {
      const unsigned char *p = fxls_pattern[mask][k];
      int pl[3];
      pl[0] = fxls_piece_level(p[0], p[1], mask, lev, inner);
      pl[1] = fxls_piece_level(p[1], p[2], mask, lev, inner);
      pl[2] = fxls_piece_level(p[2], p[0], mask, lev, inner);
      made += fxls_split(slot[p[0]], slot[p[1]], slot[p[2]], pl, 0, s);
   }
   return made;
}

#endif /* FXLSPLIT_H */
