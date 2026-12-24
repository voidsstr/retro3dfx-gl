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


#ifdef HAVE_CONFIG_H
#include "conf.h"
#endif

#if defined(FX)

#include "fxdrv.h"
#include "enums.h"
#include "image.h"
#include "teximage.h"
#include "texformat.h"
#include "texcompress.h"
#include "texobj.h"
#include "texstore.h"


/* no borders! can't halve 1x1! (stride > width * comp) not allowed */
static void
_mesa_halve2x2_teximage2d ( GLcontext *ctx,
			    struct gl_texture_image *texImage,
			    GLuint bytesPerPixel,
			    GLint srcWidth, GLint srcHeight,
			    const GLvoid *srcImage, GLvoid *dstImage )
{
   GLint i, j, k;
   GLint dstWidth = srcWidth / 2;
   GLint dstHeight = srcHeight / 2;
   GLint srcRowStride = srcWidth * bytesPerPixel;
   GLubyte *src = (GLubyte *)srcImage;
   GLubyte *dst = dstImage;

   GLuint bpt = 0;
   GLubyte *_s = NULL;
   GLubyte *_d = NULL;
   GLenum _t = 0;

   if (texImage->TexFormat->MesaFormat == MESA_FORMAT_RGB565) {
      _t = GL_UNSIGNED_SHORT_5_6_5_REV;
      bpt = bytesPerPixel;
   } else if (texImage->TexFormat->MesaFormat == MESA_FORMAT_ARGB4444) {
      _t = GL_UNSIGNED_SHORT_4_4_4_4_REV;
      bpt = bytesPerPixel;
   } else if (texImage->TexFormat->MesaFormat == MESA_FORMAT_ARGB1555) {
      _t = GL_UNSIGNED_SHORT_1_5_5_5_REV;
      bpt = bytesPerPixel;
   }
   if (bpt) {
      bytesPerPixel = 4;
      srcRowStride = srcWidth * bytesPerPixel;
      if (dstWidth == 0) {
         dstWidth = 1;
      }
      if (dstHeight == 0) {
         dstHeight = 1;
      }
      _s = src = MALLOC(srcRowStride * srcHeight);
      _d = dst = MALLOC(dstWidth * bytesPerPixel * dstHeight);
      _mesa_texstore_rgba8888(ctx, 2, GL_RGBA,
                              &_mesa_texformat_rgba8888_rev, src,
                              0, 0, 0, /* dstX/Y/Zoffset */
                              srcRowStride, /* dstRowStride */
                              0, /* dstImageStride */
                              srcWidth, srcHeight, 1,
                              texImage->Format, _t, srcImage, &ctx->DefaultPacking);
   }

   if (srcHeight == 1) {
      for (i = 0; i < dstWidth; i++) {
         for (k = 0; k < bytesPerPixel; k++) {
            dst[0] = (src[0] + src[bytesPerPixel] + 1) / 2;
            src++;
            dst++;
         }
         src += bytesPerPixel;
      }
   } else if (srcWidth == 1) {
      for (j = 0; j < dstHeight; j++) {
         for (k = 0; k < bytesPerPixel; k++) {
            dst[0] = (src[0] + src[srcRowStride] + 1) / 2;
            src++;
            dst++;
         }
         src += srcRowStride;
      }
   } else {
      for (j = 0; j < dstHeight; j++) {
         for (i = 0; i < dstWidth; i++) {
            for (k = 0; k < bytesPerPixel; k++) {
               dst[0] = (src[0] +
                         src[bytesPerPixel] +
                         src[srcRowStride] +
                         src[srcRowStride + bytesPerPixel] + 2) / 4;
               src++;
               dst++;
            }
            src += bytesPerPixel;
         }
         src += srcRowStride;
      }
   }

   if (bpt) {
      src = _s;
      dst = _d;
      texImage->TexFormat->StoreImage(ctx, 2, texImage->Format,
                                      texImage->TexFormat, dstImage,
                                      0, 0, 0, /* dstX/Y/Zoffset */
                                      dstWidth * bpt,
                                      0, /* dstImageStride */
                                      dstWidth, dstHeight, 1,
                                      GL_BGRA, CHAN_TYPE, dst, &ctx->DefaultPacking);
      FREE(dst);
      FREE(src);
   }
}


#if 0
void
fxPrintTextureData(tfxTexInfo * ti)
{
   fprintf(stderr, "Texture Data:\n");
   if (ti->tObj) {
      fprintf(stderr, "\tName: %d\n", ti->tObj->Name);
      fprintf(stderr, "\tBaseLevel: %d\n", ti->tObj->BaseLevel);
      fprintf(stderr, "\tSize: %d x %d\n",
	      ti->tObj->Image[0][ti->tObj->BaseLevel]->Width,
	      ti->tObj->Image[0][ti->tObj->BaseLevel]->Height);
   }
   else
      fprintf(stderr, "\tName: UNNAMED\n");
   fprintf(stderr, "\tLast used: %d\n", ti->lastTimeUsed);
   fprintf(stderr, "\tTMU: %ld\n", ti->whichTMU);
   fprintf(stderr, "\t%s\n", (ti->isInTM) ? "In TMU" : "Not in TMU");
   if (ti->tm[0])
      fprintf(stderr, "\tMem0: %x-%x\n", (unsigned) ti->tm[0]->startAddr,
	      (unsigned) ti->tm[0]->endAddr);
   if (ti->tm[1])
      fprintf(stderr, "\tMem1: %x-%x\n", (unsigned) ti->tm[1]->startAddr,
	      (unsigned) ti->tm[1]->endAddr);
   fprintf(stderr, "\tMipmaps: %d-%d\n", ti->minLevel, ti->maxLevel);
   fprintf(stderr, "\tFilters: min %d max %d\n",
	   (int) ti->minFilt, (int) ti->maxFilt);
   fprintf(stderr, "\tClamps: s %d t %d\n", (int) ti->sClamp,
	   (int) ti->tClamp);
   fprintf(stderr, "\tScales: s %f t %f\n", ti->sScale, ti->tScale);
   fprintf(stderr, "\t%s\n",
	   (ti->fixedPalette) ? "Fixed palette" : "Non fixed palette");
   fprintf(stderr, "\t%s\n", (ti->validated) ? "Validated" : "Not validated");
}
#endif


/************************************************************************/
/*************************** Texture Mapping ****************************/
/************************************************************************/

static void
fxTexInvalidate(GLcontext * ctx, struct gl_texture_object *tObj)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti;

   ti = fxTMGetTexInfo(tObj);
   if (ti->isInTM)
      fxTMMoveOutTM(fxMesa, tObj);	/* TO DO: SLOW but easy to write */

   ti->validated = GL_FALSE;
   fxMesa->new_state |= FX_NEW_TEXTURING;
}

static tfxTexInfo *
fxAllocTexObjData(fxMesaContext fxMesa)
{
   tfxTexInfo *ti;

   if (!(ti = CALLOC(sizeof(tfxTexInfo)))) {
      fprintf(stderr, "fxAllocTexObjData: ERROR: out of memory !\n");
      fxCloseHardware();
      exit(-1);
   }

   ti->validated = GL_FALSE;
   ti->isInTM = GL_FALSE;

   ti->whichTMU = FX_TMU_NONE;

   ti->tm[FX_TMU0] = NULL;
   ti->tm[FX_TMU1] = NULL;

   ti->minFilt = GR_TEXTUREFILTER_POINT_SAMPLED;
   ti->maxFilt = GR_TEXTUREFILTER_BILINEAR;

   ti->sClamp = GR_TEXTURECLAMP_WRAP;
   ti->tClamp = GR_TEXTURECLAMP_WRAP;

   ti->mmMode = GR_MIPMAP_NEAREST;
   ti->LODblend = FXFALSE;

   return ti;
}

void
fxDDTexBind(GLcontext * ctx, GLenum target, struct gl_texture_object *tObj)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxDDTexBind(%d, %x)\n", tObj->Name, (GLuint)tObj->DriverData);
   }

   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX=1: binding another texture (any
    * target) means the application is done specifying the pending one -
    * decide about its download now (fxsetup.c fxTMEagerFlush) */
   if (fxst_eager > 0)
      fxTMEagerFlush(ctx, tObj);

   if ((target != GL_TEXTURE_1D) && (target != GL_TEXTURE_2D))
      return;

   if (!tObj->DriverData) {
      tObj->DriverData = fxAllocTexObjData(fxMesa);
   }
   ti = fxTMGetTexInfo(tObj);

   fxMesa->texBindNumber++;
   ti->lastTimeUsed = fxMesa->texBindNumber;

   fxMesa->new_state |= FX_NEW_TEXTURING;
}

/* [retro3dfx 0.1.106 I4] fxwgl.c; declared again below with the QUIT-TRACE
 * hooks */
extern void rgl_log_x(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

void
fxDDTexEnv(GLcontext * ctx, GLenum target, GLenum pname,
	   const GLfloat * param)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      if (param)
	 fprintf(stderr, "fxDDTexEnv(%x, %x)\n", pname, (GLint) (*param));
      else
	 fprintf(stderr, "fxDDTexEnv(%x)\n", pname);
   }

   /* [retro3dfx 0.1.106 I4] The bias is the current unit's (Mesa keeps it in
    * gl_texture_unit's LodBias, and calls this only when it changes). Up to
    * 0.1.105 it went to both TMUs at once, whichever unit it was set on, and
    * a non-zero forced bias overwrote it at the next single-texture setup.
    * Now the unit is marked, and the texture setup FX_NEW_TEXTURING runs
    * gives each TMU the bias of the unit it samples (fxsetup.c
    * fxSetupLodBias, the rule in fxlodbias.h: the application's bias wins). */
   if (pname == GL_TEXTURE_LOD_BIAS_EXT) {
      const GLuint u = ctx->Texture.CurrentUnit;
      /* [0.1.106] the next setup of every TMU runs the bias rule again
       * (fxsetup.c fxSetupLodBias's exit) */
      fxSetupLodBiasChanged();
      if (u < 2 && !fxMesa->lodBiasSet[u]) {
         fxMesa->lodBiasSet[u] = GL_TRUE;
         /* once per unit and context: a frame that differs from 0.1.105's in
          * a title that sets a bias is expected, and this line says so */
         rgl_log_x("lodbias: the application set GL_TEXTURE_LOD_BIAS_EXT %g on unit %u - "
                   "that unit's texture gets it from now on (0.1.106 I4)",
                   (double) *param, (unsigned) u);
      }
   }

   fxMesa->new_state |= FX_NEW_TEXTURING;
}

