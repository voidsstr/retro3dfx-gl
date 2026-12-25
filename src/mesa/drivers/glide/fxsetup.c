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
 *    David Bucciarelli
 *    Brian Paul
 *    Daryll Strauss
 *    Keith Whitwell
 *    Daniel Borca
 *    Hiroshi Morii
 */

/* fxsetup.c - 3Dfx VooDoo rendering mode setup functions */


#ifdef HAVE_CONFIG_H
#include "conf.h"
#endif


#if defined(FX)

#include "fxdrv.h"
#include "fxtrilin.h"   /* [retro3dfx 0.1.101 candidate] RETROGL_TRILINEAR */
#include "fxstrip.h"    /* [retro3dfx 0.1.102 candidate] RETROGL_STRIPS */
#include "fxd3psse.h"   /* [retro3dfx 0.1.105 candidate] RETROGL_D3PALSSE */
#include "fxlodbias.h"  /* [retro3dfx 0.1.106 I4] the LOD bias rule */
#include "fxc36.h"      /* [retro3dfx 0.1.110-c36 candidate] RETROGL_C36 */

/* [retro3dfx] Glide state shadow cache.
 *
 * Every glBindTexture funnels through the fxSetupTexture* paths below, which
 * unconditionally re-issue the full set of grTex + grCombine state calls (8-10
 * Glide DLL calls) even when nothing changed since the last bind - Q3 alone
 * rebinds per surface. Shadow the last value of each state register and skip
 * the DLL call when identical. fxsetup.c is the only translation unit that
 * issues these calls on the Win32 hardware path (fxg.c is a trace shim,
 * glide3x_dxe.c is DJGPP-only), so a TU-local cache cannot desync.
 * fxSetupShadowReset() must be called whenever a fresh Glide context is
 * opened/selected (grSstWinOpen resets the real registers). */
static struct {
   struct { FxU32 s, t; } sh_clamp[2];
   struct { FxU32 mn, mx; } sh_filter[2];
   struct { FxU32 mode, blend; } sh_mip[2];
   struct { FxU32 addr, mask, sm, lg, ar, fmt; } sh_src[2];
   struct { FxU32 f, fac, l, o, inv; } sh_acomb, sh_ccomb;
   /* [retro3dfx 0.1.48] grTexCombine was NOT shadowed. On a 2-TMU part it
    * is issued TWICE per texture bind and each call runs Glide's full
    * _grRebuildDataList. Measured on .171 (Voodoo 2): enabling
    * multitexture cut per-pixel fill by 65% but added ~22ms of fixed
    * per-frame CPU, which is where it went. */
   struct { FxU32 rf, rfac, af, afac, rinv, ainv; } sh_tcomb[2];
   /* [retro3dfx 0.1.106 I4] the LOD bias each TMU was given last, as float
    * bits (fxlodbias.h fxlb_changed; fxSetupLodBias) - 32 bits, the width of
    * a float, which FxU32 (unsigned long) is not on every host */
   unsigned int sh_lodbias[2];
   /* [retro3dfx 0.1.106] sh_lbidle[t]: the context whose LOD bias setups of
    * TMU t would write nothing and change nothing, until one of these drops
    * it: a write of any TMU's bias, fxSetupLodBiasChanged (the application
    * set a bias) or the memset above (which leaves no context here). See
    * fxSetupLodBias. */
   void *sh_lbidle[2];
} fxShadow;

/* [retro3dfx] FX_PROFILE=1 per-frame instrumentation.
 * Enabling multitexture on the Voodoo 2 cut per-pixel fill 65% but added ~22ms
 * of FIXED per-frame CPU. Four guesses (texture thrashing, the
 * ClientActiveTexture array flush, per-vertex texcoord submission, redundant
 * grTexCombine) were each measured and refuted, so: count and time it instead. */
unsigned long fxp_setup_calls, fxp_dbl_calls, fxp_single_calls;
unsigned long fxp_texcomb_issued, fxp_texcomb_skipped;
unsigned long fxp_texsource_issued;
unsigned long long fxp_setup_cycles;
int fxp_enabled = -1;
unsigned long fxp_pipeline_runs, fxp_verts;
unsigned long long fxp_swap_cycles;
unsigned long fxp_fixup, fxp_choose, fxp_begins, fxp_vsize;
unsigned long long fxp_imm_cycles;
unsigned long long fxp_pipeline_cycles;

static __inline unsigned long long fxp_rdtsc(void)
{
   unsigned long lo, hi;
   __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
   return ((unsigned long long)hi << 32) | lo;
}


/* [retro3dfx 0.1.88] RETROGL_EXT_SHADOW / RETROGL_EAGER_TEX (fxstatetex.h
 * holds the decisions and the reasoning) and, since 0.1.89,
 * RETROGL_TEXCOMPRESS (fxtexcomp.h). All three are read ONCE, at the first
 * board open (fxSetupShadowReset runs right after grSstWinOpen, before any
 * texture setup or glTexImage can reach this driver); -1 = not read yet, 0 =
 * off, 1 = on. Every shadow/eager call site tests `> 0`, so until they are
 * read - and when they are off - each site falls straight through to the
 * Glide call it always made, with the same arguments, in the same order.
 *   RETROGL_EXT_SHADOW   ON by default since 0.1.89: off only for the off
 *                        words "0"/"off"/"false"/"no" (fxst_shadow_switch;
 *                        fxst_known = 0 when the value was none of its words,
 *                        named in the log);
 *   RETROGL_EAGER_TEX    opt-in, as in 0.1.88: on only for exactly "1";
 *   RETROGL_TEXCOMPRESS  unset/"1"/"game" = the default (a compressed RGB/RGBA
 *                        internal format is stored as FXT1: the specific ones
 *                        as 0.1.86 did, the generic GL_COMPRESSED_RGB[A] of a
 *                        2D texture since the 0.1.89 review), "0"/"off" =
 *                        stored uncompressed (fxtc_mode; -1, not read yet,
 *                        means the default to fxtc_teximage). fxtc_stored /
 *                        fxtc_kept / fxtc_nofxt1 count the three outcomes of a
 *                        compressed request: stored as FXT1, kept uncompressed
 *                        by "off", and one neither mode compresses (a generic
 *                        alpha/luminance/intensity format, or a 1D texture).
 *                        "force" (0.1.92, FXTC_FORCE): game mode, and a plain
 *                        RGB/RGBA level of a 2D texture is stored as FXT1 too
 *                        until the game updates the texture in place
 *                        (fxtexcomp.h); fxtc_forced / fxtc_fkept[why] /
 *                        fxtc_unforced / fxtc_unforced_tex / fxtc_unforce_fail
 *                        / fxtc_reforced count what it did (fxddtex.c).
 * fxst is global because FX_grHints_NoLock (fxglidew.c) shares it. */
fxst_shadow fxst;
int fxst_on = -1;
int fxst_known = 1;          /* 0: RETROGL_EXT_SHADOW held none of its words */
int fxst_eager = -1;
unsigned long fxst_eager_reason[FXST_EAGER_NREASON]; /* [0] = loaded, [-r] = skipped for r */
unsigned long fxst_eager_bytes;
int fxtc_mode_cur = -1;
unsigned long fxtc_nofxt1;   /* compressed requests neither mode compresses, stored as asked */
int fxtc_known = 1;          /* 0: RETROGL_TEXCOMPRESS held none of its words */
unsigned long fxtc_stored;   /* glTexImage levels stored compressed (FXT1) */
unsigned long fxtc_kept;     /* ... a compressed request stored uncompressed ("off") */
unsigned long fxtc_forced;   /* [0.1.92] "force": plain RGB/RGBA levels stored as FXT1 */
unsigned long fxtc_fkept[FXTC_WHY_N]; /* ... left uncompressed, by FXTC_WHY_* */
unsigned long fxtc_unforced; /* ... forced levels re-stored uncompressed */
unsigned long fxtc_unforced_tex;  /* ... the textures those belonged to */
unsigned long fxtc_unforce_fail;  /* ... forced levels that could not go back (no memory) */
unsigned long fxtc_reforced; /* [0.1.92 review] ... forced levels the first 0.1.92 build kept (a reload) */

/* [retro3dfx 0.1.90] RETROGL_COLOR16 (fxcolor16.h holds the decision and the
 * reasoning). Read ONCE like the switches above, but at its first use rather
 * than in fxSetupShadowReset: the pixel format is chosen (wglChoosePixelFormat)
 * before wglCreateContext opens the board, so the first board open would be
 * too late. -1 = not read yet, FXC16_OFF, FXC16_ON. */
int fxc16_on_cur = -1;
int fxc16_known = 1;         /* 0: RETROGL_COLOR16 held a value it does not know */
unsigned long fxc16_asked;   /* 24/32-bit requests judged with the switch on (Voodoo4/5) */
unsigned long fxc16_to16;    /* ... matched 16-bit: the display was 16 bpp or less */
int fxc16_last_bpp;          /* the display depth read for the last of them (0: unknown) */

int
fxColor16Switch(void)
{
   if (fxc16_on_cur < 0)
      fxc16_on_cur = fxc16_switch(getenv("RETROGL_COLOR16"), &fxc16_known);
   return fxc16_on_cur;
}

static int
fxst_env_is_1(const char *name)
{
   const char *e = getenv(name);
   return (e != NULL && e[0] == '1' && e[1] == '\0');
}

void fxSetupShadowReset(void)
{
   /* 0xff fill = impossible register values, so first use always issues */
   memset(&fxShadow, 0xff, sizeof(fxShadow));
   if (fxst_on < 0) {
      fxst_on = fxst_shadow_switch(getenv("RETROGL_EXT_SHADOW"), &fxst_known);
      fxst_eager = fxst_env_is_1("RETROGL_EAGER_TEX");
      fxtc_mode_cur = fxtc_mode(getenv("RETROGL_TEXCOMPRESS"), &fxtc_known);
      fxDoom3ReadSwitches();   /* [retro3dfx 0.1.93] fxdoom3.h */
   }
   /* a board open / grGlideSetState replaced Glide's state behind us */
   fxst_reset(&fxst);
}

static void fx_sh_grTexClampMode(GrChipID_t tmu, GrTextureClampMode_t s,
                                 GrTextureClampMode_t t)
{
   if (tmu < 2 && fxShadow.sh_clamp[tmu].s == (FxU32)s
               && fxShadow.sh_clamp[tmu].t == (FxU32)t)
      return;
   if (tmu < 2) { fxShadow.sh_clamp[tmu].s = s; fxShadow.sh_clamp[tmu].t = t; }
   grTexClampMode(tmu, s, t);
}

static void fx_sh_grTexFilterMode(GrChipID_t tmu, GrTextureFilterMode_t mn,
                                  GrTextureFilterMode_t mx)
{
   if (tmu < 2 && fxShadow.sh_filter[tmu].mn == (FxU32)mn
               && fxShadow.sh_filter[tmu].mx == (FxU32)mx)
      return;
   if (tmu < 2) { fxShadow.sh_filter[tmu].mn = mn; fxShadow.sh_filter[tmu].mx = mx; }
   grTexFilterMode(tmu, mn, mx);
}

static void fx_sh_grTexMipMapMode(GrChipID_t tmu, GrMipMapMode_t mode,
                                  FxBool blend)
{
   if (tmu < 2 && fxShadow.sh_mip[tmu].mode == (FxU32)mode
               && fxShadow.sh_mip[tmu].blend == (FxU32)blend)
      return;
   if (tmu < 2) { fxShadow.sh_mip[tmu].mode = mode; fxShadow.sh_mip[tmu].blend = blend; }
   grTexMipMapMode(tmu, mode, blend);
}

static void fx_sh_grTexCombine(GrChipID_t tmu,
                               GrCombineFunction_t rf, GrCombineFactor_t rfac,
                               GrCombineFunction_t af, GrCombineFactor_t afac,
                               FxBool rinv, FxBool ainv)
{
   if (tmu < 2 && fxShadow.sh_tcomb[tmu].rf   == (FxU32)rf
               && fxShadow.sh_tcomb[tmu].rfac == (FxU32)rfac
               && fxShadow.sh_tcomb[tmu].af   == (FxU32)af
               && fxShadow.sh_tcomb[tmu].afac == (FxU32)afac
               && fxShadow.sh_tcomb[tmu].rinv == (FxU32)rinv
               && fxShadow.sh_tcomb[tmu].ainv == (FxU32)ainv)
   { fxp_texcomb_skipped++; return; }
   if (tmu < 2) {
      fxShadow.sh_tcomb[tmu].rf   = rf;   fxShadow.sh_tcomb[tmu].rfac = rfac;
      fxShadow.sh_tcomb[tmu].af   = af;   fxShadow.sh_tcomb[tmu].afac = afac;
      fxShadow.sh_tcomb[tmu].rinv = rinv; fxShadow.sh_tcomb[tmu].ainv = ainv;
   }
   fxp_texcomb_issued++;
   /* [retro3dfx 0.1.88] RETROGL_EXT_SHADOW: Glide's grTexCombine clears this
    * TMU's extended combine bits and resets its "texture in use" mask bit, so
    * no extended TAC/TCC pair may be skipped after it (fxst_classic_tcomb). */
   if (fxst_on > 0)
      fxst_classic_tcomb(&fxst);
   grTexCombine(tmu, rf, rfac, af, afac, rinv, ainv);
}

static void fx_sh_grTexSource(GrChipID_t tmu, FxU32 startAddress,
                              FxU32 evenOdd, GrTexInfo *info)
{
   if (tmu < 2 && fxShadow.sh_src[tmu].addr == startAddress
               && fxShadow.sh_src[tmu].mask == evenOdd
               && fxShadow.sh_src[tmu].sm  == (FxU32)info->smallLodLog2
               && fxShadow.sh_src[tmu].lg  == (FxU32)info->largeLodLog2
               && fxShadow.sh_src[tmu].ar  == (FxU32)info->aspectRatioLog2
               && fxShadow.sh_src[tmu].fmt == (FxU32)info->format)
      return;
   if (tmu < 2) {
      fxShadow.sh_src[tmu].addr = startAddress;
      fxShadow.sh_src[tmu].mask = evenOdd;
      fxShadow.sh_src[tmu].sm   = info->smallLodLog2;
      fxShadow.sh_src[tmu].lg   = info->largeLodLog2;
      fxShadow.sh_src[tmu].ar   = info->aspectRatioLog2;
      fxShadow.sh_src[tmu].fmt  = info->format;
   }
   grTexSource(tmu, startAddress, evenOdd, info);
}

static void fx_sh_grAlphaCombine(GrCombineFunction_t f, GrCombineFactor_t fac,
                                 GrCombineLocal_t l, GrCombineOther_t o,
                                 FxBool inv)
{
   if (fxShadow.sh_acomb.f == (FxU32)f && fxShadow.sh_acomb.fac == (FxU32)fac
       && fxShadow.sh_acomb.l == (FxU32)l && fxShadow.sh_acomb.o == (FxU32)o
       && fxShadow.sh_acomb.inv == (FxU32)inv)
      return;
   fxShadow.sh_acomb.f = f; fxShadow.sh_acomb.fac = fac;
   fxShadow.sh_acomb.l = l; fxShadow.sh_acomb.o = o; fxShadow.sh_acomb.inv = inv;
   /* [retro3dfx 0.1.88] a classic combine turns GR_COMBINEEXT_MODE off */
   if (fxst_on > 0)
      fxst_classic_ccac(&fxst);
   grAlphaCombine(f, fac, l, o, inv);
}

static void fx_sh_grColorCombine(GrCombineFunction_t f, GrCombineFactor_t fac,
                                 GrCombineLocal_t l, GrCombineOther_t o,
                                 FxBool inv)
{
   if (fxShadow.sh_ccomb.f == (FxU32)f && fxShadow.sh_ccomb.fac == (FxU32)fac
       && fxShadow.sh_ccomb.l == (FxU32)l && fxShadow.sh_ccomb.o == (FxU32)o
       && fxShadow.sh_ccomb.inv == (FxU32)inv)
      return;
   fxShadow.sh_ccomb.f = f; fxShadow.sh_ccomb.fac = fac;
   fxShadow.sh_ccomb.l = l; fxShadow.sh_ccomb.o = o; fxShadow.sh_ccomb.inv = inv;
   /* [retro3dfx 0.1.88] a classic combine turns GR_COMBINEEXT_MODE off */
   if (fxst_on > 0)
      fxst_classic_ccac(&fxst);
   grColorCombine(f, fac, l, o, inv);
}

/* [retro3dfx 0.1.88] RETROGL_EXT_SHADOW (on by default since 0.1.89; "0" /
 * "off" / "false" / "no" turns it off): the Napalm combine-extension calls
 * fxsetup.h makes at every texture setup, routed through fxstatetex.h's shadow
 * (why each one is safe to skip, and why the TMU pair goes as a pair, is
 * explained there). Off, each wrapper is one test of fxst_on and then the
 * exact call the ICD always made - and, since 0.1.106 (I5), the same drop of
 * the classic combine shadows it makes with the shadow on, because the call
 * changed what they describe.
 *
 * Where Glide's combine state can change behind this shadow, and what drops
 * it (checked against every call site in the ICD):
 *   - grSstWinOpen / grSstWinOpenExt / the windowed fxWinOpen (Glide's
 *     assertDefaultState): fxSetupShadowReset after the board open
 *     (fxMesaCreateContext);
 *   - grGlideSetState (fxMesaMakeCurrent, the only caller): fxSetupShadowReset
 *     right after it. grGlideGetState only reads;
 *   - a classic grColorCombine / grAlphaCombine (GR_COMBINEEXT_MODE off) or
 *     grTexCombine (clears a TMU's extended bits): the classic wrappers above;
 *   - grReset(GR_VERTEX_PARAMETER) and the direct grVertexLayout calls in
 *     FX_setupGrVertexLayout: fxst_layout there;
 *   - Glide's own splash/banner/triangle-fill save and restore the whole state
 *     (grGlideGetState ... grGlideSetState inside Glide), leaving it as it was.
 * No other ICD code calls a combine-extension function, grConstantColorValueExt,
 * grDisable(GR_COMBINEEXT_MODE) or a grVertexLayout of Q0/ST1/Q1 (fxg.c is the
 * FX_TRAP_GLIDE trace shim, compiled out; glide3x_dxe.c is DJGPP-only). The
 * fallback paths (fxMultipass_ColorSum) set texture state through
 * fxSetupTexture, i.e. through these wrappers. */
static void
fx_sh_grColorCombineExt(fxMesaContext fxMesa,
                        GrCCUColor_t a, GrCombineMode_t a_mode,
                        GrCCUColor_t b, GrCombineMode_t b_mode,
                        GrCCUColor_t c, FxBool c_invert,
                        GrCCUColor_t d, FxBool d_invert,
                        FxU32 shift, FxBool invert)
{
   if (fxst_on > 0) {
      unsigned int k[FXST_NARG];
      k[0] = a; k[1] = a_mode; k[2] = b; k[3] = b_mode; k[4] = c;
      k[5] = c_invert; k[6] = d; k[7] = d_invert; k[8] = shift; k[9] = invert;
      if (!fxst_cc(&fxst, k))
         return;
   }
   /* it turns GR_COMBINEEXT_MODE on: a classic re-issue must go out.
    * [retro3dfx 0.1.106 I5] with the shadow off as well - the classic shadow
    * (0.1.52) is always on, and RETROGL_EXT_SHADOW=0 left it believing the
    * classic combine it last sent was still in force */
   memset(&fxShadow.sh_ccomb, 0xff, sizeof(fxShadow.sh_ccomb));
   memset(&fxShadow.sh_acomb, 0xff, sizeof(fxShadow.sh_acomb));
   fxMesa->Glide.grColorCombineExt(a, a_mode, b, b_mode, c, c_invert,
                                   d, d_invert, shift, invert);
}

static void
fx_sh_grAlphaCombineExt(fxMesaContext fxMesa,
                        GrACUColor_t a, GrCombineMode_t a_mode,
                        GrACUColor_t b, GrCombineMode_t b_mode,
                        GrACUColor_t c, FxBool c_invert,
                        GrACUColor_t d, FxBool d_invert,
                        FxU32 shift, FxBool invert)
{
   if (fxst_on > 0) {
      unsigned int k[FXST_NARG];
      k[0] = a; k[1] = a_mode; k[2] = b; k[3] = b_mode; k[4] = c;
      k[5] = c_invert; k[6] = d; k[7] = d_invert; k[8] = shift; k[9] = invert;
      if (!fxst_ac(&fxst, k))
         return;
   }
   /* [retro3dfx 0.1.106 I5] shadow on or off, as fx_sh_grColorCombineExt */
   memset(&fxShadow.sh_ccomb, 0xff, sizeof(fxShadow.sh_ccomb));
   memset(&fxShadow.sh_acomb, 0xff, sizeof(fxShadow.sh_acomb));
   fxMesa->Glide.grAlphaCombineExt(a, a_mode, b, b_mode, c, c_invert,
                                   d, d_invert, shift, invert);
}

