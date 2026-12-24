/* fxnvsetup.h - [retro3dfx 0.1.107-nv10] GL_NV_register_combiners for DOOM 3's
 * NV10 back end, step S3: the texture setup of the kinds the card draws with a
 * program of its own (fxnvhw.h), and P2's combine. Our own code (MIT, like the
 * rest of the ICD); the design is retro-agent voodoo-cleanroom/docs/research/
 * doom3-v5/impl-nv10-design.md, sections 3.2 and 5.6.
 *
 * Included by fxsetup.c only, right before fxsetup.h: it uses fxsetup.c's
 * shadow wrappers (fx_sh_*), the DOT3 palette record's helpers (fxd3p_cache,
 * fxd3_src_palette) and the Napalm texture setups of fxsetup.h, declared here.
 * Nothing in it runs unless a draw is under combiners, which only an
 * advertised GL_NV_register_combiners (RETROGL_NV10) can enable:
 *   - fxSetupTexture_NoLock calls fxnvSetupTexture_NoLock for FXD3S_NV_FALLOFF,
 *     _NV_AMB, _NV_AMBV and _NV_COLOR (fxdd.c fx_check_IsInHardware sets them
 *     only under combiners);
 *   - fxsetup.h's Napalm environment calls fxnv_p2_comb for an FXD3S_DOT3
 *     draw under combiners (P2): the combine of 0.1.105's DOT3 pass with unit
 *     0's environment taken as MODULATE and a white primary colour.
 *
 * Each NV kind is set up by the Napalm setup of 0.1.105 (which also sources
 * the textures: the TMU they live in, the clamp, the filter, the mipmap mode,
 * the palettes of 0.1.105's rules, the hints) and then programmed: the TMU
 * combines (fx_sh_grTexCombineExtPair), the TMU constant the kind reads, and
 * the frame-buffer combines. The environment the Napalm setup programmed on
 * the way is overwritten - it costs its Glide calls (a lever for later, after
 * the retro3dfx-0106-quality merge changes those setups' signatures).
 *
 * The record of the texture palette (fxnvhw.h, "the palette owner"): A's
 * table goes through it (fxnv_amb_ensure), and a DOT3 palette's two places
 * that meet an NV table - the P2 setup (fxsetup.c fxd3_palette_for_setup) and
 * the render start that finds no light (fxsetup.c fxd3PaletteForDraw) - read
 * its kind tag.
 *
 * [S4] P4 in the flat mode (fxnvspec.h, FXD3S_NV_SPEC): the lobe table, a
 * hidden 2D texture made at the first such draw of the context (fxnv_lobe),
 * set up on TMU0 by 0.1.105's single-texture Napalm setup with unit 1's
 * current texture swapped for it (fxnv_p4_setup, as fxsetup.c
 * fxSetupTextureFace swaps a cube face in), and the coordinates that read it,
 * written over unit 1's in the render start (fxnvSpecRenderStart, from
 * fxnv_p4_start: the render start a P4 setup puts in front of fxvb.c
 * fxCheckTexSizes - 0.1.105's own, untouched - which takes itself out at the
 * first render start of any other state). The lobe is an ALPHA_8 texture: no
 * palette, and the record is not touched.
 */
#ifndef FXNVSETUP_H
#define FXNVSETUP_H

#include "fxnvhw.h"
#include "fxnvspec.h"   /* [S4] P4: the lobes, their coordinates, its state (pure C) */
#include "fxnvratio.h"  /* [S5] P4 in the ratio mode: H0, the cull, G, the classes (pure C) */
#include "teximage.h"   /* [S4] the lobe's level image (_mesa_init_teximage_fields) */

/* ---- fxnvhw.h's mirrors are the real numbers ------------------------------ */

#define FXNV_CHK(name, cond) typedef char fxnv_chk_##name[(cond) ? 1 : -1]
FXNV_CHK(cmbx_a, FXNVH_CMBX_ZERO == GR_CMBX_ZERO
                 && FXNVH_CMBX_TEXTURE_ALPHA == GR_CMBX_TEXTURE_ALPHA
                 && FXNVH_CMBX_ITALPHA == GR_CMBX_ITALPHA
                 && FXNVH_CMBX_ITRGB == GR_CMBX_ITRGB);
FXNV_CHK(cmbx_b, FXNVH_CMBX_LOCAL_TEXTURE_ALPHA == GR_CMBX_LOCAL_TEXTURE_ALPHA
                 && FXNVH_CMBX_LOCAL_TEXTURE_RGB == GR_CMBX_LOCAL_TEXTURE_RGB
                 && FXNVH_CMBX_OTHER_TEXTURE_ALPHA == GR_CMBX_OTHER_TEXTURE_ALPHA
                 && FXNVH_CMBX_OTHER_TEXTURE_RGB == GR_CMBX_OTHER_TEXTURE_RGB);
FXNV_CHK(cmbx_c, FXNVH_CMBX_TEXTURE_RGB == GR_CMBX_TEXTURE_RGB
                 && FXNVH_CMBX_TMU_CALPHA == GR_CMBX_TMU_CALPHA
                 && FXNVH_CMBX_TMU_CCOLOR == GR_CMBX_TMU_CCOLOR);
FXNV_CHK(mode, FXNVH_MODE_ZERO == GR_FUNC_MODE_ZERO && FXNVH_MODE_X == GR_FUNC_MODE_X);
FXNV_CHK(st_a, FXNVH_ST_NONE == FXD3S_NONE && FXNVH_ST_DOT3 == FXD3S_DOT3
               && FXNVH_ST_SKIP == FXD3S_SKIP && FXNVH_ST_DOT3V == FXD3S_DOT3V
               && FXNVH_ST_CUBE == FXD3S_CUBE);
FXNV_CHK(st_b, FXNVH_ST_NV_ZERO == FXD3S_NV_ZERO && FXNVH_ST_NV_FALLOFF == FXD3S_NV_FALLOFF
               && FXNVH_ST_NV_AMB == FXD3S_NV_AMB && FXNVH_ST_NV_AMBV == FXD3S_NV_AMBV
               && FXNVH_ST_NV_COLOR == FXD3S_NV_COLOR);
/* fxtris.c fxRunPipeline counts d3why 1 and 2 as fxd3_skipped and fxd3_nopal */
FXNV_CHK(why, FXNVH_WHY_D3_SKIP == 1 && FXNVH_WHY_D3_NOPAL == 2
              && FXNVH_WHY_UNKNOWN == FXD3_WHY_NV_UNKNOWN);
FXNV_CHK(d3mode, FXNVH_D3_OFF == FXD3_OFF && FXNVH_D3_SKIP == FXD3_SKIP
                 && FXNVH_D3_DRAW == FXD3_DRAW && FXNVH_D3_VERTEX == FXD3_VERTEX);
FXNV_CHK(key, FXD3P_KEY_VALID == FXD3_KEY_VALID && FXD3P_KEY_COHERENT == FXD3_KEY_COHERENT
              && !(FXNVH_PAL_KIND & (FXD3P_KEY_RGB | FXD3P_KEY_VALID | FXD3P_KEY_COHERENT)));
/* [S4] P4's state (fxnvspec.h) is the driver's, and one more than P3/P5's */
FXNV_CHK(st_s4, FXNVS_ST_NV_SPEC == FXD3S_NV_SPEC && FXD3S_NV_SPEC == FXD3S_NV_COLOR + 1);
/* [S5] the ratio mode's numbers are the driver's (fxnvratio.h): fxnv10.h's
 * modes, the cull's reason after S2's (fxtris.c counts it), no map below 0 */
