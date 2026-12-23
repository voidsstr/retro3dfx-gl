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
 */
#ifndef FXNVSETUP_H
#define FXNVSETUP_H

#include "fxnvhw.h"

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
#undef FXNV_CHK

/* ---- the counters (fxnvdraw.c's totals line) ------------------------------- */

unsigned long fxnv_amb_sent, fxnv_amb_kept, fxnv_p2_defer, fxnv_p2_nolight, fxnv_p2tint,
              fxnv_p2_white_n;
unsigned long fxnv_setups[5];

/* fxsetup.h: the Napalm texture setups the NV kinds are sourced by */
static void fxSetupTextureSingleTMUNapalm_NoLock(GLcontext * ctx, GLuint textureset);
static void fxSetupTextureDoubleTMUNapalm_NoLock(GLcontext * ctx);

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

static void
fxnvSetupTexture_NoLock(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   const int st = (int) fxMesa->d3state;
   const struct fxnvm_ctx *m = fxMesa->nvm;
   struct fxnvh_prog p;
   struct tdfx_combine_alpha_ext al;
   struct tdfx_combine_color_ext co;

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