void
fxDDTexParam(GLcontext * ctx, GLenum target, struct gl_texture_object *tObj,
	     GLenum pname, const GLfloat * params)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLenum param = (GLenum) (GLint) params[0];
   tfxTexInfo *ti;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxDDTexParam(%d, %x, %s, %s)\n",
                      tObj->Name, (GLuint) tObj->DriverData,
                      _mesa_lookup_enum_by_nr(pname),
                      _mesa_lookup_enum_by_nr(param));
   }

   if ((target != GL_TEXTURE_1D) && (target != GL_TEXTURE_2D))
      return;

   if (!tObj->DriverData)
      tObj->DriverData = fxAllocTexObjData(fxMesa);
   ti = fxTMGetTexInfo(tObj);

   switch (pname) {
   case GL_TEXTURE_MIN_FILTER:
      switch (param) {
      case GL_NEAREST:
	 ti->mmMode = GR_MIPMAP_DISABLE;
	 ti->minFilt = GR_TEXTUREFILTER_POINT_SAMPLED;
	 ti->LODblend = FXFALSE;
	 break;
      case GL_LINEAR:
	 ti->mmMode = GR_MIPMAP_DISABLE;
	 ti->minFilt = GR_TEXTUREFILTER_BILINEAR;
	 ti->LODblend = FXFALSE;
	 break;
      case GL_NEAREST_MIPMAP_LINEAR:
         /* [dBorca]
          * currently Napalm can't do single-pass trilinear,
          * because the way its combiners are set. So we fall back
          * to GL_NEAREST_MIPMAP_NEAREST. We'll let true trilinear
          * enabled for V2, V3.
          */
         if (!fxMesa->HaveCmbExt) {
	    if (fxMesa->haveTwoTMUs) {
	       ti->mmMode = GR_MIPMAP_NEAREST;
	       ti->LODblend = FXTRUE;
            } else {
	       ti->mmMode = GR_MIPMAP_NEAREST_DITHER;
	       ti->LODblend = FXFALSE;
            }
	    ti->minFilt = GR_TEXTUREFILTER_POINT_SAMPLED;
	    break;
         }
         if (fxtri_mode_cur == FXTRI_DITHER) {   /* [retro3dfx 0.1.101 candidate] fxtrilin.h */
            ti->mmMode = GR_MIPMAP_NEAREST_DITHER;
            ti->minFilt = GR_TEXTUREFILTER_POINT_SAMPLED;
            ti->LODblend = FXFALSE;
            break;
         }
      case GL_NEAREST_MIPMAP_NEAREST:
	 ti->mmMode = GR_MIPMAP_NEAREST;
	 ti->minFilt = GR_TEXTUREFILTER_POINT_SAMPLED;
	 ti->LODblend = FXFALSE;
	 break;
      case GL_LINEAR_MIPMAP_LINEAR:
         /* [dBorca]
          * currently Napalm can't do single-pass trilinear,
          * because the way its combiners are set. So we fall back
          * to GL_LINEAR_MIPMAP_NEAREST. We'll let true trilinear
          * enabled for V2, V3.
          */
         if (!fxMesa->HaveCmbExt) {
            if (fxMesa->haveTwoTMUs) {
               ti->mmMode = GR_MIPMAP_NEAREST;
               ti->LODblend = FXTRUE;
            } else {
               ti->mmMode = GR_MIPMAP_NEAREST_DITHER;
               ti->LODblend = FXFALSE;
            }
            ti->minFilt = GR_TEXTUREFILTER_BILINEAR;
            break;
         }
         if (fxtri_mode_cur == FXTRI_DITHER) {   /* [retro3dfx 0.1.101 candidate] fxtrilin.h */
            ti->mmMode = GR_MIPMAP_NEAREST_DITHER;
            ti->minFilt = GR_TEXTUREFILTER_BILINEAR;
            ti->LODblend = FXFALSE;
            break;
         }
      case GL_LINEAR_MIPMAP_NEAREST:
	 ti->mmMode = GR_MIPMAP_NEAREST;
	 ti->minFilt = GR_TEXTUREFILTER_BILINEAR;
	 ti->LODblend = FXFALSE;
	 break;
      default:
	 break;
      }
      fxTexInvalidate(ctx, tObj);
      /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX=1: a min filter can complete a
       * texture (a base-only image becomes complete under GL_LINEAR) and the
       * invalidation above moved it out; note it - its download is decided
       * once the application moves on (fxsetup.c fxTMEagerNote) */
      if (fxst_eager > 0)
         fxTMEagerNote(ctx, tObj);
      break;

   case GL_TEXTURE_MAG_FILTER:
      switch (param) {
      case GL_NEAREST:
	 ti->maxFilt = GR_TEXTUREFILTER_POINT_SAMPLED;
	 break;
      case GL_LINEAR:
	 ti->maxFilt = GR_TEXTUREFILTER_BILINEAR;
	 break;
      default:
	 break;
      }
      fxMesa->new_state |= FX_NEW_TEXTURING;
      break;

   case GL_TEXTURE_WRAP_S:
      switch (param) {
      case GL_MIRRORED_REPEAT:
         ti->sClamp = GR_TEXTURECLAMP_MIRROR_EXT;
         break;
      case GL_CLAMP_TO_BORDER: /* no-no, but don't REPEAT, either */
      case GL_CLAMP_TO_EDGE: /* CLAMP discarding border */
      case GL_CLAMP:
	 ti->sClamp = GR_TEXTURECLAMP_CLAMP;
	 break;
      case GL_REPEAT:
	 ti->sClamp = GR_TEXTURECLAMP_WRAP;
	 break;
      default:
	 break;
      }
      fxMesa->new_state |= FX_NEW_TEXTURING;
      break;

   case GL_TEXTURE_WRAP_T:
      switch (param) {
      case GL_MIRRORED_REPEAT:
         ti->tClamp = GR_TEXTURECLAMP_MIRROR_EXT;
         break;
      case GL_CLAMP_TO_BORDER: /* no-no, but don't REPEAT, either */
      case GL_CLAMP_TO_EDGE: /* CLAMP discarding border */
      case GL_CLAMP:
	 ti->tClamp = GR_TEXTURECLAMP_CLAMP;
	 break;
      case GL_REPEAT:
	 ti->tClamp = GR_TEXTURECLAMP_WRAP;
	 break;
      default:
	 break;
      }
      fxMesa->new_state |= FX_NEW_TEXTURING;
      break;

   case GL_TEXTURE_BORDER_COLOR:
      /* TO DO */
      break;

   case GL_TEXTURE_MIN_LOD:
      /* TO DO */
      break;
   case GL_TEXTURE_MAX_LOD:
      /* TO DO */
      break;
   case GL_TEXTURE_BASE_LEVEL:
      fxTexInvalidate(ctx, tObj);
      if (fxst_eager > 0)          /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX */
         fxTMEagerNote(ctx, tObj);
      break;
   case GL_TEXTURE_MAX_LEVEL:
      fxTexInvalidate(ctx, tObj);
      if (fxst_eager > 0)          /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX */
         fxTMEagerNote(ctx, tObj);
      break;

   default:
      break;
   }
}

/* [retro3dfx 0.1.79] QUIT-TRACE (fxrlog.h; defined in fxwgl.c - this file
 * does not include windows.h) */
extern unsigned long rgl_swaps;
extern int rgl_armed;
extern void rgl_sync_x(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
extern void rgl_maybe_arm_x(const char *why);
extern int rgl_sync_level_x(void);
extern void rgl_log_x(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* [retro3dfx 0.1.92] (fxwgl.c) */

static unsigned long rgl_texdels;

void
fxDDTexDel(GLcontext * ctx, struct gl_texture_object *tObj)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti = fxTMGetTexInfo(tObj);

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxDDTexDel(%d, %p)\n", tObj->Name, (void *) ti);
   }

   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: a deleted texture is never left
    * pending (fxsetup.c fxTMEagerForget) */
   if (fxst_eager > 0)
      fxTMEagerForget(tObj);

   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: a cube's hidden face textures
    * go with it (fxcube.c) */
   if (fxcm_mode_cur == FXCM_FACE && tObj->Target == GL_TEXTURE_CUBE_MAP_ARB)
      fxcfCubeDeleted(ctx, tObj);

   /* [retro3dfx 0.1.94] a later object at this address must not inherit the
    * DOT3 lookups' classification of this one (fxsetup.c fxcm_kind: keyed by
    * object and name) */
   fxcmForget(tObj);

   if (!ti) {
      /* [retro3dfx 0.1.94] no tfxTexInfo: the texture manager never held it -
       * every cube map (0.1.93 keeps its faces in Mesa's images, fxcmStoreFace,
       * and gives it none), a default or proxy object, a name never bound.
       * Mesa has already unlinked it and frees an object only through this
       * hook (glDeleteTextures, and the shared state at context teardown), so
       * returning here - as 0.1.93 did - leaked the object, every face image
       * and every stored face of every deleted cube (DOOM 3 purges its level
       * cube maps at every map load under com_purgeAll). */
      if (tObj->Target == GL_TEXTURE_CUBE_MAP_ARB)
         fxcm_freed++;
      _mesa_delete_texture_object(ctx, tObj);
      return;
   }

   /* [retro3dfx 0.1.79] QUIT-TRACE: a quit deletes hundreds - the first four,
    * then one in 32, and every one once armed */
   rgl_texdels++;
   if (rgl_sync_level_x() && (rgl_armed || rgl_texdels <= 4 || rgl_texdels % 32 == 0))
      rgl_sync_x("texdel #%lu (name %u) at swap %lu -> fxTMFreeTexture", rgl_texdels,
                 (unsigned) tObj->Name, rgl_swaps);
   fxTMFreeTexture(fxMesa, tObj);

   FREE(ti);
   tObj->DriverData = NULL;
   /* [retro3dfx 0.1.94] its palette's address may be a new texture's next:
    * no decoded normals (fxd3pal.h) may be found under it */
   fxd3p_gen++;

   /* Free mipmap images and the texture object itself */
   _mesa_delete_texture_object(ctx, tObj);
}


/**
 * Allocate a new texture object.
 * Called via ctx->Driver.NewTextureObject.
 * Note: this function will be called during context creation to
 * allocate the default texture objects.
 */
struct gl_texture_object *
fxDDNewTextureObject( GLcontext *ctx, GLuint name, GLenum target )
{
   struct gl_texture_object *obj;
   obj = _mesa_new_texture_object(ctx, name, target);
   return obj;
}


/*
 * Return true if texture is resident, false otherwise.
 */
GLboolean
fxDDIsTextureResident(GLcontext *ctx, struct gl_texture_object *tObj)
{
   tfxTexInfo *ti = fxTMGetTexInfo(tObj);
   return (ti && ti->isInTM);
}



/*
 * Convert a gl_color_table texture palette to Glide's format.
 */
static GrTexTable_t
convertPalette(const fxMesaContext fxMesa, FxU32 data[256], const struct gl_color_table *table)
{
   const GLubyte *tableUB = (const GLubyte *) table->Table;
   GLint width = table->Size;
   FxU32 r, g, b, a;
   GLint i;

   ASSERT(table->Type == GL_UNSIGNED_BYTE);

   switch (table->Format) {
   case GL_INTENSITY:
      for (i = 0; i < width; i++) {
	 r = tableUB[i];
	 g = tableUB[i];
	 b = tableUB[i];
	 a = tableUB[i];
	 data[i] = (a << 24) | (r << 16) | (g << 8) | b;
      }
      return fxMesa->HavePalExt ? GR_TEXTABLE_PALETTE_6666_EXT : GR_TEXTABLE_PALETTE;
   case GL_LUMINANCE:
      for (i = 0; i < width; i++) {
	 r = tableUB[i];
	 g = tableUB[i];
	 b = tableUB[i];
	 a = 255;
	 data[i] = (a << 24) | (r << 16) | (g << 8) | b;
      }
      return GR_TEXTABLE_PALETTE;
   case GL_ALPHA:
      for (i = 0; i < width; i++) {
	 r = g = b = 255;
	 a = tableUB[i];
	 data[i] = (a << 24) | (r << 16) | (g << 8) | b;
      }
      return fxMesa->HavePalExt ? GR_TEXTABLE_PALETTE_6666_EXT : GR_TEXTABLE_PALETTE;
   case GL_LUMINANCE_ALPHA:
      for (i = 0; i < width; i++) {
	 r = g = b = tableUB[i * 2 + 0];
	 a = tableUB[i * 2 + 1];
	 data[i] = (a << 24) | (r << 16) | (g << 8) | b;
      }
      return fxMesa->HavePalExt ? GR_TEXTABLE_PALETTE_6666_EXT : GR_TEXTABLE_PALETTE;
   default:
   case GL_RGB:
      for (i = 0; i < width; i++) {
	 r = tableUB[i * 3 + 0];
	 g = tableUB[i * 3 + 1];
	 b = tableUB[i * 3 + 2];
	 a = 255;
	 data[i] = (a << 24) | (r << 16) | (g << 8) | b;
      }
      return GR_TEXTABLE_PALETTE;
   case GL_RGBA:
      for (i = 0; i < width; i++) {
	 r = tableUB[i * 4 + 0];
	 g = tableUB[i * 4 + 1];
	 b = tableUB[i * 4 + 2];
	 a = tableUB[i * 4 + 3];
	 data[i] = (a << 24) | (r << 16) | (g << 8) | b;
      }
      return fxMesa->HavePalExt ? GR_TEXTABLE_PALETTE_6666_EXT : GR_TEXTABLE_PALETTE;
   }
}


void
fxDDTexPalette(GLcontext * ctx, struct gl_texture_object *tObj)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (tObj) {
      /* per-texture palette */
      tfxTexInfo *ti;
      if (TDFX_DEBUG & VERBOSE_DRIVER) {
	 fprintf(stderr, "fxDDTexPalette(%d, %x)\n",
		 tObj->Name, (GLuint) tObj->DriverData);
      }
      /* This might be a proxy texture. */
      if (!tObj->Palette.Table)
         return; 
      if (!tObj->DriverData)
         tObj->DriverData = fxAllocTexObjData(fxMesa);
      ti = fxTMGetTexInfo(tObj);
      ti->paltype = convertPalette(fxMesa, ti->palette.data, &tObj->Palette);
      /* [retro3dfx 0.1.94] a source palette changed in place: the DOT3
       * palette's decoded-normal cache and table key no longer hold
       * (fxd3pal.h; 0.1.93 kept a DOT3 palette built from the old entries) */
      fxd3p_gen++;
      if (rgl_armed)
         rgl_sync_x("palette(texture %u) at swap %lu", (unsigned) tObj->Name, rgl_swaps);
      fxTexInvalidate(ctx, tObj);
   }
   else {
      /* global texture palette */
      if (TDFX_DEBUG & VERBOSE_DRIVER) {
	 fprintf(stderr, "fxDDTexPalette(global)\n");
      }
      fxMesa->glbPalType = convertPalette(fxMesa, fxMesa->glbPalette.data, &ctx->Texture.Palette);
      fxMesa->new_state |= FX_NEW_TEXTURING;
      /* [retro3dfx 0.1.93] the download below replaces any DOT3 palette in the
       * table (fxdoom3.h), and may change the table type: re-source the next
       * paletted texture (the shadow's key has no table type) */
      fxMesa->d3palInHw = GL_FALSE;
      fxMesa->d3palKey = 0;
      fxd3p_gen++;   /* [retro3dfx 0.1.94] fxd3pal.h: the decoded normals of the old table go */
      fxShadowInvalidateTexSource();

      /* [retro3dfx 0.1.79] QUIT-TRACE: Quake II resets the shared palette in
       * CL_Disconnect, i.e. at quit - a late one arms the per-swap log */
      rgl_maybe_arm_x("a global palette download");
      rgl_sync_x("palette(global) at swap %lu: grTexDownloadTable(type %d) ->", rgl_swaps,
                 (int) fxMesa->glbPalType);
      grTexDownloadTable(fxMesa->glbPalType, &(fxMesa->glbPalette));
      rgl_sync_x("palette(global): grTexDownloadTable returned");
   }
}