/* grTexAlphaCombineExt then grTexColorCombineExt on one TMU - the order every
 * caller always used - skipped only as a whole */
static void
fx_sh_grTexCombineExtPair(fxMesaContext fxMesa, GrChipID_t tmu,
                          const struct tdfx_combine_alpha_ext *al,
                          const struct tdfx_combine_color_ext *co)
{
   if (fxst_on > 0) {
      unsigned int ka[FXST_NARG], kc[FXST_NARG];
      ka[0] = al->SourceA; ka[1] = al->ModeA; ka[2] = al->SourceB;
      ka[3] = al->ModeB; ka[4] = al->SourceC; ka[5] = al->InvertC;
      ka[6] = al->SourceD; ka[7] = al->InvertD; ka[8] = al->Shift;
      ka[9] = al->Invert;
      kc[0] = co->SourceA; kc[1] = co->ModeA; kc[2] = co->SourceB;
      kc[3] = co->ModeB; kc[4] = co->SourceC; kc[5] = co->InvertC;
      kc[6] = co->SourceD; kc[7] = co->InvertD; kc[8] = co->Shift;
      kc[9] = co->Invert;
      if (!fxst_tpair(&fxst, (int) tmu, ka, kc))
         return;
   }
   /* The 0.1.52 classic grTexCombine shadow is stale from here, on BOTH
    * TMUs: this pair rewrites the bits grTexCombine set on its own TMU, and
    * ORs the other TMU's extended masks into that TMU's tmuMaskShadow bit,
    * which a classic grTexCombine there would reset.
    * [retro3dfx 0.1.106 I5] dropped with RETROGL_EXT_SHADOW off as well: the
    * classic shadow is always on, and up to 0.1.105 the shadow-off path kept
    * it - on Napalm that let the TMU1-texture path skip TMU0's passthrough
    * grTexCombine after a multitextured setup, leaving TMU0 on the
    * multitexture combine. With the shadow on (the default since 0.1.89)
    * this is the drop it always made, at the same point. */
   memset(&fxShadow.sh_tcomb, 0xff, sizeof(fxShadow.sh_tcomb));
   fxMesa->Glide.grTexAlphaCombineExt(tmu, al->SourceA, al->ModeA,
                                      al->SourceB, al->ModeB,
                                      al->SourceC, al->InvertC,
                                      al->SourceD, al->InvertD,
                                      al->Shift, al->Invert);
   fxMesa->Glide.grTexColorCombineExt(tmu, co->SourceA, co->ModeA,
                                      co->SourceB, co->ModeB,
                                      co->SourceC, co->InvertC,
                                      co->SourceD, co->InvertD,
                                      co->Shift, co->Invert);
}

static void
fx_sh_grConstantColorValueExt(fxMesaContext fxMesa, GrChipID_t tmu, GrColor_t value)
{
   if (fxst_on > 0 && !fxst_ccv(&fxst, (int) tmu, (unsigned int) value))
      return;
   fxMesa->Glide.grConstantColorValueExt(tmu, value);
}

/* Route every later call in this file through the shadow cache. */
#define grTexClampMode  fx_sh_grTexClampMode
#define grTexFilterMode fx_sh_grTexFilterMode
#define grTexMipMapMode fx_sh_grTexMipMapMode
#define grTexSource     fx_sh_grTexSource
#define grAlphaCombine  fx_sh_grAlphaCombine
#define grColorCombine  fx_sh_grColorCombine

#include "enums.h"
#include "tnl.h"
#include "tnl/t_context.h"
#include "swrast.h"
#include "texstore.h"
#include "texobj.h"   /* [retro3dfx 0.1.88] _mesa_test_texobj_completeness (eager download) */
#include "texformat.h" /* [retro3dfx 0.1.93] _mesa_texformat_rgba (cube faces) */


/* =====================================================================
 * [retro3dfx 0.1.93] DOOM 3-class emulation. fxdoom3.h holds the switches,
 * the decisions and the reasoning; this is the driver side: the switches
 * (read once, beside the others), the DOT3 palette, and the stencil/cull
 * state of the two-sided walk.
 * ===================================================================== */
int fxem_mode_cur = -1, fxem_known = 1, fxem_exe_d3 = 0, fxem_scope = 0;
int fxd3_mode_cur = -1, fxd3_known = 1, fxcm_mode_cur = -1, fxcm_known = 1;
int fxd3_vterms_norm = 0;   /* [retro3dfx 0.1.100] this draw's colour array holds a normalisation-cube term per vertex (fxlsplit.c) */
int fxcm_cfg = FXCM_DOOM3;   /* [retro3dfx 0.1.99] RETROGL_CUBEMAP as written (FXCM_*), before the scope */
int fxs2_mode_cur = -1, fxs2_known = 1, fxzb_mode_cur = -1, fxzb_known = 1;
float fxaalb_cur = 0.0f;     /* RETROGL_AA_LOD_BIAS (fxdoom3.h fxaalb_bias) */
int fxaalb_known = 1;
unsigned long fxd3_draws;    /* DOT3 draws drawn with a palette */
unsigned long fxd3_pals;     /* DOT3 palettes downloaded (a draw whose light texel matched the last one reuses it) */
unsigned long fxd3_nopal;    /* DOT3 draws dropped: unit 0 was not paletted (image_useNormalCompression 0) */
unsigned long fxd3_skipped;  /* DOT3 draws dropped by RETROGL_DOT3=skip */
unsigned long fxd3_noL;      /* DOT3 draws that kept the last palette: no usable light vector / cube texel */
unsigned long fxd3_vonly;    /* DOT3 draws on an unpaletted normal map drawn with the per-vertex term alone */
unsigned long fxcm_skipped;  /* draws dropped because they sample a cube map another way */
unsigned long fxcm_faces;    /* cube faces stored (level 0) */
unsigned long fxcm_big;      /* cube faces larger than FXCM_MAX_STORED, kept as dimensions only */
unsigned long fxcm_nulls;    /* [0.1.94] cube faces specified without texels: zeroed storage for their sub-images */
unsigned long fxcm_freed;    /* [0.1.94] cube texture objects freed (fxDDTexDel; 0.1.93 leaked them) */
unsigned long fxd3_resetups; /* [0.1.94] d3state changes that raised FX_NEW_TEXTURING themselves */
unsigned long fxs2_draws;    /* two-sided stencil draws walked twice over one transform */
unsigned long fxs2_soft;     /* two-sided stencil states sent to software (not exact as a split) */
unsigned long fxzb_states;   /* polygon-offset states taken by the hardware depth bias */
/* [retro3dfx 0.1.94] the 0.1.93 audit's fixes (fxdoom3.h) */
unsigned long fxs2_prims;    /* point/line runs inside a two-sided split given the front state once */
unsigned long fxzb_inexact;  /* constant offsets left to the template: Glide's bias is x256 here (fxzb_exact) */
unsigned long fxd3_unserved; /* DOT3 draws dropped: a unit-0 env / colour mask / lighting the emulation does not reproduce */
unsigned long fxd3_tinted;   /* DOT3 draws whose primary colour was not white (drawn as if white) */
unsigned long fxcb_soft;     /* combine states sent to software: ADD_SIGNED of two ONE_MINUS operands, scaled */
/* [retro3dfx 0.1.94] RETROGL_DOT3PAL (fxd3pal.h): how the DOT3 palette is built
 * and sent; fxd3p_gen counts source-palette changes (fxddtex.c, fxapi.c bump
 * it) for the decoded-normal cache; the counters are for the totals line */
int fxd3p_mode_cur = -1, fxd3p_known = 1;
/* [retro3dfx 0.1.105 candidate] RETROGL_TEXROUND (main/texround16.h): the
 * switch itself is Mesa core's _mesa_texstore_round16 (main/texstore.c) */
int fxtexrnd_known = 1;
unsigned long fxd3p_gen = 1;
unsigned long fxd3p_kept;    /* palette requests the table already held by key: nothing built */
unsigned long fxd3p_built;   /* palettes built */
unsigned long fxd3p_same;    /* built, not sent: the table held it at 6666 precision (or nodl) */
unsigned long fxd3p_decodes; /* source palettes decoded (cache misses) */
unsigned long fxd3p_flats;   /* DOT3 draws with the flat palette (vertex mode, light vectors disagreed) */
unsigned long fxd3p_flatkept; /* of fxd3p_kept: flat palettes, which 0.1.93 re-sent per light texel */
unsigned long fxd3p_constL;  /* DOT3 draws with one constant light vector (a stride-0 array) */
static fxd3p_cache_t fxd3p_cache;
/* [retro3dfx 0.1.105 candidate] RETROGL_D3PALSSE (fxd3psse.h): fxd3s_cfg = the
 * switch as written (FXDM_*; -1 = not read yet), fxd3s_cpu = CPUID reports SSE
 * and MMX, fxd3s_on = both: fxd3_ensure builds with fxd3psse.h and its cache */
int fxd3s_on = 0, fxd3s_known = 1, fxd3s_cfg = -1, fxd3s_cpu = 0;
unsigned long fxd3s_built;  /* palettes built by fxd3psse.h's SSE builders */
static fxd3s_cache_t fxd3s_cache;
/* [retro3dfx 0.1.107-nv10 candidate] RETROGL_NV10 (fxnv10.h): the mode, the
 * variable held a known word, the extension was advertised in a context of
 * this process (fxdd.c fxDDInitExtensions); S1's counters (fxdrv.h) */
int fxnv10_mode_cur = FXNV_OFF, fxnv10_known = 1, fxnv10_adv = 0;
unsigned long fxnv_zero;     /* combiner states drawn with source alpha 0 (per validation) */
unsigned long fxnv_unknown;  /* combiner draws dropped: they write R, G or B */
unsigned long fxnv_soft;     /* software-fallback bits under combiners, converted */
unsigned long fxnv_softdrop; /* of those, draws dropped (they write R, G or B) */
unsigned long fxnv_culled;   /* [S5] RETROGL_NV10=ratio: P4s with F = 0, and their P5s, not drawn */
/* [retro3dfx 0.1.110-c36 candidate] RETROGL_C36 (fxc36.h): the switch (opt-in,
 * off = 0.1.109-border's setup exactly), and for the totals line: pipeline
 * runs looked at, eligible, eligible with one colour, texture setups asked
 * for the constant, setups that put it in force, setups C36 raised itself
 * (the constant in force, a draw that is not constant), constant-register
 * rewrites, draws drawn with the constant in force */
int fxc36_on = 0, fxc36_known = 1;
unsigned long fxc36_draws, fxc36_eligible_n, fxc36_const_n, fxc36_armed, fxc36_chosen;
unsigned long fxc36_forced, fxc36_revalued, fxc36_cdraws;

void
fxDoom3ReadSwitches(void)
{
   if (fxem_mode_cur >= 0)
      return;
   fxem_mode_cur = fxem_mode(getenv("RETROGL_EMULATE"), &fxem_known);
   fxem_exe_d3 = fxem_exe_is_doom3(fxwgl_exe_path());
   fxem_scope = fxem_in_scope(fxem_mode_cur, fxem_exe_d3);
   fxd3_mode_cur = fxd3_mode(getenv("RETROGL_DOT3"), &fxd3_known);
   fxd3p_mode_cur = fxd3p_mode(getenv("RETROGL_DOT3PAL"), &fxd3p_known);
   /* [retro3dfx 0.1.105 candidate] fxd3psse.h: the "fast" palette's entries
    * four at a time with SSE, bit-exact to fxd3pal.h's. On by default where
    * CPUID reports SSE; 0 or an off word = fxd3pal.h's integer builders */
   fxd3s_cfg = fxd3s_mode(getenv("RETROGL_D3PALSSE"), &fxd3s_known);
   fxd3s_cpu = fxd3s_cpu_sse();
   fxd3s_on = fxd3s_active(fxd3s_cfg, fxd3s_cpu);
   /* [retro3dfx 0.1.100] fxlsplit.h: the vertex mode's light term cut where
    * the chip's interpolation of it is off. Opt-in: the picture is closer to a
    * full-OpenGL reference and DOOM 3 runs 5-12 % slower on .124 (retro-agent
    * vcr-kmd/evidence/perf_1219/lsplit), so unset is 0.1.99's draw */
   fxls_mode_cur = fxdm_offon(getenv("RETROGL_LIGHTSPLIT"), &fxls_known);
   /* [retro3dfx 0.1.101 candidate] fxcull.h: drop a back face in the ICD when
    * Glide would drop it and the sign is beyond doubt. Opt-in */
   fxcull_on = fxdm_offon(getenv("RETROGL_CULL"), &fxcull_known) == FXDM_ON;
   /* [retro3dfx 0.1.101 candidate] fxtrilin.h: trilinear on a Voodoo 4/5 */
   fxtri_mode_cur = fxtri_mode(getenv("RETROGL_TRILINEAR"), &fxtri_known);
   /* [retro3dfx 0.1.102 candidate] fxstrip.h: an indexed GL_TRIANGLES list
    * sent as Glide strips where it chains. Opt-in */
   fxstrip_min = fxstrip_mode(getenv("RETROGL_STRIPS"), &fxstrip_known);
   /* [retro3dfx 0.1.104] fxubcol.h: a GL_UNSIGNED_BYTE colour array goes into
    * the vertex as its own bytes. On by default (0.1.103's candidate opt-in) */
   fxubcol_on = fxubcol_mode(getenv("RETROGL_UBCOLOR"), &fxubcol_known);
   /* [retro3dfx 0.1.105 candidate] main/texround16.h: a 16-bit texel is
    * stored as the code nearest its source under the TMU's MSB replication.
    * On unless 0 or an off word (0.1.104's truncation); an unknown value is on */
   _mesa_texstore_round16 =
      fxdm_onoff(getenv("RETROGL_TEXROUND"), &fxtexrnd_known) == FXDM_ON ? GL_TRUE : GL_FALSE;
   /* [retro3dfx 0.1.99] the default "doom3" is face inside RETROGL_EMULATE's
    * scope (read above), skip outside it (fxdoom3.h fxcm_active) */
   fxcm_cfg = fxcm_mode(getenv("RETROGL_CUBEMAP"), &fxcm_known);
   fxcm_mode_cur = fxcm_active(fxcm_cfg, fxem_scope);
   fxs2_mode_cur = fxdm_onoff(getenv("RETROGL_STENCIL2S"), &fxs2_known);
   fxzb_mode_cur = fxdm_onoff(getenv("RETROGL_ZBIAS"), &fxzb_known);
   fxaalb_cur = fxaalb_bias(getenv("RETROGL_AA_LOD_BIAS"), &fxaalb_known);
   /* tnl/t_array_api.c: glDrawElements without the per-index loopback */
   {
      extern int tnl_compact_mode;
      tnl_compact_mode = fxdm_onoff(getenv("RETROGL_TNL_COMPACT"), &fxtnlc_known);
   }
   /* [retro3dfx 0.1.105 candidate] tnl/t_array_api.c RETROGL_COMPACT2: that
    * compaction in fewer passes over memory, the same draws byte for byte. On
    * by default; 0 or an off word = 0.1.104's passes */
   {
      extern int tnl_compact2_mode;
      tnl_compact2_mode = fxdm_onoff(getenv("RETROGL_COMPACT2"), &fxtnlc2_known);
   }
   /* [retro3dfx 0.1.94] tnl/t_reuse.h: the transformed positions of one draw
    * reused by the next draw of the same vertices with the same transform;
    * "doom3" keys only inside RETROGL_EMULATE's scope (read above) */
   {
      extern int tnl_reuse_mode;
      fxtnlr_cfg = tnlr_mode(getenv("RETROGL_TNL_REUSE"), &fxtnlr_known);
      tnl_reuse_mode = tnlr_active(fxtnlr_cfg, fxem_scope);
   }
   /* [retro3dfx 0.1.95] tnl/t_vboguard.h: who is offered vertex buffers (fxdd.c
    * fxDDInitExtensions); "doom3" withholds them inside RETROGL_EMULATE's scope
    * (read above), where DOOM 3's ARB path reads vertex colours from the wrong
    * buffer */
   fxvbo_cfg = tnlv_vbo_mode(getenv("RETROGL_VBO"), &fxvbo_known);
   fxvbo_offered = tnlv_vbo_advertised(fxvbo_cfg, fxem_scope);
   /* [retro3dfx 0.1.107-nv10 candidate] fxnv10.h: GL_NV_register_combiners
    * for DOOM 3's NV10 back end. Opt-in: unset, 0, off or an unknown value
    * installs nothing (fxdd.c fxDDInitExtensions) - the ICD is 0.1.105's */
   fxnv10_mode_cur = fxnv10_mode(getenv("RETROGL_NV10"), &fxnv10_known);
   /* [retro3dfx 0.1.110-c36 candidate] fxc36.h: a constant colour on the
    * two-unit draws whose byte colours are all one value. Opt-in: unset, 0,
    * off or an unknown value is 0.1.109-border's setup */
   fxc36_on = fxdm_offon(getenv("RETROGL_C36"), &fxc36_known) == FXDM_ON;
}
int fxtnlc_known = 1;
int fxtnlc2_known = 1;  /* [retro3dfx 0.1.105 candidate] RETROGL_COMPACT2 held a known word */
int fxtnlr_known = 1;   /* [retro3dfx 0.1.94] RETROGL_TNL_REUSE held a known word */
int fxtnlr_cfg = TNLR_OFF;   /* [retro3dfx 0.1.94] its value (TNLR_*), before the scope */
int fxvbo_known = 1;    /* [retro3dfx 0.1.95] RETROGL_VBO held a known word */
int fxvbo_cfg = TNLV_VBO_DOOM3;   /* [retro3dfx 0.1.95] its value (TNLV_VBO_*) */
int fxvbo_offered = 1;  /* [retro3dfx 0.1.95] GL_ARB_vertex_buffer_object is offered */

/* A table type change (DOT3 palette 6666 <-> the real table) changes how
 * Glide reads a P_8 texture, and Glide decides that at grTexSource time
 * (gtex.c: P_8 -> P_8_RGBA under a 6666 table) - so the next grTexSource must
 * not be skipped by the shadow, whose key has no table type. */
void
fxShadowInvalidateTexSource(void)
{
   fxShadow.sh_src[0].addr = 0xffffffffu;
   fxShadow.sh_src[1].addr = 0xffffffffu;
}

/* the cube texel at direction d, level BaseLevel, nearest - the faces are
 * stored RGBA8 by fxddtex.c fxcmStoreFace. 0 = no data for that face. */
static int
fxcm_sample(const struct gl_texture_object *tObj, const float d[3], GLubyte rgb[3])
{
   int face, x, y;
   float s, t;
   const struct gl_texture_image *img;
   const GLubyte *p;

   if (!tObj || !fxcm_select(d, &face, &s, &t))
      return 0;
   img = tObj->Image[face][tObj->BaseLevel];
   if (!img || !img->Data || img->TexFormat != &_mesa_texformat_rgba
       || img->Width <= 0 || img->Height <= 0)
      return 0;
   fxcm_texel(s, t, img->Width, img->Height, &x, &y);
   p = (const GLubyte *) img->Data + (y * img->Width + x) * 4;
   rgb[0] = p[0];
   rgb[1] = p[1];
   rgb[2] = p[2];
   return 1;
}

/* the palette a DOT3 draw's unit-0 texture is read through */
static const FxU32 *
fxd3_src_palette(fxMesaContext fxMesa, tfxTexInfo *ti)
{
   return fxMesa->haveGlobalPaletteTexture ? fxMesa->glbPalette.data
                                           : ti->palette.data;
}

/* the key's bit 25: the draw's light vectors agreed (RETROGL_DOT3=vertex) */
#define FXD3_KEY_COHERENT 0x2000000u

static void
fxd3_download(fxMesaContext fxMesa, GLint tmu, const FxU32 *src, GLuint key)
{
   GuTexPalette pal;
   if (fxd3_mode_cur == FXD3_VERTEX)
      fxd3_build_palette_ratio((const unsigned int *) src, (key >> 16) & 0xff,
                               (key >> 8) & 0xff, key & 0xff,
                               (key & FXD3_KEY_COHERENT) != 0,
                               (unsigned int *) pal.data);
   else
      fxd3_build_palette((const unsigned int *) src, (key >> 16) & 0xff,
                         (key >> 8) & 0xff, key & 0xff, (unsigned int *) pal.data);
   fxMesa->Glide.grTexDownloadTableExt(tmu, GR_TEXTABLE_PALETTE_6666_EXT, &pal);
   fxMesa->d3palInHw = GL_TRUE;
   fxMesa->d3palKey = (key & (0xffffffu | FXD3_KEY_COHERENT)) | FXD3_KEY_VALID;
   fxMesa->d3palSrc = src;
   fxd3_pals++;
}