FXNV_CHK(s5, FXNVR_MODE_FLAT == FXNV_FLAT && FXNVR_MODE_RATIO == FXNV_RATIO
             && FXD3_WHY_NV_CULL == FXD3_WHY_NV_SOFT + 1 && FXNVR_MAP_NONE < 0
             && FXNVR_MAP_RATIO == 0);
#undef FXNV_CHK

/* ---- the counters (fxnvdraw.c's totals line) ------------------------------- */

unsigned long fxnv_amb_sent, fxnv_amb_kept, fxnv_p2_defer, fxnv_p2_nolight, fxnv_p2tint,
              fxnv_p2_white_n;
unsigned long fxnv_setups[5];
/* [S4] P4 in the flat mode: texture setups; lobe tables made; downloads of
 * the lobe into TMU0 (the first, and each after it was evicted or moved);
 * setups that found it outside TMU0 afterwards (must be 0); render starts; of
 * those, the ones at the table's zero corner, per reason (fxnvspec.h
 * FXNVS_FB_*); render starts that found no texture scale for TMU0 */
unsigned long fxnv_p4_setups, fxnv_p4_built, fxnv_p4_loads, fxnv_p4_tmu1, fxnv_p4_starts,
              fxnv_p4_fb[FXNVS_NFB], fxnv_p4_noscale;
/* [S5] the ratio mode's counters (fxnvratio.h FXNVR_C_*, fxnvdraw.c's "nv10
 * ratio" line) */
unsigned long fxnvr_n[FXNVR_NC];

/* fxsetup.h: the Napalm texture setups the NV kinds are sourced by */
static void fxSetupTextureSingleTMUNapalm_NoLock(GLcontext * ctx, GLuint textureset);
static void fxSetupTextureDoubleTMUNapalm_NoLock(GLcontext * ctx);
/* fxsetup.c: S1's setup (source alpha 0), for a P4 whose lobe could not be made */
static void fxSetupTextureNvZero_NoLock(GLcontext * ctx);

/* ---- fxnvhw.h's combines as Glide takes them --------------------------------- */

static void
fxnv_ext_alpha(struct tdfx_combine_alpha_ext *e, const struct fxnvh_cmb *m)
{
   e->SourceA = m->a;
   e->ModeA = m->a_mode;
   e->SourceB = m->b;
   e->ModeB = m->b_mode;
   e->SourceC = m->c;
   e->InvertC = m->c_invert ? FXTRUE : FXFALSE;
   e->SourceD = m->d;
   e->InvertD = m->d_invert ? FXTRUE : FXFALSE;
   e->Shift = m->shift;
   e->Invert = m->invert ? FXTRUE : FXFALSE;
}

static void
fxnv_ext_color(struct tdfx_combine_color_ext *e, const struct fxnvh_cmb *m)
{
   e->SourceA = m->a;
   e->ModeA = m->a_mode;
   e->SourceB = m->b;
   e->ModeB = m->b_mode;
   e->SourceC = m->c;
   e->InvertC = m->c_invert ? FXTRUE : FXFALSE;
   e->SourceD = m->d;
   e->InvertD = m->d_invert ? FXTRUE : FXFALSE;
   e->Shift = m->shift;
   e->Invert = m->invert ? FXTRUE : FXFALSE;
}

/* fxsetup.h fxSetupTextureEnvNapalm_NoLock, an FXD3S_DOT3 draw under
 * combiners (P2): its unit-0 combine, whatever the environment holds -
 * 0.1.105's MODULATE with a white primary colour (fxnvhw.h fxnvh_program) */
static void
fxnv_p2_comb(struct tdfx_combine_alpha_ext *a, struct tdfx_combine_color_ext *c)
{
   struct fxnvh_prog p;
   fxnvh_program(FXNVH_ST_DOT3, FXNVM_V_NONE, fxd3_mode_cur == FXD3_VERTEX, &p);
   fxnv_ext_alpha(a, &p.up_a);
   fxnv_ext_color(c, &p.up_c);
   fxnv_setups[4]++;
}

/* ---- A's table, through the record ------------------------------------------ */

/* A's table for light C0 from source table src (the bump map's palette: the
 * shared one, or its own) on the table, unless the record says it is there:
 * built from the decoded normals of the DOT3 palette's cache, sent at 6666,
 * and recorded - the last DOT3 key saved, the kind tag, the source, its
 * generation and the light */
static void
fxnv_amb_ensure(fxMesaContext fxMesa, GrChipID_t tmu, const FxU32 *src, const GLfloat *c0)
{
   GuTexPalette pal;
   const int (*n)[4];
   int lq[3], decoded;

   lq[0] = fxnvh_lq(c0[0]);
   lq[1] = fxnvh_lq(c0[1]);
   lq[2] = fxnvh_lq(c0[2]);
   if (fxnvh_amb_keep(fxMesa->d3palInHw, fxMesa->d3palKey, fxMesa->d3palSrc,
                      fxMesa->d3palGen, fxMesa->d3palNvLq, lq, src, fxd3p_gen)) {
      fxnv_amb_kept++;
      return;
   }
   n = fxd3p_normals(&fxd3p_cache, (const unsigned int *) src, fxd3p_gen, &decoded);
   fxd3p_decodes += decoded;
   fxnvh_amb_build(n, lq, (unsigned int *) pal.data);
   fxMesa->Glide.grTexDownloadTableExt(tmu, GR_TEXTABLE_PALETTE_6666_EXT, &pal);
   MEMCPY(fxMesa->d3palHw, pal.data, sizeof(fxMesa->d3palHw));
   fxMesa->d3palDot3Key = fxnvh_saved_key(fxMesa->d3palKey, fxMesa->d3palDot3Key);
   fxMesa->d3palInHw = GL_TRUE;
   fxMesa->d3palKey = FXNVH_PAL_AMB;
   fxMesa->d3palSrc = src;
   fxMesa->d3palGen = fxd3p_gen;
   fxMesa->d3palNvLq[0] = lq[0];
   fxMesa->d3palNvLq[1] = lq[1];
   fxMesa->d3palNvLq[2] = lq[2];
   fxnv_amb_sent++;
   /* the table type may have changed under a sourced paletted texture (Glide
    * converts its format, fxddtex.c): the next grTexSource goes out */
   fxShadowInvalidateTexSource();
}

/* ---- the setup ---------------------------------------------------------------- */

/* the TMU a single-texture Napalm setup programs for unit u's texture
 * (fxsetup.h fxSetupTextureSingleTMUNapalm_NoLock's choice) */
static GrChipID_t
fxnv_single_tmu(GLcontext *ctx, GLuint u)
{
   tfxTexInfo *ti = fxTMGetTexInfo(ctx->Texture.Unit[u]._Current);
   return ti->whichTMU == FX_TMU_BOTH ? FX_TMU0 : ti->whichTMU;
}

/* ---- [S4] P4 in the flat mode ------------------------------------------------ */

/* [S5] a hidden 2D texture of this context made from n x n alpha bytes: GL_ALPHA8
 * (Glide's ALPHA_8), one level, bilinear, clamped (the zero ring then answers
 * every position outside the table, and W clamping every Hz <= 0); on the
 * shared list (the eviction walk, as fxcube.c's faces), not in the name table.
 * NULL when it cannot be made (memory). S4's lobes (fxnv_lobe) and S5's class
 * tables (fxnvr_class_obj); S4's code, the table's bytes made by the caller */