void
fxDDTexUseGlbPalette(GLcontext * ctx, GLboolean state)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxDDTexUseGlbPalette(%d)\n", state);
   }

   fxMesa->haveGlobalPaletteTexture = state;
   fxMesa->new_state |= FX_NEW_TEXTURING;
}


static int
logbase2(int n)
{
   GLint i = 1;
   GLint log2 = 0;

   if (n < 0) {
      return -1;
   }

   while (n > i) {
      i *= 2;
      log2++;
   }
   if (i != n) {
      return -1;
   }
   else {
      return log2;
   }
}


/* fxTexGetInfo
 * w, h     - source texture width and height
 * lodlevel - Glide lod level token for the larger texture dimension
 * ar       - Glide aspect ratio token
 * sscale   - S scale factor used during triangle setup
 * tscale   - T scale factor used during triangle setup
 * wscale   - OpenGL -> Glide image width scale factor
 * hscale   - OpenGL -> Glide image height scale factor
 */
int
fxTexGetInfo(int w, int h, GrLOD_t * lodlevel, GrAspectRatio_t * ar,
	     float *sscale, float *tscale,
	     int *wscale, int *hscale)
{
   int logw, logh, ws, hs;
   GrLOD_t l;
   GrAspectRatio_t aspectratio;
   float s, t;

   logw = logbase2(w);
   logh = logbase2(h);

   l = MAX2(logw, logh);
   aspectratio = logw - logh;
   ws = hs = 1;
   s = t = 256.0f;

   /* hardware only allows a maximum aspect ratio of 8x1, so handle
    * |aspectratio| > 3 by scaling the image and using an 8x1 aspect
    * ratio
    */
   switch (aspectratio) {
   case 0:
      break;
   case 1:
      t = 128.0f;
      break;
   case 2:
      t = 64.0f;
      break;
   case 3:
      t = 32.0f;
      break;
   case -1:
      s = 128.0f;
      break;
   case -2:
      s = 64.0f;
      break;
   case -3:
      s = 32.0f;
      break;
   default:
      if (aspectratio > 3) {
         t = 32.0f;
         hs = 1 << (aspectratio - 3);
         aspectratio = GR_ASPECT_LOG2_8x1;
      } else /*if (aspectratio < -3)*/ {
         s = 32.0f;
         ws = 1 << (-aspectratio - 3);
         aspectratio = GR_ASPECT_LOG2_1x8;
      }
   }

   if (lodlevel)
      (*lodlevel) = l;

   if (ar)
      (*ar) = aspectratio;

   if (sscale)
      (*sscale) = s;

   if (tscale)
      (*tscale) = t;

   if (wscale)
      (*wscale) = ws;

   if (hscale)
      (*hscale) = hs;


   return 1;
}

/* [retro3dfx 0.1.93] RETROGL_CUBEMAP (fxdoom3.h): the VSA-100 cannot sample a
 * cube map, so a face never reaches texture memory. It is kept in system
 * memory instead - level BaseLevel only, RGBA8 (Mesa's GLchan RGBA, so Mesa
 * frees it), at most FXCM_MAX_STORED texels a side - for the DOT3 lookups
 * (fxsetup.c fxcm_sample); every other level, and a larger face, keeps only
 * its dimensions, which is all Mesa's completeness test reads. [0.1.94] A
 * level specified without texels gets zeroed storage for the sub-images that
 * define it, a compressed one keeps its dimensions (fxdoom3.h fxcm_keep). The
 * texture object gets no tfxTexInfo, so the texture manager never sees it -
 * and fxDDTexDel frees it itself (0.1.93 leaked every one). */
static GLboolean
fxcm_is_face(GLenum target)
{
   return target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB
       && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z_ARB;
}

/* [0.1.93-fix] Store (part of) a cube face as R,G,B,A bytes, whatever its
 * base format. The face's TexFormat is _mesa_texformat_rgba (GLchan RGBA =
 * bytes R,G,B,A, CHAN_BITS 8), but that format's StoreImage
 * (_mesa_texstore_rgba) copies components_in_format(base) bytes per texel of
 * a temporary image it has already expanded to four: a GL_RGB8 face - DOOM
 * 3's 32x32 normalisation cube in every configuration, and its 2x2 ambient
 * cube under image_useNormalCompression 1 - was squashed into 3/4 of each row
 * and the last quarter never written (the 0.1.93 audit, verified), so the
 * per-vertex light term and the palette's light texel read misplaced or
 * uninitialised texels and fxcm_kind could never tell either cube. Mesa's
 * 32-bit store into rgba8888_rev expands every colour base the GL way (RGB:
 * A=1; L: LLL1; A: 000A; I: IIII; LA: LLLA) into the same byte layout and
 * honours the offsets and the row stride. Any other base keeps dimensions
 * only (GL_FALSE). */
static GLboolean
fxcm_store(GLcontext *ctx, struct gl_texture_image *ti,
           GLint x, GLint y, GLint w, GLint h,
           GLenum format, GLenum type, const GLvoid *pixels,
           const struct gl_pixelstore_attrib *packing)
{
   switch (ti->Format) {
   case GL_RGBA: case GL_RGB: case GL_LUMINANCE: case GL_LUMINANCE_ALPHA:
   case GL_ALPHA: case GL_INTENSITY:
      break;
   default:
      return GL_FALSE;
   }
   if (!pixels) {
      /* [0.1.94] specified without texels (glTexImage2D with NULL pixels):
       * GL leaves them undefined until a sub-image defines them - zeroed, so
       * the storage is there for glTexSubImage2D / glCopyTexSubImage2D to
       * land in (fxdoom3.h fxcm_keep) */
      GLint row;
      for (row = 0; row < h; row++)
         _mesa_bzero((GLubyte *) ti->Data + ((y + row) * ti->Width + x) * 4, w * 4);
      return GL_TRUE;
   }
   return _mesa_texformat_rgba8888_rev.StoreImage(ctx, 2, ti->Format,
                                                  &_mesa_texformat_rgba8888_rev,
                                                  ti->Data, x, y, 0,
                                                  ti->Width * 4, 0, w, h, 1,
                                                  format, type, pixels, packing);
}

/* compressed = the level came through glCompressedTexImage2D (its texels are
 * not decoded here) */
static void
fxcmStoreFace(GLcontext *ctx, GLint level, GLint width, GLint height,
              GLenum format, GLenum type, const GLvoid *pixels,
              const struct gl_pixelstore_attrib *packing,
              struct gl_texture_object *texObj,
              struct gl_texture_image *texImage, GLboolean compressed)
{
   fxcmForget(texObj);   /* any (re)specified face changes what fxcm_kind sees */
   texImage->TexFormat = &_mesa_texformat_rgba;
   texImage->FetchTexelc = texImage->TexFormat->FetchTexel2D;
   texImage->FetchTexelf = texImage->TexFormat->FetchTexel2Df;
   texImage->IsCompressed = GL_FALSE;   /* stored as RGBA, whatever was asked */
   texImage->CompressedSize = 0;
   /* [0.1.94] fxdoom3.h fxcm_keep: 0.1.93 kept nothing of a face specified
    * with NULL pixels, so a sub-image filling it later never reached the
    * lookups (the 0.1.93 audit) - it now gets zeroed storage (TEXELS and ZERO
    * go on; fxcm_store zeroes when there are no pixels) */
   switch (fxcm_keep(level, texObj->BaseLevel, width, height, pixels != NULL, compressed)) {
   case FXCM_KEEP_BIG:
      fxcm_big++;
      return;
   case FXCM_KEEP_DIMS:
      return;
   default:
      break;
   }
   texImage->Data = MESA_PBUFFER_ALLOC(width * height * 4);
   if (!texImage->Data) {
      _mesa_error(ctx, GL_OUT_OF_MEMORY, "glTexImage2D(cube face)");
      return;
   }
   if (!fxcm_store(ctx, texImage, 0, 0, width, height,
                   format, type, pixels, packing)) {
      MESA_PBUFFER_FREE(texImage->Data);
      texImage->Data = NULL;
      return;
   }
   if (pixels)
      fxcm_faces++;
   else
      fxcm_nulls++;
}

static GLboolean
fxIsTexSupported(GLenum target, GLint internalFormat,
		 const struct gl_texture_image *image)
{
   if ((target != GL_TEXTURE_1D) && (target != GL_TEXTURE_2D))
      return GL_FALSE;

#if 0
   if (!fxTexGetInfo(image->Width, image->Height, NULL, NULL, NULL, NULL, NULL, NULL))
       return GL_FALSE;
#endif

   if (image->Border > 0)
      return GL_FALSE;

   return GL_TRUE;
}


/**********************************************************************/
/**** NEW TEXTURE IMAGE FUNCTIONS                                  ****/
/**********************************************************************/
extern void
fxt1_decode_1 (const void *texture, int width,
               int i, int j, unsigned char *rgba);

/* Texel-fetch functions for software texturing and glGetTexImage().
 * We should have been able to use some "standard" fetch functions (which
 * may get defined in texutil.c) but we have to account for scaled texture
 * images on tdfx hardware (the 8:1 aspect ratio limit).
 * Hence, we need special functions here.
 */

static void
fetch_intensity8(const struct gl_texture_image *texImage,
		 GLint i, GLint j, GLint k, GLchan *rgba)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLubyte *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLubyte *) texImage->Data) + j * mml->width + i;
   rgba[RCOMP] = *texel;
   rgba[GCOMP] = *texel;
   rgba[BCOMP] = *texel;
   rgba[ACOMP] = *texel;
}


static void
fetch_luminance8(const struct gl_texture_image *texImage,
		 GLint i, GLint j, GLint k, GLchan *rgba)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLubyte *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLubyte *) texImage->Data) + j * mml->width + i;
   rgba[RCOMP] = *texel;
   rgba[GCOMP] = *texel;
   rgba[BCOMP] = *texel;
   rgba[ACOMP] = 255;
}


static void
fetch_alpha8(const struct gl_texture_image *texImage,
	     GLint i, GLint j, GLint k, GLchan *rgba)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLubyte *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLubyte *) texImage->Data) + j * mml->width + i;
   rgba[RCOMP] = 255;
   rgba[GCOMP] = 255;
   rgba[BCOMP] = 255;
   rgba[ACOMP] = *texel;
}


static void
fetch_index8(const struct gl_texture_image *texImage,
	     GLint i, GLint j, GLint k, GLchan *indexOut)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLubyte *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLubyte *) texImage->Data) + j * mml->width + i;
   *indexOut = *texel;
}


static void
fetch_luminance8_alpha8(const struct gl_texture_image *texImage,
			GLint i, GLint j, GLint k, GLchan *rgba)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLubyte *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLubyte *) texImage->Data) + (j * mml->width + i) * 2;
   rgba[RCOMP] = texel[0];
   rgba[GCOMP] = texel[0];
   rgba[BCOMP] = texel[0];
   rgba[ACOMP] = texel[1];
}


static void
fetch_r5g6b5(const struct gl_texture_image *texImage,
	     GLint i, GLint j, GLint k, GLchan *rgba)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLushort *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLushort *) texImage->Data) + j * mml->width + i;
   rgba[RCOMP] = FX_rgb_scale_5[(*texel >> 11) & 0x1F];
   rgba[GCOMP] = FX_rgb_scale_6[(*texel >>  5) & 0x3F];
   rgba[BCOMP] = FX_rgb_scale_5[ *texel        & 0x1F];
   rgba[ACOMP] = 255;
}


static void
fetch_r4g4b4a4(const struct gl_texture_image *texImage,
	       GLint i, GLint j, GLint k, GLchan *rgba)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLushort *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLushort *) texImage->Data) + j * mml->width + i;
   rgba[RCOMP] = FX_rgb_scale_4[(*texel >>  8) & 0xF];
   rgba[GCOMP] = FX_rgb_scale_4[(*texel >>  4) & 0xF];
   rgba[BCOMP] = FX_rgb_scale_4[ *texel        & 0xF];
   rgba[ACOMP] = FX_rgb_scale_4[(*texel >> 12) & 0xF];
}


static void
fetch_r5g5b5a1(const struct gl_texture_image *texImage,
	       GLint i, GLint j, GLint k, GLchan *rgba)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
   const GLushort *texel;

   i = i * mml->wScale;
   j = j * mml->hScale;

   texel = ((GLushort *) texImage->Data) + j * mml->width + i;
   rgba[RCOMP] = FX_rgb_scale_5[(*texel >> 10) & 0x1F];
   rgba[GCOMP] = FX_rgb_scale_5[(*texel >>  5) & 0x1F];
   rgba[BCOMP] = FX_rgb_scale_5[ *texel        & 0x1F];
   rgba[ACOMP] = (*texel >> 15) * 255;
}