/* [retro3dfx 0.1.94] The DOT3 palette for key (the light texel | in the vertex
 * mode FXD3_KEY_COHERENT) from source table src in the table, if it is not
 * there already. RETROGL_DOT3PAL=0: 0.1.93's check - the key and the table's
 * address - and fxd3_download above, unchanged but for the generation
 * (fxd3p_keep with no flat sharing): a source table changed in place or freed
 * since is not taken for the one the table was built from, which 0.1.93 did
 * (the 0.1.93 audit: a texture's own palette rewritten by glColorTable keeps
 * its address, and a freed texture's tfxTexInfo can come back at the same
 * one). Otherwise fxd3pal.h fxd3p_prepare: nothing built when the table holds
 * it by key (a flat palette whatever its light texel and source), else built
 * from the cached decoded normals - bit-exact to fxd3_download's - and sent
 * only when the table does not already hold it at 6666 precision. */
static void
fxd3_ensure(fxMesaContext fxMesa, GLint tmu, const FxU32 *src, GLuint key)
{
   GuTexPalette pal;
   int vertex = fxd3_mode_cur == FXD3_VERTEX, decoded, r;

   if (fxd3p_mode_cur == FXD3P_REF) {
      if (fxd3p_keep(fxMesa->d3palInHw, fxMesa->d3palKey, fxMesa->d3palSrc,
                     fxMesa->d3palGen, key | FXD3_KEY_VALID, src, fxd3p_gen, 0)) {
         fxd3p_kept++;
         return;
      }
      fxd3p_built++;
      fxd3_download(fxMesa, tmu, src, key);
      fxMesa->d3palGen = fxd3p_gen;
      return;
   }
   /* [retro3dfx 0.1.105 candidate] RETROGL_D3PALSSE: fxd3psse.h's mirror of
    * fxd3p_prepare (the same answers and entries, SSE builders, its own cache
    * of the same keys); off, or no SSE: fxd3pal.h's */
   if (fxd3s_on)
      r = fxd3s_prepare(fxd3p_mode_cur, vertex, key, (const unsigned int *) src, fxd3p_gen,
                        fxMesa->d3palInHw, fxMesa->d3palKey, fxMesa->d3palSrc,
                        fxMesa->d3palGen, fxMesa->d3palHw, &fxd3s_cache,
                        (unsigned int *) pal.data, &decoded);
   else
      r = fxd3p_prepare(fxd3p_mode_cur, vertex, key, (const unsigned int *) src, fxd3p_gen,
                        fxMesa->d3palInHw, fxMesa->d3palKey, fxMesa->d3palSrc,
                        fxMesa->d3palGen, fxMesa->d3palHw, &fxd3p_cache,
                        (unsigned int *) pal.data, &decoded);
   fxd3p_decodes += decoded;
   if (r == FXD3P_KEEP) {
      fxd3p_kept++;
      if (fxd3p_flat(key, vertex))
         fxd3p_flatkept++;   /* 0.1.93 keyed it by its light texel and re-sent it */
      return;
   }
   fxd3p_built++;
   if (fxd3s_on && !fxd3p_flat(key, vertex))
      fxd3s_built++;   /* [0.1.105 candidate] built by fxd3psse.h's SSE builders */
   if (r == FXD3P_SEND) {
      fxMesa->Glide.grTexDownloadTableExt(tmu, GR_TEXTABLE_PALETTE_6666_EXT, &pal);
      MEMCPY(fxMesa->d3palHw, pal.data, sizeof(fxMesa->d3palHw));
      fxMesa->d3palInHw = GL_TRUE;
      fxd3_pals++;
   }
   else
      fxd3p_same++;
   /* what the table holds now (SAME: a palette equal to it at 6666 precision) */
   fxMesa->d3palKey = fxd3p_canon(key, vertex) | FXD3_KEY_VALID;
   fxMesa->d3palSrc = src;
   fxMesa->d3palGen = fxd3p_gen;
}

/* Texture setup, before a paletted texture is sourced: a DOT3 draw's unit-0
 * texture gets the DOT3 palette (for the last light texel; the draw's own is
 * set at its render start, fxd3PaletteForDraw); any other paletted texture
 * gets the real table back. Returns GL_TRUE when the palette is handled
 * (the caller must not download the texture's own on top of it). */
static GLboolean
fxd3_palette_for_setup(GLcontext *ctx, struct gl_texture_object *tObj,
                       tfxTexInfo *ti, GLint tmu)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (ti->info.format != GR_TEXFMT_P_8)
      return GL_FALSE;
   if (fxMesa->d3state == FXD3S_DOT3 && tObj == ctx->Texture.Unit[0]._Current) {
      const FxU32 *src = fxd3_src_palette(fxMesa, ti);
      GLuint key;
      if (fxMesa->d3palKey & FXD3_KEY_VALID)
         key = fxMesa->d3palKey & (0xffffffu | FXD3_KEY_COHERENT);
      /* [0.1.107-nv10] S3, the palette owner (fxnvhw.h): the table holds an
       * NV table (a DOT3 draw after an NV kind: a P2 under combiners, or an
       * ARB one). Nothing is sent here: the render start sends the draw's key
       * (or, with no light, the saved one); the table is marked unknown, so
       * it does even in nodl mode */
      else if (fxMesa->d3palKey & FXNVH_PAL_KIND) {
         fxMesa->d3palInHw = GL_FALSE;
         fxnv_p2_defer++;
         fxShadowInvalidateTexSource();
         return GL_TRUE;
      }
      else   /* no light seen yet: +Z, the flat normal's own light */
         key = 0x8080ffu | FXD3_KEY_COHERENT;
      fxd3_ensure(fxMesa, tmu, src, key);   /* [0.1.94] 0.1.93's check under RETROGL_DOT3PAL=0 */
      fxShadowInvalidateTexSource();
      return GL_TRUE;
   }
   if (fxMesa->d3palInHw) {
      fxMesa->d3palInHw = GL_FALSE;
      if (fxMesa->haveGlobalPaletteTexture)
         grTexDownloadTable(fxMesa->glbPalType, &(fxMesa->glbPalette));
      /* (a texture with its own palette downloads it in the caller) */
      fxShadowInvalidateTexSource();
   }
   return GL_FALSE;
}

/* Render start of a DOT3 draw (fxvb.c fxCheckTexSizes): the light texel for
 * this draw - the cube texture on unit 1 sampled at the mean direction of the
 * draw's unit-1 texture coordinates (DOOM 3: the per-vertex tangent-space
 * light vectors) - and its palette, downloaded only when that texel (or, in
 * the vertex mode, whether the vectors agree) changed. RETROGL_DOT3=vertex
 * also puts, per vertex, the flat normal's term with the cube texel at that
 * vertex's own light vector into the vertex colour's alpha (white RGB: the
 * pass writes alpha only) - the colour array the emit reads, for this run of
 * the pipeline only (fxvbtmp.h reads VB->ColorPtr[0] after this). */
static GLvector4f fxd3_col;
static GLfloat (*fxd3_col_data)[4];
static GLuint fxd3_col_size;

/* [r8] What a cube texture is, for the per-vertex term: FXCM_KIND_NORM = DOOM
 * 3's normalisation cube (Image_init.cpp: 128 + 127 x normalize(dir) per
 * texel) - its term is max(0, z / |v|), no lookup; FXCM_KIND_CONST = one
 * colour on every face (DOOM 3's 2x2 ambient cube) - one term for the draw;
 * FXCM_KIND_ANY = sampled per vertex. Told by sampling four directions, once
 * per texture object (a 4-entry cache keyed by object and name). The
 * per-vertex cube lookup was 6 % of the frame at 640x480 (r6, .124). */
#define FXCM_KIND_ANY   0
#define FXCM_KIND_NORM  1
#define FXCM_KIND_CONST 2
static const struct gl_texture_object *fxcm_kind_obj[4];
static GLuint fxcm_kind_name[4];
static GLubyte fxcm_kind_val[4];
static int fxcm_kind_next;

unsigned long fxcm_kinds[3];  /* cube objects classified: [FXCM_KIND_ANY], [_NORM], [_CONST] */

/* [0.1.93-fix] A face of this cube was (re)stored: drop its classification,
 * so the next draw samples the new faces (the cache is keyed by object and
 * name, which an in-place re-specification keeps). */
void
fxcmForget(const struct gl_texture_object *cube)
{
   int i;
   for (i = 0; i < 4; i++)
      if (fxcm_kind_obj[i] == cube)
         fxcm_kind_obj[i] = NULL;
}

static int
fxcm_kind(const struct gl_texture_object *cube)
{
   static const float probe[4][3] = { { 1.0f, 0.3f, -0.2f }, { -0.4f, 1.0f, 0.5f },
                                      { 0.2f, -0.3f, -1.0f }, { 0.7f, 0.7f, 0.1f } };
   GLubyte got[4][3];
   int i, k, c, norm = 1, same = 1;

   for (i = 0; i < 4; i++)
      if (fxcm_kind_obj[i] == cube && fxcm_kind_name[i] == cube->Name)
         return fxcm_kind_val[i];
   for (k = 0; k < 4; k++) {
      float l = (float) sqrt((double) (probe[k][0] * probe[k][0] + probe[k][1] * probe[k][1]
                                       + probe[k][2] * probe[k][2]));
      if (!fxcm_sample(cube, probe[k], got[k])) {
         norm = same = 0;
         break;
      }
      for (c = 0; c < 3; c++) {
         int want = (int) (128.0f + 127.0f * probe[k][c] / l + 0.5f);
         int d = (int) got[k][c] - want;
         if (d < -10 || d > 10)
            norm = 0;
         if (got[k][c] != got[0][c])
            same = 0;
      }
   }
   i = fxcm_kind_next;
   fxcm_kind_next = (fxcm_kind_next + 1) & 3;
   fxcm_kind_obj[i] = cube;
   fxcm_kind_name[i] = cube->Name;
   fxcm_kind_val[i] = (GLubyte) (norm ? FXCM_KIND_NORM : same ? FXCM_KIND_CONST : FXCM_KIND_ANY);
   fxcm_kinds[fxcm_kind_val[i]]++;
   return fxcm_kind_val[i];
}

/* [retro3dfx 0.1.94] fxdoom3.h fxd3_state_served: GL takes the dot with unit
 * 0's output - the normal x the primary colour (MODULATE) - and the emulation
 * stands for the normal alone, i.e. a WHITE primary colour (DOOM 3's pass 1
 * leaves glColor3f(1,1,1)). The colour is per draw, not state, so a draw with
 * any other R, G or B is drawn as if it were white and counted (fxd3_tinted,
 * the doom3 totals line). Read before the vertex mode replaces the array. */
static GLboolean
fxd3_primary_white(const GLvector4f *c, GLuint count)
{
   const GLubyte *p;
   GLuint i, n;

   if (!c || !c->data || !count)
      return GL_TRUE;
   p = (const GLubyte *) c->data;
   n = c->stride ? count : 1;
   for (i = 0; i < n; i++, p += c->stride) {
      const GLfloat *v = (const GLfloat *) p;
      if (v[0] != 1.0F || v[1] != 1.0F || v[2] != 1.0F)
         return GL_FALSE;
   }
   return GL_TRUE;
}

/* [0.1.107-nv10] S3: a P2 under combiners with no light, RETROGL_DOT3=vertex
 * (fxd3PaletteForDraw): the vertex mode's colour array, white - its alpha too,
 * as unit 0's environment taken as MODULATE by white (R, G and B hold 1.0 from
 * fxd3p_col_grow) */
static void
fxnv_p2_white(struct vertex_buffer *VB)
{
   GLuint i, count = VB->Count;

   fxd3_col_data = (GLfloat (*)[4]) fxd3p_col_grow(fxd3_col_data, &fxd3_col_size, count,
                                                   256, _mesa_malloc, _mesa_free);
   if (!fxd3_col_data || count > fxd3_col_size)
      return;
   for (i = 0; i < count; i++)
      fxd3_col_data[i][3] = 1.0F;
   fxd3_col.data = fxd3_col_data;
   fxd3_col.start = (GLfloat *) fxd3_col_data;
   fxd3_col.count = count;
   fxd3_col.stride = 4 * sizeof(GLfloat);
   fxd3_col.size = 4;
   fxd3_col.flags = 0;
   VB->ColorPtr[0] = &fxd3_col;
   fxnv_p2_white_n++;
}

void
fxd3PaletteForDraw(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct vertex_buffer *VB = &TNL_CONTEXT(ctx)->vb;
   struct gl_texture_object *bump = ctx->Texture.Unit[0]._Current;
   struct gl_texture_object *cube = ctx->Texture.Unit[1]._Current;
   GLvector4f *tc = VB->TexCoordPtr[1];
   tfxTexInfo *ti;
   const FxU32 *src;
   float d[3];
   GLubyte rgb[3];
   GLuint key;
   int n, stride;

   fxd3_vterms_norm = 0;   /* [0.1.100] set below once the terms are in place */
   if (!bump || !cube)
      return;
   if (!fxd3_primary_white(VB->ColorPtr[0], VB->Count))
      fxd3_tinted++;
   ti = bump->DriverData ? fxTMGetTexInfo(bump) : NULL;
   if (!ti && fxMesa->d3state == FXD3S_DOT3)
      return;
   stride = tc ? (int) (tc->stride / sizeof(GLfloat)) : 0;
   if (!tc || !tc->data
       || !(n = fxd3_mean_dir((const float *) tc->data, (int) VB->Count, stride,
                              (int) tc->size, d))
       || !fxcm_sample(cube, d, rgb)) {
      fxd3_noL++;
      /* [0.1.107-nv10] S3, the palette owner (fxnvhw.h): its setup left an NV
       * table in place for this draw's key - with no light, the last DOT3 key
       * goes instead, so a DOT3 draw never draws on an NV table */
      if ((fxMesa->d3palKey & FXNVH_PAL_KIND) && fxMesa->d3state == FXD3S_DOT3) {
         fxnv_p2_nolight++;
         fxd3_ensure(fxMesa, ti->whichTMU == FX_TMU1 ? GR_TMU1 : GR_TMU0,
                     fxd3_src_palette(fxMesa, ti),
                     fxnvh_dot3_key(fxMesa->d3palKey, fxMesa->d3palDot3Key));
      }
      /* [S3] P2 under combiners, the vertex mode: its program modulates by the
       * iterated colour (fxnvhw.h fxnvh_program), which holds the term when
       * there is a light (below); with none it would hold the primary colour,
       * which P2 never reads - white instead */
      if (ctx->NVCombine.enabled && fxd3_mode_cur == FXD3_VERTEX
          && fxMesa->d3state == FXD3S_DOT3)
         fxnv_p2_white(VB);
      return;
   }
   fxd3_draws++;
   if (stride == 0)
      fxd3p_constL++;   /* [0.1.94] one constant light vector (fxdoom3.h fxd3_mean_dir) */
   key = ((GLuint) rgb[0] << 16) | ((GLuint) rgb[1] << 8) | rgb[2];

   if (fxd3_mode_cur == FXD3_VERTEX) {
      GLuint count = VB->Count;
      const GLfloat *t = (const GLfloat *) tc->data;
      if (fxd3_coherent(d, n))
         key |= FXD3_KEY_COHERENT;
      else if (fxMesa->d3state == FXD3S_DOT3)
         fxd3p_flats++;   /* [0.1.94] the flat palette (fxd3pal.h) */
      /* [0.1.94] fxd3pal.h fxd3p_col_grow: a new block (R, G, B = 1.0)
       * before the old one is freed - 0.1.93's _mesa_realloc freed it on a
       * failed allocation and kept the pointer */
      fxd3_col_data = (GLfloat (*)[4]) fxd3p_col_grow(fxd3_col_data, &fxd3_col_size, count,
                                                      256, _mesa_malloc, _mesa_free);
      if (fxd3_col_data && count <= fxd3_col_size) {
         int kind = fxcm_kind(cube);
         /* [0.1.94] the alpha alone (R, G, B hold 1.0 from the allocation),
          * the size and the kind tested once, not at every vertex
          * (fxd3pal.h fxd3p_vertex_terms: 0.1.93's values bit for bit) */
         if (kind == FXCM_KIND_ANY) {
            GLuint i, size = tc->size, run = stride ? count : 1;
            for (i = 0; i < run; i++, t += stride) {
               float v[3];
               GLubyte lv[3];
               v[0] = t[0];
               v[1] = size > 1 ? t[1] : 0.0f;
               v[2] = size > 2 ? t[2] : 0.0f;
               fxd3_col_data[i][3] = fxcm_sample(cube, v, lv)
                                   ? fxd3_vertex_alpha(lv[0], lv[1], lv[2]) : 1.0f;
            }
            if (!stride)   /* one constant vector: its term for every vertex */
               fxd3p_vertex_terms(t, count, 0, 0, 0, fxd3_col_data[0][3], fxd3_col_data);
         }
         else {
            fxd3p_vertex_terms(t, count, stride, (int) tc->size, kind == FXCM_KIND_NORM,
                               fxd3_vertex_alpha(rgb[0], rgb[1], rgb[2]), fxd3_col_data);
            /* [0.1.100] fxlsplit.c cuts only what it can recompute: a term
             * per vertex from the normalisation cube */
            fxd3_vterms_norm = kind == FXCM_KIND_NORM && stride && tc->size >= 3;
         }
         fxd3_col.data = fxd3_col_data;
         fxd3_col.start = (GLfloat *) fxd3_col_data;
         fxd3_col.count = count;
         fxd3_col.stride = 4 * sizeof(GLfloat);
         fxd3_col.size = 4;
         fxd3_col.flags = 0;
         VB->ColorPtr[0] = &fxd3_col;
      }
   }

   if (fxMesa->d3state == FXD3S_DOT3V) {   /* untextured: no palette to set */
      fxd3_vonly++;
      return;
   }
   src = fxd3_src_palette(fxMesa, ti);
   /* [0.1.94] 0.1.93's check and download under RETROGL_DOT3PAL=0 */
   fxd3_ensure(fxMesa, ti->whichTMU == FX_TMU1 ? GR_TMU1 : GR_TMU0, src, key);
}


/* [retro3dfx 0.1.93] The LOD bias forced at texture setup: FX_LOD_BIAS when
 * non-zero (unset, "0" or a value atof reads as 0 = none of its own - the
 * same as unset since 0.1.86, so it does not win), else - only while the context renders with
 * anti-aliasing - RETROGL_AA_LOD_BIAS (fxdoom3.h fxaalb_bias): supersampling's
 * resolve averages the samples, which softens textures, and a negative bias
 * restores the sharpness (research doom3-v5/r08 section 9: "auto" = -0.5 at
 * any sample count, within the aliasing-safe -0.5 x log2(samples)). Read once. */
float
fxForcedLodBias(fxMesaContext fxMesa)
{
   static float lodbias = 1e30f;
   if (lodbias > 1e29f) {
      const char *e = getenv("FX_LOD_BIAS");
      lodbias = e ? (float) atof(e) : 0.0f;
   }
   if (lodbias != 0.0f)
      return lodbias;
   return (fxMesa && fxMesa->fsaa > 1) ? fxaalb_cur : 0.0f;
}

/* [retro3dfx 0.1.106 I4] Give a TMU the LOD bias of the GL texture unit whose
 * texture it samples - the one rule (fxlodbias.h fxlb_pick) every setup path
 * uses: the application's own GL_TEXTURE_LOD_BIAS_EXT on that unit once it
 * set one (fxDDTexEnv), else the forced bias, else the bias this board's
 * Glide opened every TMU with (fxlb_open_bias: 0.5 on a Voodoo 4/5, 0.0 on
 * the others). Shadowed like the other TMU state: a TMU given the same value
 * last is not written again (fxSetupShadowReset drops it after a board open
 * or grGlideSetState, and nothing else in the ICD writes a TMU's bias). Until
 * the context has written a bias, a dropped shadow is the open-time bias
 * (fxlb_changed), so a context that asks for no bias writes none at all, as
 * 0.1.104 did - on every board, whatever its Glide opens with.
 *
 * [retro3dfx 0.1.106] fxSetupLodBiasRule is that rule. fxSetupLodBias (below)
 * skips it where it would do nothing at all: for an idle context - no unit
 * has an application bias, nothing is forced, no bias was written - the rule
 * picks the open bias whatever unit a TMU samples, and once a run of it for
 * TMU t has written nothing, t's shadow holds that bias. Every later run for
 * t then writes nothing and changes nothing - fxlb_changed turns only the
 * reset value into the open bias, and t's shadow no longer holds it - until
 * something changes what the rule sees: a bias written to a TMU (by any
 * context), a shadow reset, or the application setting a bias (fxDDTexEnv).
 * Each of those drops sh_lbidle. Nothing else the rule reads changes in a
 * context's life: lodBiasWritten is set only here, the board type and
 * MaxTextureLodBias are fixed, and the forced bias is too (FX_LOD_BIAS and
 * RETROGL_AA_LOD_BIAS are read once, before the first setup; fsaa is set when
 * the context is created). So the exit leaves out only calls that would have
 * done nothing, with or without a context switch in between
 * (tests/native/test_icd_lodbias_exit.c runs both versions through every
 * case and compares every grTexLodBiasValue) - and such a setup costs a load
 * and a branch instead of the rule, which 0.1.106-quality ran at every
 * texture setup. (Skipping it for the whole idle context instead would skip
 * the reset-to-open step above for a TMU not set up yet, and that TMU's
 * first setup after the context's first write would write again.) */