static struct gl_texture_object *
fxnv_a8(GLcontext *ctx, GLint n, const GLubyte *tab)
{
   struct gl_texture_object *o;
   struct gl_texture_image *img = NULL;
   const int eager = fxst_eager;
   GLfloat v;

   o = _mesa_new_texture_object(ctx, 0, GL_TEXTURE_2D);
   if (o)
      img = ctx->Driver.NewTextureImage(ctx);
   if (!img) {
      if (o)
         _mesa_delete_texture_object(ctx, o);
      return NULL;
   }
   o->MinFilter = GL_LINEAR;
   o->MagFilter = GL_LINEAR;
   o->WrapS = GL_CLAMP_TO_EDGE;
   o->WrapT = GL_CLAMP_TO_EDGE;
   o->BaseLevel = 0;
   o->MaxLevel = 0;
   _mesa_save_texture_object(ctx, o);
   _mesa_set_tex_image(o, GL_TEXTURE_2D, 0, img);
   _mesa_init_teximage_fields(ctx, GL_TEXTURE_2D, img, n, n, 1, 0, GL_ALPHA8);
   fxst_eager = 0;               /* downloaded by the setup, into TMU0 */
   fxDDTexImage2D(ctx, GL_TEXTURE_2D, 0, GL_ALPHA8, n, n, 0, GL_ALPHA, GL_UNSIGNED_BYTE,
                  tab, &ctx->DefaultPacking, o, img);
   fxst_eager = eager;
   if (!img->Data || !o->DriverData) {
      _mesa_remove_texture_object(ctx, o);
      if (o->DriverData)
         fxDDTexDel(ctx, o);
      else
         _mesa_delete_texture_object(ctx, o);
      return NULL;
   }
   if (img->TexFormat) {
      if (!img->FetchTexelc)
         img->FetchTexelc = img->TexFormat->FetchTexel2D;
      if (!img->FetchTexelf)
         img->FetchTexelf = img->TexFormat->FetchTexel2Df;
   }
   v = (GLfloat) GL_LINEAR;
   fxDDTexParam(ctx, GL_TEXTURE_2D, o, GL_TEXTURE_MIN_FILTER, &v);
   fxDDTexParam(ctx, GL_TEXTURE_2D, o, GL_TEXTURE_MAG_FILTER, &v);
   v = (GLfloat) GL_CLAMP_TO_EDGE;
   fxDDTexParam(ctx, GL_TEXTURE_2D, o, GL_TEXTURE_WRAP_S, &v);
   fxDDTexParam(ctx, GL_TEXTURE_2D, o, GL_TEXTURE_WRAP_T, &v);
   _mesa_test_texobj_completeness(ctx, o);
   return o;
}

/* [S5] a hidden texture of fxnv_a8's, gone: off the list, its texture memory,
 * driver data, images and object (context teardown) */
static void
fxnv_a8_free(GLcontext *ctx, struct gl_texture_object *o)
{
   _mesa_remove_texture_object(ctx, o);
   if (o->DriverData)
      fxDDTexDel(ctx, o);      /* texture memory, driver data, images, object */
   else
      _mesa_delete_texture_object(ctx, o);
}

/* lobe's table as a hidden 2D texture of this context, made at its first use
 * (fxnv_a8). NULL when it cannot be made (memory). */
static struct gl_texture_object *
fxnv_lobe(GLcontext *ctx, int lobe)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct gl_texture_object *o = fxMesa->nvLobe[lobe];
   const GLint n = fxnvs_lobe_size(lobe);
   GLubyte *tab;

   if (o)
      return o;
   tab = (GLubyte *) MALLOC(n * n);
   if (!tab)
      return NULL;
   fxnvs_table(lobe, tab);
   o = fxnv_a8(ctx, n, tab);
   FREE(tab);
   if (!o)
      return NULL;
   fxMesa->nvLobe[lobe] = o;
   fxnv_p4_built++;
   return o;
}

static void fxnv_p4_start(GLcontext *ctx);

/* P4 from one table on TMU0 (the TMU unit 1's coordinates feed: fxvb.c, the
 * vertex carries unit 1 alone, in its first TMU slot) through 0.1.105's
 * single-texture Napalm setup with unit 1's current texture swapped for it,
 * then P4's program (fxnvspec.h fxnvs_program: the TMU passes the table's
 * alpha, the frame buffer takes the texture alpha). The game's own blend,
 * DST_ALPHA, SRC_ALPHA, does the doubling. [S5] S4's setup after its lobe,
 * as it was: the flat mode's lobe, and in the ratio mode every one-table
 * mapping (the effective lobe's class tables, the true lobe of _flat) */
static void
fxnv_p4_single(GLcontext *ctx, struct gl_texture_object *tab)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct gl_texture_unit *u1 = &ctx->Texture.Unit[1];
   struct gl_texture_object *cur = u1->_Current;
   const GLbitfield re = u1->_ReallyEnabled;
   struct fxnvh_prog p;
   struct tdfx_combine_alpha_ext al;
   struct tdfx_combine_color_ext co;
   tfxTexInfo *ti;
   GrChipID_t tmu;

   fxnvs_program(FXNVS_ST_NV_SPEC, FXNVM_V_NONE, 0, &p);
   ti = fxTMGetTexInfo(tab);
   fxTexValidate(ctx, tab);
   /* in TMU0, where unit 1's coordinates go (no pin: every P4 setup marks it
    * used, and one evicted in between comes back here) */
   if (ti->isInTM && ti->whichTMU != FX_TMU0)
      fxTMMoveOutTM(fxMesa, tab);
   if (!ti->isInTM) {
      fxTMMoveInTM_NoLock(fxMesa, tab, FX_TMU0);
      fxnv_p4_loads++;
   }
   u1->_Current = tab;
   u1->_ReallyEnabled = TEXTURE_2D_BIT;
   fxSetupTextureSingleTMUNapalm_NoLock(ctx, 1);
   u1->_Current = cur;
   u1->_ReallyEnabled = re;
   tmu = ti->whichTMU == FX_TMU_BOTH ? FX_TMU0 : ti->whichTMU;
   if (tmu != FX_TMU0)
      fxnv_p4_tmu1++;
   fxnv_ext_alpha(&al, &p.up_a);
   fxnv_ext_color(&co, &p.up_c);
   fx_sh_grTexCombineExtPair(fxMesa, tmu, &al, &co);
   fx_sh_grColorCombineExt(fxMesa, p.fbi_c.a, p.fbi_c.a_mode, p.fbi_c.b, p.fbi_c.b_mode,
                           p.fbi_c.c, p.fbi_c.c_invert ? FXTRUE : FXFALSE,
                           p.fbi_c.d, p.fbi_c.d_invert ? FXTRUE : FXFALSE,
                           p.fbi_c.shift, p.fbi_c.invert ? FXTRUE : FXFALSE);
   fx_sh_grAlphaCombineExt(fxMesa, p.fbi_a.a, p.fbi_a.a_mode, p.fbi_a.b, p.fbi_a.b_mode,
                           p.fbi_a.c, p.fbi_a.c_invert ? FXTRUE : FXFALSE,
                           p.fbi_a.d, p.fbi_a.d_invert ? FXTRUE : FXFALSE,
                           p.fbi_a.shift, p.fbi_a.invert ? FXTRUE : FXFALSE);
}

/* fxnvSetupTexture_NoLock, FXD3S_NV_SPEC: the flat mode's lobe on TMU0
 * (fxnv_p4_single). No lobe (memory): S1's setup, source alpha 0. [S4 review]
 * P4's render start goes in front of fxvb.c fxCheckTexSizes here - in the
 * setup, after fxtris.c fxCheckIsInHardware's leave-software block has put
 * fxCheckTexSizes back; a state change always sets the texture state up
 * again (fxdoom3.h fxd3_resetup), and no software draw is ever P4 - so every
 * P4 render start finds it, and no other draw does any new work. */