static void
fetch_a8r8g8b8(const struct gl_texture_image *texImage,
	       GLint i, GLint j, GLint k, GLchan *rgba)
{
    const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);
    const GLuint *texel;

    i = i * mml->wScale;
    j = j * mml->hScale;

    texel = ((GLuint *) texImage->Data) + j * mml->width + i;
    rgba[RCOMP] = (((*texel) >> 16) & 0xff);
    rgba[GCOMP] = (((*texel) >>  8) & 0xff);
    rgba[BCOMP] = (((*texel)      ) & 0xff);
    rgba[ACOMP] = (((*texel) >> 24) & 0xff);
}


/* [retro3dfx 0.1.106] FXT1 texel fetches (swrast's fallback, the
 * mipmap generator): the level is stored at a whole number of 8x4 blocks per
 * block row (_mesa_compressed_row_stride), and fxt1_decode_1 finds a texel's
 * block from the width it is given - so it gets the width rounded up to a
 * block, fxtc_fxt1_row_width, as fxtc_unforce_level has since 0.1.92. With
 * mml->width a level narrower than 8 and taller than 4 (4x8, 2x8, 1x16 - the
 * small mipmaps of a tall texture) read row 4 and below from the first block
 * row. For a width of 8 or more the two are the same number. */
static void
fetch_rgb_fxt1(const struct gl_texture_image *texImage,
	       GLint i, GLint j, GLint k, GLchan *rgba)
{
    const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);

    i = i * mml->wScale;
    j = j * mml->hScale;

    fxt1_decode_1(texImage->Data,
                  (GLint) fxtc_fxt1_row_width((unsigned int) mml->width), i, j, rgba);
    rgba[ACOMP] = 255;
}


static void
fetch_rgba_fxt1(const struct gl_texture_image *texImage,
		GLint i, GLint j, GLint k, GLchan *rgba)
{
    const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);

    i = i * mml->wScale;
    j = j * mml->hScale;

    fxt1_decode_1(texImage->Data,
                  (GLint) fxtc_fxt1_row_width((unsigned int) mml->width), i, j, rgba);
}


static void
fetch_rgb_dxt1(const struct gl_texture_image *texImage,
	       GLint i, GLint j, GLint k, GLchan *rgba)
{
    const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);

    i = i * mml->wScale;
    j = j * mml->hScale;

    _mesa_texformat_rgb_dxt1.FetchTexel2D(texImage, i, j, k, rgba);
}


static void
fetch_rgba_dxt1(const struct gl_texture_image *texImage,
		GLint i, GLint j, GLint k, GLchan *rgba)
{
    const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);

    i = i * mml->wScale;
    j = j * mml->hScale;

    _mesa_texformat_rgba_dxt1.FetchTexel2D(texImage, i, j, k, rgba);
}


static void
fetch_rgba_dxt3(const struct gl_texture_image *texImage,
		GLint i, GLint j, GLint k, GLchan *rgba)
{
    const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);

    i = i * mml->wScale;
    j = j * mml->hScale;

    _mesa_texformat_rgba_dxt3.FetchTexel2D(texImage, i, j, k, rgba);
}


static void
fetch_rgba_dxt5(const struct gl_texture_image *texImage,
		GLint i, GLint j, GLint k, GLchan *rgba)
{
    const tfxMipMapLevel *mml = FX_MIPMAP_DATA(texImage);

    i = i * mml->wScale;
    j = j * mml->hScale;

    _mesa_texformat_rgba_dxt5.FetchTexel2D(texImage, i, j, k, rgba);
}


#if 0
static void
PrintTexture(int w, int h, int c, const GLubyte * data)
{
   int i, j;
   for (i = 0; i < h; i++) {
      for (j = 0; j < w; j++) {
	 if (c == 2)
	    fprintf(stderr, "%02x %02x  ", data[0], data[1]);
	 else if (c == 3)
	    fprintf(stderr, "%02x %02x %02x  ", data[0], data[1], data[2]);
	 data += c;
      }
      fprintf(stderr, "\n");
   }
}
#endif


const struct gl_texture_format *
fxDDChooseTextureFormat( GLcontext *ctx, GLint internalFormat,
                         GLenum srcFormat, GLenum srcType )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLboolean allow32bpt = fxMesa->HaveTexFmt;

   if (TDFX_DEBUG & VERBOSE_TEXTURE) {
      fprintf(stderr, "fxDDChooseTextureFormat(...)\n");
   }

   switch (internalFormat) {
   case GL_COMPRESSED_RGB:
     /* intentional fall through */
   case 3:
   case GL_RGB:
     if ( srcFormat == GL_RGB && srcType == GL_UNSIGNED_SHORT_5_6_5 ) {
       return &_mesa_texformat_rgb565;
     }
     /* intentional fall through */
   case GL_RGB8:
   case GL_RGB10:
   case GL_RGB12:
   case GL_RGB16:
      return (allow32bpt) ? &_mesa_texformat_argb8888
                          : &_mesa_texformat_rgb565;
   case GL_RGBA2:
   case GL_RGBA4:
      return &_mesa_texformat_argb4444;
   case GL_COMPRESSED_RGBA:
     /* intentional fall through */
   case 4:
   case GL_RGBA:
     if ( srcFormat == GL_BGRA ) {
       if ( srcType == GL_UNSIGNED_INT_8_8_8_8_REV ) {
         return &_mesa_texformat_argb8888;
       }
       else if ( srcType == GL_UNSIGNED_SHORT_4_4_4_4_REV ) {
         return &_mesa_texformat_argb4444;
       }
       else if ( srcType == GL_UNSIGNED_SHORT_1_5_5_5_REV ) {
         return &_mesa_texformat_argb1555;
       }
     }
     /* intentional fall through */
   case GL_RGBA8:
   case GL_RGB10_A2:
   case GL_RGBA12:
   case GL_RGBA16:
      return (allow32bpt) ? &_mesa_texformat_argb8888
                          : &_mesa_texformat_argb4444;
   case GL_INTENSITY:
   case GL_INTENSITY4:
   case GL_INTENSITY8:
   case GL_INTENSITY12:
   case GL_INTENSITY16:
   case GL_COMPRESSED_INTENSITY:
      return &_mesa_texformat_i8;
   case 1:
   case GL_LUMINANCE:
   case GL_LUMINANCE4:
   case GL_LUMINANCE8:
   case GL_LUMINANCE12:
   case GL_LUMINANCE16:
   case GL_COMPRESSED_LUMINANCE:
      return &_mesa_texformat_l8;
   case GL_ALPHA:
   case GL_ALPHA4:
   case GL_ALPHA8:
   case GL_ALPHA12:
   case GL_ALPHA16:
   case GL_COMPRESSED_ALPHA:
      return &_mesa_texformat_a8;
   case GL_COLOR_INDEX:
   case GL_COLOR_INDEX1_EXT:
   case GL_COLOR_INDEX2_EXT:
   case GL_COLOR_INDEX4_EXT:
   case GL_COLOR_INDEX8_EXT:
   case GL_COLOR_INDEX12_EXT:
   case GL_COLOR_INDEX16_EXT:
      return &_mesa_texformat_ci8;
   case 2:
   case GL_LUMINANCE_ALPHA:
   case GL_LUMINANCE4_ALPHA4:
   case GL_LUMINANCE6_ALPHA2:
   case GL_LUMINANCE8_ALPHA8:
   case GL_LUMINANCE12_ALPHA4:
   case GL_LUMINANCE12_ALPHA12:
   case GL_LUMINANCE16_ALPHA16:
   case GL_COMPRESSED_LUMINANCE_ALPHA:
      return &_mesa_texformat_al88;
   case GL_R3_G3_B2:
   case GL_RGB4:
   case GL_RGB5:
      return &_mesa_texformat_rgb565;
   case GL_RGB5_A1:
      return &_mesa_texformat_argb1555;
   /* GL_EXT_texture_compression_s3tc */
   /* GL_S3_s3tc */
   case GL_COMPRESSED_RGB_S3TC_DXT1_EXT:
   case GL_RGB_S3TC:
   case GL_RGB4_S3TC:
      return &_mesa_texformat_rgb_dxt1;
   case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
      return &_mesa_texformat_rgba_dxt1;
   case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
   case GL_RGBA_S3TC:
   case GL_RGBA4_S3TC:
      return &_mesa_texformat_rgba_dxt3;
   case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
      return &_mesa_texformat_rgba_dxt5;
   /* GL_3DFX_texture_compression_FXT1 */
   case GL_COMPRESSED_RGB_FXT1_3DFX:
      return &_mesa_texformat_rgb_fxt1;
   case GL_COMPRESSED_RGBA_FXT1_3DFX:
      return &_mesa_texformat_rgba_fxt1;
   default:
      _mesa_problem(NULL, "unexpected format in fxDDChooseTextureFormat");
      return NULL;
   }
}


static GrTextureFormat_t
fxGlideFormat(GLint mesaFormat)
{
   switch (mesaFormat) {
   case MESA_FORMAT_I8:
      return GR_TEXFMT_ALPHA_8;
   case MESA_FORMAT_A8:
      return GR_TEXFMT_ALPHA_8;
   case MESA_FORMAT_L8:
      return GR_TEXFMT_INTENSITY_8;
   case MESA_FORMAT_CI8:
      return GR_TEXFMT_P_8;
   case MESA_FORMAT_AL88:
      return GR_TEXFMT_ALPHA_INTENSITY_88;
   case MESA_FORMAT_RGB565:
      return GR_TEXFMT_RGB_565;
   case MESA_FORMAT_ARGB4444:
      return GR_TEXFMT_ARGB_4444;
   case MESA_FORMAT_ARGB1555:
      return GR_TEXFMT_ARGB_1555;
   case MESA_FORMAT_ARGB8888:
      return GR_TEXFMT_ARGB_8888;
   case MESA_FORMAT_RGB_FXT1:
   case MESA_FORMAT_RGBA_FXT1:
     return GR_TEXFMT_ARGB_CMP_FXT1;
   case MESA_FORMAT_RGB_DXT1:
   case MESA_FORMAT_RGBA_DXT1:
     return GR_TEXFMT_ARGB_CMP_DXT1;
   case MESA_FORMAT_RGBA_DXT3:
     return GR_TEXFMT_ARGB_CMP_DXT3;
   case MESA_FORMAT_RGBA_DXT5:
     return GR_TEXFMT_ARGB_CMP_DXT5;
   default:
      _mesa_problem(NULL, "Unexpected format in fxGlideFormat");
      return 0;
   }
}


static FetchTexelFuncC
fxFetchFunction(GLint mesaFormat)
{
   switch (mesaFormat) {
   case MESA_FORMAT_I8:
      return &fetch_intensity8;
   case MESA_FORMAT_A8:
      return &fetch_alpha8;
   case MESA_FORMAT_L8:
      return &fetch_luminance8;
   case MESA_FORMAT_CI8:
      return &fetch_index8;
   case MESA_FORMAT_AL88:
      return &fetch_luminance8_alpha8;
   case MESA_FORMAT_RGB565:
      return &fetch_r5g6b5;
   case MESA_FORMAT_ARGB4444:
      return &fetch_r4g4b4a4;
   case MESA_FORMAT_ARGB1555:
      return &fetch_r5g5b5a1;
   case MESA_FORMAT_ARGB8888:
      return &fetch_a8r8g8b8;
   case MESA_FORMAT_RGB_FXT1:
      return &fetch_rgb_fxt1;
   case MESA_FORMAT_RGBA_FXT1:
      return &fetch_rgba_fxt1;
   case MESA_FORMAT_RGB_DXT1:
      return &fetch_rgb_dxt1;
   case MESA_FORMAT_RGBA_DXT1:
      return &fetch_rgba_dxt1;
   case MESA_FORMAT_RGBA_DXT3:
      return &fetch_rgba_dxt3;
   case MESA_FORMAT_RGBA_DXT5:
      return &fetch_rgba_dxt5;
   default:
      _mesa_problem(NULL, "Unexpected format in fxFetchFunction");
      return NULL;
   }
}