static void fxSetupLodBiasRule(fxMesaContext fxMesa, GrChipID_t tmu, GLuint unit)
   __attribute__((__noinline__));

static void
fxSetupLodBiasRule(fxMesaContext fxMesa, GrChipID_t tmu, GLuint unit)
{
   GLcontext *ctx = fxMesa->glCtx;
   const float open = fxlb_open_bias(fxMesa->type >= GR_SSTTYPE_Voodoo4);
   const float forced = fxForcedLodBias(fxMesa);
   const int app_set = unit < 2 && fxMesa->lodBiasSet[unit];
   const float bias = fxlb_pick(app_set,
                                app_set ? ctx->Texture.Unit[unit].LodBias : 0.0f,
                                forced,
                                (float) ctx->Const.MaxTextureLodBias, open);

   if (tmu < 2 && !fxlb_changed(&fxShadow.sh_lodbias[tmu], bias, open,
                                !fxMesa->lodBiasWritten)) {
      if (!fxMesa->lodBiasSet[0] && !fxMesa->lodBiasSet[1] &&
          forced == 0.0f && !fxMesa->lodBiasWritten)
         fxShadow.sh_lbidle[tmu] = fxMesa;   /* idle: t's later setups are no-ops */
      return;
   }
   fxMesa->lodBiasWritten = GL_TRUE;
   fxShadow.sh_lbidle[0] = fxShadow.sh_lbidle[1] = NULL;
   grTexLodBiasValue(tmu, bias);
}

static __inline void
fxSetupLodBias(fxMesaContext fxMesa, GrChipID_t tmu, GLuint unit)
{
   if (tmu < 2 && fxShadow.sh_lbidle[tmu] == (void *) fxMesa)
      return;
   fxSetupLodBiasRule(fxMesa, tmu, unit);
}

void
fxSetupLodBiasChanged(void)
{
   fxShadow.sh_lbidle[0] = fxShadow.sh_lbidle[1] = NULL;
}

static void
fxTexValidate(GLcontext * ctx, struct gl_texture_object *tObj)
{
   tfxTexInfo *ti = fxTMGetTexInfo(tObj);
   GLint minl, maxl;

   if (ti->validated) {
      if (TDFX_DEBUG & VERBOSE_DRIVER) {
	 fprintf(stderr, "fxTexValidate(NOP)\n");
      }
      return;
   }

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxTexValidate(%p (%d))\n", (void *)tObj, tObj->Name);
   }

   ti->tObj = tObj;
   minl = ti->minLevel = tObj->BaseLevel;
   maxl = ti->maxLevel = MIN2(tObj->MaxLevel, tObj->Image[0][0]->MaxLog2);

#if FX_RESCALE_BIG_TEXURES_HACK
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   /* [dBorca]
    * Fake textures larger than HW supports:
    * 1) we have mipmaps. Then we just push up to the first supported
    *    LOD. A possible drawback is that Mesa will ignore the skipped
    *    LODs on further texture handling.
    *    Will this interfere with GL_TEXTURE_[MIN|BASE]_LEVEL? How?
    * 2) we don't have mipmaps. We need to rescale the big LOD in place.
    *    The above approach is somehow dumb! we might have rescaled
    *    once in TexImage2D to accomodate aspect ratio, and now we
    *    are rescaling again. The thing is, in TexImage2D we don't
    *    know whether we'll hit 1) or 2) by the time of validation.
    */
   if ((tObj->MinFilter == GL_NEAREST) || (tObj->MinFilter == GL_LINEAR)) {
      /* no mipmaps! */
      struct gl_texture_image *texImage = tObj->Image[0][minl];
      tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
      GLint _w, _h, maxSize = 1 << fxMesa->textureMaxLod;
      if ((mml->width > maxSize) || (mml->height > maxSize)) {
         /* need to rescale */
         GLint texelBytes = texImage->TexFormat->TexelBytes;
         GLvoid *texImage_Data = texImage->Data;
         _w = MIN2(texImage->Width, maxSize);
         _h = MIN2(texImage->Height, maxSize);
         if (TDFX_DEBUG & VERBOSE_TEXTURE) {
            fprintf(stderr, "fxTexValidate: rescaling %d x %d -> %d x %d\n",
                            texImage->Width, texImage->Height, _w, _h);
         }
         /* we should leave these as is and... (!) */
         texImage->Width = _w;
         texImage->Height = _h;
         fxTexGetInfo(_w, _h, NULL, NULL, NULL, NULL,
                      &(mml->wScale), &(mml->hScale));
         _w *= mml->wScale;
         _h *= mml->hScale;
         texImage->Data = MESA_PBUFFER_ALLOC(_w * _h * texelBytes);
         _mesa_rescale_teximage2d(texelBytes,
                                  _w * texelBytes, /* dst stride */
                                  mml->width, mml->height, /* src */
                                  _w, _h, /* dst */
                                  texImage_Data /*src*/, texImage->Data /*dst*/ );
         MESA_PBUFFER_FREE(texImage_Data);
         mml->width = _w;
         mml->height = _h;
         /* (!) ... and set mml->wScale = _w / texImage->Width */
      }
   } else {
      /* mipmapping */
      if (maxl - minl > fxMesa->textureMaxLod) {
         /* skip a certain number of LODs */
         minl += maxl - fxMesa->textureMaxLod;
         if (TDFX_DEBUG & VERBOSE_TEXTURE) {
            fprintf(stderr, "fxTexValidate: skipping %d LODs\n", minl - ti->minLevel);
         }
         ti->minLevel = tObj->BaseLevel = minl;
      }
   }
}
#endif

   fxTexGetInfo(tObj->Image[0][minl]->Width, tObj->Image[0][minl]->Height,
		&(FX_largeLodLog2(ti->info)), &(FX_aspectRatioLog2(ti->info)),
		&(ti->sScale), &(ti->tScale),
		NULL, NULL);

   if ((tObj->MinFilter != GL_NEAREST) && (tObj->MinFilter != GL_LINEAR))
      fxTexGetInfo(tObj->Image[0][maxl]->Width, tObj->Image[0][maxl]->Height,
		   &(FX_smallLodLog2(ti->info)), NULL,
		   NULL, NULL, NULL, NULL);
   else
      FX_smallLodLog2(ti->info) = FX_largeLodLog2(ti->info);

   /* [dBorca] this is necessary because of fxDDCompressedTexImage2D */
   if (ti->padded) {
      struct gl_texture_image *texImage = tObj->Image[0][minl];
      tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
      if (mml->wScale != 1 || mml->hScale != 1) {
         ti->sScale /= mml->wScale;
         ti->tScale /= mml->hScale;
      }
   }

   ti->baseLevelInternalFormat = tObj->Image[0][minl]->Format;

   ti->validated = GL_TRUE;

   ti->info.data = NULL;
}

/* [retro3dfx 0.1.88] RETROGL_EAGER_TEX=1: download a texture once its
 * specification is done instead of at the first fxSetupTexture that binds it -
 * which inside a timedemo is a frame. fxstatetex.h holds the decisions: WHEN
 * (the specification hooks in fxddtex.c only NOTE a texture, fxTMEagerNote;
 * it is decided about once the application moves on - another texture noted,
 * another bound, SwapBuffers: fxTMEagerFlush), WHETHER and WHERE
 * (fxst_eager_where). fxTMEagerLoad gathers the inputs and makes the same
 * fxTMMoveInTM the first bind would make, with the placement
 * fxSetupSingleTMU_NoLock would choose, and only into a free range that fits -
 * an eager download never evicts. lastTimeUsed and texBindNumber are not
 * touched, so the eviction order is the one binding made. Re-specification
 * still goes through fxTexInvalidate first (moved out, validated = FALSE),
 * exactly as before; the hooks only run after it. Off, nothing calls any of
 * this: every hook is `if (fxst_eager > 0)` at its call site. */
fxst_pending fxst_pend;

/* Mesa's own completeness rule, evaluated now without leaving a trace: it
 * writes Complete/_IsPowerOfTwo/_MaxLevel/_MaxLambda, which Mesa recomputes at
 * its next texture-state update (TexImage/TexParameter set Complete = FALSE);
 * they are put back so Mesa's state is exactly what it was. */
static GLboolean
fx_eager_complete(GLcontext * ctx, struct gl_texture_object *t)
{
   const GLboolean c0 = t->Complete, p0 = t->_IsPowerOfTwo;
   const GLint ml0 = t->_MaxLevel;
   const GLfloat mlam0 = t->_MaxLambda;
   GLboolean c;

   _mesa_test_texobj_completeness(ctx, t);
   c = t->Complete;
   t->Complete = c0;
   t->_IsPowerOfTwo = p0;
   t->_MaxLevel = ml0;
   t->_MaxLambda = mlam0;
   return c;
}

/* every mipmap level as fxst_eager_levels() (fxstatetex.h) wants it; that
 * picks the levels fxTexValidate + fxTMMoveInTM_NoLock read and fills
 * levels_ok / have_pixels / needs_rescale */
static void
fx_eager_levels(fxMesaContext fxMesa, struct gl_texture_object *t, fxst_eager_in *in)
{
   fxst_level lv[MAX_TEXTURE_LEVELS];
   int l;

   memset(lv, 0, sizeof(lv));
   for (l = 0; l < MAX_TEXTURE_LEVELS; l++) {
      const struct gl_texture_image *im = t->Image[0][l];
      if (!im)
         continue;
      lv[l].present = 1;
      lv[l].data = (im->Data != NULL);
      lv[l].max_log2 = (int) im->MaxLog2;
      if (im->DriverData) {
         const tfxMipMapLevel *mml = FX_MIPMAP_DATA(im);
         lv[l].driver_data = 1;
         lv[l].texels = mml->fxstTexels;
         lv[l].width = mml->width;
         lv[l].height = mml->height;
      }
   }
   fxst_eager_levels(in, lv, MAX_TEXTURE_LEVELS, t->BaseLevel, t->MaxLevel,
                     (t->MinFilter != GL_NEAREST) && (t->MinFilter != GL_LINEAR),
                     fxMesa->textureMaxLod, FX_RESCALE_BIG_TEXURES_HACK);
}

/* the largest free range a texture could take from this TMU's pool without an
 * eviction (fxTMFindStartAddr takes the first range that fits) */
static FxU32
fx_eager_room(fxMesaContext fxMesa, int tmu)
{
   const MemRange *r;
   FxU32 best = 0;

   if (fxMesa->HaveTexUma)
      tmu = FX_TMU0;
   for (r = fxMesa->tmFree[tmu]; r; r = r->next)
      if (r->endAddr - r->startAddr > best)
         best = r->endAddr - r->startAddr;
   return best;
}

/* the decision about one texture the application has finished specifying */
static void
fxTMEagerLoad(GLcontext * ctx, struct gl_texture_object *tObj)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti = (tObj && tObj->DriverData) ? fxTMGetTexInfo(tObj) : NULL;
   fxst_eager_in in;
   int where;

   if (fxst_eager <= 0 || !fxMesa || !fxMesa->glideContext || !ti)
      return;

   memset(&in, 0, sizeof(in));
   in.on = 1;
   in.target_ok = (tObj->Target == GL_TEXTURE_1D || tObj->Target == GL_TEXTURE_2D);
   in.resident = ti->isInTM;
   in.genmip = tObj->GenerateMipmap;
   in.lodblend = ti->LODblend;
   in.two_tmus = fxMesa->haveTwoTMUs;
   in.uma = fxMesa->HaveTexUma;
   /* the expensive inputs only once the cheap ones pass */
   if (in.target_ok && !in.resident && !in.genmip) {
      in.complete = fx_eager_complete(ctx, tObj);
      if (in.complete)
         fx_eager_levels(fxMesa, tObj, &in);
   }
   where = fxst_eager_gate(&in);
   if (where == 0) {
      /* what the first bind would do first: validate (fills ti->info). A
       * texture left validated but not resident is an ordinary state - an
       * eviction leaves every evicted texture that way. */
      fxTexValidate(ctx, tObj);
      in.size = grTexTextureMemRequired(GR_MIPMAPLEVELMASK_BOTH, &(ti->info));
      in.room0 = fx_eager_room(fxMesa, FX_TMU0);
      in.room1 = (fxMesa->haveTwoTMUs && !fxMesa->HaveTexUma)
                 ? fx_eager_room(fxMesa, FX_TMU1) : 0;
      where = fxst_eager_where(&in);
   }
   if (where < 0) {
      if (-where < FXST_EAGER_NREASON)
         fxst_eager_reason[-where]++;
      return;
   }
   fxTMMoveInTM(fxMesa, tObj, (where == FXST_EAGER_TMU1) ? FX_TMU1 : FX_TMU0);
   if (ti->isInTM) {
      fxst_eager_reason[0]++;
      fxst_eager_bytes += in.size;
   }
}

/* a specification hook (fxddtex.c) ran for tObj: it is pending now; a
 * different texture that was pending is decided about first */
void
fxTMEagerNote(GLcontext * ctx, struct gl_texture_object *tObj)
{
   struct gl_texture_object *prev;

   if (fxst_eager <= 0 || !tObj || !tObj->DriverData)
      return;
   prev = (struct gl_texture_object *) fxst_pend_note(&fxst_pend, tObj);
   if (prev)
      fxTMEagerLoad(ctx, prev);
}

/* glBindTexture(keep) (fxDDTexBind) or SwapBuffers (keep = NULL, fxapi.c):
 * decide about the pending texture unless it is the one being bound */
void
fxTMEagerFlush(GLcontext * ctx, struct gl_texture_object *keep)
{
   struct gl_texture_object *prev;

   if (fxst_eager <= 0)
      return;
   prev = (struct gl_texture_object *) fxst_pend_flush(&fxst_pend, keep);
   if (prev)
      fxTMEagerLoad(ctx, prev);
}

/* tObj is being downloaded by the lazy path (fxTMMoveInTM_NoLock) or deleted
 * (fxDDTexDel): forget it if it is pending */
void
fxTMEagerForget(struct gl_texture_object *tObj)
{
   if (fxst_eager > 0)
      fxst_pend_forget(&fxst_pend, tObj);
}

#if FX_DEBUG
static void
fxPrintUnitsMode(const char *msg, GLuint mode)
{
   fprintf(stderr,
	   "%s: (0x%x) %s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s\n",
	   msg,
	   mode,
	   (mode & FX_UM_E0_REPLACE) ? "E0_REPLACE, " : "",
	   (mode & FX_UM_E0_MODULATE) ? "E0_MODULATE, " : "",
	   (mode & FX_UM_E0_DECAL) ? "E0_DECAL, " : "",
	   (mode & FX_UM_E0_BLEND) ? "E0_BLEND, " : "",
	   (mode & FX_UM_E1_REPLACE) ? "E1_REPLACE, " : "",
	   (mode & FX_UM_E1_MODULATE) ? "E1_MODULATE, " : "",
	   (mode & FX_UM_E1_DECAL) ? "E1_DECAL, " : "",
	   (mode & FX_UM_E1_BLEND) ? "E1_BLEND, " : "",
	   (mode & FX_UM_E0_ALPHA) ? "E0_ALPHA, " : "",
	   (mode & FX_UM_E0_LUMINANCE) ? "E0_LUMINANCE, " : "",
	   (mode & FX_UM_E0_LUMINANCE_ALPHA) ? "E0_LUMINANCE_ALPHA, " : "",
	   (mode & FX_UM_E0_INTENSITY) ? "E0_INTENSITY, " : "",
	   (mode & FX_UM_E0_RGB) ? "E0_RGB, " : "",
	   (mode & FX_UM_E0_RGBA) ? "E0_RGBA, " : "",
	   (mode & FX_UM_E1_ALPHA) ? "E1_ALPHA, " : "",
	   (mode & FX_UM_E1_LUMINANCE) ? "E1_LUMINANCE, " : "",
	   (mode & FX_UM_E1_LUMINANCE_ALPHA) ? "E1_LUMINANCE_ALPHA, " : "",
	   (mode & FX_UM_E1_INTENSITY) ? "E1_INTENSITY, " : "",
	   (mode & FX_UM_E1_RGB) ? "E1_RGB, " : "",
	   (mode & FX_UM_E1_RGBA) ? "E1_RGBA, " : "",
	   (mode & FX_UM_COLOR_ITERATED) ? "COLOR_ITERATED, " : "",
	   (mode & FX_UM_COLOR_CONSTANT) ? "COLOR_CONSTANT, " : "",
	   (mode & FX_UM_ALPHA_ITERATED) ? "ALPHA_ITERATED, " : "",
	   (mode & FX_UM_ALPHA_CONSTANT) ? "ALPHA_CONSTANT, " : "");
}
#endif

static GLuint
fxGetTexSetConfiguration(GLcontext * ctx,
			 struct gl_texture_object *tObj0,
			 struct gl_texture_object *tObj1)
{
   GLuint unitsmode = 0;
   GLuint envmode = 0;
   GLuint ifmt = 0;

   if ((ctx->Light.ShadeModel == GL_SMOOTH) || 1 ||
       (ctx->Point.SmoothFlag) ||
       (ctx->Line.SmoothFlag) ||
       (ctx->Polygon.SmoothFlag)) unitsmode |= FX_UM_ALPHA_ITERATED;
   else
      unitsmode |= FX_UM_ALPHA_CONSTANT;

   if (ctx->Light.ShadeModel == GL_SMOOTH || 1)
      unitsmode |= FX_UM_COLOR_ITERATED;
   else
      unitsmode |= FX_UM_COLOR_CONSTANT;



   /* 
      OpenGL Feeds Texture 0 into Texture 1
      Glide Feeds Texture 1 into Texture 0
    */
   if (tObj0) {
      tfxTexInfo *ti0 = fxTMGetTexInfo(tObj0);

      switch (ti0->baseLevelInternalFormat) {
      case GL_ALPHA:
	 ifmt |= FX_UM_E0_ALPHA;
	 break;
      case GL_LUMINANCE:
	 ifmt |= FX_UM_E0_LUMINANCE;
	 break;
      case GL_LUMINANCE_ALPHA:
	 ifmt |= FX_UM_E0_LUMINANCE_ALPHA;
	 break;
      case GL_INTENSITY:
	 ifmt |= FX_UM_E0_INTENSITY;
	 break;
      case GL_RGB:
	 ifmt |= FX_UM_E0_RGB;
	 break;
      case GL_RGBA:
	 ifmt |= FX_UM_E0_RGBA;
	 break;
      }

      switch (ctx->Texture.Unit[0].EnvMode) {
      case GL_DECAL:
	 envmode |= FX_UM_E0_DECAL;
	 break;
      case GL_MODULATE:
	 envmode |= FX_UM_E0_MODULATE;
	 break;
      case GL_REPLACE:
	 envmode |= FX_UM_E0_REPLACE;
	 break;
      case GL_BLEND:
	 envmode |= FX_UM_E0_BLEND;
	 break;
      case GL_ADD:
	 envmode |= FX_UM_E0_ADD;
	 break;
      default:
	 /* do nothing */
	 break;
      }
   }