static void
fxnv_p4_setup(GLcontext *ctx)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct gl_texture_object *lobe;

   fxnv_p4_setups++;
   if (tnl->Driver.Render.Start == fxCheckTexSizes)
      tnl->Driver.Render.Start = fxnv_p4_start;
   lobe = fxnv_lobe(ctx, FXNVS_LOBE_FLAT);
   if (!lobe) {
      fxSetupTextureNvZero_NoLock(ctx);
      return;
   }
   fxnv_p4_single(ctx, lobe);
}

/* The render start of a FXD3S_NV_SPEC draw (fxnv_p4_start, before fxvb.c
 * fxCheckTexSizes and its projective check): unit 1's coordinates replaced by
 * table tab's (fxnvspec.h fxnvs_coord with k: s, t, 0, q from H, w ignored),
 * as a 4-component array of this context's (fxMesa->nvP4Vec), so the vertices
 * switch to the projective format (SETUP_PTEX: TMU0's own q). With alias0 the
 * array also stands as unit 0's for this draw: the projective check of a
 * vertex format that carries one unit looks at unit 0's array (fxvbtmp.h
 * check_tex_sizes), and a one-table P4 does not read unit 0 ([S5] the ratio
 * mode's two-TMU draw keeps unit 0's: its bump map's coordinates, TMU1's).
 * [S4 review] The emit multiplies s and t by TMU0's scale (fxvbtmp.h
 * s0scale), which fxtris.c fxRunPipeline reads from unit 1's current texture
 * - the cube, which has none - so for this draw it is the table's own, and
 * what it was before goes back once the draw is done (fxnvSpecDrawn, from
 * fxnvdraw.c fxnv_run): no state of P4's outlives the draw. A render start
 * that found no scale (0: the last texture fxtris.c read it from had never
 * been validated) is counted. A P4 whose unit 1 is not DOOM 3's normalisation
 * cube, or has fewer than 3 coordinates, reads the table's zero corner at
 * every vertex: source alpha 0, counted (design 3.5, 5.5). Returns the
 * reason it took the zero corner (FXNVS_FB_*), or -1. */
static int
fxnv_p4_coords(GLcontext *ctx, struct gl_texture_object *tab, GLfloat k, int alias0)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct vertex_buffer *VB = &TNL_CONTEXT(ctx)->vb;
   const GLvector4f *in = VB->TexCoordPtr[1];
   const struct gl_texture_object *cube = ctx->Texture.Unit[1]._Current;
   const tfxTexInfo *ti = tab ? fxTMGetTexInfo(tab) : NULL;
   const GLuint n = VB->Count;
   GLvector4f *v = &fxMesa->nvP4Zero;
   int fb = -1;

   fxnv_p4_starts++;
   if (!ti || !ti->validated)
      fb = FXNVS_FB_NOTABLE;    /* the setup drew S1's rule: untextured, source alpha 0 */
   else if (!in || in->size < 3)
      fb = FXNVS_FB_SIZE;
   else if (!cube || cube->Target != GL_TEXTURE_CUBE_MAP_ARB
            || fxcm_kind(cube) != FXCM_KIND_NORM)
      fb = FXNVS_FB_NOTNORM;
   else if (fxMesa->nvP4Cap < VB->Size) {
      if (fxMesa->nvP4Cap)
         _mesa_vector4f_free(&fxMesa->nvP4Vec);
      _mesa_vector4f_alloc(&fxMesa->nvP4Vec, 0, VB->Size, 32);
      fxMesa->nvP4Cap = fxMesa->nvP4Vec.storage ? VB->Size : 0;
      if (!fxMesa->nvP4Cap)
         fb = FXNVS_FB_NOTABLE;
   }
   if (fb < 0) {
      GLfloat (*out)[4] = fxMesa->nvP4Vec.data;
      const GLubyte *h = (const GLubyte *) in->data;
      GLuint i;
      if (!(fxMesa->s0scale > 0.0f) || !(fxMesa->t0scale > 0.0f))
         fxnv_p4_noscale++;
      if (!fxMesa->nvP4Put) {
         fxMesa->nvP4Scale[0] = fxMesa->s0scale;
         fxMesa->nvP4Scale[1] = fxMesa->t0scale;
         fxMesa->nvP4Scale[2] = fxMesa->inv_s0scale;
         fxMesa->nvP4Scale[3] = fxMesa->inv_t0scale;
         fxMesa->nvP4Put = GL_TRUE;
      }
      fxMesa->s0scale = ti->sScale;
      fxMesa->t0scale = ti->tScale;
      fxMesa->inv_s0scale = 1.0F / ti->sScale;
      fxMesa->inv_t0scale = 1.0F / ti->tScale;
      for (i = 0; i < n; i++, h += in->stride)
         fxnvs_coord((const GLfloat *) h, k, out[i]);
      v = &fxMesa->nvP4Vec;
      v->size = 4;
      v->flags |= VEC_SIZE_4;
   }
   else {
      fxnv_p4_fb[fb]++;
      fxnvs_coord_zero(fxMesa->nvP4Zc);
      v->data = (GLfloat (*)[4]) fxMesa->nvP4Zc;
      v->start = fxMesa->nvP4Zc;
      v->stride = 0;
      v->size = 4;
      v->flags = VEC_SIZE_4;
   }
   v->count = n;
   VB->TexCoordPtr[1] = v;
   if (alias0)
      VB->TexCoordPtr[0] = v;
   return fb;
}

/* the flat mode's render start: the lobe's coordinates (fxnv_p4_coords) */
static void
fxnvSpecRenderStart(GLcontext *ctx)
{
   (void) fxnv_p4_coords(ctx, FX_CONTEXT(ctx)->nvLobe[FXNVS_LOBE_FLAT],
                         fxnvs_k(FXNVS_LOBE_FLAT), 1);
}

/* ==== [S5] P4 in the ratio mode (fxnvratio.h; design 3.5, 4.4-4.6, 6.4) ====
 *
 * Per pipeline run of a P4 (fxnvdraw.c fxnvHwState calls fxnvRatioRun after
 * fxnvspec.h's state): the decision - from the whole call when fxnvdraw.c
 * recorded one (glDrawElements, glDrawRangeElements: H0 over its index list,
 * the spread pass and the cull over every vertex it references), else from
 * the texture alone - kept for the call's later runs (a call the TNL module
 * cuts into pieces). A culled run is not drawn (FXD3S_SKIP, FXD3_WHY_NV_CULL)
 * and arms the P5 partner skip; a COLOR run of the same call key is then not
 * drawn either, until a run that writes alpha (fxnvdraw.c fxnvr_run). A
 * mapping other than the last setup's sets the texture state up again
 * (fxnvr_p4_setup); the G table follows each run's H0 at its render start
 * (fxnvRatioRenderStart). */

/* the classes' tables and E(0): from the tilt law alone, the same in every
 * context, made at their first use */
static unsigned char fxnvr_cls_bytes[FXNVR_NCLASS][FXNVR_CLASS_SIZE * FXNVR_CLASS_SIZE];
static int fxnvr_cls_made[FXNVR_NCLASS];
static double fxnvr_e0c[FXNVR_NCLASS];
static int fxnvr_e0c_made;

static const double *
fxnvr_class_e0s(void)
{
   if (!fxnvr_e0c_made) {
      int c;
      for (c = 0; c < FXNVR_NCLASS; c++)
         fxnvr_e0c[c] = fxnvr_class_e0(c);
      fxnvr_e0c_made = 1;
   }
   return fxnvr_e0c;
}

/* class c's table as a hidden texture of this context (fxnv_a8); NULL when it
 * cannot be made (memory) */
