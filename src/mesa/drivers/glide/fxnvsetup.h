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

/* lobe's table as a hidden 2D texture of this context, made at its first use:
 * GL_ALPHA8 (Glide's ALPHA_8), one level, bilinear, clamped (the zero ring
 * then answers every position outside the table, and W clamping every Hz <= 0);
 * on the shared list (the eviction walk, as fxcube.c's faces), not in the
 * name table. NULL when it cannot be made (memory). */
static struct gl_texture_object *
fxnv_lobe(GLcontext *ctx, int lobe)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct gl_texture_object *o = fxMesa->nvLobe[lobe];
   struct gl_texture_image *img = NULL;
   const GLint n = fxnvs_lobe_size(lobe);
   const int eager = fxst_eager;
   GLubyte *tab;
   GLfloat v;

   if (o)
      return o;
   tab = (GLubyte *) MALLOC(n * n);
   o = tab ? _mesa_new_texture_object(ctx, 0, GL_TEXTURE_2D) : NULL;
   if (o)
      img = ctx->Driver.NewTextureImage(ctx);
   if (!img) {
      if (o)
         _mesa_delete_texture_object(ctx, o);
      if (tab)
         FREE(tab);
      return NULL;
   }
   fxnvs_table(lobe, tab);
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
   FREE(tab);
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
   fxMesa->nvLobe[lobe] = o;
   fxnv_p4_built++;
   return o;
}

static void fxnv_p4_start(GLcontext *ctx);

/* fxnvSetupTexture_NoLock, FXD3S_NV_SPEC: the flat mode's lobe on TMU0 - the
 * TMU unit 1's coordinates feed (fxvb.c: the vertex carries unit 1 alone, in
 * its first TMU slot) - through 0.1.105's single-texture Napalm setup with
 * unit 1's current texture swapped for it, then P4's program (fxnvspec.h
 * fxnvs_program: the TMU passes the lobe's alpha, the frame buffer takes the
 * texture alpha). The game's own blend, DST_ALPHA, SRC_ALPHA, does the
 * doubling. No lobe (memory): S1's setup, source alpha 0. [S4 review] P4's
 * render start goes in front of fxvb.c fxCheckTexSizes here - in the setup,
 * after fxtris.c fxCheckIsInHardware's leave-software block has put
 * fxCheckTexSizes back; a state change always sets the texture state up
 * again (fxdoom3.h fxd3_resetup), and no software draw is ever P4 - so every
 * P4 render start finds it, and no other draw does any new work. */
static void
fxnv_p4_setup(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct gl_texture_unit *u1 = &ctx->Texture.Unit[1];
   struct gl_texture_object *cur = u1->_Current, *lobe;
   const GLbitfield re = u1->_ReallyEnabled;
   struct fxnvh_prog p;
   struct tdfx_combine_alpha_ext al;
   struct tdfx_combine_color_ext co;
   tfxTexInfo *ti;
   GrChipID_t tmu;

   fxnv_p4_setups++;
   if (tnl->Driver.Render.Start == fxCheckTexSizes)
      tnl->Driver.Render.Start = fxnv_p4_start;
   lobe = fxnv_lobe(ctx, FXNVS_LOBE_FLAT);
   if (!lobe) {
      fxSetupTextureNvZero_NoLock(ctx);
      return;
   }
   fxnvs_program(FXNVS_ST_NV_SPEC, FXNVM_V_NONE, 0, &p);
   ti = fxTMGetTexInfo(lobe);
   fxTexValidate(ctx, lobe);
   /* in TMU0, where unit 1's coordinates go (no pin: every P4 setup marks it
    * used, and one evicted in between comes back here) */
   if (ti->isInTM && ti->whichTMU != FX_TMU0)
      fxTMMoveOutTM(fxMesa, lobe);
   if (!ti->isInTM) {
      fxTMMoveInTM_NoLock(fxMesa, lobe, FX_TMU0);
      fxnv_p4_loads++;
   }
   u1->_Current = lobe;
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

/* The render start of a FXD3S_NV_SPEC draw (fxnv_p4_start, before fxvb.c
 * fxCheckTexSizes and its projective check): unit 1's coordinates replaced by
 * the lobe's (fxnvspec.h fxnvs_coord: s, t, 0, q from H, w ignored), as a
 * 4-component array of this context's (fxMesa->nvP4Vec), so the vertices
 * switch to the projective format (SETUP_PTEX: TMU0's own q). The array also
 * stands as unit 0's for this draw: the projective check of a vertex format
 * that carries one unit looks at unit 0's array (fxvbtmp.h check_tex_sizes),
 * and P4 flat does not read unit 0. [S4 review] The emit multiplies s and t by
 * TMU0's scale (fxvbtmp.h s0scale), which fxtris.c fxRunPipeline reads from
 * unit 1's current texture - the cube, which has none - so for this draw it
 * is the lobe's own, and what it was before goes back once the draw is done
 * (fxnvSpecDrawn, from fxnvdraw.c fxnv_run): no state of P4's outlives the
 * draw. A render start that found no scale (0: the last texture fxtris.c read
 * it from had never been validated) is counted. A P4 whose unit 1 is not DOOM
 * 3's normalisation cube, or has fewer than 3 coordinates, reads the table's
 * zero corner at every vertex: source alpha 0, counted (design 3.5, 5.5). */
static void
fxnvSpecRenderStart(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct vertex_buffer *VB = &TNL_CONTEXT(ctx)->vb;
   const GLvector4f *in = VB->TexCoordPtr[1];
   const struct gl_texture_object *cube = ctx->Texture.Unit[1]._Current;
   struct gl_texture_object *lobe = fxMesa->nvLobe[FXNVS_LOBE_FLAT];
   const tfxTexInfo *ti = lobe ? fxTMGetTexInfo(lobe) : NULL;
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
      const GLfloat k = fxnvs_k(FXNVS_LOBE_FLAT);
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
   VB->TexCoordPtr[0] = v;
}

/* tnl->Driver.Render.Start while a P4 setup has put it there (fxnv_p4_setup):
 * a P4 draw's coordinates, then 0.1.105's render start; the first render start
 * of any other state puts fxCheckTexSizes back and runs it */
static void
fxnv_p4_start(GLcontext *ctx)
{
   if (FX_CONTEXT(ctx)->d3state == FXD3S_NV_SPEC)
      fxnvSpecRenderStart(ctx);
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
      _mesa_remove_texture_object(ctx, o);
      if (o->DriverData)
         fxDDTexDel(ctx, o);      /* texture memory, driver data, images, object */
      else
         _mesa_delete_texture_object(ctx, o);
   }
   if (fxMesa->nvP4Cap) {
      _mesa_vector4f_free(&fxMesa->nvP4Vec);
      fxMesa->nvP4Cap = 0;
   }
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

   if (st == FXD3S_NV_SPEC) {     /* [S4] P4 in the flat mode: the lobe (below) */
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