   if (tObj1) {
      tfxTexInfo *ti1 = fxTMGetTexInfo(tObj1);

      switch (ti1->baseLevelInternalFormat) {
      case GL_ALPHA:
	 ifmt |= FX_UM_E1_ALPHA;
	 break;
      case GL_LUMINANCE:
	 ifmt |= FX_UM_E1_LUMINANCE;
	 break;
      case GL_LUMINANCE_ALPHA:
	 ifmt |= FX_UM_E1_LUMINANCE_ALPHA;
	 break;
      case GL_INTENSITY:
	 ifmt |= FX_UM_E1_INTENSITY;
	 break;
      case GL_RGB:
	 ifmt |= FX_UM_E1_RGB;
	 break;
      case GL_RGBA:
	 ifmt |= FX_UM_E1_RGBA;
	 break;
      default:
	 /* do nothing */
	 break;
      }

      switch (ctx->Texture.Unit[1].EnvMode) {
      case GL_DECAL:
	 envmode |= FX_UM_E1_DECAL;
	 break;
      case GL_MODULATE:
	 envmode |= FX_UM_E1_MODULATE;
	 break;
      case GL_REPLACE:
	 envmode |= FX_UM_E1_REPLACE;
	 break;
      case GL_BLEND:
	 envmode |= FX_UM_E1_BLEND;
	 break;
      case GL_ADD:
	 envmode |= FX_UM_E1_ADD;
	 break;
      default:
	 /* do nothing */
	 break;
      }
   }

   unitsmode |= (ifmt | envmode);

#if FX_DEBUG
   if (TDFX_DEBUG & (VERBOSE_DRIVER | VERBOSE_TEXTURE))
      fxPrintUnitsMode("fxGetTexSetConfiguration", unitsmode);
#endif

   return unitsmode;
}

/************************************************************************/
/************************* Rendering Mode SetUp *************************/
/************************************************************************/

/************************* Single Texture Set ***************************/

static void
fxSetupSingleTMU_NoLock(fxMesaContext fxMesa, struct gl_texture_object *tObj,
                        GLuint unit /* [retro3dfx 0.1.106 I4] the GL unit tObj is bound to */)
{
   tfxTexInfo *ti = fxTMGetTexInfo(tObj);
   int tmu;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxSetupSingleTMU_NoLock(%p (%d))\n", (void *)tObj, tObj->Name);
   }

   ti->lastTimeUsed = fxMesa->texBindNumber;

   /* Make sure we're not loaded incorrectly */
   if (ti->isInTM) {
      if (ti->LODblend) {
	 if (ti->whichTMU != FX_TMU_SPLIT)
	    fxTMMoveOutTM(fxMesa, tObj);
      }
      else {
	 if (ti->whichTMU == FX_TMU_SPLIT)
	    fxTMMoveOutTM(fxMesa, tObj);
      }
   }

   /* Make sure we're loaded correctly */
   if (!ti->isInTM) {
      if (ti->LODblend)
	 fxTMMoveInTM_NoLock(fxMesa, tObj, FX_TMU_SPLIT);
      else {
	 if (fxMesa->haveTwoTMUs) {
            if (fxTMCheckStartAddr(fxMesa, FX_TMU0, ti)) {
	       fxTMMoveInTM_NoLock(fxMesa, tObj, FX_TMU0);
	    }
	    else {
	       fxTMMoveInTM_NoLock(fxMesa, tObj, FX_TMU1);
	    }
	 }
	 else
	    fxTMMoveInTM_NoLock(fxMesa, tObj, FX_TMU0);
      }
   }

   if (ti->LODblend && ti->whichTMU == FX_TMU_SPLIT) {
      /* broadcast */
      /* [retro3dfx 0.1.93] the DOT3 palette, or the real table back */
      if (!fxd3_palette_for_setup(fxMesa->glCtx, tObj, ti, GR_TMU0)
          && (ti->info.format == GR_TEXFMT_P_8)
	  && (!fxMesa->haveGlobalPaletteTexture)) {
	 if (TDFX_DEBUG & VERBOSE_DRIVER) {
	    fprintf(stderr, "fxSetupSingleTMU_NoLock: uploading texture palette\n");
	 }
	 grTexDownloadTable(ti->paltype, &(ti->palette));
      }

      grTexClampMode(GR_TMU0, ti->sClamp, ti->tClamp);
      grTexClampMode(GR_TMU1, ti->sClamp, ti->tClamp);
      grTexFilterMode(GR_TMU0, ti->minFilt, ti->maxFilt);
      grTexFilterMode(GR_TMU1, ti->minFilt, ti->maxFilt);
      grTexMipMapMode(GR_TMU0, ti->mmMode, ti->LODblend);
      grTexMipMapMode(GR_TMU1, ti->mmMode, ti->LODblend);

      /* [retro3dfx opt/lod-bias] A forced LOD bias, OFF by default since
       * voodoo-cleanroom 0.1.86. It was -0.5 (a sharpening bias for the Voodoo3
       * bilinear + nearest-mip path), and it cost the Voodoo 5 6000 fill: an
       * A/B/A on .124 (4 chips, 1024x768x32, vsync off, 2026-12-06) read RtCW
       * 52.5 / 63.6 / 52.2 fps and Quake III 94.0 / 97.5 / 94.1 with -0.5 / 0 /
       * -0.5. FX_LOD_BIAS=<value> still forces one, for whoever wants the old
       * sharpening.
       * [retro3dfx 0.1.106 I4] Both TMUs hold this one texture: both get its
       * unit's bias by the one rule (fxSetupLodBias) - the application's own
       * bias wins over a forced one, which up to 0.1.105 overwrote it here at
       * every setup. */
      fxSetupLodBias(fxMesa, GR_TMU0, unit);
      fxSetupLodBias(fxMesa, GR_TMU1, unit);

      grTexSource(GR_TMU0, ti->tm[FX_TMU0]->startAddr,
			    GR_MIPMAPLEVELMASK_ODD, &(ti->info));
      grTexSource(GR_TMU1, ti->tm[FX_TMU1]->startAddr,
			    GR_MIPMAPLEVELMASK_EVEN, &(ti->info));
   }
   else {
      if (ti->whichTMU == FX_TMU_BOTH)
	 tmu = FX_TMU0;
      else
	 tmu = ti->whichTMU;

      /* pointcast */
      /* [retro3dfx 0.1.93] the DOT3 palette, or the real table back */
      if (!fxd3_palette_for_setup(fxMesa->glCtx, tObj, ti, tmu)
          && (ti->info.format == GR_TEXFMT_P_8)
	  && (!fxMesa->haveGlobalPaletteTexture)) {
	 if (TDFX_DEBUG & VERBOSE_DRIVER) {
	    fprintf(stderr, "fxSetupSingleTMU_NoLock: uploading texture palette\n");
	 }
	 fxMesa->Glide.grTexDownloadTableExt(tmu, ti->paltype, &(ti->palette));
      }

      /* KW: The alternative is to do the download to the other tmu.  If
       * we get to this point, I think it means we are thrashing the
       * texture memory, so perhaps it's not a good idea.  
       */
      if (ti->LODblend && (TDFX_DEBUG & VERBOSE_DRIVER)) {
	 fprintf(stderr, "fxSetupSingleTMU_NoLock: not blending texture - only one tmu\n");
      }

      grTexClampMode(tmu, ti->sClamp, ti->tClamp);
      grTexFilterMode(tmu, ti->minFilt, ti->maxFilt);
      grTexMipMapMode(tmu, ti->mmMode, FXFALSE);

      /* [retro3dfx opt/lod-bias] the forced bias on the active TMU, OFF by
       * default since 0.1.86 (see the split block above for why).
       * [retro3dfx 0.1.106 I4] by the one rule, as the split block */
      fxSetupLodBias(fxMesa, tmu, unit);

      grTexSource(tmu, ti->tm[tmu]->startAddr, GR_MIPMAPLEVELMASK_BOTH, &(ti->info));
   }
}

static void
fxSelectSingleTMUSrc_NoLock(fxMesaContext fxMesa, GLint tmu, FxBool LODblend)
{
   struct tdfx_texcombine tex0, tex1;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxSelectSingleTMUSrc_NoLock(%d, %d)\n", tmu, LODblend);
   }

   tex0.InvertRGB     = FXFALSE;
   tex0.InvertAlpha   = FXFALSE;
   tex1.InvertRGB     = FXFALSE;
   tex1.InvertAlpha   = FXFALSE;

   if (LODblend) {
      tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND;
      tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE_MINUS_LOD_FRACTION;
      tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND;
      tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE_MINUS_LOD_FRACTION;

      tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
      tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
      tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
      tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

      fxMesa->tmuSrc = FX_TMU_SPLIT;
   }
   else {
      if (tmu != FX_TMU1) {
         tex0.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
         tex0.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex0.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
         tex0.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

         tex1.FunctionRGB   = GR_COMBINE_FUNCTION_ZERO;
         tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex1.FunctionAlpha = GR_COMBINE_FUNCTION_ZERO;
         tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

	 fxMesa->tmuSrc = FX_TMU0;
      }
      else {
         tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

	 /* correct values to set TMU0 in passthrough mode */
         tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND;
         tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE;
         tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND;
         tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE;

	 fxMesa->tmuSrc = FX_TMU1;
      }
   }

   fx_sh_grTexCombine(GR_TMU0,
                tex0.FunctionRGB,
                tex0.FactorRGB,
                tex0.FunctionAlpha,
                tex0.FactorAlpha,
                tex0.InvertRGB,
                tex0.InvertAlpha);
   if (fxMesa->haveTwoTMUs) {
      fx_sh_grTexCombine(GR_TMU1,
                   tex1.FunctionRGB,
                   tex1.FactorRGB,
                   tex1.FunctionAlpha,
                   tex1.FactorAlpha,
                   tex1.InvertRGB,
                   tex1.InvertAlpha);
   }
}

static void
fxSetupTextureSingleTMU_NoLock(GLcontext * ctx, GLuint textureset)
{
   fxp_single_calls++;
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct tdfx_combine alphaComb, colorComb;
   GrCombineLocal_t localc, locala;
   GLuint unitsmode;
   GLint ifmt;
   tfxTexInfo *ti;
   struct gl_texture_object *tObj = ctx->Texture.Unit[textureset]._Current;
   int tmu;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxSetupTextureSingleTMU_NoLock(%d)\n", textureset);
   }

   ti = fxTMGetTexInfo(tObj);

   fxTexValidate(ctx, tObj);

   fxSetupSingleTMU_NoLock(fxMesa, tObj, textureset);

   if (ti->whichTMU == FX_TMU_BOTH)
      tmu = FX_TMU0;
   else
      tmu = ti->whichTMU;
   if (fxMesa->tmuSrc != tmu)
      fxSelectSingleTMUSrc_NoLock(fxMesa, tmu, ti->LODblend);

   if (textureset == 0 || !fxMesa->haveTwoTMUs)
      unitsmode = fxGetTexSetConfiguration(ctx, tObj, NULL);
   else
      unitsmode = fxGetTexSetConfiguration(ctx, NULL, tObj);

/*    if(fxMesa->lastUnitsMode==unitsmode) */
/*      return; */

   fxMesa->lastUnitsMode = unitsmode;

   fxMesa->stw_hint_state = 0;
   FX_grHints_NoLock(GR_HINT_STWHINT, 0);

   ifmt = ti->baseLevelInternalFormat;

   if (unitsmode & FX_UM_ALPHA_ITERATED)
      locala = GR_COMBINE_LOCAL_ITERATED;
   else
      locala = GR_COMBINE_LOCAL_CONSTANT;

   if (unitsmode & FX_UM_COLOR_ITERATED)
      localc = GR_COMBINE_LOCAL_ITERATED;
   else
      localc = GR_COMBINE_LOCAL_CONSTANT;

   if (TDFX_DEBUG & (VERBOSE_DRIVER | VERBOSE_TEXTURE))
      fprintf(stderr, "fxSetupTextureSingleTMU_NoLock: envmode is %s\n",
	      _mesa_lookup_enum_by_nr(ctx->Texture.Unit[textureset].EnvMode));

   alphaComb.Local    = locala;
   alphaComb.Invert   = FXFALSE;
   colorComb.Local    = localc;
   colorComb.Invert   = FXFALSE;

   switch (ctx->Texture.Unit[textureset].EnvMode) {
   case GL_DECAL:
      alphaComb.Function = GR_COMBINE_FUNCTION_LOCAL;
      alphaComb.Factor   = GR_COMBINE_FACTOR_NONE;
      alphaComb.Other    = GR_COMBINE_OTHER_NONE;

      colorComb.Function = GR_COMBINE_FUNCTION_BLEND;
      colorComb.Factor   = GR_COMBINE_FACTOR_TEXTURE_ALPHA;
      colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      break;
   case GL_MODULATE:
      alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
      alphaComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
      alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;

      if (ifmt == GL_ALPHA) {
         colorComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         colorComb.Factor   = GR_COMBINE_FACTOR_NONE;
         colorComb.Other    = GR_COMBINE_OTHER_NONE;
      } else {
         colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         colorComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
         colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      }
      break;
   case GL_BLEND:
      if (ifmt == GL_LUMINANCE || ifmt == GL_RGB) {
         /* Av = Af */
         alphaComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         alphaComb.Factor   = GR_COMBINE_FACTOR_NONE;
         alphaComb.Other    = GR_COMBINE_OTHER_NONE;
      }
      else if (ifmt == GL_INTENSITY) {
         /* Av = Af * (1 - It) + Ac * It */
         alphaComb.Function = GR_COMBINE_FUNCTION_BLEND;
         alphaComb.Factor   = GR_COMBINE_FACTOR_TEXTURE_ALPHA;
         alphaComb.Other    = GR_COMBINE_OTHER_CONSTANT;
      }
      else {
         /* Av = Af * At */
         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         alphaComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
         alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      }

      if (ifmt == GL_ALPHA) {
         colorComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         colorComb.Factor   = GR_COMBINE_FACTOR_NONE;
         colorComb.Other    = GR_COMBINE_OTHER_NONE;
      } else {
         if (fxMesa->type >= GR_SSTTYPE_Voodoo2) {
            colorComb.Function = GR_COMBINE_FUNCTION_BLEND;
            colorComb.Factor   = GR_COMBINE_FACTOR_TEXTURE_RGB;
            colorComb.Other    = GR_COMBINE_OTHER_CONSTANT;
         } else if (ifmt == GL_INTENSITY) {
            /* just a hack: RGB == ALPHA */
            colorComb.Function = GR_COMBINE_FUNCTION_BLEND;
            colorComb.Factor   = GR_COMBINE_FACTOR_TEXTURE_ALPHA;
            colorComb.Other    = GR_COMBINE_OTHER_CONSTANT;
         } else {
            /* Only Voodoo^2 can GL_BLEND (GR_COMBINE_FACTOR_TEXTURE_RGB)
             * These settings assume that the TexEnv color is black and
             * incoming fragment color is white.
             */
            colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
            colorComb.Factor   = GR_COMBINE_FACTOR_ONE;
            colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
            colorComb.Invert   = FXTRUE;
            _mesa_problem(NULL, "can't GL_BLEND with SST1");
         }
      }

      grConstantColorValue(
         (((GLuint)(ctx->Texture.Unit[textureset].EnvColor[0] * 255.0f))      ) |
         (((GLuint)(ctx->Texture.Unit[textureset].EnvColor[1] * 255.0f)) <<  8) |
         (((GLuint)(ctx->Texture.Unit[textureset].EnvColor[2] * 255.0f)) << 16) |
         (((GLuint)(ctx->Texture.Unit[textureset].EnvColor[3] * 255.0f)) << 24));
      break;
   case GL_REPLACE:
      if ((ifmt == GL_RGB) || (ifmt == GL_LUMINANCE)) {
         alphaComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         alphaComb.Factor   = GR_COMBINE_FACTOR_NONE;
         alphaComb.Other    = GR_COMBINE_OTHER_NONE;
      } else {
         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         alphaComb.Factor   = GR_COMBINE_FACTOR_ONE;
         alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      }

      if (ifmt == GL_ALPHA) {
         colorComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         colorComb.Factor   = GR_COMBINE_FACTOR_NONE;
         colorComb.Other    = GR_COMBINE_OTHER_NONE;
      } else {
         colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         colorComb.Factor   = GR_COMBINE_FACTOR_ONE;
         colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      }
      break;
   case GL_ADD:
      if (ifmt == GL_ALPHA ||
          ifmt == GL_LUMINANCE_ALPHA ||
          ifmt == GL_RGBA) {
         /* product of texel and fragment alpha */
         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         alphaComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
         alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      }
      else if (ifmt == GL_LUMINANCE || ifmt == GL_RGB) {
         /* fragment alpha is unchanged */
         alphaComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         alphaComb.Factor   = GR_COMBINE_FACTOR_NONE;
         alphaComb.Other    = GR_COMBINE_OTHER_NONE;
      }
      else {
         /* sum of texel and fragment alpha */
         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
         alphaComb.Factor   = GR_COMBINE_FACTOR_ONE;
         alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      }

      if (ifmt == GL_ALPHA) {
         /* rgb unchanged */
         colorComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         colorComb.Factor   = GR_COMBINE_FACTOR_NONE;
         colorComb.Other    = GR_COMBINE_OTHER_NONE;
      }
      else {
         /* sum of texel and fragment rgb */
         colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
         colorComb.Factor   = GR_COMBINE_FACTOR_ONE;
         colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      }
      break;
   default:
      if (TDFX_DEBUG & VERBOSE_DRIVER) {
	 fprintf(stderr, "fxSetupTextureSingleTMU_NoLock: %x Texture.EnvMode not yet supported\n",
		 ctx->Texture.Unit[textureset].EnvMode);
      }
      /* [0.1.110-c36] no combine sent: the one in force stays, and so does
       * what fxRunPipeline knows about it */
      fxMesa->c36cur = fxMesa->c36prev;
      return;
   }

   grAlphaCombine(alphaComb.Function,
                  alphaComb.Factor,
                  alphaComb.Local,
                  alphaComb.Other,
                  alphaComb.Invert);
   grColorCombine(colorComb.Function,
                  colorComb.Factor,
                  colorComb.Local,
                  colorComb.Other,
                  colorComb.Invert);
}

#if 00
static void
fxSetupTextureSingleTMU(GLcontext * ctx, GLuint textureset)
{
   BEGIN_BOARD_LOCK();
   fxSetupTextureSingleTMU_NoLock(ctx, textureset);
   END_BOARD_LOCK();
}
#endif


/************************* Double Texture Set ***************************/

