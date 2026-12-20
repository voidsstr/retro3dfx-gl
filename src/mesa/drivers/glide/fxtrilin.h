/* fxtrilin.h - [retro3dfx 0.1.101 candidate] RETROGL_TRILINEAR: what a
 * GL_*_MIPMAP_LINEAR (trilinear) request gets on a Voodoo 4/5.
 *
 * Napalm boards run the ICD's combine-extension path, and there dBorca's
 * fallback (fxddtex.c) turns trilinear into GL_*_MIPMAP_NEAREST: one bilinear
 * tap from the nearest mip level, so every level change is a visible line.
 * Wicked3D GL draws the same request with the chip's LOD dither
 * (grTexMipMapMode GR_MIPMAP_NEAREST_DITHER, lodBlend off - read from its
 * code, 2026-12-19, and selectable there with HKLM\Software\Metabyte
 * WickedGL_MipMap_Dither): each pixel takes its level from a dithered LOD, so
 * the line becomes a stippled band. In RtCW on .124 it cost Wicked3D 10 %
 * (106.4 against 118.0 fps, retro-agent vcr-kmd/evidence/perf_1219/rtcw).
 * 3dfx's own SGL ICD did what we do today (SST_TEX.C: "unsupported by sst").
 *
 * The ICD enables the dither at context creation (fxdd.c
 * grEnable(GR_ALLOW_MIPMAP_DITHER)). In a multi-sample AA mode Glide replaces
 * the dither with its sub-sample LOD dither for every mip-mapped texture
 * (gtex.c, FX_GLIDE_LOD_SUBSAMPLE_DITHER, on by default), so under AA this
 * switch changes nothing.
 *
 *   unset, 0, off, no, false   - the fallback (0.1.100 and earlier)
 *   1, on, yes, true, dither    - GR_MIPMAP_NEAREST_DITHER
 *
 * Needs fxdoom3.h (fxdm_offon) first. */
#ifndef FXTRILIN_H
#define FXTRILIN_H

#include <string.h>

#ifndef FXTRI_NEAREST   /* also in fxdrv.h, for the files that only test the mode */
#define FXTRI_NEAREST 0
#define FXTRI_DITHER  1
#endif

static __inline int
fxtri_mode(const char *e, int *known)
{
   if (e && (!strcmp(e, "dither") || !strcmp(e, "DITHER") || !strcmp(e, "Dither"))) {
      if (known)
         *known = 1;
      return FXTRI_DITHER;
   }
   return fxdm_offon(e, known) == FXDM_ON ? FXTRI_DITHER : FXTRI_NEAREST;
}

#endif /* FXTRILIN_H */