static struct gl_texture_object *
fxnvr_class_obj(GLcontext *ctx, struct fxnvr_ctx *r, int c)
{
   if (!r->cls[c]) {
      if (!fxnvr_cls_made[c]) {
         float curve[FXNVR_CURVE_N];
         fxnvr_class_curve(c, curve);
         fxnvr_class_table(curve, c, fxnvr_cls_bytes[c]);
         fxnvr_cls_made[c] = 1;
      }
      r->cls[c] = fxnv_a8(ctx, FXNVR_CLASS_SIZE, fxnvr_cls_bytes[c]);
      if (r->cls[c])
         fxnvr_n[FXNVR_C_CLASS]++;
   }
   return (struct gl_texture_object *) r->cls[c];
}

/* a texture's texel facts (fxnvratio.h struct fxnvr_tex): a CI8 map's indices
 * over every level (the used set) and its base level's histogram; for any
 * other map whether every texel of every level is _flat's (fxnvr_flat_texel),
 * and their largest tilt. A level missing its storage or not CI8 marks every
 * index used (the cull's bound then covers the whole palette). */
static void
fxnvr_scan(const struct gl_texture_object *t, struct fxnvr_tex *x)
{
   const struct gl_texture_image *base;
   int l;

   memset(x->used, 0, sizeof(x->used));
   memset(x->hist, 0, sizeof(x->hist));
   x->flatbeta = 0.0f;
   x->src = FXNVR_SRC_OTHER;
   if (t->BaseLevel < 0 || t->BaseLevel >= MAX_TEXTURE_LEVELS)
      return;
   base = t->Image[0][t->BaseLevel];
   if (!base || !base->TexFormat)
      return;
   /* every level from 0, whatever the base and the filter: the used set and
    * _flat's test then hold for any level the board may sample */
   if (base->TexFormat->MesaFormat == MESA_FORMAT_CI8) {
      x->src = FXNVR_SRC_PAL;
      for (l = 0; l < MAX_TEXTURE_LEVELS; l++) {
         const struct gl_texture_image *img = t->Image[0][l];
         const tfxMipMapLevel *mml;
         const GLubyte *d;
         unsigned long i, n;
         if (!img)
            continue;
         mml = FX_MIPMAP_DATA(img);
         d = (const GLubyte *) img->Data;
         if (!mml || !d || !img->TexFormat || img->TexFormat->MesaFormat != MESA_FORMAT_CI8
             || img->IsCompressed) {
            memset(x->used, 1, sizeof(x->used));
            continue;
         }
         n = (unsigned long) mml->width * (unsigned long) mml->height;
         for (i = 0; i < n; i++)
            x->used[d[i]] = 1;
         if (img == base)
            for (i = 0; i < n; i++)
               x->hist[d[i]]++;
      }
      return;
   }
   {
      double tilt = 0.0;
      for (l = 0; l < MAX_TEXTURE_LEVELS; l++) {
         const struct gl_texture_image *img = t->Image[0][l];
         GLint i, j;
         if (!img)
            continue;
         if (!img->Data || !img->FetchTexelc)
            return;
         for (j = 0; j < img->Height; j++)
            for (i = 0; i < img->Width; i++) {
               GLchan c[4];
               double a;
               img->FetchTexelc(img, i, j, 0, c);
               if (!fxnvr_flat_texel(c[0], c[1], c[2]))
                  return;
               a = fxnvr_texel_tilt(c[0], c[1], c[2]);
               if (a > tilt)
                  tilt = a;
            }
      }
      x->src = FXNVR_SRC_FLAT;
      x->flatbeta = (float) tilt;
   }
}

/* unit 0's texture's facts, taken when its texels or its palette changed
 * (fxnvdraw.c clears valid at every image specification); NULL: no texture,
 * or no memory for its facts (the caller then takes it as unpaletted, not
 * _flat: never culled) */
static struct fxnvr_tex *
fxnvr_tex_get(GLcontext *ctx, struct gl_texture_object *t)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct fxnvr_tex *x;
   tfxTexInfo *ti;

   if (!t || !t->DriverData)
      return NULL;
   ti = fxTMGetTexInfo(t);
   x = (struct fxnvr_tex *) ti->nvrTex;
   if (!x) {
      x = (struct fxnvr_tex *) CALLOC(sizeof(struct fxnvr_tex));
      if (!x)
         return NULL;
      ti->nvrTex = x;
   }
   if (!x->valid) {
      fxnvr_scan(t, x);
      x->valid = 1;
      x->pvalid = 0;
      fxnvr_n[FXNVR_C_SCANS]++;
   }
   if (x->src == FXNVR_SRC_PAL) {
      const FxU32 *src = fxd3_src_palette(fxMesa, ti);
      if (!x->pvalid || x->psrc != (const void *) src || x->pgen != fxd3p_gen) {
         const int (*n)[4];
         int decoded;
         n = fxd3p_normals(&fxd3p_cache, (const unsigned int *) src, fxd3p_gen, &decoded);
         fxd3p_decodes += decoded;
         x->beta = fxnvr_beta_max(x->used, n);
         x->cls = fxnvr_class_pick_e0(fxnvr_class_e0s(), fxnvr_map_e0(x->hist, n));
         x->psrc = (const void *) src;
         x->pgen = fxd3p_gen;
         x->pvalid = 1;
      }
   }
   return x;
}

/* the spread pass's mask, at least span bytes; 0: no memory */
static int
fxnvr_mask_grow(struct fxnvr_ctx *r, unsigned int span)
{
   if (r->maskcap >= span)
      return 1;
   if (r->mask)
      FREE(r->mask);
   r->mask = (unsigned char *) MALLOC(span);
   r->maskcap = r->mask ? span : 0u;
   return r->mask != NULL;
}

/* unit 1's array of the recorded call as the pipeline reads it, the vertices
 * up to index hi inside its buffer: NULL when the GL state changes what it
 * reads (unit 1's texture matrix or texgen, a vertex program) */
static const unsigned char *
fxnvr_h(const GLcontext *ctx, const struct fxnvr_call *c, unsigned int hi)
{
   if (!c->h)
      return NULL;
   if ((ctx->Texture._TexMatEnabled & ENABLE_TEXMAT(1)) || ctx->Texture.Unit[1].TexGenEnabled
       || ctx->VertexProgram._Enabled)
      return NULL;
   if (c->hlimit && (unsigned long long) hi * c->hstride + 12u > (unsigned long long) c->hlimit)
      return NULL;
   return c->h;
}

/* this run's decision (r->dec): fxnvratio.h fxnvr_analyse and fxnvr_decide
 * over the recorded call where one is being drawn and unit 1's array can be
 * read, else fxnvr_decide_tex */