static void
fxSetupDoubleTMU_NoLock(fxMesaContext fxMesa,
			struct gl_texture_object *tObj0,
			struct gl_texture_object *tObj1,
			GLuint unit0, GLuint unit1 /* [retro3dfx 0.1.106 I4] the GL units tObj0 and tObj1 are bound to */)
{
#define T0_NOT_IN_TMU  0x01
#define T1_NOT_IN_TMU  0x02
#define T0_IN_TMU0     0x04
#define T1_IN_TMU0     0x08
#define T0_IN_TMU1     0x10
#define T1_IN_TMU1     0x20

   tfxTexInfo *ti0 = fxTMGetTexInfo(tObj0);
   tfxTexInfo *ti1 = fxTMGetTexInfo(tObj1);
   GLuint tstate = 0;
   int tmu0 = 0, tmu1 = 1;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxSetupDoubleTMU_NoLock(...)\n");
   }

   /* We shouldn't need to do this. There is something wrong with
      mutlitexturing when the TMUs are swapped. So, we're forcing
      them to always be loaded correctly. !!! */
   if (ti0->whichTMU == FX_TMU1)
      fxTMMoveOutTM_NoLock(fxMesa, tObj0);
   if (ti1->whichTMU == FX_TMU0)
      fxTMMoveOutTM_NoLock(fxMesa, tObj1);

   if (ti0->isInTM) {
      switch (ti0->whichTMU) {
      case FX_TMU0:
	 tstate |= T0_IN_TMU0;
	 break;
      case FX_TMU1:
	 tstate |= T0_IN_TMU1;
	 break;
      case FX_TMU_BOTH:
	 tstate |= T0_IN_TMU0 | T0_IN_TMU1;
	 break;
      case FX_TMU_SPLIT:
	 tstate |= T0_NOT_IN_TMU;
	 break;
      }
   }
   else
      tstate |= T0_NOT_IN_TMU;

   if (ti1->isInTM) {
      switch (ti1->whichTMU) {
      case FX_TMU0:
	 tstate |= T1_IN_TMU0;
	 break;
      case FX_TMU1:
	 tstate |= T1_IN_TMU1;
	 break;
      case FX_TMU_BOTH:
	 tstate |= T1_IN_TMU0 | T1_IN_TMU1;
	 break;
      case FX_TMU_SPLIT:
	 tstate |= T1_NOT_IN_TMU;
	 break;
      }
   }
   else
      tstate |= T1_NOT_IN_TMU;

   ti0->lastTimeUsed = fxMesa->texBindNumber;
   ti1->lastTimeUsed = fxMesa->texBindNumber;

   /* Move texture maps into TMUs */

   if (!(((tstate & T0_IN_TMU0) && (tstate & T1_IN_TMU1)) ||
	 ((tstate & T0_IN_TMU1) && (tstate & T1_IN_TMU0)))) {
      if (tObj0 == tObj1)
	 fxTMMoveInTM_NoLock(fxMesa, tObj1, FX_TMU_BOTH);
      else {
	 /* Find the minimal way to correct the situation */
	 if ((tstate & T0_IN_TMU0) || (tstate & T1_IN_TMU1)) {
	    /* We have one in the standard order, setup the other */
	    if (tstate & T0_IN_TMU0) {	/* T0 is in TMU0, put T1 in TMU1 */
	       fxTMMoveInTM_NoLock(fxMesa, tObj1, FX_TMU1);
	    }
	    else {
	       fxTMMoveInTM_NoLock(fxMesa, tObj0, FX_TMU0);
	    }
	    /* tmu0 and tmu1 are setup */
	 }
	 else if ((tstate & T0_IN_TMU1) || (tstate & T1_IN_TMU0)) {
	    /* we have one in the reverse order, setup the other */
	    if (tstate & T1_IN_TMU0) {	/* T1 is in TMU0, put T0 in TMU1 */
	       fxTMMoveInTM_NoLock(fxMesa, tObj0, FX_TMU1);
	    }
	    else {
	       fxTMMoveInTM_NoLock(fxMesa, tObj1, FX_TMU0);
	    }
	    tmu0 = 1;
	    tmu1 = 0;
	 }
	 else {			/* Nothing is loaded */
	    fxTMMoveInTM_NoLock(fxMesa, tObj0, FX_TMU0);
	    fxTMMoveInTM_NoLock(fxMesa, tObj1, FX_TMU1);
	    /* tmu0 and tmu1 are setup */
	 }
      }
   }

   /* [dBorca] Hack alert:
    * we put these in reverse order, so that if we can't
    * do _REAL_ pointcast, the TMU0 table gets broadcasted
    */
   /* [retro3dfx 0.1.93] a DOT3 palette left in the table goes (a DOT3 draw
    * never takes this two-TMU path: its unit 1 is a cube map) */
   if (fxMesa->d3palInHw) {
      fxd3_palette_for_setup(fxMesa->glCtx, tObj0, ti0, ti0->whichTMU);
      fxd3_palette_for_setup(fxMesa->glCtx, tObj1, ti1, ti1->whichTMU);
   }
   if (!fxMesa->haveGlobalPaletteTexture) {
      /* pointcast */
      if (ti1->info.format == GR_TEXFMT_P_8) {
	 if (TDFX_DEBUG & VERBOSE_DRIVER) {
	    fprintf(stderr, "fxSetupDoubleTMU_NoLock: uploading texture palette for TMU1\n");
	 }
	 fxMesa->Glide.grTexDownloadTableExt(ti1->whichTMU, ti1->paltype, &(ti1->palette));
      }
      if (ti0->info.format == GR_TEXFMT_P_8) {
	 if (TDFX_DEBUG & VERBOSE_DRIVER) {
	    fprintf(stderr, "fxSetupDoubleTMU_NoLock: uploading texture palette for TMU0\n");
	 }
	 fxMesa->Glide.grTexDownloadTableExt(ti0->whichTMU, ti0->paltype, &(ti0->palette));
      }
   }

   grTexSource(tmu0, ti0->tm[tmu0]->startAddr,
			 GR_MIPMAPLEVELMASK_BOTH, &(ti0->info));
   grTexClampMode(tmu0, ti0->sClamp, ti0->tClamp);
   grTexFilterMode(tmu0, ti0->minFilt, ti0->maxFilt);
   grTexMipMapMode(tmu0, ti0->mmMode, FXFALSE);
   /* [retro3dfx 0.1.106 I4] each TMU its own unit's bias, by the rule the
    * single-texture setup uses. Up to 0.1.105 this path wrote none: a
    * multitextured pass kept whatever the last write had left. */
   fxSetupLodBias(fxMesa, tmu0, unit0);

   grTexSource(tmu1, ti1->tm[tmu1]->startAddr,
			 GR_MIPMAPLEVELMASK_BOTH, &(ti1->info));
   grTexClampMode(tmu1, ti1->sClamp, ti1->tClamp);
   grTexFilterMode(tmu1, ti1->minFilt, ti1->maxFilt);
   grTexMipMapMode(tmu1, ti1->mmMode, FXFALSE);
   fxSetupLodBias(fxMesa, tmu1, unit1);

#undef T0_NOT_IN_TMU
#undef T1_NOT_IN_TMU
#undef T0_IN_TMU0
#undef T1_IN_TMU0
#undef T0_IN_TMU1
#undef T1_IN_TMU1
}

static void
fxSetupTextureDoubleTMU_NoLock(GLcontext * ctx)
{
   fxp_dbl_calls++;
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct tdfx_combine alphaComb, colorComb;
   struct tdfx_texcombine tex0, tex1;
   GrCombineLocal_t localc, locala;
   tfxTexInfo *ti0, *ti1;
   struct gl_texture_object *tObj0 = ctx->Texture.Unit[1]._Current;
   struct gl_texture_object *tObj1 = ctx->Texture.Unit[0]._Current;
   GLuint envmode, ifmt, unitsmode;
   int tmu0 = 0, tmu1 = 1;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxSetupTextureDoubleTMU_NoLock(...)\n");
   }

   ti0 = fxTMGetTexInfo(tObj0);
   fxTexValidate(ctx, tObj0);

   ti1 = fxTMGetTexInfo(tObj1);
   fxTexValidate(ctx, tObj1);

   fxSetupDoubleTMU_NoLock(fxMesa, tObj0, tObj1, 1, 0);   /* tObj0 = unit 1's, tObj1 = unit 0's */

   unitsmode = fxGetTexSetConfiguration(ctx, tObj0, tObj1);

/*    if(fxMesa->lastUnitsMode==unitsmode) */
/*      return; */

   fxMesa->lastUnitsMode = unitsmode;

   fxMesa->stw_hint_state |= GR_STWHINT_ST_DIFF_TMU1;
   FX_grHints_NoLock(GR_HINT_STWHINT, fxMesa->stw_hint_state);

   envmode = unitsmode & FX_UM_E_ENVMODE;
   ifmt = unitsmode & FX_UM_E_IFMT;

   if (unitsmode & FX_UM_ALPHA_ITERATED)
      locala = GR_COMBINE_LOCAL_ITERATED;
   else
      locala = GR_COMBINE_LOCAL_CONSTANT;

   if (unitsmode & FX_UM_COLOR_ITERATED)
      localc = GR_COMBINE_LOCAL_ITERATED;
   else
      localc = GR_COMBINE_LOCAL_CONSTANT;

   /* [retro3dfx 0.1.110-c36 candidate] RETROGL_C36: fxRunPipeline found this
    * draw's colours all one value, and nothing else reads the constant
    * register (fxc36.h fxc36_eligible): the local colour and alpha are that
    * constant, set below - the colour combine no longer reads the iterated
    * colour, so Glide sends no PARGB */
   if (fxMesa->c36arm) {
      locala = GR_COMBINE_LOCAL_CONSTANT;
      localc = GR_COMBINE_LOCAL_CONSTANT;
   }


   if (TDFX_DEBUG & (VERBOSE_DRIVER | VERBOSE_TEXTURE))
      fprintf(stderr, "fxSetupTextureDoubleTMU_NoLock: envmode is %s/%s\n",
	      _mesa_lookup_enum_by_nr(ctx->Texture.Unit[0].EnvMode),
	      _mesa_lookup_enum_by_nr(ctx->Texture.Unit[1].EnvMode));


   if ((ti0->whichTMU == FX_TMU1) || (ti1->whichTMU == FX_TMU0)) {
      tmu0 = 1;
      tmu1 = 0;
   }
   fxMesa->tmuSrc = FX_TMU_BOTH;

   tex0.InvertRGB     = FXFALSE;
   tex0.InvertAlpha   = FXFALSE;
   tex1.InvertRGB     = FXFALSE;
   tex1.InvertAlpha   = FXFALSE;
   alphaComb.Local    = locala;
   alphaComb.Invert   = FXFALSE;
   colorComb.Local    = localc;
   colorComb.Invert   = FXFALSE;

   switch (envmode) {
   case (FX_UM_E0_MODULATE | FX_UM_E1_MODULATE):
      {
	 GLboolean isalpha[FX_NUM_TMU];

	 isalpha[tmu0] = (ti0->baseLevelInternalFormat == GL_ALPHA);
	 isalpha[tmu1] = (ti1->baseLevelInternalFormat == GL_ALPHA);

	 if (isalpha[FX_TMU1]) {
            tex1.FunctionRGB   = GR_COMBINE_FUNCTION_ZERO;
            tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
            tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
            tex1.InvertRGB     = FXTRUE;
	 } else {
            tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
            tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
         }

	 if (isalpha[FX_TMU0]) {
            tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND_OTHER;
            tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE;
            tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND_OTHER;
            tex0.FactorAlpha   = GR_COMBINE_FACTOR_LOCAL;
	 } else {
            tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND_OTHER;
            tex0.FactorRGB     = GR_COMBINE_FACTOR_LOCAL;
            tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND_OTHER;
            tex0.FactorAlpha   = GR_COMBINE_FACTOR_LOCAL;
         }

         colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         colorComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
         colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;

         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         alphaComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
         alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
	 break;
      }
   case (FX_UM_E0_REPLACE | FX_UM_E1_BLEND):	/* Only for GLQuake */
      if (tmu0 == FX_TMU1) {
         tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
         tex1.InvertRGB     = FXTRUE;

         tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorRGB     = GR_COMBINE_FACTOR_LOCAL;
         tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorAlpha   = GR_COMBINE_FACTOR_LOCAL;
      }
      else {
         tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

         tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE_MINUS_LOCAL;
         tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE_MINUS_LOCAL;
      }

      alphaComb.Function = GR_COMBINE_FUNCTION_LOCAL;
      alphaComb.Factor   = GR_COMBINE_FACTOR_NONE;
      alphaComb.Other    = GR_COMBINE_OTHER_NONE;

      colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
      colorComb.Factor   = GR_COMBINE_FACTOR_ONE;
      colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      break;
   case (FX_UM_E0_REPLACE | FX_UM_E1_MODULATE):	/* Quake 2 and 3 */
      if (tmu1 == FX_TMU1) {
         tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex1.FunctionAlpha = GR_COMBINE_FUNCTION_ZERO;
         tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
         tex1.InvertAlpha   = FXTRUE;

         tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorRGB     = GR_COMBINE_FACTOR_LOCAL;
         tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorAlpha   = GR_COMBINE_FACTOR_LOCAL;
      }
      else {
         tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
         tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

         tex0.FunctionRGB   = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorRGB     = GR_COMBINE_FACTOR_LOCAL;
         tex0.FunctionAlpha = GR_COMBINE_FUNCTION_BLEND_OTHER;
         tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE;
      }

      if (ti0->baseLevelInternalFormat == GL_RGB) {
         alphaComb.Function = GR_COMBINE_FUNCTION_LOCAL;
         alphaComb.Factor   = GR_COMBINE_FACTOR_NONE;
         alphaComb.Other    = GR_COMBINE_OTHER_NONE;
      } else {
         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         alphaComb.Factor   = GR_COMBINE_FACTOR_ONE;
         alphaComb.Other    = GR_COMBINE_OTHER_NONE;
      }

      colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
      colorComb.Factor   = GR_COMBINE_FACTOR_ONE;
      colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
      break;


   case (FX_UM_E0_MODULATE | FX_UM_E1_ADD):	/* Quake 3 Sky */
      {
	 GLboolean isalpha[FX_NUM_TMU];

	 isalpha[tmu0] = (ti0->baseLevelInternalFormat == GL_ALPHA);
	 isalpha[tmu1] = (ti1->baseLevelInternalFormat == GL_ALPHA);

	 if (isalpha[FX_TMU1]) {
            tex1.FunctionRGB   = GR_COMBINE_FUNCTION_ZERO;
            tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
            tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
            tex1.InvertRGB     = FXTRUE;
	 } else {
            tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
            tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
         }

	 if (isalpha[FX_TMU0]) {
            tex0.FunctionRGB   = GR_COMBINE_FUNCTION_SCALE_OTHER;
            tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE;
            tex0.FunctionAlpha = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
            tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE;
	 } else {
            tex0.FunctionRGB   = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
            tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE;
            tex0.FunctionAlpha = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
            tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE;
         }

         colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         colorComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
         colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;

         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         alphaComb.Factor   = GR_COMBINE_FACTOR_LOCAL;
         alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
	 break;
      }

   case (FX_UM_E0_REPLACE | FX_UM_E1_ADD):	/* Vulpine Sky */
      {
	 GLboolean isalpha[FX_NUM_TMU];

	 isalpha[tmu0] = (ti0->baseLevelInternalFormat == GL_ALPHA);
	 isalpha[tmu1] = (ti1->baseLevelInternalFormat == GL_ALPHA);

	 if (isalpha[FX_TMU1]) {
            tex1.FunctionRGB   = GR_COMBINE_FUNCTION_ZERO;
            tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
            tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
            tex1.InvertRGB     = FXTRUE;
	 } else {
            tex1.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
            tex1.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
            tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;
         }

	 if (isalpha[FX_TMU0]) {
            tex0.FunctionRGB   = GR_COMBINE_FUNCTION_SCALE_OTHER;
            tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE;
            tex0.FunctionAlpha = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
            tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE;
	 } else {
            tex0.FunctionRGB   = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
            tex0.FactorRGB     = GR_COMBINE_FACTOR_ONE;
            tex0.FunctionAlpha = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL;
            tex0.FactorAlpha   = GR_COMBINE_FACTOR_ONE;
         }

         colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         colorComb.Factor   = GR_COMBINE_FACTOR_ONE;
         colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;

         alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
         alphaComb.Factor   = GR_COMBINE_FACTOR_ONE;
         alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
	 break;
      }

   case (FX_UM_E0_MODULATE | FX_UM_E1_REPLACE): /* Homeworld2 */
      {
         tex1.FunctionRGB   = GR_COMBINE_FUNCTION_ZERO;
         tex1.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex1.FunctionAlpha = GR_COMBINE_FUNCTION_ZERO;
         tex1.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

         tex0.FunctionRGB   = GR_COMBINE_FUNCTION_LOCAL;
         tex0.FactorRGB     = GR_COMBINE_FACTOR_NONE;
         tex0.FunctionAlpha = GR_COMBINE_FUNCTION_LOCAL;
         tex0.FactorAlpha   = GR_COMBINE_FACTOR_NONE;

         if (ifmt & (FX_UM_E0_RGB | FX_UM_E0_LUMINANCE)) {
            alphaComb.Function = GR_COMBINE_FUNCTION_LOCAL;
            alphaComb.Factor   = GR_COMBINE_FACTOR_NONE;
            alphaComb.Other    = GR_COMBINE_OTHER_NONE;
         } else {
            alphaComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
            alphaComb.Factor   = GR_COMBINE_FACTOR_ONE;
            alphaComb.Other    = GR_COMBINE_OTHER_TEXTURE;
         }

         if (ifmt & FX_UM_E0_ALPHA) {
            colorComb.Function = GR_COMBINE_FUNCTION_LOCAL;
            colorComb.Factor   = GR_COMBINE_FACTOR_NONE;
            colorComb.Other    = GR_COMBINE_OTHER_NONE;
         } else {
            colorComb.Function = GR_COMBINE_FUNCTION_SCALE_OTHER;
            colorComb.Factor   = GR_COMBINE_FACTOR_ONE;
            colorComb.Other    = GR_COMBINE_OTHER_TEXTURE;
         }
         break;
      }
   default:
      fprintf(stderr, "fxSetupTextureDoubleTMU_NoLock: Unexpected dual texture mode encountered\n");
      fxMesa->c36cur = fxMesa->c36prev;   /* [0.1.110-c36] no combine sent */
      return;
   }

   grAlphaCombine(alphaComb.Function,
                  alphaComb.Factor,
                  alphaComb.Local,
                  alphaComb.Other,
                  alphaComb.Invert);
   grColorCombine(colorComb.Function,
                  colorComb.Factor,
                  colorComb.Local,
                  colorComb.Other,
                  colorComb.Invert);
   fx_sh_grTexCombine(GR_TMU0,
                tex0.FunctionRGB,
                tex0.FactorRGB,
                tex0.FunctionAlpha,
                tex0.FactorAlpha,
                tex0.InvertRGB,
                tex0.InvertAlpha);
   fx_sh_grTexCombine(GR_TMU1,
                tex1.FunctionRGB,
                tex1.FactorRGB,
                tex1.FunctionAlpha,
                tex1.FactorAlpha,
                tex1.InvertRGB,
                tex1.InvertAlpha);
   /* [retro3dfx 0.1.110-c36 candidate] the constant the local colour reads.
    * Nothing else on this path uses the register: GL_BLEND (the one
    * environment that does, FX_UM_E0_REPLACE | FX_UM_E1_BLEND) is never
    * eligible */
   if (fxMesa->c36arm) {
      grConstantColorValue(fxMesa->c36armval);
      fxMesa->c36cur = 1;
      fxMesa->c36val = fxMesa->c36armval;
      fxMesa->c36tmu = -1;
      fxc36_chosen++;
   }
}

/* [retro3dfx 0.1.110-c36 candidate] RETROGL_C36: the constant in force, a
 * draw of another constant colour - only the register the combine reads is
 * rewritten (fxtris.c fxc36_pre, FXC36_REVALUE): no combine, no texture setup */
void
fxc36Revalue(fxMesaContext fxMesa, GLuint abgr)
{
   if (fxMesa->c36tmu < 0)
      grConstantColorValue(abgr);
   else
      fx_sh_grConstantColorValueExt(fxMesa, (GrChipID_t) fxMesa->c36tmu, abgr);
   fxMesa->c36val = abgr;
   fxc36_revalued++;
}

/************************* No Texture ***************************/

static void
fxSetupTextureNone_NoLock(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrCombineLocal_t localc, locala;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxSetupTextureNone_NoLock(...)\n");
   }

   if ((ctx->Light.ShadeModel == GL_SMOOTH) || 1 ||
       (ctx->Point.SmoothFlag) ||
       (ctx->Line.SmoothFlag) ||
       (ctx->Polygon.SmoothFlag)) locala = GR_COMBINE_LOCAL_ITERATED;
   else
      locala = GR_COMBINE_LOCAL_CONSTANT;

   if (ctx->Light.ShadeModel == GL_SMOOTH || 1)
      localc = GR_COMBINE_LOCAL_ITERATED;
   else
      localc = GR_COMBINE_LOCAL_CONSTANT;

   grAlphaCombine(GR_COMBINE_FUNCTION_LOCAL,
                  GR_COMBINE_FACTOR_NONE,
                  locala,
                  GR_COMBINE_OTHER_NONE,
                  FXFALSE);

   grColorCombine(GR_COMBINE_FUNCTION_LOCAL,
                  GR_COMBINE_FACTOR_NONE,
                  localc,
                  GR_COMBINE_OTHER_NONE,
                  FXFALSE);

   fxMesa->lastUnitsMode = FX_UM_NONE;
}

#include "fxnvsetup.h"   /* [0.1.107-nv10] S3: the NV kinds' setup, P2's combine */
#include "fxsetup.h"

/* [retro3dfx 0.1.107-nv10 candidate] GL_NV_register_combiners, S1 (fxnv10.h
 * fxnv_s1_fallback): a draw under combiners that writes no R, G or B is drawn
 * untextured with source alpha 0 under the game's own blend - ONE, ZERO writes
 * 0, DST_ALPHA, ZERO gives 0, DST_ALPHA, SRC_ALPHA gives 0: the light adds
 * nothing for that surface. The colour is the iterated one (not written). */
static void
fxSetupTextureNvZero_NoLock(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (fxMesa->HaveCmbExt) {
      /* colour, (A + B) * C + D: (ITRGB + 0) * (1 - 0) + 0, the iterated colour */
      fx_sh_grColorCombineExt(fxMesa, GR_CMBX_ITRGB, GR_FUNC_MODE_X,
                              GR_CMBX_ZERO, GR_FUNC_MODE_ZERO,
                              GR_CMBX_ZERO, FXTRUE, GR_CMBX_ZERO, FXFALSE, 0, FXFALSE);
      /* alpha, (A + B) * C + D: (0 + 0) * 0 + 0 = 0, source alpha 0 */
      fx_sh_grAlphaCombineExt(fxMesa, GR_CMBX_ZERO, GR_FUNC_MODE_ZERO,
                              GR_CMBX_ZERO, GR_FUNC_MODE_ZERO,
                              GR_CMBX_ZERO, FXFALSE, GR_CMBX_ZERO, FXFALSE, 0, FXFALSE);
   }
   else {
      /* colour LOCAL, the local colour being the iterated one; alpha ZERO */
      grColorCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE,
                     GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_NONE, FXFALSE);
      grAlphaCombine(GR_COMBINE_FUNCTION_ZERO, GR_COMBINE_FACTOR_NONE,
                     GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_NONE, FXFALSE);
   }
   fxMesa->lastUnitsMode = FX_UM_NONE;
}

