/*
 * fxlodbias.h - [retro3dfx 0.1.106 I4] the texture LOD bias a TMU is given.
 *
 * ONE rule, on every path that sets up a TMU - fxsetup.c
 * fxSetupSingleTMU_NoLock (its pointcast branch and its split/trilinear
 * branch, which spreads one texture over both TMUs) and
 * fxSetupDoubleTMU_NoLock - for the GL texture unit whose texture that TMU
 * samples:
 *   1. the application's own GL_TEXTURE_LOD_BIAS_EXT on that unit, once it
 *      has set one in this context (fxddtex.c fxDDTexEnv), clamped as
 *      fxDDTexEnv always clamped it: [-max, max - 0.25];
 *   2. else the forced bias (fxsetup.c fxForcedLodBias: a non-zero
 *      FX_LOD_BIAS, else RETROGL_AA_LOD_BIAS while the context renders with
 *      anti-aliasing), when it is not 0;
 *   3. else Glide's own default, FXLB_GLIDE_DEFAULT - the 0.5 grSstWinOpen's
 *      assertDefaultState writes to every TMU (h5 Glide gsst.c), i.e. what
 *      each TMU held up to 0.1.105 whenever nothing else wrote it. Writing it
 *      changes no register: Glide adds the same environment and AA offsets
 *      (gtex.c grTexLodBiasValue) as it did at the open.
 *
 * Up to 0.1.105 there were three rules. fxDDTexEnv wrote the application's
 * bias at once to BOTH TMUs, whichever unit it was set on. The single-TMU
 * setup then overwrote it with a non-zero forced bias at every setup (the
 * forced bias won). The two-TMU setup wrote no bias at all, so a
 * multitextured pass got whatever the last write had left: the forced bias
 * on a TMU a single-texture setup had used, Glide's 0.5 on the other, or the
 * bias of whichever unit the application had set last, on both.
 *
 * The per-object bias (glTexParameter GL_TEXTURE_LOD_BIAS, GL 1.4's - Mesa
 * 6.2 stores it in gl_texture_object's LodBias whenever EXT_texture_lod_bias
 * is on, although GL_VERSION says 1.2) is not part of the rule: no path of
 * this driver has ever read it (in Mesa only swrast's NV fragment programs
 * do). A separate finding, left as it was.
 *
 * Host-testable: no Mesa or Glide type (tests/native/test_icd_lodbias_rule.c
 * compiles this file).
 */
#ifndef FXLODBIAS_H
#define FXLODBIAS_H

/* h5 Glide gsst.c assertDefaultState: grTexLodBiasValue(GR_TMUn, 0.5F) */
#define FXLB_GLIDE_DEFAULT 0.5f

/* The bias for one TMU. app_set: the application set a bias on the unit the
 * TMU samples (fxDDTexEnv); app: that unit's bias (gl_texture_unit LodBias);
 * forced: fxForcedLodBias; maxbias: ctx->Const.MaxTextureLodBias. */
static __inline float
fxlb_pick(int app_set, float app, float forced, float maxbias)
{
   if (app_set) {
      if (app < -maxbias)
         app = -maxbias;
      else if (app > maxbias - 0.25f)
         app = maxbias - 0.25f;
      return app;
   }
   if (forced != 0.0f)
      return forced;
   return FXLB_GLIDE_DEFAULT;
}

/* The LOD bias shadow: 1 = write the bias (and remember it), 0 = this TMU was
 * given exactly this value last - grTexLodBiasValue is a FIFO register write
 * (two chip-mask switches with it on a multi-chip board), and the setup runs
 * at every texture bind. Compared as bits, so the fill fxSetupShadowReset
 * leaves (0xffffffff, a NaN no bias computed here can be) always writes. */
static __inline int
fxlb_changed(unsigned int *shadow, float bias)
{
   union { float f; unsigned int u; } v;
   v.f = bias;
   if (*shadow == v.u)
      return 0;
   *shadow = v.u;
   return 1;
}

#endif /* FXLODBIAS_H */