static GLboolean
adjust2DRatio (GLcontext *ctx,
	       GLint xoffset, GLint yoffset,
	       GLint width, GLint height,
	       GLenum format, GLenum type, const GLvoid *pixels,
	       const struct gl_pixelstore_attrib *packing,
	       tfxMipMapLevel *mml,
	       struct gl_texture_image *texImage,
	       GLint texelBytes,
	       GLint dstRowStride)
{
   const GLint newWidth = width * mml->wScale;
   const GLint newHeight = height * mml->hScale;
   GLvoid *tempImage;

   if (!texImage->IsCompressed) {
      GLubyte *destAddr;
      tempImage = MALLOC(width * height * texelBytes);
      if (!tempImage) {
         return GL_FALSE;
      }

      texImage->TexFormat->StoreImage(ctx, 2, texImage->Format,
                                      texImage->TexFormat, tempImage,
                                      0, 0, 0, /* dstX/Y/Zoffset */
                                      width * texelBytes, /* dstRowStride */
                                      0, /* dstImageStride */
                                      width, height, 1,
                                      format, type, pixels, packing);

      /* now rescale */
      /* compute address of dest subimage within the overal tex image */
      destAddr = (GLubyte *) texImage->Data
         + (yoffset * mml->hScale * mml->width
            + xoffset * mml->wScale) * texelBytes;

      _mesa_rescale_teximage2d(texelBytes,
                               dstRowStride, /* dst stride */
                               width, height,
                               newWidth, newHeight,
                               tempImage, destAddr);
   } else {
      const GLint rawBytes = 4;
      GLvoid *rawImage = MALLOC(width * height * rawBytes);
      if (!rawImage) {
         return GL_FALSE;
      }
      tempImage = MALLOC(newWidth * newHeight * rawBytes);
      if (!tempImage) {
         return GL_FALSE;
      }
      /* unpack image, apply transfer ops and store in rawImage */
      _mesa_texstore_rgba8888(ctx, 2, GL_RGBA,
                              &_mesa_texformat_rgba8888_rev, rawImage,
                              0, 0, 0, /* dstX/Y/Zoffset */
                              width * rawBytes, /* dstRowStride */
                              0, /* dstImageStride */
                              width, height, 1,
                              format, type, pixels, packing);
      _mesa_rescale_teximage2d(rawBytes,
                               newWidth * rawBytes, /* dst stride */
                               width, height, /* src */
                               newWidth, newHeight, /* dst */
                               rawImage /*src*/, tempImage /*dst*/ );
      texImage->TexFormat->StoreImage(ctx, 2, texImage->Format,
                                      texImage->TexFormat, texImage->Data,
                                      xoffset * mml->wScale, yoffset * mml->hScale, 0, /* dstX/Y/Zoffset */
                                      dstRowStride,
                                      0, /* dstImageStride */
                                      newWidth, newHeight, 1,
                                      GL_RGBA, CHAN_TYPE, tempImage, &ctx->DefaultPacking);
      FREE(rawImage);
   }

   FREE(tempImage);

   return GL_TRUE;
}


/* [retro3dfx 0.1.92] RETROGL_TEXCOMPRESS=force (fxtexcomp.h holds the decision
 * and the reasoning). Nothing in this block runs in any other mode:
 * fxDDTexImage2D gathers a level's force inputs only when fxtc_mode_cur ==
 * FXTC_FORCE on a Voodoo4/5 (and passes NULL to fxtc_teximage otherwise), the
 * level and texture flags read here are only ever set in that mode, and the
 * dispatch wrappers at the end are installed (fxtcForceInstall, from
 * fxMesaCreateContext) only then. */

/* > 0 while a glCopyTexImage2D runs (fxtc_CopyTexImage2D): fxDDTexImage2D's
 * texels then come from the framebuffer */
static int fxtc_copying;

/* a level force stored as FXT1 that still holds it (a glCompressedTexImage2D
 * since clears fxtcForced: data that arrives compressed is the application's) */
static GLboolean
fxtc_level_forced(const struct gl_texture_image *img)
{
   const tfxMipMapLevel *mml = FX_MIPMAP_DATA(img);

   return mml && mml->fxtcForced && img->IsCompressed && img->Data &&
          (img->TexFormat == &_mesa_texformat_rgb_fxt1 ||
           img->TexFormat == &_mesa_texformat_rgba_fxt1);
}

/* Re-store a forced level uncompressed: the level 0.1.91 would have made from
 * the same glTexImage2D - its internal format, fxDDChooseTextureFormat's
 * choice for its internal format and source format/type, the Glide format
 * and fetch functions that go with it - filled with the level's FXT1 texels
 * decoded, i.e. the picture the card showed. The level keeps its stored size
 * (mml->width x height, the 8:1 aspect fix-up included), as a plain level is
 * stored. GL_FALSE (the level untouched, still FXT1) when the memory is not
 * there. */
static GLboolean
fxtc_unforce_level(GLcontext *ctx, struct gl_texture_image *img)
{
   tfxMipMapLevel *mml = FX_MIPMAP_DATA(img);
   const GLint w = mml->width, h = mml->height;
   const GLint bw = (GLint) fxtc_fxt1_row_width((unsigned int) w);
   const GLboolean rgb = (img->TexFormat == &_mesa_texformat_rgb_fxt1);
   const struct gl_texture_format *plain;
   GLubyte *rgba;
   GLvoid *data;
   GLint x, y, texelBytes;
   GLuint xfer;

   plain = (*ctx->Driver.ChooseTextureFormat)(ctx, mml->fxtcAsked,
                                              mml->fxtcSrcFormat, mml->fxtcSrcType);
   if (!plain || !plain->StoreImage || plain->TexelBytes <= 0)
      return GL_FALSE;
   texelBytes = plain->TexelBytes;
   rgba = (GLubyte *) MALLOC(w * h * 4);
   data = MESA_PBUFFER_ALLOC(w * h * texelBytes);
   if (!rgba || !data) {
      if (rgba)
         FREE(rgba);
      if (data)
         MESA_PBUFFER_FREE(data);
      return GL_FALSE;
   }
   for (y = 0; y < h; y++) {
      for (x = 0; x < w; x++) {
         GLubyte *t = rgba + (y * w + x) * 4;
         fxt1_decode_1(img->Data, bw, x, y, t);
         if (rgb)
            t[ACOMP] = 255;        /* as fetch_rgb_fxt1 reads it */
      }
   }
   /* the texels went through the pixel transfer operations once, when the
    * glTexImage2D stored them: not again */
   xfer = ctx->_ImageTransferState;
   ctx->_ImageTransferState = 0;
   plain->StoreImage(ctx, 2, img->Format, plain, data,
                     0, 0, 0, /* dstX/Y/Zoffset */
                     w * texelBytes, /* dstRowStride */
                     0, /* dstImageStride */
                     w, h, 1,
                     GL_RGBA, GL_UNSIGNED_BYTE, rgba, &ctx->DefaultPacking);
   ctx->_ImageTransferState = xfer;
   FREE(rgba);
   MESA_PBUFFER_FREE(img->Data);
   img->Data = data;
   img->IntFormat = mml->fxtcAsked;
   img->IsCompressed = GL_FALSE;
   img->CompressedSize = 0;
   img->TexFormat = plain;
   img->FetchTexelc = fxFetchFunction(plain->MesaFormat);
   img->FetchTexelf = plain->FetchTexel2Df;   /* what Mesa sets for a plain level */
   mml->glideFormat = fxGlideFormat(plain->MesaFormat);
   mml->fxtcForced = GL_FALSE;
   return GL_TRUE;
}

/* every forced level of tObj but `skip` back to uncompressed (the texture
 * leaves texture memory and is validated and downloaded again at its next
 * use); mark: the texture is updated in place from now on - none of its
 * levels is forced while the game keeps writing it (fxtexcomp.h
 * FXTC_QUICK_SWAPS). self [0.1.92 review]: 1 when level `skip` itself held a
 * forced image that the specification being made replaces uncompressed as an
 * update in place (a quick same-size re-upload, a framebuffer copy) - it goes
 * back to uncompressed too, so it is counted and logged with the others (the
 * first 0.1.92 build logged a single-level texture's turn-back nowhere). `why`
 * names the cause in the log, which carries the first 16 turn-backs and every
 * 256th after (a game force-killed at its quit never writes the context's
 * totals). */
static void
fxtc_unforce_object(GLcontext *ctx, struct gl_texture_object *tObj, GLint skip,
                    GLboolean mark, GLint self, const char *why)
{
   tfxTexInfo *ti = fxTMGetTexInfo(tObj);
   GrTextureFormat_t glideFormat = 0;
   GLint i, n = 0, bad = 0;

   if (!ti)
      return;
   if (mark)
      ti->fxtcInplace = GL_TRUE;
   for (i = 0; i < MAX_TEXTURE_LEVELS; i++) {
      struct gl_texture_image *img = tObj->Image[0][i];
      if (i == skip || !img || !fxtc_level_forced(img))
         continue;
      if (fxtc_unforce_level(ctx, img)) {
         glideFormat = FX_MIPMAP_DATA(img)->glideFormat;
         n++;
      }
      else
         bad++;
   }
   if (bad) {
      fxtc_unforce_fail += bad;
      if (fxtc_unforce_fail <= 4)
         rgl_log_x("texcompress: force: texture %u %s - %d forced level(s) could not get the "
                   "memory to go back and stay FXT1", (unsigned) tObj->Name, why, bad);
   }
   if (n) {
      ti->info.format = glideFormat;
      tObj->Complete = GL_FALSE;      /* its texel formats changed: Mesa re-tests */
      fxTexInvalidate(ctx, tObj);
      ctx->NewState |= _NEW_TEXTURE;
   }
   if (n + self) {
      fxtc_unforced += n + self;
      fxtc_unforced_tex++;
      if (fxtc_unforced_tex <= 16 || (fxtc_unforced_tex & 255) == 0)
         rgl_log_x("texcompress: force: texture %u %s - %d forced level(s) back to "
                   "uncompressed (texture #%lu turned back, %lu level(s) forced so far)",
                   (unsigned) tObj->Name, why, n + self, fxtc_unforced_tex, fxtc_forced);
   }
}

/* fxDDTexImage2D's inputs to fxtc_teximage in force mode, for level `level`
 * of texObj asked as internalFormat from format/type. wasForced / oldW /
 * oldH: what the level held before (read before fxTexGetInfo). *plainOut:
 * fxDDChooseTextureFormat's answer for the request - the plain level 0.1.91
 * makes - for a plain RGB/RGBA request, else NULL. [0.1.92 review] The ages,
 * in SwapBuffers: of the texture's last write - the newest
 * tfxMipMapLevel.fxtcWriteSwap among this level's previous write (Mesa has
 * freed its texels already, the record is still here) and the levels that
 * hold an image - and of this level's previous specification. Returns lv. */
static const fxtc_lvl *
fxtc_force_inputs(GLcontext *ctx, struct gl_texture_object *texObj, GLint level,
                  GLint internalFormat, GLenum format, GLenum type,
                  const tfxMipMapLevel *mml, GLboolean wasForced,
                  GLsizei oldW, GLsizei oldH, fxtc_lvl *lv,
                  const struct gl_texture_format **plainOut)
{
   const tfxTexInfo *ti = fxTMGetTexInfo(texObj);
   const unsigned int base = fxtc_plain_base((unsigned int) internalFormat);
   const struct gl_texture_format *plain = NULL;
   fxtc_peer peer[MAX_TEXTURE_LEVELS];
   unsigned int fxt1 = 0;
   unsigned long newest = rgl_swaps - mml->fxtcWriteSwap;
   GLint i;

   if (base) {
      plain = (*ctx->Driver.ChooseTextureFormat)(ctx, internalFormat, format, type);
      fxt1 = (base == FXTC_GL_RGB) ? FXTC_GL_COMPRESSED_RGB_FXT1_3DFX
                                   : FXTC_GL_COMPRESSED_RGBA_FXT1_3DFX;
   }
   for (i = 0; i < MAX_TEXTURE_LEVELS; i++) {
      const struct gl_texture_image *img = texObj->Image[0][i];
      const tfxMipMapLevel *m = img ? FX_MIPMAP_DATA(img) : NULL;
      peer[i].holds = (img && m && img->Data) ? 1 : 0;
      peer[i].forced = (peer[i].holds && fxtc_level_forced(img)) ? 1 : 0;
      peer[i].plain = m ? (unsigned int) m->fxtcPlain : 0;
      peer[i].fxt1 = img ? (unsigned int) img->IntFormat : 0;
      if (peer[i].holds && rgl_swaps - m->fxtcWriteSwap < newest)
         newest = rgl_swaps - m->fxtcWriteSwap;
   }
   lv->w = (unsigned int) mml->width;
   lv->h = (unsigned int) mml->height;
   lv->inplace = (ti && ti->fxtcInplace) ? 1 : 0;
   lv->copy = fxtc_copying > 0;
   lv->respec = (wasForced && oldW == mml->width && oldH == mml->height) ? 1 : 0;
   lv->peers = fxtc_peers(peer, MAX_TEXTURE_LEVELS, level,
                          plain ? (unsigned int) plain->MesaFormat : 0, fxt1);
   lv->inplace_age = lv->inplace ? newest : 0;
   lv->respec_age = lv->respec ? rgl_swaps - mml->fxtcWriteSwap : 0;
   *plainOut = plain;
   return lv;
}

/* act on the decision before the level is stored: [0.1.92 review] an expired
 * in-place mark cleared (tc->expire: a reload); the texture's other forced
 * levels back to uncompressed (tc->unforce) and/or the texture marked updated
 * in place (tc->mark) - the level's own forced image counted with them when
 * the mark is what ends it (wasForced); the level's write time and its own
 * force record; the kept count, and a level forced again (tc->again) counted
 * and logged */