/************************************************************************/
/************************** Texture Mode SetUp **************************/
/************************************************************************/

static void
fxSetupTexture_NoLock(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxSetupTexture_NoLock(...)\n");
   }

   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: a face draw sets each face up
    * itself, before that face's triangles (fxcube.c, fxSetupTextureFace) */
   if (fxMesa->d3state == FXD3S_CUBE && !fxMesa->cfFaceSetup)
      return;

   /* [retro3dfx 0.1.110-c36 candidate] RETROGL_C36: every path below sends
    * its own colour combine, iterated unless the two-TMU path puts the
    * constant in force (c36cur = 1 there); a path that returns before its
    * combine puts c36prev back. Off, c36arm is never set and nothing reads
    * these */
   if (fxc36_on > 0) {
      fxMesa->c36prev = fxMesa->c36cur;
      fxMesa->c36cur = 0;
   }

   /* [retro3dfx 0.1.107-nv10 candidate] a combiner draw S1 draws with source
    * alpha 0 (fxnv10.h fxnv_s1_fallback); [S3] the kinds with a program of
    * their own (fxnvsetup.h) */
   if (FXD3S_IS_NV(fxMesa->d3state)) {
      if (fxMesa->d3state == FXD3S_NV_ZERO)
         fxSetupTextureNvZero_NoLock(ctx);
      else
         fxnvSetupTexture_NoLock(ctx);
      return;
   }

   if (fxMesa->HaveCmbExt) {
      /* [retro3dfx 0.1.93] RETROGL_DOT3=vertex on an unpaletted normal map:
       * untextured, the iterated alpha (the per-vertex term) is the result */
      if (fxMesa->d3state == FXD3S_DOT3V)
         fxSetupTextureNoneNapalm_NoLock(ctx);
      /* Texture Combine, Color Combine and Alpha Combine. */
      else if ((ctx->Texture.Unit[0]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) &&
          (ctx->Texture.Unit[1]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) &&
          fxMesa->haveTwoTMUs) {
         fxSetupTextureDoubleTMUNapalm_NoLock(ctx);
      }
      else if (ctx->Texture.Unit[0]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) {
         fxSetupTextureSingleTMUNapalm_NoLock(ctx, 0);
      }
      else if (ctx->Texture.Unit[1]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) {
         fxSetupTextureSingleTMUNapalm_NoLock(ctx, 1);
      }
      else {
         fxSetupTextureNoneNapalm_NoLock(ctx);
      }
   } else {
      /* Texture Combine, Color Combine and Alpha Combine. */
      if ((ctx->Texture.Unit[0]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) &&
          (ctx->Texture.Unit[1]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) &&
          fxMesa->haveTwoTMUs) {
         fxSetupTextureDoubleTMU_NoLock(ctx);
      }
      else if (ctx->Texture.Unit[0]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) {
         fxSetupTextureSingleTMU_NoLock(ctx, 0);
      }
      else if (ctx->Texture.Unit[1]._ReallyEnabled & (TEXTURE_1D_BIT|TEXTURE_2D_BIT)) {
         fxSetupTextureSingleTMU_NoLock(ctx, 1);
      }
      else {
         fxSetupTextureNone_NoLock(ctx);
      }
   }
}

/* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face (fxcube.c): the texture setup of
 * one face of a face draw - unit `unit`'s cube replaced, for this one call,
 * by the hidden 2D texture that holds the face, so the face takes the
 * ordinary path: validated, downloaded at its first use and evicted like any
 * texture later, combined by the unit's own environment */
void
fxSetupTextureFace(GLcontext * ctx, GLuint unit, struct gl_texture_object *face)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct gl_texture_unit *u = &ctx->Texture.Unit[unit];
   struct gl_texture_object *cur = u->_Current;
   GLuint enabled = u->_ReallyEnabled;

   u->_Current = face;
   u->_ReallyEnabled = TEXTURE_2D_BIT;
   fxMesa->cfFaceSetup = GL_TRUE;
   BEGIN_BOARD_LOCK();
   fxSetupTexture_NoLock(ctx);
   END_BOARD_LOCK();
   fxMesa->cfFaceSetup = GL_FALSE;
   u->_Current = cur;
   u->_ReallyEnabled = enabled;
}

void
fxSetupTexture(GLcontext * ctx)
{
   unsigned long long fxp_t0 = fxp_enabled > 0 ? fxp_rdtsc() : 0;
   BEGIN_BOARD_LOCK();
   fxSetupTexture_NoLock(ctx);
   END_BOARD_LOCK();
   if (fxp_enabled > 0) {
      fxp_setup_cycles += fxp_rdtsc() - fxp_t0;
      fxp_setup_calls++;
   }
}

/************************************************************************/
/**************************** Blend SetUp *******************************/
/************************************************************************/

void
fxDDBlendFuncSeparate(GLcontext * ctx, GLenum sfactor, GLenum dfactor, GLenum asfactor, GLenum adfactor)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;
   GLboolean isNapalm = (fxMesa->type >= GR_SSTTYPE_Voodoo4);
   GLboolean have32bpp = (fxMesa->colDepth == 32);
   GLboolean haveAlpha = fxMesa->haveHwAlpha;
   GrAlphaBlendFnc_t sfact, dfact, asfact, adfact;

   /*
    * 15/16 BPP alpha channel alpha blending modes
    *   0x0	AZERO		Zero
    *   0x4	AONE		One
    *
    * 32 BPP alpha channel alpha blending modes
    *   0x0	AZERO		Zero
    *   0x1	ASRC_ALPHA	Source alpha
    *   0x3	ADST_ALPHA	Destination alpha
    *   0x4	AONE		One
    *   0x5	AOMSRC_ALPHA	1 - Source alpha
    *   0x7	AOMDST_ALPHA	1 - Destination alpha
    *
    * If we don't have HW alpha buffer:
    *   DST_ALPHA == 1
    *   ONE_MINUS_DST_ALPHA == 0
    * Unsupported modes are:
    *   1 if used as src blending factor
    *   0 if used as dst blending factor
    */

   switch (sfactor) {
   case GL_ZERO:
      sfact = GR_BLEND_ZERO;
      break;
   case GL_ONE:
      sfact = GR_BLEND_ONE;
      break;
   case GL_DST_COLOR:
      sfact = GR_BLEND_DST_COLOR;
      break;
   case GL_ONE_MINUS_DST_COLOR:
      sfact = GR_BLEND_ONE_MINUS_DST_COLOR;
      break;
   case GL_SRC_ALPHA:
      sfact = GR_BLEND_SRC_ALPHA;
      break;
   case GL_ONE_MINUS_SRC_ALPHA:
      sfact = GR_BLEND_ONE_MINUS_SRC_ALPHA;
      break;
   case GL_DST_ALPHA:
      sfact = haveAlpha ? GR_BLEND_DST_ALPHA : GR_BLEND_ONE/*bad*/;
      break;
   case GL_ONE_MINUS_DST_ALPHA:
      sfact = haveAlpha ? GR_BLEND_ONE_MINUS_DST_ALPHA : GR_BLEND_ZERO/*bad*/;
      break;
   case GL_SRC_ALPHA_SATURATE:
      sfact = GR_BLEND_ALPHA_SATURATE;
      break;
   case GL_SRC_COLOR:
      if (isNapalm) {
         sfact = GR_BLEND_SAME_COLOR_EXT;
         break;
      }
   case GL_ONE_MINUS_SRC_COLOR:
      if (isNapalm) {
         sfact = GR_BLEND_ONE_MINUS_SAME_COLOR_EXT;
         break;
      }
   default:
      sfact = GR_BLEND_ONE;
      break;
   }

   switch (asfactor) {
   case GL_ZERO:
      asfact = GR_BLEND_ZERO;
      break;
   case GL_ONE:
      asfact = GR_BLEND_ONE;
      break;
   case GL_SRC_COLOR:
   case GL_SRC_ALPHA:
      asfact = have32bpp ? GR_BLEND_SRC_ALPHA : GR_BLEND_ONE/*bad*/;
      break;
   case GL_ONE_MINUS_SRC_COLOR:
   case GL_ONE_MINUS_SRC_ALPHA:
      asfact = have32bpp ? GR_BLEND_ONE_MINUS_SRC_ALPHA : GR_BLEND_ONE/*bad*/;
      break;
   case GL_DST_COLOR:
   case GL_DST_ALPHA:
      asfact = (have32bpp && haveAlpha) ? GR_BLEND_DST_ALPHA : GR_BLEND_ONE/*bad*/;
      break;
   case GL_ONE_MINUS_DST_COLOR:
   case GL_ONE_MINUS_DST_ALPHA:
      asfact = (have32bpp && haveAlpha) ? GR_BLEND_ONE_MINUS_DST_ALPHA : GR_BLEND_ZERO/*bad*/;
      break;
   case GL_SRC_ALPHA_SATURATE:
      asfact = GR_BLEND_ONE;
      break;
   default:
      asfact = GR_BLEND_ONE;
      break;
   }

   switch (dfactor) {
   case GL_ZERO:
      dfact = GR_BLEND_ZERO;
      break;
   case GL_ONE:
      dfact = GR_BLEND_ONE;
      break;
   case GL_SRC_COLOR:
      dfact = GR_BLEND_SRC_COLOR;
      break;
   case GL_ONE_MINUS_SRC_COLOR:
      dfact = GR_BLEND_ONE_MINUS_SRC_COLOR;
      break;
   case GL_SRC_ALPHA:
      dfact = GR_BLEND_SRC_ALPHA;
      break;
   case GL_ONE_MINUS_SRC_ALPHA:
      dfact = GR_BLEND_ONE_MINUS_SRC_ALPHA;
      break;
   case GL_DST_ALPHA:
      dfact = haveAlpha ? GR_BLEND_DST_ALPHA : GR_BLEND_ONE/*bad*/;
      break;
   case GL_ONE_MINUS_DST_ALPHA:
      dfact = haveAlpha ? GR_BLEND_ONE_MINUS_DST_ALPHA : GR_BLEND_ZERO/*bad*/;
      break;
   case GL_DST_COLOR:
      if (isNapalm) {
         dfact = GR_BLEND_SAME_COLOR_EXT;
         break;
      }
   case GL_ONE_MINUS_DST_COLOR:
      if (isNapalm) {
         dfact = GR_BLEND_ONE_MINUS_SAME_COLOR_EXT;
         break;
      }
   default:
      dfact = GR_BLEND_ZERO;
      break;
   }

   switch (adfactor) {
   case GL_ZERO:
      adfact = GR_BLEND_ZERO;
      break;
   case GL_ONE:
      adfact = GR_BLEND_ONE;
      break;
   case GL_SRC_COLOR:
   case GL_SRC_ALPHA:
      adfact = have32bpp ? GR_BLEND_SRC_ALPHA : GR_BLEND_ZERO/*bad*/;
      break;
   case GL_ONE_MINUS_SRC_COLOR:
   case GL_ONE_MINUS_SRC_ALPHA:
      adfact = have32bpp ? GR_BLEND_ONE_MINUS_SRC_ALPHA : GR_BLEND_ZERO/*bad*/;
      break;
   case GL_DST_COLOR:
   case GL_DST_ALPHA:
      adfact = (have32bpp && haveAlpha) ? GR_BLEND_DST_ALPHA : GR_BLEND_ONE/*bad*/;
      break;
   case GL_ONE_MINUS_DST_COLOR:
   case GL_ONE_MINUS_DST_ALPHA:
      adfact = (have32bpp && haveAlpha) ? GR_BLEND_ONE_MINUS_DST_ALPHA : GR_BLEND_ZERO/*bad*/;
      break;
   default:
      adfact = GR_BLEND_ZERO;
      break;
   }

   if ((sfact != us->blendSrcFuncRGB) || (asfact != us->blendSrcFuncAlpha)) {
      us->blendSrcFuncRGB = sfact;
      us->blendSrcFuncAlpha = asfact;
      fxMesa->new_state |= FX_NEW_BLEND;
   }

   if ((dfact != us->blendDstFuncRGB) || (adfact != us->blendDstFuncAlpha)) {
      us->blendDstFuncRGB = dfact;
      us->blendDstFuncAlpha = adfact;
      fxMesa->new_state |= FX_NEW_BLEND;
   }
}

void
fxDDBlendEquationSeparate(GLcontext * ctx, GLenum modeRGB, GLenum modeA)
{
 fxMesaContext fxMesa = FX_CONTEXT(ctx);
 tfxUnitsState *us = &fxMesa->unitsState;
 GrAlphaBlendOp_t q;

 switch (modeRGB) {
        case GL_FUNC_ADD:
             q = GR_BLEND_OP_ADD;
             break;
        case GL_FUNC_SUBTRACT:
             q = GR_BLEND_OP_SUB;
             break;
        case GL_FUNC_REVERSE_SUBTRACT:
             q = GR_BLEND_OP_REVSUB;
             break;
        default:
             q = us->blendEqRGB;
 }
 if (q != us->blendEqRGB) {
    us->blendEqRGB = q;
    fxMesa->new_state |= FX_NEW_BLEND;
 }

 switch (modeA) {
        case GL_FUNC_ADD:
             q = GR_BLEND_OP_ADD;
             break;
        case GL_FUNC_SUBTRACT:
             q = GR_BLEND_OP_SUB;
             break;
        case GL_FUNC_REVERSE_SUBTRACT:
             q = GR_BLEND_OP_REVSUB;
             break;
        default:
             q = us->blendEqAlpha;
 }
 if (q != us->blendEqAlpha) {
    us->blendEqAlpha = q;
    fxMesa->new_state |= FX_NEW_BLEND;
 }
}

void
fxSetupBlend(GLcontext * ctx)
{
 fxMesaContext fxMesa = FX_CONTEXT(ctx);
 tfxUnitsState *us = &fxMesa->unitsState;

 if (fxMesa->HavePixExt) {
    if (us->blendEnabled) {
       fxMesa->Glide.grAlphaBlendFunctionExt(us->blendSrcFuncRGB, us->blendDstFuncRGB,
                                             us->blendEqRGB,
                                             us->blendSrcFuncAlpha, us->blendDstFuncAlpha,
                                             us->blendEqAlpha);
    } else {
       fxMesa->Glide.grAlphaBlendFunctionExt(GR_BLEND_ONE, GR_BLEND_ZERO,
                                             GR_BLEND_OP_ADD,
                                             GR_BLEND_ONE, GR_BLEND_ZERO,
                                             GR_BLEND_OP_ADD);
    }
 } else {
    if (us->blendEnabled) {
       grAlphaBlendFunction(us->blendSrcFuncRGB, us->blendDstFuncRGB,
                            us->blendSrcFuncAlpha, us->blendDstFuncAlpha);
    } else {
       grAlphaBlendFunction(GR_BLEND_ONE, GR_BLEND_ZERO,
                            GR_BLEND_ONE, GR_BLEND_ZERO);
    }
 }
}

/************************************************************************/
/************************** Alpha Test SetUp ****************************/
/************************************************************************/

void
fxDDAlphaFunc(GLcontext * ctx, GLenum func, GLfloat ref)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (
       (us->alphaTestFunc != func)
       ||
       (us->alphaTestRefValue != ref)
      ) {
      us->alphaTestFunc = func;
      us->alphaTestRefValue = ref;
      fxMesa->new_state |= FX_NEW_ALPHA;
   }
}

static void
fxSetupAlphaTest(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (us->alphaTestEnabled) {
      GrAlpha_t ref = (GLint) (us->alphaTestRefValue * 255.0);
      grAlphaTestFunction(us->alphaTestFunc - GL_NEVER + GR_CMP_NEVER);
      grAlphaTestReferenceValue(ref);
   }
   else
      grAlphaTestFunction(GR_CMP_ALWAYS);
}

/************************************************************************/
/************************** Depth Test SetUp ****************************/
/************************************************************************/

void
fxDDDepthFunc(GLcontext * ctx, GLenum func)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (us->depthTestFunc != func) {
      us->depthTestFunc = func;
      fxMesa->new_state |= FX_NEW_DEPTH;
   }
}

void
fxDDDepthMask(GLcontext * ctx, GLboolean flag)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (flag != us->depthMask) {
      us->depthMask = flag;
      fxMesa->new_state |= FX_NEW_DEPTH;
   }
}

void
fxSetupDepthTest(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (us->depthTestEnabled) {
      grDepthBufferFunction(us->depthTestFunc - GL_NEVER + GR_CMP_NEVER);
      grDepthMask(us->depthMask);
   }
   else {
      grDepthBufferFunction(GR_CMP_ALWAYS);
      grDepthMask(FXFALSE);
   }
}

/************************************************************************/
/************************** Stencil SetUp *******************************/
/************************************************************************/

static GrStencil_t convertGLStencilOp( GLenum op )
{
   switch ( op ) {
   case GL_KEEP:
      return GR_STENCILOP_KEEP;
   case GL_ZERO:
      return GR_STENCILOP_ZERO;
   case GL_REPLACE:
      return GR_STENCILOP_REPLACE;
   case GL_INCR:
      return GR_STENCILOP_INCR_CLAMP;
   case GL_DECR:
      return GR_STENCILOP_DECR_CLAMP;
   case GL_INVERT:
      return GR_STENCILOP_INVERT;
   case GL_INCR_WRAP_EXT:
      return GR_STENCILOP_INCR_WRAP;
   case GL_DECR_WRAP_EXT:
      return GR_STENCILOP_DECR_WRAP;
   default:
      _mesa_problem( NULL, "bad stencil op in convertGLStencilOp" );
   }
   return GR_STENCILOP_KEEP;   /* never get, silence compiler warning */
}

/* [retro3dfx 0.1.94] The three hooks below compare with the values of the
 * LAST call, which with GL_EXT_stencil_two_side may have been for the other
 * face (Mesa calls a hook only when the ACTIVE face's values changed): a front
 * face set to the values the back face was just set to raised nothing, and the
 * card kept the old front state (fxSetupStencil programs the front face from
 * Mesa). With the extension advertised every call is a change, so it always
 * raises FX_NEW_STENCIL; without it, the old test, call for call. */
void
fxDDStencilFunc (GLcontext *ctx, GLenum func, GLint ref, GLuint mask)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (
       ctx->Extensions.EXT_stencil_two_side
       ||
       (us->stencilFunction != func)
       ||
       (us->stencilRefValue != ref)
       ||
       (us->stencilValueMask != mask)
      ) {
      us->stencilFunction = func;
      us->stencilRefValue = ref;
      us->stencilValueMask = mask;
      fxMesa->new_state |= FX_NEW_STENCIL;
   }
}

void
fxDDStencilMask (GLcontext *ctx, GLuint mask)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (ctx->Extensions.EXT_stencil_two_side || us->stencilWriteMask != mask) {
      us->stencilWriteMask = mask;
      fxMesa->new_state |= FX_NEW_STENCIL;
   }
}

void
fxDDStencilOp (GLcontext *ctx, GLenum sfail, GLenum zfail, GLenum zpass)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (
       ctx->Extensions.EXT_stencil_two_side
       ||
       (us->stencilFailFunc != sfail)
       ||
       (us->stencilZFailFunc != zfail)
       ||
       (us->stencilZPassFunc != zpass)
      ) {
      us->stencilFailFunc = sfail;
      us->stencilZFailFunc = zfail;
      us->stencilZPassFunc = zpass;
      fxMesa->new_state |= FX_NEW_STENCIL;
   }
}

void
fxSetupStencil (GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (us->stencilEnabled) {
      grEnable(GR_STENCIL_MODE_EXT);
      /* [retro3dfx 0.1.93] the FRONT face's state, read from Mesa: with
       * GL_EXT_stencil_two_side the hooks above see whichever face
       * glActiveStencilFaceEXT selected (DOOM 3 sets BACK, then FRONT), and
       * one-sided rendering uses the front state (EXT_stencil_two_side).
       * Without the extension ActiveFace is always 0 and these are exactly
       * the values the hooks stored. */
      fxs2ProgramFace(ctx, 0);
   } else {
      grDisable(GR_STENCIL_MODE_EXT);
   }
}

/* [retro3dfx 0.1.93] program Glide's one stencil state from Mesa's face f
 * (0 front, 1 back) */