static void
fxnvr_decide_now(GLcontext *ctx, struct fxnvr_ctx *r)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   const struct fxnvr_call *c = &r->call;
   const struct gl_texture_object *cube = ctx->Texture.Unit[1]._Current;
   struct fxnvr_tex *x = fxnvr_tex_get(ctx, ctx->Texture.Unit[0]._Current);
   const int src = x ? x->src : FXNVR_SRC_OTHER;
   const int cls = src == FXNVR_SRC_PAL ? x->cls : FXNVR_CLASS_UNPAL;
   const int two = fxMesa->haveTwoTMUs && fxMesa->HaveCmbExt && fxMesa->HavePalExt;
   int zero = !cube || cube->Target != GL_TEXTURE_CUBE_MAP_ARB
              || fxcm_kind(cube) != FXCM_KIND_NORM;
   const unsigned char *h = NULL;
   unsigned int lo = 0, hi = 0;

   r->decided = 1;
   r->dseq = c->active ? c->seq : 0ul;
   if (c->active && c->hsize && c->hsize < 3)
      zero = 1;
   if (c->active && !zero) {
      fxnvr_range(c->idx, c->tsize, c->count, &lo, &hi);
      fxnvr_n[FXNVR_C_IDX] += c->count;
      h = fxnvr_h(ctx, c, hi);
      if (h && (hi - lo >= FXNVR_SPAN_MAX || !fxnvr_mask_grow(r, hi - lo + 1u))) {
         fxnvr_n[FXNVR_C_BIG]++;
         h = NULL;
      }
   }
   if (h) {
      const unsigned int span = hi - lo + 1u;
      const int cullable = src == FXNVR_SRC_PAL || src == FXNVR_SRC_FLAT;
      const double beta = src == FXNVR_SRC_FLAT ? (double) x->flatbeta
                        : src == FXNVR_SRC_PAL ? x->beta : 180.0;
      const unsigned int nref = fxnvr_mark(c->idx, c->tsize, c->count, lo, span, r->mask);
      struct fxnvr_an an;
      fxnvr_n[FXNVR_C_VTX] += nref;
      fxnvr_analyse(h, c->hstride, c->idx, c->tsize, c->count, r->mask, lo, span, nref,
                    cullable, beta, &an);
      if (an.bad)
         fxnvr_n[FXNVR_C_BADH]++;
      fxnvr_decide(src, two, 0, &an, cls, &r->dec);
      fxnvr_n[FXNVR_C_CALLS]++;
      if (r->dec.map == FXNVR_MAP_CULL)
         fxnvr_n[FXNVR_C_CULLCALL]++;
   }
   else {
      fxnvr_decide_tex(src, zero, cls, &r->dec);
      fxnvr_n[FXNVR_C_RUNS]++;
   }
}

/* fxnvdraw.c fxnvHwState, after fxnvspec.h's state st: 1 when the run is not
 * drawn - a culled P4, or a COLOR run (P3/P5) of the culled call's key while
 * the partner skip is armed */
int
fxnvRatioRun(GLcontext *ctx, GLuint st)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct fxnvr_ctx *r = fxMesa->nvr;

   if (!r)
      return 0;
   if (st == FXD3S_NV_SPEC) {
      const unsigned long want = r->call.active ? r->call.seq : 0ul;
      if (!r->decided || r->dseq != want || !want)
         fxnvr_decide_now(ctx, r);
      else
         fxnvr_n[FXNVR_C_REUSE]++;
      if (r->dec.map == FXNVR_MAP_CULL) {
         r->culled = 1;
         fxnvr_n[FXNVR_C_CULLRUN]++;
         fxnvr_skip_arm(&r->skip, &r->call.key);   /* a cull needs the call: it is active */
         return 1;
      }
      if (r->dec.map != r->setreq || r->dec.lobe != r->setlobe || r->dec.shift != r->setshift
          || r->dec.cls != r->setcls)
         fxMesa->new_state |= FX_NEW_TEXTURING;
      return 0;
   }
   if (st == FXD3S_NV_COLOR && r->skip.armed) {
      if (!r->call.active) {
         fxnvr_n[FXNVR_C_NOKEY]++;
         return 0;
      }
      if (fxnvr_skip_color(&r->skip, &r->call.key)) {
         r->skipped = 1;
         fxnvr_n[FXNVR_C_SKIP]++;
         return 1;
      }
   }
   return 0;
}

/* G for H0 with lobe and shift from source table src on the table, unless the
 * record says it is there (fxnvratio.h fxnvr_g_keep: the key, the source, its
 * generation and H0's bits): built from the decoded normals of the DOT3
 * palette's cache, sent at 6666 and recorded, as A's table is
 * (fxnv_amb_ensure) */
static void
fxnvr_g_ensure(fxMesaContext fxMesa, const FxU32 *src, const float h0[3], int lobe, int shift)
{
   GuTexPalette pal;
   const int (*n)[4];
   const unsigned int key = fxnvr_g_key(lobe, shift);
   int lq[3], decoded;

   memcpy(lq, h0, sizeof(lq));
   if (fxnvr_g_keep(fxMesa->d3palInHw, fxMesa->d3palKey, fxMesa->d3palSrc, fxMesa->d3palGen,
                    fxMesa->d3palNvLq, key, lq, src, fxd3p_gen)) {
      fxnvr_n[FXNVR_C_GKEPT]++;
      return;
   }
   n = fxd3p_normals(&fxd3p_cache, (const unsigned int *) src, fxd3p_gen, &decoded);
   fxd3p_decodes += decoded;
   fxnvr_g_table(n, h0, lobe, shift, (unsigned int *) pal.data);
   fxMesa->Glide.grTexDownloadTableExt(GR_TMU1, GR_TEXTABLE_PALETTE_6666_EXT, &pal);
   MEMCPY(fxMesa->d3palHw, pal.data, sizeof(fxMesa->d3palHw));
   fxMesa->d3palDot3Key = fxnvh_saved_key(fxMesa->d3palKey, fxMesa->d3palDot3Key);
   fxMesa->d3palInHw = GL_TRUE;
   fxMesa->d3palKey = key;
   fxMesa->d3palSrc = src;
   fxMesa->d3palGen = fxd3p_gen;
   fxMesa->d3palNvLq[0] = lq[0];
   fxMesa->d3palNvLq[1] = lq[1];
   fxMesa->d3palNvLq[2] = lq[2];
   fxnvr_n[FXNVR_C_GSENT]++;
   /* the table type may have changed under the sourced bump map (Glide
    * converts its format): the next grTexSource goes out */
   fxShadowInvalidateTexSource();
}

/* the ratio's setup: the lobe on TMU0 and the bump map on TMU1 through
 * 0.1.105's two-texture Napalm setup with unit 1's current texture swapped
 * for the lobe (as A's: the record hidden, so no global palette goes back -
 * G goes next, at the render start), then fxnvratio.h fxnvr_program: TMU1
 * passes the bump map's palette alpha (G / s), TMU0 multiplies the lobe's
 * alpha by it with the x2 or x4 shift. 0 when it cannot be drawn: no lobe
 * (memory), the bump map not stored P_8 (no table to carry G: found before the
 * setup), or the two not placed lobe-on-TMU0, bump-on-TMU1 (after it) */
static int
fxnvr_setup_ratio(GLcontext *ctx, const struct fxnvr_dec *d, struct gl_texture_object **tab)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct gl_texture_unit *u1 = &ctx->Texture.Unit[1];
   struct gl_texture_object *cur = u1->_Current, *lobe;
   struct gl_texture_object *bump = ctx->Texture.Unit[0]._Current;
   const GLbitfield re = u1->_ReallyEnabled;
   const GLboolean inhw = fxMesa->d3palInHw;
   struct fxnvh_prog p;
   struct tdfx_combine_alpha_ext al;
   struct tdfx_combine_color_ext co;
   tfxTexInfo *lt, *bt;

   lobe = fxnv_lobe(ctx, d->lobe);
   if (!lobe || !bump || !bump->DriverData)
      return 0;
   bt = fxTMGetTexInfo(bump);
   fxTexValidate(ctx, bump);
   if (bt->info.format != GR_TEXFMT_P_8) {
      fxnvr_n[FXNVR_C_NOTP8]++;
      return 0;
   }
   u1->_Current = lobe;
   u1->_ReallyEnabled = TEXTURE_2D_BIT;
   fxMesa->d3palInHw = GL_FALSE;
   fxSetupTextureDoubleTMUNapalm_NoLock(ctx);
   u1->_Current = cur;
   u1->_ReallyEnabled = re;
   /* a bump map with its own palette: the setup sent it over the table */
   fxMesa->d3palInHw = fxMesa->haveGlobalPaletteTexture ? inhw : GL_FALSE;
   lt = fxTMGetTexInfo(lobe);
   if (!lt->isInTM || !bt->isInTM
       || (lt->whichTMU != FX_TMU0 && lt->whichTMU != FX_TMU_BOTH)
       || (bt->whichTMU != FX_TMU1 && bt->whichTMU != FX_TMU_BOTH)) {
      fxnvr_n[FXNVR_C_PLACE]++;
      return 0;
   }
   fxnvr_program(d->shift, &p);
   fxnv_ext_alpha(&al, &p.up_a);
   fxnv_ext_color(&co, &p.up_c);
   fx_sh_grTexCombineExtPair(fxMesa, GR_TMU1, &al, &co);
   fxnv_ext_alpha(&al, &p.dn_a);
   fxnv_ext_color(&co, &p.dn_c);
   fx_sh_grTexCombineExtPair(fxMesa, GR_TMU0, &al, &co);
   fx_sh_grColorCombineExt(fxMesa, p.fbi_c.a, p.fbi_c.a_mode, p.fbi_c.b, p.fbi_c.b_mode,
                           p.fbi_c.c, p.fbi_c.c_invert ? FXTRUE : FXFALSE,
                           p.fbi_c.d, p.fbi_c.d_invert ? FXTRUE : FXFALSE,
                           p.fbi_c.shift, p.fbi_c.invert ? FXTRUE : FXFALSE);
   fx_sh_grAlphaCombineExt(fxMesa, p.fbi_a.a, p.fbi_a.a_mode, p.fbi_a.b, p.fbi_a.b_mode,
                           p.fbi_a.c, p.fbi_a.c_invert ? FXTRUE : FXFALSE,
                           p.fbi_a.d, p.fbi_a.d_invert ? FXTRUE : FXFALSE,
                           p.fbi_a.shift, p.fbi_a.invert ? FXTRUE : FXFALSE);
   *tab = lobe;
   return 1;
}