static void
fxtc_force_apply(GLcontext *ctx, struct gl_texture_object *texObj, GLint level,
                 tfxMipMapLevel *mml, const fxtc_store *tc, const fxtc_lvl *lv,
                 GLboolean wasForced, GLint internalFormat, GLenum format, GLenum type,
                 const struct gl_texture_format *plain)
{
   tfxTexInfo *ti = fxTMGetTexInfo(texObj);

   if (tc->expire && ti)
      ti->fxtcInplace = GL_FALSE;
   if (tc->unforce || tc->mark)
      fxtc_unforce_object(ctx, texObj, level, tc->mark ? GL_TRUE : GL_FALSE,
                          (tc->mark && wasForced) ? 1 : 0,
                          !tc->mark ? "given a level stored another way"
                          : fxtc_copying ? "drawn from the framebuffer (glCopyTexImage2D)"
                          : "re-uploaded at the same size soon after its last upload");
   mml->fxtcWriteSwap = rgl_swaps;
   mml->fxtcForced = tc->forced ? GL_TRUE : GL_FALSE;
   if (tc->forced) {
      mml->fxtcAsked = internalFormat;
      mml->fxtcSrcFormat = format;
      mml->fxtcSrcType = type;
      mml->fxtcPlain = plain ? (GLuint) plain->MesaFormat : 0;
      if (!fxtc_forced)
         rgl_log_x("texcompress: force: the first plain level stored as FXT1 - texture %u "
                   "level %d, %dx%d, asked 0x%x, stored 0x%x", (unsigned) texObj->Name, level,
                   (int) mml->width, (int) mml->height, (unsigned) internalFormat, tc->format);
      if (tc->again) {
         fxtc_reforced++;
         if (fxtc_reforced <= 16 || (fxtc_reforced & 255) == 0)
            rgl_log_x("texcompress: force: texture %u level %d specified again %lu swap(s) after "
                      "the texture's last write (more than %lu: a reload, not an update in place)"
                      " - stored as FXT1 again (#%lu)", (unsigned) texObj->Name, level,
                      lv->inplace ? lv->inplace_age : lv->respec_age, FXTC_QUICK_SWAPS,
                      fxtc_reforced);
      }
   }
   if (tc->fkept && tc->why > 0 && tc->why < FXTC_WHY_N)
      fxtc_fkept[tc->why]++;
}

/* The in-place updates Mesa would check against a COMPRESSED level - offsets
 * multiples of 4, sizes multiples of 4 or the whole level, else the call is
 * refused (teximage.c subtexture_error_check / copytexsubimage_error_check) -
 * and then store with the FXT1 encoder at the sub-image's own origin. So the
 * wrappers act BEFORE Mesa sees the call: when the call writes a forced level
 * of the bound 2D texture, every forced level of that texture goes back to
 * uncompressed first (flushing what was drawn with it), and the call then
 * meets a plain level, exactly as with every other mode. A call Mesa refuses
 * outright (inside glBegin/glEnd, a level out of range, nothing to write) is
 * passed on untouched. [0.1.92 review] A call into a texture that carries the
 * in-place mark, or into a forced level, records the write's time on that
 * level (tfxMipMapLevel.fxtcWriteSwap): the mark lives while such writes keep
 * coming (fxtexcomp.h FXTC_QUICK_SWAPS). */
static void (GLAPIENTRYP fxtc_next_TexSubImage2D)(GLenum target, GLint level,
   GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format,
   GLenum type, const GLvoid *pixels);
static void (GLAPIENTRYP fxtc_next_CopyTexSubImage2D)(GLenum target, GLint level,
   GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
static void (GLAPIENTRYP fxtc_next_CopyTexImage2D)(GLenum target, GLint level,
   GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height,
   GLint border);

static void
fxtc_before_subimage(GLenum target, GLint level, GLsizei width, GLsizei height)
{
   GET_CURRENT_CONTEXT(ctx);
   struct gl_texture_object *tObj;
   struct gl_texture_image *img;
   const tfxTexInfo *ti;
   GLboolean forced;

   if (!ctx || target != GL_TEXTURE_2D || level < 0 || level >= MAX_TEXTURE_LEVELS ||
       width <= 0 || height <= 0 ||
       ctx->Driver.CurrentExecPrimitive != PRIM_OUTSIDE_BEGIN_END)
      return;
   tObj = ctx->Texture.Unit[ctx->Texture.CurrentUnit].Current2D;
   img = tObj ? tObj->Image[0][level] : NULL;
   if (!img || !FX_MIPMAP_DATA(img))
      return;
   ti = fxTMGetTexInfo(tObj);
   forced = fxtc_level_forced(img);
   if (forced || (ti && ti->fxtcInplace))
      FX_MIPMAP_DATA(img)->fxtcWriteSwap = rgl_swaps;
   if (!forced)
      return;
   FLUSH_VERTICES(ctx, _NEW_TEXTURE);
   fxtc_unforce_object(ctx, tObj, -1, GL_TRUE, 0, "updated in place (glTexSubImage2D/glCopyTexSubImage2D)");
}

static void GLAPIENTRY
fxtc_TexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                   GLsizei width, GLsizei height, GLenum format, GLenum type,
                   const GLvoid *pixels)
{
   fxtc_before_subimage(target, level, width, height);
   fxtc_next_TexSubImage2D(target, level, xoffset, yoffset, width, height,
                           format, type, pixels);
}

static void GLAPIENTRY
fxtc_CopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                       GLint x, GLint y, GLsizei width, GLsizei height)
{
   fxtc_before_subimage(target, level, width, height);
   fxtc_next_CopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width, height);
}

/* a glCopyTexImage2D reaches fxDDTexImage2D through swrast
 * (_swrast_copy_teximage2d): say where its texels come from */
static void GLAPIENTRY
fxtc_CopyTexImage2D(GLenum target, GLint level, GLenum internalformat,
                    GLint x, GLint y, GLsizei width, GLsizei height, GLint border)
{
   fxtc_copying++;
   fxtc_next_CopyTexImage2D(target, level, internalformat, x, y, width, height, border);
   fxtc_copying--;
}

/* Put the three wrappers in the context's execute table - the one Mesa's
 * dispatch (glapi: every gl* entry this DLL exports, the ICD table fxicd.c
 * hands opengl32, wglGetProcAddress) and display-list execution (dlist.c,
 * ctx->Exec) call. Called once per context, after Mesa built the table
 * (fxMesaCreateContext), and ONLY in force mode on a Voodoo4/5. */
void
fxtcForceInstall(GLcontext *ctx)
{
   struct _glapi_table *exec = ctx->Exec;

   if (exec->TexSubImage2D != fxtc_TexSubImage2D) {
      fxtc_next_TexSubImage2D = exec->TexSubImage2D;
      exec->TexSubImage2D = fxtc_TexSubImage2D;
   }
   if (exec->CopyTexSubImage2D != fxtc_CopyTexSubImage2D) {
      fxtc_next_CopyTexSubImage2D = exec->CopyTexSubImage2D;
      exec->CopyTexSubImage2D = fxtc_CopyTexSubImage2D;
   }
   if (exec->CopyTexImage2D != fxtc_CopyTexImage2D) {
      fxtc_next_CopyTexImage2D = exec->CopyTexImage2D;
      exec->CopyTexImage2D = fxtc_CopyTexImage2D;
   }
}


/* [retro3dfx 0.1.106 I8] FX_TRACE_TEX, read once. fxDDTexImage2D called
 * getenv for it at EVERY glTexImage2D (twice for an unsupported format): a
 * walk of the process environment per upload - every lightmap page, every
 * cinematic frame Quake II re-uploads whole. Read once per process, as
 * FX_FULL_TEXSUB (fxDDTexSubImage2D) and FX_LOD_BIAS (fxForcedLodBias) are:
 * set it before the game starts. */
static int
fx_trace_tex(void)
{
   static int on = -1;
   if (on < 0)
      on = getenv("FX_TRACE_TEX") != NULL;
   return on;
}

/* [retro3dfx 0.1.109] A BORDERED image (glTexImage1D/2D border = 1, or
 * glCopyTexImage2D's, which swrast hands to fxDDTexImage2D) - Glide has no
 * border texels, and fxIsTexSupported refuses Border > 0, so until 0.1.109 such
 * a level got no format at all and its draw lost the texture. Strip the border
 * and keep the interior, as Mesa's later drivers without hardware borders do
 * (Gallium's st_TexImage strip_texture_border, then core Mesa's
 * Const.StripTextureBorder): the unpack state is re-pointed at the first
 * interior texel (SkipPixels/SkipRows + border, RowLength = the full bordered
 * width when the caller left it 0), the width (and for a 2D image the height)
 * loses 2 * border, and the level's fields are set again as an unbordered
 * level of the interior size - so everything after this (the 8:1 rescale, the
 * store, the generate-mipmap chain, the download) sees an ordinary level.
 * What this gives up: GL_CLAMP with GL_LINEAR blends with the border texels at
 * the edge, and here samples the edge texel instead (what this driver already
 * does for an unbordered GL_CLAMP: the border COLOUR was never implemented);
 * GL_TEXTURE_BORDER reads 0 and GL_TEXTURE_WIDTH/HEIGHT the interior size; a
 * later glTexSubImage that reaches into the border is refused by Mesa's own
 * bounds check (Border is 0 now) instead of writing the border. A 1D image
 * has no vertical border. Cube faces are not reached (handled above). */
static void
fxStripTexBorder(GLcontext *ctx, GLenum target, GLint internalFormat,
                 GLint *width, GLint *height, GLint *border,
                 const struct gl_pixelstore_attrib **packing,
                 struct gl_pixelstore_attrib *own,
                 struct gl_texture_image *texImage)
{
   const GLint b = *border;

   *own = **packing;
   if (own->RowLength == 0)
      own->RowLength = *width;
   own->SkipPixels += b;
   *width -= 2 * b;
   if (target != GL_TEXTURE_1D) {
      own->SkipRows += b;
      *height -= 2 * b;
   }
   *packing = own;
   *border = 0;
   _mesa_init_teximage_fields(ctx, target, texImage, *width, *height, 1, 0, internalFormat);
}