void
fxs2ProgramFace(GLcontext *ctx, GLint f)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   fxMesa->Glide.grStencilOpExt(convertGLStencilOp(ctx->Stencil.FailFunc[f]),
                                convertGLStencilOp(ctx->Stencil.ZFailFunc[f]),
                                convertGLStencilOp(ctx->Stencil.ZPassFunc[f]));
   fxMesa->Glide.grStencilFuncExt(ctx->Stencil.Function[f] - GL_NEVER + GR_CMP_NEVER,
                                  ctx->Stencil.Ref[f],
                                  ctx->Stencil.ValueMask[f]);
   fxMesa->Glide.grStencilMaskExt(ctx->Stencil.WriteMask[f]);
}

/* the Glide cull mode that removes GL front faces (cull_front) or GL back
 * faces, for the current glFrontFace - fxSetupCull's own mapping */
static GrCullMode_t
fxs2_cull_for(GLcontext *ctx, GLboolean cull_front)
{
   GLboolean ccw = (ctx->Polygon.FrontFace == GL_CCW);
   if (cull_front)
      return ccw ? GR_CULL_POSITIVE : GR_CULL_NEGATIVE;
   return ccw ? GR_CULL_NEGATIVE : GR_CULL_POSITIVE;
}

/* [retro3dfx 0.1.94 review] the raster class (fxtris.c reduced_prim) of the
 * first primitive Mesa's render stage will notify for this vertex buffer -
 * tnl/t_vb_render.c run_render skips the empty ones - or -1 when the buffer
 * draws nothing (never GL_NONE: that is GL_POINTS' value). Unfilled polygons,
 * which notify no triangle class, never reach a split (fx_check_IsInHardware
 * sends them to software). */
static GLint
fxs2_first_class(GLcontext *ctx)
{
   const struct vertex_buffer *VB = &TNL_CONTEXT(ctx)->vb;
   GLuint i;

   for (i = 0; i < VB->PrimitiveCount; i++)
      if (VB->Primitive[i].count) {
         const GLuint m = VB->Primitive[i].mode & PRIM_MODE_MASK;
         return m == GL_POINTS ? (GLint) GL_POINTS
              : m < GL_TRIANGLES ? (GLint) GL_LINES : (GLint) GL_TRIANGLES;
      }
   return -1;
}

/* [retro3dfx 0.1.93] RETROGL_STENCIL2S (fxdoom3.h): the render start of a
 * two-sided stencil draw (fxtris.c). Walk 1 draws the GL back faces with the
 * back state (the card culls the front ones); fxMultipass_TwoSide then runs
 * walk 2 over the same transformed vertices - the front faces with the front
 * state. With GL culling on only one walk is needed: culling back faces
 * leaves the one-sided front state as it is; culling front faces draws the
 * back faces with the back state. s2pass: 0 = nothing to undo, 1 = walk 1 of
 * 2, 2 = walk 2, 3 = the only walk, back state.
 * [0.1.94] The back state is for TRIANGLES: points and lines take the front
 * state once (fxs2ProgramForPrim), so the state is programmed for the raster
 * primitive in force once s2pass is known - the draw's first primitive
 * notifies no change when it is the class the previous draw ended with.
 * [0.1.94 review] ... and ONLY then: this runs at the render start (fxvb.c
 * fxCheckTexSizes), before the first PrimitiveNotify, so raster_primitive is
 * still the PREVIOUS draw's last class. When this draw's first primitive is
 * another class, its notify changes the raster primitive and fxRasterPrimitive
 * programs (and counts) that class before anything is drawn; programming the
 * stale class here as well counted a point/line run that never happened in
 * fxs2_prims - the "0 point/line run(s)" the .124 plan reads - and sent a
 * write mask or front state no primitive used (fxs2_first_class). */
void
fxs2Begin(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   fxMesa->s2pass = 0;
   if (ctx->Polygon.CullFlag
       && (ctx->Polygon.CullFaceMode == GL_BACK
           || ctx->Polygon.CullFaceMode == GL_FRONT_AND_BACK))
      return;
   fxs2_draws++;
   if (ctx->Polygon.CullFlag) {         /* GL_FRONT: GL culls them already */
      fxMesa->s2pass = 3;
      if (fxs2_first_class(ctx) == (GLint) fxMesa->raster_primitive)
         fxs2ProgramForPrim(ctx);
      return;
   }
   fxMesa->s2cullOverride = (GLint) fxs2_cull_for(ctx, GL_TRUE);
   fxSetupCull(ctx);
   fxMesa->s2pass = 1;
   if (fxs2_first_class(ctx) == (GLint) fxMesa->raster_primitive)
      fxs2ProgramForPrim(ctx);
}

/* [retro3dfx 0.1.94] fxdoom3.h fxs2_prim_face: inside a split (s2pass 1 or
 * 3), the stencil state of the raster primitive in force - the back state for
 * triangles; the front state for points and lines in the only walk; and in
 * walk 1 of 2 a write mask of 0 for points and lines (walk 2 draws them with
 * the front state, once). Called by fxs2Begin (only when the draw's first
 * primitive is the class already in force) and at every raster primitive
 * change (fxtris.c fxRasterPrimitive); walk 2 needs nothing (fxMultipass_
 * TwoSide programs the front state, its write mask included, for everything). */
void
fxs2ProgramForPrim(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   int pf;

   if (fxMesa->s2pass != 1 && fxMesa->s2pass != 3)
      return;
   pf = fxs2_prim_face(fxMesa->s2pass, fxMesa->raster_primitive == GL_TRIANGLES);
   if (pf == FXS2_PF_NONE) {
      fxMesa->Glide.grStencilMaskExt(0);
      fxs2_prims++;
      return;
   }
   fxs2ProgramFace(ctx, pf == FXS2_PF_BACK ? 1 : 0);
   if (pf == FXS2_PF_FRONT)
      fxs2_prims++;
}

GLboolean
fxMultipass_TwoSide(GLcontext *ctx, GLuint pass)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (fxMesa->s2pass == 1 && pass == 1) {
      fxs2ProgramFace(ctx, 0);
      fxMesa->s2cullOverride = (GLint) fxs2_cull_for(ctx, GL_FALSE);
      fxSetupCull(ctx);
      fxMesa->s2pass = 2;
      return GL_TRUE;
   }
   if (fxMesa->s2pass) {
      /* back to the one-sided state: front stencil, GL's own culling */
      fxMesa->s2pass = 0;
      fxMesa->s2cullOverride = -1;
      fxSetupCull(ctx);
      fxs2ProgramFace(ctx, 0);
   }
   return GL_FALSE;
}

/* [retro3dfx 0.1.93] RETROGL_ZBIAS (fxdoom3.h fxzb_applies): the chip's
 * constant depth bias, programmed only when it changes.
 * [0.1.94] The level the render state wants (zbiasOn/zbiasWant, fxtris.c
 * fxDDChooseRenderState) goes to TRIANGLES only (fxdoom3.h fxzb_level_for):
 * points and lines get none, as GL. Called at every state choice and at
 * every raster primitive change (fxtris.c fxRasterPrimitive). */
void
fxSetupZBias(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   FxI32 want = (FxI32) fxzb_level_for(fxMesa->zbiasOn,
                                       fxMesa->raster_primitive == GL_TRIANGLES,
                                       (long) fxMesa->zbiasWant);

   if (fxMesa->zbiasValid && fxMesa->zbiasLevel == want)
      return;
   grDepthBiasLevel(want);
   fxMesa->zbiasLevel = want;
   fxMesa->zbiasValid = GL_TRUE;
}

/************************************************************************/
/**************************** Color Mask SetUp **************************/
/************************************************************************/

void
fxDDColorMask(GLcontext * ctx,
	      GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   fxMesa->new_state |= FX_NEW_COLOR_MASK;
   (void) r;
   (void) g;
   (void) b;
   (void) a;
}

void
fxSetupColorMask(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (fxMesa->colDepth == 32) {
      /* 32bpp mode */
      fxMesa->Glide.grColorMaskExt(ctx->Color.ColorMask[RCOMP],
                                   ctx->Color.ColorMask[GCOMP],
                                   ctx->Color.ColorMask[BCOMP],
                                   ctx->Color.ColorMask[ACOMP] && fxMesa->haveHwAlpha);
   }
   else {
      /* 15/16 bpp mode */
      grColorMask(ctx->Color.ColorMask[RCOMP] |
                  ctx->Color.ColorMask[GCOMP] |
                  ctx->Color.ColorMask[BCOMP],
                  ctx->Color.ColorMask[ACOMP] && fxMesa->haveHwAlpha);
   }
}




/************************************************************************/
/**************************** Fog Mode SetUp ****************************/
/************************************************************************/

/*
 * This is called during state update in order to update the Glide fog state.
 */
static void
fxSetupFog(GLcontext * ctx)
{
   if (ctx->Fog.Enabled /*&& ctx->FogMode==FOG_FRAGMENT */ ) {
      fxMesaContext fxMesa = FX_CONTEXT(ctx);

      /* update fog color */
      GLubyte col[4];
      col[0] = (unsigned int) (255 * ctx->Fog.Color[0]);
      col[1] = (unsigned int) (255 * ctx->Fog.Color[1]);
      col[2] = (unsigned int) (255 * ctx->Fog.Color[2]);
      col[3] = (unsigned int) (255 * ctx->Fog.Color[3]);
      grFogColorValue(FXCOLOR4(col));

      if (fxMesa->fogTableMode != ctx->Fog.Mode ||
	  fxMesa->fogDensity != ctx->Fog.Density ||
	  fxMesa->fogStart != ctx->Fog.Start ||
	  fxMesa->fogEnd != ctx->Fog.End) {
	 /* reload the fog table */
	 switch (ctx->Fog.Mode) {
	 case GL_LINEAR:
	    guFogGenerateLinear(fxMesa->fogTable, ctx->Fog.Start,
				ctx->Fog.End);
	    if (fxMesa->fogTable[0] > 63) {
	       /* [dBorca] Hack alert:
	        * As per Glide3 Programming Guide:
	        * The difference between consecutive fog values
	        * must be less than 64.
	        */
	       fxMesa->fogTable[0] = 63;
	    }
	    break;
	 case GL_EXP:
	    guFogGenerateExp(fxMesa->fogTable, ctx->Fog.Density);
	    break;
	 case GL_EXP2:
	    guFogGenerateExp2(fxMesa->fogTable, ctx->Fog.Density);
	    break;
	 default:
	    ;
	 }
	 fxMesa->fogTableMode = ctx->Fog.Mode;
	 fxMesa->fogDensity = ctx->Fog.Density;
	 fxMesa->fogStart = ctx->Fog.Start;
	 fxMesa->fogEnd = ctx->Fog.End;
      }

      grFogTable(fxMesa->fogTable);
      if (ctx->Fog.FogCoordinateSource == GL_FOG_COORDINATE_EXT) {
         grVertexLayout(GR_PARAM_FOG_EXT, GR_VERTEX_FOG_OFFSET << 2,
                                          GR_PARAM_ENABLE);
         grFogMode(GR_FOG_WITH_TABLE_ON_FOGCOORD_EXT);
      } else {
         grVertexLayout(GR_PARAM_FOG_EXT, GR_VERTEX_FOG_OFFSET << 2,
                                          GR_PARAM_DISABLE);
         grFogMode(GR_FOG_WITH_TABLE_ON_Q);
      }
   }
   else {
      grFogMode(GR_FOG_DISABLE);
   }
}

void
fxDDFogfv(GLcontext * ctx, GLenum pname, const GLfloat * params)
{
   FX_CONTEXT(ctx)->new_state |= FX_NEW_FOG;
   switch (pname) {
      case GL_FOG_COORDINATE_SOURCE_EXT: {
         GLenum p = (GLenum)*params;
         if (p == GL_FOG_COORDINATE_EXT) {
            _swrast_allow_vertex_fog(ctx, GL_TRUE);
            _swrast_allow_pixel_fog(ctx, GL_FALSE);
            _tnl_allow_vertex_fog( ctx, GL_TRUE);
            _tnl_allow_pixel_fog( ctx, GL_FALSE);
         } else {
            _swrast_allow_vertex_fog(ctx, GL_FALSE);
            _swrast_allow_pixel_fog(ctx, GL_TRUE);
            _tnl_allow_vertex_fog( ctx, GL_FALSE);
            _tnl_allow_pixel_fog( ctx, GL_TRUE);
         }
         break;
      }
      default:
         ;
   }
}

/************************************************************************/
/************************** Scissor Test SetUp **************************/
/************************************************************************/

/* This routine is used in managing the lock state, and therefore can't lock */
void
fxSetScissorValues(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   int xmin, xmax;
   int ymin, ymax;

   if (ctx->Scissor.Enabled) {
      xmin = ctx->Scissor.X;
      xmax = ctx->Scissor.X + ctx->Scissor.Width;
      ymin = ctx->Scissor.Y;
      ymax = ctx->Scissor.Y + ctx->Scissor.Height;

      if (xmin < 0)
         xmin = 0;
      if (xmax > fxMesa->width)
         xmax = fxMesa->width;
      if (ymin < fxMesa->screen_height - fxMesa->height)
         ymin = fxMesa->screen_height - fxMesa->height;
      if (ymax > fxMesa->screen_height - 0)
         ymax = fxMesa->screen_height - 0;
   }
   else {
      xmin = 0;
      ymin = 0;
      xmax = fxMesa->width;
      ymax = fxMesa->height;
   }

   fxMesa->clipMinX = xmin;
   fxMesa->clipMinY = ymin;
   fxMesa->clipMaxX = xmax;
   fxMesa->clipMaxY = ymax;
   grClipWindow(xmin, ymin, xmax, ymax);
}

void
fxSetupScissor(GLcontext * ctx)
{
   BEGIN_BOARD_LOCK();
   fxSetScissorValues(ctx);
   END_BOARD_LOCK();
}

void
fxDDScissor(GLcontext * ctx, GLint x, GLint y, GLsizei w, GLsizei h)
{
   FX_CONTEXT(ctx)->new_state |= FX_NEW_SCISSOR;
}

/************************************************************************/
/*************************** Cull mode setup ****************************/
/************************************************************************/


void
fxDDCullFace(GLcontext * ctx, GLenum mode)
{
   (void) mode;
   FX_CONTEXT(ctx)->new_state |= FX_NEW_CULL;
}

void
fxDDFrontFace(GLcontext * ctx, GLenum mode)
{
   (void) mode;
   FX_CONTEXT(ctx)->new_state |= FX_NEW_CULL;
}


void
fxSetupCull(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrCullMode_t mode = GR_CULL_DISABLE;

   if (ctx->Polygon.CullFlag && (fxMesa->raster_primitive == GL_TRIANGLES)) {
      switch (ctx->Polygon.CullFaceMode) {
      case GL_BACK:
	 if (ctx->Polygon.FrontFace == GL_CCW)
	    mode = GR_CULL_NEGATIVE;
	 else
	    mode = GR_CULL_POSITIVE;
	 break;
      case GL_FRONT:
	 if (ctx->Polygon.FrontFace == GL_CCW)
	    mode = GR_CULL_POSITIVE;
	 else
	    mode = GR_CULL_NEGATIVE;
	 break;
      case GL_FRONT_AND_BACK:
	 /* Handled as a fallback on triangles in tdfx_tris.c */
	 return;
      default:
	 ASSERT(0);
	 break;
      }
   }

   /* [retro3dfx 0.1.93] a two-sided stencil walk (fxs2Begin) culls the other
    * facing itself */
   if (fxMesa->s2cullOverride >= 0 && fxMesa->raster_primitive == GL_TRIANGLES)
      mode = (GrCullMode_t) fxMesa->s2cullOverride;

   if (fxMesa->cullMode != mode) {
      fxMesa->cullMode = mode;
      grCullMode(mode);
   }
}


/************************************************************************/
/****************************** DD Enable ******************************/
/************************************************************************/

void
fxDDEnable(GLcontext * ctx, GLenum cap, GLboolean state)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxUnitsState *us = &fxMesa->unitsState;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "%s(%s)\n", state ? "fxDDEnable" : "fxDDDisable",
	      _mesa_lookup_enum_by_nr(cap));
   }

   switch (cap) {
   case GL_ALPHA_TEST:
      if (state != us->alphaTestEnabled) {
	 us->alphaTestEnabled = state;
	 fxMesa->new_state |= FX_NEW_ALPHA;
      }
      break;
   case GL_BLEND:
      if (state != us->blendEnabled) {
	 us->blendEnabled = state;
	 fxMesa->new_state |= FX_NEW_BLEND;
      }
      break;
   case GL_DEPTH_TEST:
      if (state != us->depthTestEnabled) {
	 us->depthTestEnabled = state;
	 fxMesa->new_state |= FX_NEW_DEPTH;
      }
      break;
   case GL_STENCIL_TEST:
      if (fxMesa->haveHwStencil && state != us->stencilEnabled) {
	 us->stencilEnabled = state;
	 fxMesa->new_state |= FX_NEW_STENCIL;
      }
      break;
   case GL_DITHER:
      if (state) {
	 grDitherMode(GR_DITHER_4x4);
      }
      else {
	 grDitherMode(GR_DITHER_DISABLE);
      }
      break;
   case GL_SCISSOR_TEST:
      fxMesa->new_state |= FX_NEW_SCISSOR;
      break;
   case GL_SHARED_TEXTURE_PALETTE_EXT:
      fxDDTexUseGlbPalette(ctx, state);
      break;
   case GL_FOG:
      fxMesa->new_state |= FX_NEW_FOG;
      break;
   case GL_CULL_FACE:
      fxMesa->new_state |= FX_NEW_CULL;
      break;
   case GL_LINE_SMOOTH:
   case GL_LINE_STIPPLE:
   case GL_POINT_SMOOTH:
   case GL_POLYGON_SMOOTH:
   case GL_TEXTURE_1D:
   case GL_TEXTURE_2D:
   case GL_TEXTURE_CUBE_MAP_ARB:   /* [retro3dfx 0.1.93] RETROGL_CUBEMAP */
      fxMesa->new_state |= FX_NEW_TEXTURING;
      break;
   default:
      ;				/* XXX no-op? */
   }
}




/************************************************************************/
/************************** Changes to units state **********************/
/************************************************************************/


/* All units setup is handled under texture setup.
 */
void
fxDDShadeModel(GLcontext * ctx, GLenum mode)
{
   FX_CONTEXT(ctx)->new_state |= FX_NEW_TEXTURING;
}



/************************************************************************/
/****************************** Units SetUp *****************************/
/************************************************************************/
#if FX_DEBUG
static void
fx_print_state_flags(const char *msg, GLuint flags)
{
   fprintf(stderr,
	   "%s: (0x%x) %s%s%s%s%s%s%s%s\n",
	   msg,
	   flags,
	   (flags & FX_NEW_TEXTURING) ? "texture, " : "",
	   (flags & FX_NEW_BLEND) ? "blend, " : "",
	   (flags & FX_NEW_ALPHA) ? "alpha, " : "",
	   (flags & FX_NEW_FOG) ? "fog, " : "",
	   (flags & FX_NEW_SCISSOR) ? "scissor, " : "",
	   (flags & FX_NEW_COLOR_MASK) ? "colormask, " : "",
	   (flags & FX_NEW_CULL) ? "cull, " : "",
	   (flags & FX_NEW_STENCIL) ? "stencil, " : "");
}
#endif

void
fxSetupFXUnits(GLcontext * ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLuint newstate = fxMesa->new_state;

#if FX_DEBUG
   if (TDFX_DEBUG & VERBOSE_DRIVER)
      fx_print_state_flags("fxSetupFXUnits", newstate);
#endif

   if (newstate) {
      if (newstate & FX_NEW_TEXTURING)
	 fxSetupTexture(ctx);

      if (newstate & FX_NEW_BLEND)
	 fxSetupBlend(ctx);

      if (newstate & FX_NEW_ALPHA)
	 fxSetupAlphaTest(ctx);

      if (newstate & FX_NEW_DEPTH)
	 fxSetupDepthTest(ctx);

      if (newstate & FX_NEW_STENCIL)
	 fxSetupStencil(ctx);

      if (newstate & FX_NEW_FOG)
	 fxSetupFog(ctx);

      if (newstate & FX_NEW_SCISSOR)
	 fxSetupScissor(ctx);

      if (newstate & FX_NEW_COLOR_MASK)
	 fxSetupColorMask(ctx);

      if (newstate & FX_NEW_CULL)
	 fxSetupCull(ctx);

      fxMesa->new_state = 0;
   }
}



#else


/*
 * Need this to provide at least one external definition.
 */

extern int gl_fx_dummy_function_setup(void);
int
gl_fx_dummy_function_setup(void)
{
   return 0;
}

#endif /* FX */