/* fxnvSetupTexture_NoLock, FXD3S_NV_SPEC, in the ratio mode: the mapping of
 * the run's decision (r->dec) - the ratio (fxnvr_setup_ratio; where it
 * cannot be drawn the effective lobe of the map's class instead, why
 * FXNVR_EFF_ONE), the effective lobe (a class table on TMU0,
 * fxnv_p4_single), or S4's one-table setup with the true lobe for _flat and
 * for the zero corner (its render start then reads the corner). No table
 * (memory): S1's setup, source alpha 0. Then the vertex state, every time:
 * the ratio's vertices carry both units (fxnvdraw.c fxnvEmitUnits), and the
 * single-texture setup clears the STW hint (Glide's Q0/ST1/Q1 layout) - a
 * re-setup with no GL state change (a new call's decision) would leave a
 * projective format behind with the hint cleared, which fxvb.c
 * fxCheckTexSizes never sends again; choosing the state puts the format back
 * to its base, and the render start's projective check sets both. */
static void
fxnvr_p4_setup(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct fxnvr_ctx *r = fxMesa->nvr;
   struct gl_texture_object *tab = NULL;
   struct fxnvr_dec d;
   int map;

   fxnv_p4_setups++;
   if (!r->inrun)
      fxnvr_n[FXNVR_C_OUTRUN]++;
   if (tnl->Driver.Render.Start == fxCheckTexSizes)
      tnl->Driver.Render.Start = fxnv_p4_start;
   if (!r->decided)
      fxnvr_decide_now(ctx, r);
   d = r->dec;
   r->setreq = d.map;
   r->setlobe = d.lobe;
   r->setshift = d.shift;
   r->setcls = d.cls;
   r->setwhy = d.why;
   map = d.map;
   if (map == FXNVR_MAP_RATIO) {
      if (fxnvr_setup_ratio(ctx, &d, &tab)) {
         r->setmap = FXNVR_MAP_RATIO;
         r->settab = tab;
         r->setk = fxnvs_k(d.lobe);
         fxChooseVertexState(ctx);
         return;
      }
      map = FXNVR_MAP_EFF;
      r->setwhy = FXNVR_EFF_ONE;
   }
   if (map == FXNVR_MAP_EFF) {
      tab = fxnvr_class_obj(ctx, r, d.cls);
      r->setk = fxnvr_k_cls(d.cls);
   }
   else {
      map = map == FXNVR_MAP_FLAT ? FXNVR_MAP_FLAT : FXNVR_MAP_ZERO;
      tab = fxnv_lobe(ctx, FXNVS_LOBE_FLAT);
      r->setk = fxnvs_k(FXNVS_LOBE_FLAT);
   }
   if (tab) {
      fxnv_p4_single(ctx, tab);
      r->setmap = map;
      r->settab = tab;
   }
   else {
      fxSetupTextureNvZero_NoLock(ctx);
      r->setmap = FXNVR_MAP_NONE;
      r->settab = NULL;
   }
   fxChooseVertexState(ctx);
}

/* The render start of a P4 in the ratio mode (fxnv_p4_start): the mapping the
 * last setup set up. The ratio: the lobe's coordinates to TMU0 (unit 1's
 * array, fxnv_p4_coords with the lobe's k), unit 0's kept for TMU1 with the
 * bump map's scale (fxtris.c fxRunPipeline set TMU1's from unit 0's texture
 * only after a texture change - put back by fxnvRatioDrawn), and the G table
 * for this run's H0. The others: S4's render start with their table. */
static void
fxnvRatioRenderStart(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct fxnvr_ctx *r = fxMesa->nvr;
   struct gl_texture_object *tab = (struct gl_texture_object *) r->settab;

   switch (r->setmap) {
   case FXNVR_MAP_RATIO: {
      struct gl_texture_object *bump = ctx->Texture.Unit[0]._Current;
      tfxTexInfo *bt = bump ? fxTMGetTexInfo(bump) : NULL;
      (void) fxnv_p4_coords(ctx, tab, r->setk, 0);
      if (bt) {
         if (!r->put1) {
            r->s1[0] = fxMesa->s1scale;
            r->s1[1] = fxMesa->t1scale;
            r->s1[2] = fxMesa->inv_s1scale;
            r->s1[3] = fxMesa->inv_t1scale;
            r->put1 = 1;
         }
         fxMesa->s1scale = bt->sScale;
         fxMesa->t1scale = bt->tScale;
         fxMesa->inv_s1scale = 1.0F / bt->sScale;
         fxMesa->inv_t1scale = 1.0F / bt->tScale;
         fxnvr_g_ensure(fxMesa, fxd3_src_palette(fxMesa, bt), r->dec.h0, r->setlobe,
                        r->setshift);
      }
      if (r->setshift == 4)
         fxnvr_n[FXNVR_C_RATIO4]++;
      else
         fxnvr_n[FXNVR_C_RATIO2 + r->setlobe]++;
      return;
   }
   case FXNVR_MAP_EFF:
      (void) fxnv_p4_coords(ctx, tab, r->setk, 1);
      fxnvr_n[FXNVR_C_EFF + r->setcls]++;
      /* a run sets nothing up again for another reason with the same class:
       * the reason is this run's, the ratio's own where that was asked */
      fxnvr_n[FXNVR_C_EFFWHY + (r->setreq == FXNVR_MAP_RATIO ? FXNVR_EFF_ONE : r->dec.why)]++;
      return;
   case FXNVR_MAP_FLAT:
   case FXNVR_MAP_ZERO:
      (void) fxnv_p4_coords(ctx, tab, r->setk, 1);
      fxnvr_n[r->setmap == FXNVR_MAP_FLAT ? FXNVR_C_FLAT : FXNVR_C_ZERO]++;
      return;
   default:
      (void) fxnv_p4_coords(ctx, NULL, 0.0f, 1);
      fxnvr_n[FXNVR_C_NOTAB]++;
      return;
   }
}

/* tnl->Driver.Render.Start while a P4 setup has put it there (fxnv_p4_setup,
 * fxnvr_p4_setup): a P4 draw's coordinates, then 0.1.105's render start; the
 * first render start of any other state puts fxCheckTexSizes back and runs it */