void
fxDDTexImage2D(GLcontext * ctx, GLenum target, GLint level,
	       GLint internalFormat, GLint width, GLint height, GLint border,
	       GLenum format, GLenum type, const GLvoid * pixels,
	       const struct gl_pixelstore_attrib *packing,
	       struct gl_texture_object *texObj,
	       struct gl_texture_image *texImage)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti;
   tfxMipMapLevel *mml;
   GLint texelBytes, dstRowStride;
   GLboolean fxtcWas = GL_FALSE;           /* [retro3dfx 0.1.92] force only */
   GLsizei fxtcOldW = 0, fxtcOldH = 0;
   struct gl_pixelstore_attrib fxbdPack;   /* [retro3dfx 0.1.109] a stripped border's unpack */

   if ((TDFX_DEBUG & VERBOSE_TEXTURE) || fx_trace_tex()) {
       fprintf(stderr, "fxDDTexImage2D: id=%d int 0x%x  format 0x%x  type 0x%x  %dx%d border=%d\n",
                       texObj->Name, texImage->IntFormat, format, type,
                       texImage->Width, texImage->Height, border);
       fflush(stderr);
   }

   /* [retro3dfx 0.1.93] RETROGL_CUBEMAP: a cube face stays in system memory */
   if (fxcm_is_face(target)) {
      fxcmStoreFace(ctx, level, width, height, format, type, pixels, packing,
                    texObj, texImage, GL_FALSE);
      /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: and into the face's hidden 2D
       * texture, which a face draw samples (fxcube.c) */
      if (fxcm_mode_cur == FXCM_FACE)
         fxcfTexImage(ctx, texObj, target, level, internalFormat, width, height,
                      border, format, type, pixels, packing);
      return;
   }

   /* [retro3dfx 0.1.109] a bordered image keeps its interior (fxStripTexBorder) */
   if (border > 0 && (target == GL_TEXTURE_1D || target == GL_TEXTURE_2D)) {
      fxStripTexBorder(ctx, target, internalFormat, &width, &height, &border,
                       &packing, &fxbdPack, texImage);
      if (fx_trace_tex()) {
         fprintf(stderr, "fxDDTexImage2D: id=%d border stripped, %dx%d interior kept\n",
                 texObj->Name, width, height);
         fflush(stderr);
      }
   }

   if (!fxIsTexSupported(target, internalFormat, texImage)) {
      if (fx_trace_tex()) {
         fprintf(stderr, "fxDDTexImage2D: UNSUPPORTED int 0x%x fmt 0x%x type 0x%x %dx%d border=%d\n",
                 internalFormat, format, type, texImage->Width, texImage->Height, border);
         fflush(stderr);
      }
      _mesa_problem(NULL, "fx Driver: unsupported texture in fxDDTexImg()\n");
      return;
   }

   if (!texObj->DriverData) {
      texObj->DriverData = fxAllocTexObjData(fxMesa);
      if (!texObj->DriverData) {
         _mesa_error(ctx, GL_OUT_OF_MEMORY, "glTexImage2D");
         return;
      }
   }
   ti = fxTMGetTexInfo(texObj);

   if (!texImage->DriverData) {
      texImage->DriverData = CALLOC(sizeof(tfxMipMapLevel));
      if (!texImage->DriverData) {
         _mesa_error(ctx, GL_OUT_OF_MEMORY, "glTexImage2D");
         return;
      }
   }
   mml = FX_MIPMAP_DATA(texImage);
   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: no texels until stored below */
   if (fxst_eager > 0)
      mml->fxstTexels = GL_FALSE;
   /* [retro3dfx 0.1.92] RETROGL_TEXCOMPRESS=force: what this level held - Mesa
    * has freed its texels already - for the re-specification rule */
   if (fxtc_mode_cur == FXTC_FORCE) {
      fxtcWas = mml->fxtcForced;
      fxtcOldW = mml->width;
      fxtcOldH = mml->height;
   }

   fxTexGetInfo(width, height, NULL, NULL, NULL, NULL,
		&mml->wScale, &mml->hScale);

   mml->width = width * mml->wScale;
   mml->height = height * mml->hScale;

   /* [retro3dfx 0.1.89] RETROGL_TEXCOMPRESS: the internal format this level is
    * stored as - one decision (fxtexcomp.h fxtc_teximage) for every
    * glTexImage2D and glCopyTexImage2D (swrast calls Driver.TexImage2D), and
    * every glTexImage1D (fxDDTexImage1D lands here; Mesa refuses a specific
    * compressed format for 1D, and the generic ones stay uncompressed below).
    * The default ("game") stores a compressed RGB/RGBA request as FXT1:
    * [koolsmoky]'s FX_COMPRESS_S3TC_AS_FXT1_HACK block that stood here stores
    * S3TC/DXTn and legacy S3TC as FXT1 (rewriting IntFormat), FXT1 stays FXT1,
    * and the FX_TC_NAPALM block that stood beside it stores the generic
    * GL_COMPRESSED_RGB[A] as FXT1. "off" stores each specific one as its base
    * format, GL_RGB / GL_RGBA, exactly as a plain GL_RGB / GL_RGBA request:
    * that is the format fxDDChooseTextureFormat gets below and the level's
    * IntFormat from here on. IsCompressed is Mesa's own is_compressed_format()
    * unless the decision changed it.
    *
    * tcNapalm is that FX_TC_NAPALM block's test, made at run time since the
    * 0.1.89 review: no build ever defined the macro (an undefined macro is 0 in
    * #if), so a game asking through GL_ARB_texture_compression's generic
    * formats - advertised on exactly these boards (fxdd.c) - got uncompressed
    * texels whatever it chose (Serious Sam's "Compressed" texture quality).
    * A 2D texture only: FXT1 is a 2D format. The GL_SGIS_generate_mipmap
    * recursion below re-enters with the decided format, never a compressed one
    * (that extension is advertised only below a Voodoo4).
    *
    * [retro3dfx 0.1.92] "force" (fxtc_mode_cur == FXTC_FORCE) on a Voodoo4/5
    * hands the decision the level as force sees it (fxtc_force_inputs) and
    * acts on its answer before the level is stored (fxtc_force_apply): a plain
    * RGB/RGBA request comes back as FXT1, compressed - stored below exactly as
    * an S3TC request is - unless the texture is being updated in place (its
    * writes come within FXTC_QUICK_SWAPS SwapBuffers of each other; a
    * specification after a longer quiet is a reload, decided afresh - the
    * 0.1.92 review) or mixed, and the texture's other forced levels go back to
    * uncompressed when this one is not forced. In every other mode, and below
    * a Voodoo4, the force input is NULL and the answer is 0.1.91's, field for
    * field. */
   {
      const int tcNapalm = (fxMesa->type >= GR_SSTTYPE_Voodoo4 && target == GL_TEXTURE_2D);
      const struct gl_texture_format *fxtcPlain = NULL;
      fxtc_lvl fxtcLv;
      const fxtc_lvl *fxtcForce = (fxtc_mode_cur == FXTC_FORCE && fxMesa->type >= GR_SSTTYPE_Voodoo4)
         ? fxtc_force_inputs(ctx, texObj, level, internalFormat, format, type, mml,
                             fxtcWas, fxtcOldW, fxtcOldH, &fxtcLv, &fxtcPlain)
         : NULL;
      const fxtc_store tc = fxtc_teximage(fxtc_mode_cur, (unsigned int) internalFormat,
                                          FX_COMPRESS_S3TC_AS_FXT1_HACK, tcNapalm, fxtcForce);
      if (fxtcForce)
         fxtc_force_apply(ctx, texObj, level, mml, &tc, fxtcForce, fxtcWas, internalFormat,
                          format, type, fxtcPlain);
      if (tc.format != (unsigned int) internalFormat)
         texImage->IntFormat = internalFormat = (GLint) tc.format;
      texImage->IsCompressed = tc.compressed ? GL_TRUE : GL_FALSE;
      if (!tc.compressed)
         texImage->CompressedSize = 0;
      if (tc.kept)
         fxtc_kept++;
      else if (tc.forced)
         fxtc_forced++;
      else if (tc.compressed)
         fxtc_stored++;
      else if (tc.nofxt1)
         fxtc_nofxt1++;
   }

   /* choose the texture format */
   assert(ctx->Driver.ChooseTextureFormat);
   texImage->TexFormat = (*ctx->Driver.ChooseTextureFormat)(ctx,
                                          internalFormat, format, type);
   assert(texImage->TexFormat);
   texelBytes = texImage->TexFormat->TexelBytes;
   /*if (!fxMesa->HaveTexFmt) assert(texelBytes == 1 || texelBytes == 2);*/

   mml->glideFormat = fxGlideFormat(texImage->TexFormat->MesaFormat);

   /* allocate mipmap buffer */
   assert(!texImage->Data);
   if (texImage->IsCompressed) {
      texImage->CompressedSize = _mesa_compressed_texture_size(ctx,
                                                               mml->width,
                                                               mml->height,
                                                               1,
                                                               internalFormat);
      dstRowStride = _mesa_compressed_row_stride(internalFormat, mml->width);
      texImage->Data = MESA_PBUFFER_ALLOC(texImage->CompressedSize);
   } else {
      dstRowStride = mml->width * texelBytes;
      texImage->Data = MESA_PBUFFER_ALLOC(mml->width * mml->height * texelBytes);
   }
   if (!texImage->Data) {
      _mesa_error(ctx, GL_OUT_OF_MEMORY, "glTexImage2D");
      return;
   }

   if (pixels != NULL) {
      if (mml->wScale != 1 || mml->hScale != 1) {
         /* rescale image to overcome 1:8 aspect limitation */
         if (!adjust2DRatio(ctx,
			    0, 0,
			    width, height,
			    format, type, pixels,
			    packing,
			    mml,
			    texImage,
			    texelBytes,
			    dstRowStride)
            ) {
            _mesa_error(ctx, GL_OUT_OF_MEMORY, "glTexImage2D");
            return;
         }
      }
      else {
         /* no rescaling needed */
         /* unpack image, apply transfer ops and store in texImage->Data */
         texImage->TexFormat->StoreImage(ctx, 2, texImage->Format,
                                         texImage->TexFormat, texImage->Data,
                                         0, 0, 0, /* dstX/Y/Zoffset */
                                         dstRowStride,
                                         0, /* dstImageStride */
                                         width, height, 1,
                                         format, type, pixels, packing);
      }
      /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: this level now holds texels */
      if (fxst_eager > 0)
         mml->fxstTexels = GL_TRUE;
   
      /* GL_SGIS_generate_mipmap */
      if (level == texObj->BaseLevel && texObj->GenerateMipmap) {
         GLint mipWidth, mipHeight;
         tfxMipMapLevel *mip;
         struct gl_texture_image *mipImage;
         const struct gl_texture_unit *texUnit = &ctx->Texture.Unit[ctx->Texture.CurrentUnit];
         const GLint maxLevels = _mesa_max_texture_levels(ctx, texObj->Target);
   
         assert(!texImage->IsCompressed);
   
         while (level < texObj->MaxLevel && level < maxLevels - 1) {
            mipWidth = width / 2;
            if (!mipWidth) {
               mipWidth = 1;
            }
            mipHeight = height / 2;
            if (!mipHeight) {
               mipHeight = 1;
            }
            if ((mipWidth == width) && (mipHeight == height)) {
               break;
            }
            _mesa_TexImage2D(target, ++level, internalFormat,
                             mipWidth, mipHeight, border,
                             format, type,
                             NULL);
            mipImage = _mesa_select_tex_image(ctx, texUnit, target, level);
            mip = FX_MIPMAP_DATA(mipImage);
            _mesa_halve2x2_teximage2d(ctx,
                                      texImage,
                                      texelBytes,
                                      mml->width, mml->height,
                                      texImage->Data, mipImage->Data);
            texImage = mipImage;
            mml = mip;
            width = mipWidth;
            height = mipHeight;
         }
      }
   }

   ti->info.format = mml->glideFormat;
   texImage->FetchTexelc = fxFetchFunction(texImage->TexFormat->MesaFormat);

   fxTexInvalidate(ctx, texObj);

   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX=1: note the texture; its download
    * is decided once the application moves on to another texture or swaps
    * (fxsetup.c fxTMEagerNote), so a chain specified level by level goes down
    * once. A level without texels (allocate-only, or the generate-mipmap
    * recursion above) keeps it lazy (fxstTexels). */
   if (fxst_eager > 0)
      fxTMEagerNote(ctx, texObj);
}


void
fxDDTexSubImage2D(GLcontext * ctx, GLenum target, GLint level,
		  GLint xoffset, GLint yoffset,
		  GLsizei width, GLsizei height,
		  GLenum format, GLenum type, const GLvoid * pixels,
		  const struct gl_pixelstore_attrib *packing,
		  struct gl_texture_object *texObj,
		  struct gl_texture_image *texImage)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti;
   tfxMipMapLevel *mml;
   GLint texelBytes, dstRowStride;

   if (TDFX_DEBUG & VERBOSE_TEXTURE) {
       fprintf(stderr, "fxDDTexSubImage2D: id=%d\n", texObj->Name);
   }

   /* [retro3dfx 0.1.93] RETROGL_CUBEMAP: update the stored face, if any */
   if (fxcm_is_face(target)) {
      if (texImage->Data && texImage->TexFormat == &_mesa_texformat_rgba && pixels) {
         fxcmForget(texObj);
         fxcm_store(ctx, texImage, xoffset, yoffset, width, height,
                    format, type, pixels, packing);
      }
      /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: and the hidden face texture */
      if (fxcm_mode_cur == FXCM_FACE && pixels)
         fxcfTexSubImage(ctx, texObj, target, level, xoffset, yoffset, width,
                         height, format, type, pixels, packing);
      return;
   }

   if (!texObj->DriverData) {
      _mesa_problem(ctx, "problem in fxDDTexSubImage2D");
      return;
   }

   ti = fxTMGetTexInfo(texObj);
   assert(ti);
   mml = FX_MIPMAP_DATA(texImage);
   assert(mml);

   assert(texImage->Data);	/* must have an existing texture image! */
   assert(texImage->Format);

   texelBytes = texImage->TexFormat->TexelBytes;
   if (texImage->IsCompressed) {
      dstRowStride = _mesa_compressed_row_stride(texImage->IntFormat, mml->width);
   } else {
      dstRowStride = mml->width * texelBytes;
   }

   if (mml->wScale != 1 || mml->hScale != 1) {
      /* need to rescale subimage to match mipmap level's rescale factors */
      if (!adjust2DRatio(ctx,
			 xoffset, yoffset,
			 width, height,
			 format, type, pixels,
			 packing,
			 mml,
			 texImage,
			 texelBytes,
			 dstRowStride)
         ) {
         _mesa_error(ctx, GL_OUT_OF_MEMORY, "glTexSubImage2D");
         return;
      }
   }
   else {
      /* no rescaling needed */
      texImage->TexFormat->StoreImage(ctx, 2, texImage->Format,
                                      texImage->TexFormat, (GLubyte *) texImage->Data,
                                      xoffset, yoffset, 0, /* dstX/Y/Zoffset */
                                      dstRowStride,
                                      0, /* dstImageStride */
                                      width, height, 1,
                                      format, type, pixels, packing);
   }
   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: a sub-image covering the whole
    * level (offsets already biased by the border, Width includes it) gives an
    * allocate-only level its texels */
   if (fxst_eager > 0 && pixels != NULL && xoffset == 0 && yoffset == 0 &&
       width == (GLsizei) texImage->Width && height == (GLsizei) texImage->Height)
      mml->fxstTexels = GL_TRUE;

   /* GL_SGIS_generate_mipmap */
   if (level == texObj->BaseLevel && texObj->GenerateMipmap) {
      GLint mipWidth, mipHeight;
      tfxMipMapLevel *mip;
      struct gl_texture_image *mipImage;
      const struct gl_texture_unit *texUnit = &ctx->Texture.Unit[ctx->Texture.CurrentUnit];
      const GLint maxLevels = _mesa_max_texture_levels(ctx, texObj->Target);

      assert(!texImage->IsCompressed);

      width = texImage->Width;
      height = texImage->Height;
      while (level < texObj->MaxLevel && level < maxLevels - 1) {
         mipWidth = width / 2;
         if (!mipWidth) {
            mipWidth = 1;
         }
         mipHeight = height / 2;
         if (!mipHeight) {
            mipHeight = 1;
         }
         if ((mipWidth == width) && (mipHeight == height)) {
            break;
         }
         ++level;
         mipImage = _mesa_select_tex_image(ctx, texUnit, target, level);
         mip = FX_MIPMAP_DATA(mipImage);
         _mesa_halve2x2_teximage2d(ctx,
                                   texImage,
                                   texelBytes,
                                   mml->width, mml->height,
                                   texImage->Data, mipImage->Data);
         texImage = mipImage;
         mml = mip;
         width = mipWidth;
         height = mipHeight;
      }
   }

   if (ti->validated && ti->isInTM && !texObj->GenerateMipmap) {
      /* [retro3dfx] 0.1.71: send only the rows this call changed. A full
       * level per glTexSubImage2D was Quake II's single-pass lightmap wall
       * (see fxTMReloadSubMipMapLevel). A rescaled or compressed level keeps
       * the full reload: its rows do not map 1:1 onto the caller's. The
       * env FX_FULL_TEXSUB=1 restores the old behaviour for A/B. */
      static int fullTexSub = -1;
      if (fullTexSub < 0)
         fullTexSub = getenv("FX_FULL_TEXSUB") != NULL;
      if (!fullTexSub && !texImage->IsCompressed &&
          mml->wScale == 1 && mml->hScale == 1 && height > 0) {
         /* 0.1.74: a patch narrower than the level goes as sub-rows when
          * this Glide has the fixed row extension; else whole rows */
         if (width >= mml->width ||
             !fxTMReloadSubRect(fxMesa, texObj, level, xoffset, yoffset, width, height))
            fxTMReloadSubMipMapLevel(fxMesa, texObj, level, yoffset, height);
      }
      else
         fxTMReloadMipMapLevel(fxMesa, texObj, level);
   }
   else
      fxTexInvalidate(ctx, texObj);
}