static void
fxnv_p4_start(GLcontext *ctx)
{
   if (FX_CONTEXT(ctx)->d3state == FXD3S_NV_SPEC) {
      if (FX_CONTEXT(ctx)->nvr)
         fxnvRatioRenderStart(ctx);
      else
         fxnvSpecRenderStart(ctx);
   }
   else
      TNL_CONTEXT(ctx)->Driver.Render.Start = fxCheckTexSizes;
   fxCheckTexSizes(ctx);
}

/* fxnvdraw.c fxnv_run, after the pipeline (fxMesa->nvP4Put: a P4 render start
 * set TMU0's scale to the lobe's): TMU0's scale as it was before that draw */
void
fxnvSpecDrawn(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   fxMesa->s0scale = fxMesa->nvP4Scale[0];
   fxMesa->t0scale = fxMesa->nvP4Scale[1];
   fxMesa->inv_s0scale = fxMesa->nvP4Scale[2];
   fxMesa->inv_t0scale = fxMesa->nvP4Scale[3];
   fxMesa->nvP4Put = GL_FALSE;
}

/* [S5] fxnvdraw.c's ratio-mode pipeline run, after it: TMU1's scale as it
 * was before a ratio draw set it to the bump map's */
void
fxnvRatioDrawn(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct fxnvr_ctx *r = fxMesa->nvr;
   if (!r || !r->put1)
      return;
   fxMesa->s1scale = r->s1[0];
   fxMesa->t1scale = r->s1[1];
   fxMesa->inv_s1scale = r->s1[2];
   fxMesa->inv_t1scale = r->s1[3];
   r->put1 = 0;
}

/* fxnvdraw.c fxnvDestroy (context teardown, before Mesa frees the shared
 * state: the list is whole): the lobes and this context's coordinates' array */
void
fxnvSpecFree(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   int i;
   for (i = 0; i < FXNVS_NLOBES; i++) {
      struct gl_texture_object *o = fxMesa->nvLobe[i];
      if (!o)
         continue;
      fxMesa->nvLobe[i] = NULL;
      fxnv_a8_free(ctx, o);
   }
   if (fxMesa->nvP4Cap) {
      _mesa_vector4f_free(&fxMesa->nvP4Vec);
      fxMesa->nvP4Cap = 0;
   }
}

/* [S5] fxnvdraw.c fxnvDestroy, after fxnvSpecFree: the ratio mode's class
 * tables, the mask and the context's state */
void
fxnvRatioFree(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct fxnvr_ctx *r = fxMesa->nvr;
   int c;
   if (!r)
      return;
   for (c = 0; c < FXNVR_NCLASS; c++)
      if (r->cls[c])
         fxnv_a8_free(ctx, (struct gl_texture_object *) r->cls[c]);
   if (r->mask)
      FREE(r->mask);
   FREE(r);
   fxMesa->nvr = NULL;
}

static void
fxnvSetupTexture_NoLock(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   const int st = (int) fxMesa->d3state;
   const struct fxnvm_ctx *m = fxMesa->nvm;
   struct fxnvh_prog p;
   struct tdfx_combine_alpha_ext al;
   struct tdfx_combine_color_ext co;

   if (st == FXD3S_NV_SPEC) {     /* [S4] P4 in the flat mode: the lobe; [S5] the ratio mode's */
      if (fxMesa->nvr)
         fxnvr_p4_setup(ctx);
      else
         fxnv_p4_setup(ctx);
      return;
   }
   if (!fxnvh_program(st, m ? m->variant : FXNVM_V_NONE, 0, &p))
      return;   /* not reached: fx_check_IsInHardware sets only states with one */
   fxnv_setups[st - FXD3S_NV_FALLOFF]++;
   if (!p.two) {
      /* P1: unit 0's texture; A unpaletted: unit 1's (the bump map is not
       * sampled - its term is the TMU's constant) */
      const GLuint u = st == FXD3S_NV_AMBV ? 1 : 0;
      GrChipID_t tmu;
      fxSetupTextureSingleTMUNapalm_NoLock(ctx, u);
      tmu = fxnv_single_tmu(ctx, u);
      fxnv_ext_alpha(&al, &p.up_a);
      fxnv_ext_color(&co, &p.up_c);
      fx_sh_grTexCombineExtPair(fxMesa, tmu, &al, &co);
      if (p.konst == FXNVH_K_AMBV) {
         int lq[3];
         lq[0] = fxnvh_lq(ctx->NVCombine.c0[0]);
         lq[1] = fxnvh_lq(ctx->NVCombine.c0[1]);
         lq[2] = fxnvh_lq(ctx->NVCombine.c0[2]);
         fx_sh_grConstantColorValueExt(fxMesa, tmu, (GrColor_t) (fxnvh_ambv_c(lq) << 24));
      }
   }
   else {
      /* A paletted, P3/P5: unit 0's texture on TMU1 (upstream), unit 1's on
       * TMU0, as the two-texture Napalm setup puts them (fxSetupDoubleTMU_NoLock
       * moves them into that order). A alone (fxnvh_owns_unit0): the record says
       * "no DOT3 table" for the setup, so no global palette goes back - its own
       * table goes next. P3/P5 keep 0.1.105's restore for a paletted texture */
      const GLboolean inhw = fxMesa->d3palInHw;
      if (fxnvh_owns_unit0(st))
         fxMesa->d3palInHw = GL_FALSE;
      fxSetupTextureDoubleTMUNapalm_NoLock(ctx);
      if (fxnvh_owns_unit0(st)) {
         struct gl_texture_object *bump = ctx->Texture.Unit[0]._Current;
         tfxTexInfo *ti = fxTMGetTexInfo(bump);
         /* a bump map with its own palette: the setup sent it over the table */
         fxMesa->d3palInHw = fxMesa->haveGlobalPaletteTexture ? inhw : GL_FALSE;
         if (ti->info.format == GR_TEXFMT_P_8)
            fxnv_amb_ensure(fxMesa, GR_TMU1, fxd3_src_palette(fxMesa, ti), ctx->NVCombine.c0);
      }
      fxnv_ext_alpha(&al, &p.up_a);
      fxnv_ext_color(&co, &p.up_c);
      fx_sh_grTexCombineExtPair(fxMesa, GR_TMU1, &al, &co);
      fxnv_ext_alpha(&al, &p.dn_a);
      fxnv_ext_color(&co, &p.dn_c);
      fx_sh_grTexCombineExtPair(fxMesa, GR_TMU0, &al, &co);
      if (p.konst == FXNVH_K_C1)
         fx_sh_grConstantColorValueExt(fxMesa, GR_TMU1, (GrColor_t) fxnvh_pack(ctx->NVCombine.c1));
   }
   fx_sh_grColorCombineExt(fxMesa, p.fbi_c.a, p.fbi_c.a_mode, p.fbi_c.b, p.fbi_c.b_mode,
                           p.fbi_c.c, p.fbi_c.c_invert ? FXTRUE : FXFALSE,
                           p.fbi_c.d, p.fbi_c.d_invert ? FXTRUE : FXFALSE,
                           p.fbi_c.shift, p.fbi_c.invert ? FXTRUE : FXFALSE);
   fx_sh_grAlphaCombineExt(fxMesa, p.fbi_a.a, p.fbi_a.a_mode, p.fbi_a.b, p.fbi_a.b_mode,
                           p.fbi_a.c, p.fbi_a.c_invert ? FXTRUE : FXFALSE,
                           p.fbi_a.d, p.fbi_a.d_invert ? FXTRUE : FXFALSE,
                           p.fbi_a.shift, p.fbi_a.invert ? FXTRUE : FXFALSE);
}

#endif /* FXNVSETUP_H */