void
fxDDCompressedTexImage2D (GLcontext *ctx, GLenum target,
                          GLint level, GLint internalFormat,
                          GLsizei width, GLsizei height, GLint border,
                          GLsizei imageSize, const GLvoid *data,
                          struct gl_texture_object *texObj,
                          struct gl_texture_image *texImage)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti;
   tfxMipMapLevel *mml;

   if (TDFX_DEBUG & VERBOSE_TEXTURE) {
       fprintf(stderr, "fxDDCompressedTexImage2D: id=%d int 0x%x  %dx%d\n",
                       texObj->Name, internalFormat,
                       width, height);
   }

   /* [retro3dfx 0.1.93] RETROGL_CUBEMAP: a pre-compressed cube face keeps its
    * dimensions only (DOOM 3 sends its cube faces as plain images) */
   if (fxcm_is_face(target)) {
      fxcmStoreFace(ctx, level, width, height, GL_RGBA, GL_UNSIGNED_BYTE,
                    NULL, NULL, texObj, texImage, GL_TRUE);
      /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: the compressed level into the
       * face's hidden 2D texture, as it came (fxcube.c) */
      if (fxcm_mode_cur == FXCM_FACE)
         fxcfCompressedTexImage(ctx, texObj, target, level, internalFormat,
                                width, height, border, imageSize, data);
      return;
   }

   assert(texImage->IsCompressed);

   if (!fxIsTexSupported(target, internalFormat, texImage)) {
      _mesa_problem(NULL, "fx Driver: unsupported texture in fxDDCompressedTexImg()\n");
      return;
   }

   if (!texObj->DriverData) {
      texObj->DriverData = fxAllocTexObjData(fxMesa);
      if (!texObj->DriverData) {
         _mesa_error(ctx, GL_OUT_OF_MEMORY, "glCompressedTexImage2D");
         return;
      }
   }
   ti = fxTMGetTexInfo(texObj);

   if (!texImage->DriverData) {
      texImage->DriverData = CALLOC(sizeof(tfxMipMapLevel));
      if (!texImage->DriverData) {
         _mesa_error(ctx, GL_OUT_OF_MEMORY, "glCompressedTexImage2D");
         return;
      }
   }
   mml = FX_MIPMAP_DATA(texImage);
   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: no texels until copied below */
   if (fxst_eager > 0)
      mml->fxstTexels = GL_FALSE;
   /* [retro3dfx 0.1.92] RETROGL_TEXCOMPRESS=force: data that arrives compressed
    * is the application's - this level is no longer one force stored, and the
    * texture's other forced levels go back to uncompressed, so the texture
    * does not mix the application's storage with force's (fxtexcomp.h: a
    * texture is forced whole or not at all) */
   if (fxtc_mode_cur == FXTC_FORCE) {
      mml->fxtcForced = GL_FALSE;
      mml->fxtcWriteSwap = rgl_swaps;      /* [0.1.92 review] a write, as any specification */
      fxtc_unforce_object(ctx, texObj, level, GL_FALSE, 0, "given a glCompressedTexImage2D level");
   }

   fxTexGetInfo(width, height, NULL, NULL, NULL, NULL,
		&mml->wScale, &mml->hScale);

   mml->width = width * mml->wScale;
   mml->height = height * mml->hScale;


   /* choose the texture format */
   assert(ctx->Driver.ChooseTextureFormat);
   texImage->TexFormat = (*ctx->Driver.ChooseTextureFormat)(ctx,
                                          internalFormat, -1/*format*/, -1/*type*/);
   assert(texImage->TexFormat);

   /* Determine the appropriate Glide texel format,
    * given the user's internal texture format hint.
    */
   mml->glideFormat = fxGlideFormat(texImage->TexFormat->MesaFormat);

   /* allocate new storage for texture image, if needed */
   if (!texImage->Data) {
      texImage->CompressedSize = _mesa_compressed_texture_size(ctx,
                                                               mml->width,
                                                               mml->height,
                                                               1,
                                                               internalFormat);
      texImage->Data = MESA_PBUFFER_ALLOC(texImage->CompressedSize);
      if (!texImage->Data) {
         _mesa_error(ctx, GL_OUT_OF_MEMORY, "glCompressedTexImage2D");
         return;
      }
   }

   /* save the texture data */
   if (mml->wScale != 1 || mml->hScale != 1) {
      /* [dBorca] Hack alert:
       * now we're screwed. We can't decompress,
       * unless we do it in HW (via textureBuffer).
       * We still have some chances:
       * 1) we got FXT1 textures - we CAN decompress, rescale for
       *    aspectratio, then compress back.
       * 2) there is a chance that MIN("s", "t") won't be overflowed.
       *    Thus, we don't care about textureclamp and we could lower
       *    MIN("uscale", "vscale") below 32. We still have to have
       *    our data aligned inside a 8:1 rectangle.
       * 3) just in case if MIN("s", "t") gets overflowed with GL_REPEAT,
       *    we replicate the data over the padded area.
       * For now, we take 2) + 3) but texelfetchers will be wrong!
       */
      GLuint srcRowStride = _mesa_compressed_row_stride(internalFormat, width);

      GLuint destRowStride = _mesa_compressed_row_stride(internalFormat,
                                                  mml->width);

      _mesa_upscale_teximage2d(srcRowStride, (height+3) / 4,
                               destRowStride, (mml->height+3) / 4,
                               1, data, srcRowStride,
                               texImage->Data);
      ti->padded = GL_TRUE;
   } else {
      MEMCPY(texImage->Data, data, texImage->CompressedSize);
   }
   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: this level now holds texels */
   if (fxst_eager > 0 && data != NULL)
      mml->fxstTexels = GL_TRUE;

   ti->info.format = mml->glideFormat;
   texImage->FetchTexelc = fxFetchFunction(texImage->TexFormat->MesaFormat);

   /* GL_SGIS_generate_mipmap */
   if (level == texObj->BaseLevel && texObj->GenerateMipmap) {
      assert(!texImage->IsCompressed);
   }

   fxTexInvalidate(ctx, texObj);

   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX=1 (see fxDDTexImage2D) */
   if (fxst_eager > 0)
      fxTMEagerNote(ctx, texObj);
}


void
fxDDCompressedTexSubImage2D( GLcontext *ctx, GLenum target,
                             GLint level, GLint xoffset,
                             GLint yoffset, GLsizei width,
                             GLint height, GLenum format,
                             GLsizei imageSize, const GLvoid *data,
                             struct gl_texture_object *texObj,
                             struct gl_texture_image *texImage )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   tfxTexInfo *ti;
   tfxMipMapLevel *mml;
   GLint destRowStride, srcRowStride;
   GLint i, rows;
   GLubyte *dest;

   if (TDFX_DEBUG & VERBOSE_TEXTURE) {
       fprintf(stderr, "fxDDCompressedTexSubImage2D: id=%d\n", texObj->Name);
   }

   if (fxcm_is_face(target)) {    /* [retro3dfx 0.1.93] nothing stored to update */
      /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: the hidden face texture
       * cannot follow - its face draws drop until the level comes again */
      if (fxcm_mode_cur == FXCM_FACE)
         fxcfCompressedTexSubImage(ctx, texObj, target, level);
      return;
   }

   ti = fxTMGetTexInfo(texObj);
   assert(ti);
   mml = FX_MIPMAP_DATA(texImage);
   assert(mml);

   srcRowStride = _mesa_compressed_row_stride(texImage->IntFormat, width);

   destRowStride = _mesa_compressed_row_stride(texImage->IntFormat,
                                               mml->width);
   dest = _mesa_compressed_image_address(xoffset, yoffset, 0,
                                         texImage->IntFormat,
                                         mml->width,
                              (GLubyte*) texImage->Data);

   rows = height / 4; /* hardcoded 4, but works for FXT1/DXTC */

   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: a sub-image covering the whole
    * level gives an allocate-only level its texels (tested before the loop
    * below advances `data`) */
   if (fxst_eager > 0 && data != NULL && xoffset == 0 && yoffset == 0 &&
       width == (GLsizei) texImage->Width && height == (GLint) texImage->Height)
      mml->fxstTexels = GL_TRUE;

   for (i = 0; i < rows; i++) {
      MEMCPY(dest, data, srcRowStride);
      dest += destRowStride;
      data = (GLvoid *)((GLuint)data + (GLuint)srcRowStride);
   }

   /* [dBorca] Hack alert:
    * see fxDDCompressedTexImage2D for caveats
    */
   if (mml->wScale != 1 || mml->hScale != 1) {
      srcRowStride = _mesa_compressed_row_stride(texImage->IntFormat, texImage->Width);

      destRowStride = _mesa_compressed_row_stride(texImage->IntFormat,
                                               mml->width);
      _mesa_upscale_teximage2d(srcRowStride, texImage->Height / 4,
                               destRowStride, mml->height / 4,
                               1, texImage->Data, destRowStride,
                               texImage->Data);
   }

   /* GL_SGIS_generate_mipmap */
   if (level == texObj->BaseLevel && texObj->GenerateMipmap) {
      assert(!texImage->IsCompressed);
   }

   if (ti->validated && ti->isInTM)
      fxTMReloadMipMapLevel(fxMesa, texObj, level);
   else
      fxTexInvalidate(ctx, texObj);
}


void
fxDDTexImage1D (GLcontext *ctx, GLenum target, GLint level,
	        GLint internalFormat, GLint width, GLint border,
	        GLenum format, GLenum type, const GLvoid *pixels,
	        const struct gl_pixelstore_attrib *packing,
	        struct gl_texture_object *texObj,
	        struct gl_texture_image *texImage)
{
 fxDDTexImage2D(ctx, target, level,
	        internalFormat, width, 1, border,
	        format, type, pixels,
	        packing,
	        texObj,
	        texImage);
}


void
fxDDTexSubImage1D(GLcontext * ctx, GLenum target, GLint level,
		  GLint xoffset,
		  GLsizei width,
		  GLenum format, GLenum type, const GLvoid * pixels,
		  const struct gl_pixelstore_attrib *packing,
		  struct gl_texture_object *texObj,
		  struct gl_texture_image *texImage)
{
 fxDDTexSubImage2D(ctx, target, level,
		   xoffset, 0, width, 1,
		   format, type, pixels,
		   packing,
		   texObj,
		   texImage);
}


GLboolean
fxDDTestProxyTexImage (GLcontext *ctx, GLenum target,
                       GLint level, GLint internalFormat,
                       GLenum format, GLenum type,
                       GLint width, GLint height,
                       GLint depth, GLint border)
{
 /* XXX todo - maybe through fxTexValidate() */
 return _mesa_test_proxy_teximage(ctx, target,
                                  level, internalFormat,
                                  format, type,
                                  width, height,
                                  depth, border);
}


#else /* FX */

/*
 * Need this to provide at least one external definition.
 */

extern int gl_fx_dummy_function_ddtex(void);
int
gl_fx_dummy_function_ddtex(void)
{
   return 0;
}

#endif /* FX */
