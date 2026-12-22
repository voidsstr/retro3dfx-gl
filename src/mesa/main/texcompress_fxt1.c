/*
 * Mesa 3-D graphics library
 * Version:  6.1
 *
 * Copyright (C) 1999-2004  Brian Paul   All Rights Reserved.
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


/**
 * \file texcompress_fxt1.c
 * GL_EXT_texture_compression_fxt1 support.
 */


#include "glheader.h"
#include "imports.h"
#include "colormac.h"
#include "context.h"
#include "convolve.h"
#include "image.h"
#include "texcompress.h"
#include "texformat.h"
#include "texstore.h"


int
fxt1_encode (GLcontext *ctx,
             unsigned int width, unsigned int height,
             int srcFormat,
             const void *source, int srcRowStride,
             void *dest, int destRowStride);
void
fxt1_decode_1 (const void *texture, int width,
               int i, int j, unsigned char *rgba);


/**
 * Called during context initialization.
 */
void
_mesa_init_texture_fxt1( GLcontext *ctx )
{
   (void) ctx;
}


/**
 * Called via TexFormat->StoreImage to store an RGB_FXT1 texture.
 */
static GLboolean
texstore_rgb_fxt1(STORE_PARAMS)
{
   const GLchan *pixels;
   GLint srcRowStride;
   GLubyte *dst;
   const GLint texWidth = dstRowStride * 8 / 16; /* a bit of a hack */
   const GLchan *tempImage = NULL;

   ASSERT(dstFormat == &_mesa_texformat_rgb_fxt1);
   ASSERT(dstXoffset % 8 == 0);
   ASSERT(dstYoffset % 4 == 0);
   ASSERT(dstZoffset     == 0);
   (void) dstZoffset; (void) dstImageStride;

   if (srcFormat != GL_RGB ||
       srcType != CHAN_TYPE ||
       ctx->_ImageTransferState ||
       srcPacking->SwapBytes) {
      /* convert image to RGB/GLchan */
      tempImage = _mesa_make_temp_chan_image(ctx, dims,
                                             baseInternalFormat,
                                             dstFormat->BaseFormat,
                                             srcWidth, srcHeight, srcDepth,
                                             srcFormat, srcType, srcAddr,
                                             srcPacking);
      if (!tempImage)
         return GL_FALSE; /* out of memory */
      _mesa_adjust_image_for_convolution(ctx, dims, &srcWidth, &srcHeight);
      pixels = tempImage;
      srcRowStride = 3 * srcWidth;
      srcFormat = GL_RGB;
   }
   else {
      pixels = (const GLchan *) srcAddr;
      srcRowStride = _mesa_image_row_stride(srcPacking, srcWidth, srcFormat,
                                            srcType) / sizeof(GLchan);
   }

   dst = _mesa_compressed_image_address(dstXoffset, dstYoffset, 0,
                                        GL_COMPRESSED_RGB_FXT1_3DFX,
                                        texWidth, (GLubyte *) dstAddr);

   fxt1_encode(ctx, srcWidth, srcHeight, srcFormat, pixels, srcRowStride,
               dst, dstRowStride);

   if (tempImage)
      _mesa_free((void*) tempImage);

   return GL_TRUE;
}


/**
 * Called via TexFormat->StoreImage to store an RGBA_FXT1 texture.
 */
static GLboolean
texstore_rgba_fxt1(STORE_PARAMS)
{
   const GLchan *pixels;
   GLint srcRowStride;
   GLubyte *dst;
   GLint texWidth = dstRowStride * 8 / 16; /* a bit of a hack */
   const GLchan *tempImage = NULL;

   ASSERT(dstFormat == &_mesa_texformat_rgba_fxt1);
   ASSERT(dstXoffset % 8 == 0);
   ASSERT(dstYoffset % 4 == 0);
   ASSERT(dstZoffset     == 0);
   (void) dstZoffset; (void) dstImageStride;

   if (srcFormat != GL_RGBA ||
       srcType != CHAN_TYPE ||
       ctx->_ImageTransferState ||
       srcPacking->SwapBytes) {
      /* convert image to RGBA/GLchan */
      tempImage = _mesa_make_temp_chan_image(ctx, dims,
                                             baseInternalFormat,
                                             dstFormat->BaseFormat,
                                             srcWidth, srcHeight, srcDepth,
                                             srcFormat, srcType, srcAddr,
                                             srcPacking);
      if (!tempImage)
         return GL_FALSE; /* out of memory */
      _mesa_adjust_image_for_convolution(ctx, dims, &srcWidth, &srcHeight);
      pixels = tempImage;
      srcRowStride = 4 * srcWidth;
      srcFormat = GL_RGBA;
   }
   else {
      pixels = (const GLchan *) srcAddr;
      srcRowStride = _mesa_image_row_stride(srcPacking, srcWidth, srcFormat,
                                            srcType) / sizeof(GLchan);
   }

   dst = _mesa_compressed_image_address(dstXoffset, dstYoffset, 0,
                                        GL_COMPRESSED_RGBA_FXT1_3DFX,
                                        texWidth, (GLubyte *) dstAddr);

   fxt1_encode(ctx, srcWidth, srcHeight, srcFormat, pixels, srcRowStride,
               dst, dstRowStride);

   if (tempImage)
      _mesa_free((void*) tempImage);

   return GL_TRUE;
}


/* [retro3dfx 0.1.106] fxt1_decode_1 finds texel (i, j)'s block as
 * (j / 4) * (width / 8) + i / 8, while a level is stored at ceil(width / 8)
 * blocks per block row (_mesa_compressed_row_stride): for a level narrower
 * than 8 texels and taller than 4 the true width decodes row 4 and below
 * from the first block row. Every fetch below hands it the width rounded up
 * to a whole block - the same number for a width of 8 or more. The glide
 * driver does the same (fxtexcomp.h fxtc_fxt1_row_width); glGetTexImage of a
 * compressed level reads through the float fetches here. */
static INLINE GLint
fxt1_fetch_width(GLint width)
{
   return (width + 7) & ~7;
}

static void
fetch_texel_2d_rgba_fxt1( const struct gl_texture_image *texImage,
                          GLint i, GLint j, GLint k, GLchan *texel )
{
   (void) k;
   fxt1_decode_1(texImage->Data, fxt1_fetch_width(texImage->Width), i, j, texel);
}


static void
fetch_texel_2d_f_rgba_fxt1( const struct gl_texture_image *texImage,
                            GLint i, GLint j, GLint k, GLfloat *texel )
{
   /* just sample as GLchan and convert to float here */
   GLchan rgba[4];
   (void) k;
   fxt1_decode_1(texImage->Data, fxt1_fetch_width(texImage->Width), i, j, rgba);
   texel[RCOMP] = CHAN_TO_FLOAT(rgba[RCOMP]);
   texel[GCOMP] = CHAN_TO_FLOAT(rgba[GCOMP]);
   texel[BCOMP] = CHAN_TO_FLOAT(rgba[BCOMP]);
   texel[ACOMP] = CHAN_TO_FLOAT(rgba[ACOMP]);
}


static void
fetch_texel_2d_rgb_fxt1( const struct gl_texture_image *texImage,
                         GLint i, GLint j, GLint k, GLchan *texel )
{
   (void) k;
   fxt1_decode_1(texImage->Data, fxt1_fetch_width(texImage->Width), i, j, texel);
   texel[ACOMP] = 255;
}


static void
fetch_texel_2d_f_rgb_fxt1( const struct gl_texture_image *texImage,
                           GLint i, GLint j, GLint k, GLfloat *texel )
{
   /* just sample as GLchan and convert to float here */
   GLchan rgba[4];
   (void) k;
   fxt1_decode_1(texImage->Data, fxt1_fetch_width(texImage->Width), i, j, rgba);
   texel[RCOMP] = CHAN_TO_FLOAT(rgba[RCOMP]);
   texel[GCOMP] = CHAN_TO_FLOAT(rgba[GCOMP]);
   texel[BCOMP] = CHAN_TO_FLOAT(rgba[BCOMP]);
   texel[ACOMP] = 1.0;
}



const struct gl_texture_format _mesa_texformat_rgb_fxt1 = {
   MESA_FORMAT_RGB_FXT1,		/* MesaFormat */
   GL_RGB,				/* BaseFormat */
   GL_UNSIGNED_NORMALIZED_ARB,		/* DataType */
   4, /*approx*/			/* RedBits */
   4, /*approx*/			/* GreenBits */
   4, /*approx*/			/* BlueBits */
   0,					/* AlphaBits */
   0,					/* LuminanceBits */
   0,					/* IntensityBits */
   0,					/* IndexBits */
   0,					/* DepthBits */
   0,					/* TexelBytes */
   texstore_rgb_fxt1,			/* StoreTexImageFunc */
   NULL, /*impossible*/ 		/* FetchTexel1D */
   fetch_texel_2d_rgb_fxt1, 		/* FetchTexel2D */
   NULL, /*impossible*/ 		/* FetchTexel3D */
   NULL, /*impossible*/ 		/* FetchTexel1Df */
   fetch_texel_2d_f_rgb_fxt1, 		/* FetchTexel2Df */
   NULL, /*impossible*/ 		/* FetchTexel3Df */
};

const struct gl_texture_format _mesa_texformat_rgba_fxt1 = {
   MESA_FORMAT_RGBA_FXT1,		/* MesaFormat */
   GL_RGBA,				/* BaseFormat */
   GL_UNSIGNED_NORMALIZED_ARB,		/* DataType */
   4, /*approx*/			/* RedBits */
   4, /*approx*/			/* GreenBits */
   4, /*approx*/			/* BlueBits */
   1, /*approx*/			/* AlphaBits */
   0,					/* LuminanceBits */
   0,					/* IntensityBits */
   0,					/* IndexBits */
   0,					/* DepthBits */
   0,					/* TexelBytes */
   texstore_rgba_fxt1,			/* StoreTexImageFunc */
   NULL, /*impossible*/ 		/* FetchTexel1D */
   fetch_texel_2d_rgba_fxt1, 		/* FetchTexel2D */
   NULL, /*impossible*/ 		/* FetchTexel3D */
   NULL, /*impossible*/ 		/* FetchTexel1Df */
   fetch_texel_2d_f_rgba_fxt1, 		/* FetchTexel2Df */
   NULL, /*impossible*/ 		/* FetchTexel3Df */
};


/***************************************************************************\
 * FXT1 encoder
 *
 * The encoder was built by reversing the decoder,
 * and is vaguely based on Texus2 by 3dfx. Note that this code
 * is merely a proof of concept, since it is higly UNoptimized;
 * moreover, it is sub-optimal due to inital conditions passed
 * to Lloyd's algorithm (the interpolation modes are worse).
\***************************************************************************/


#define MAX_COMP 4 /* ever needed maximum number of components in texel */
#define MAX_VECT 4 /* ever needed maximum number of base vectors to find */
#define N_TEXELS 32 /* number of texels in a block (always 32) */
#define LL_N_REP 50 /* number of iterations in lloyd's vq */
#define LL_RMS_D 10 /* fault tolerance (maximum delta) */
#define LL_RMS_E 255 /* fault tolerance (maximum error) */
#define ALPHA_TS 2 /* alpha threshold: (255 - ALPHA_TS) deemed opaque */
#define ISTBLACK(v) (*((unsigned long *)(v)) == 0)


#ifdef __GNUC__

#define FX64_NATIVE 1

typedef unsigned long long Fx64;

#define FX64_MOV32(a, b) a = b
#define FX64_OR32(a, b)  a |= b
#define FX64_SHL(a, c)   a <<= c

#else  /* !__GNUC__ */

#define FX64_NATIVE 0

typedef struct {
        unsigned long lo, hi;
} Fx64;

#define FX64_MOV32(a, b) a.lo = b
#define FX64_OR32(a, b)  a.lo |= b

#define FX64_SHL(a, c)                                 \
   do {                                                \
       if ((c) >= 32) {                                \
          a.hi = a.lo << ((c) - 32);                   \
          a.lo = 0;                                    \
       } else {                                        \
          a.hi = (a.hi << (c)) | (a.lo >> (32 - (c))); \
          a.lo <<= (c);                                \
       }                                               \
   } while (0)

#endif /* !__GNUC__ */


static int
fxt1_bestcol (float vec[][MAX_COMP], int nv,
              unsigned char input[MAX_COMP], int nc)
{
   int i, j, best = -1;
   float err = 1e9; /* big enough */

   for (j = 0; j < nv; j++) {
      float e = 0;
      for (i = 0; i < nc; i++) {
         e += (vec[j][i] - input[i]) * (vec[j][i] - input[i]);
      }
      if (e < err) {
         err = e;
         best = j;
      }
   }

   return best;
}


static int
fxt1_worst (float vec[MAX_COMP],
            unsigned char input[N_TEXELS][MAX_COMP], int nc, int n)
{
   int i, k, worst = -1;
   float err = -1; /* small enough */

   for (k = 0; k < n; k++) {
      float e = 0;
      for (i = 0; i < nc; i++) {
         e += (vec[i] - input[k][i]) * (vec[i] - input[k][i]);
      }
      if (e > err) {
         err = e;
         worst = k;
      }
   }

   return worst;
}


static int
fxt1_variance (double variance[MAX_COMP],
               unsigned char input[N_TEXELS][MAX_COMP], int nc, int n)
{
   int i, k, best = 0;
   int sx, sx2;
   double var, maxvar = -1; /* small enough */
   double teenth = 1.0 / n;

   for (i = 0; i < nc; i++) {
      sx = sx2 = 0;
      for (k = 0; k < n; k++) {
         int t = input[k][i];
         sx += t;
         sx2 += t * t;
      }
      var = sx2 * teenth - sx * sx * teenth * teenth;
      if (maxvar < var) {
         maxvar = var;
         best = i;
      }
      if (variance) {
         variance[i] = var;
      }
   }

   return best;
}


static int
fxt1_choose (float vec[][MAX_COMP], int nv,
            unsigned char input[N_TEXELS][MAX_COMP], int nc, int n)
{
#if 0
   /* Choose colors from a grid.
    */
   int i, j;

   for (j = 0; j < nv; j++) {
      int m = j * (n - 1) / (nv - 1);
      for (i = 0; i < nc; i++) {
         vec[j][i] = input[m][i];
      }
   }
#else
   /* Our solution here is to find the darkest and brightest colors in
    * the 8x4 tile and use those as the two representative colors.
    * There are probably better algorithms to use (histogram-based).
    */
   int i, j, k;
   int minSum = 1000; /* big enough */
   int maxSum = -1; /* small enough */
   int minCol = 0; /* phoudoin: silent compiler! */
   int maxCol = 0; /* phoudoin: silent compiler! */

   struct {
      int flag;
      int key;
      int freq;
      int idx;
   } hist[N_TEXELS];
   int lenh = 0;

   memset(hist, 0, sizeof(hist));

   for (k = 0; k < n; k++) {
      int l;
      int key = 0;
      int sum = 0;
      for (i = 0; i < nc; i++) {
         key <<= 8;
         key |= input[k][i];
         sum += input[k][i];
      }
      for (l = 0; l < n; l++) {
         if (!hist[l].flag) {
            /* alloc new slot */
            hist[l].flag = !0;
            hist[l].key = key;
            hist[l].freq = 1;
            hist[l].idx = k;
            lenh = l + 1;
            break;
         } else if (hist[l].key == key) {
            hist[l].freq++;
            break;
         }
      }
      if (minSum > sum) {
         minSum = sum;
         minCol = k;
      }
      if (maxSum < sum) {
         maxSum = sum;
         maxCol = k;
      }
   }

   if (lenh <= nv) {
      for (j = 0; j < lenh; j++) {
         for (i = 0; i < nc; i++) {
            vec[j][i] = (float)input[hist[j].idx][i];
         }
      }
      for (; j < nv; j++) {
         for (i = 0; i < nc; i++) {
            vec[j][i] = vec[0][i];
         }
      }
      return 0;
   }

   for (j = 0; j < nv; j++) {
      for (i = 0; i < nc; i++) {
         vec[j][i] = ((nv - 1 - j) * input[minCol][i] + j * input[maxCol][i] + (nv - 1) / 2) / (nv - 1);
      }
   }
#endif

   return !0;
}


static int
fxt1_lloyd (float vec[][MAX_COMP], int nv,
            unsigned char input[N_TEXELS][MAX_COMP], int nc, int n)
{
   /* Use the generalized lloyd's algorithm for VQ:
    *     find 4 color vectors.
    *
    *     for each sample color
    *         sort to nearest vector.
    *
    *     replace each vector with the centroid of it's matching colors.
    *
    *     repeat until RMS doesn't improve.
    *
    *     if a color vector has no samples, or becomes the same as another
    *     vector, replace it with the color which is farthest from a sample.
    *
    * vec[][MAX_COMP]           initial vectors and resulting colors
    * nv                        number of resulting colors required
    * input[N_TEXELS][MAX_COMP] input texels
    * nc                        number of components in input / vec
    * n                         number of input samples
    */

   int sum[MAX_VECT][MAX_COMP]; /* used to accumulate closest texels */
   int cnt[MAX_VECT]; /* how many times a certain vector was chosen */
   float error, lasterror = 1e9;

   int i, j, k, rep;

   /* the quantizer */
   for (rep = 0; rep < LL_N_REP; rep++) {
      /* reset sums & counters */
      for (j = 0; j < nv; j++) {
         for (i = 0; i < nc; i++) {
            sum[j][i] = 0;
         }
         cnt[j] = 0;
      }
      error = 0;

      /* scan whole block */
      for (k = 0; k < n; k++) {
#if 1
         int best = -1;
         float err = 1e9; /* big enough */
         /* determine best vector */
         for (j = 0; j < nv; j++) {
            float e = (vec[j][0] - input[k][0]) * (vec[j][0] - input[k][0]) +
                      (vec[j][1] - input[k][1]) * (vec[j][1] - input[k][1]) +
                      (vec[j][2] - input[k][2]) * (vec[j][2] - input[k][2]);
            if (nc == 4) {
               e += (vec[j][3] - input[k][3]) * (vec[j][3] - input[k][3]);
            }
            if (e < err) {
               err = e;
               best = j;
            }
         }
#else
         int best = fxt1_bestcol(vec, n_vect, input[k], n_comp, &err);
#endif
         /* add in closest color */
         for (i = 0; i < nc; i++) {
            sum[best][i] += input[k][i];
         }
         /* mark this vector as used */
         cnt[best]++;
         /* accumulate error */
         error += err;
      }

      /* check RMS */
      if ((error < LL_RMS_E) ||
          ((error < lasterror) && ((lasterror - error) < LL_RMS_D))) {
         return !0; /* good match */
      }
      lasterror = error;

      /* move each vector to the barycenter of its closest colors */
      for (j = 0; j < nv; j++) {
         if (cnt[j]) {
            float div = 1.0 / cnt[j];
            for (i = 0; i < nc; i++) {
               vec[j][i] = div * sum[j][i];
            }
         } else {
            /* this vec has no samples or is identical with a previous vec */
            int worst = fxt1_worst(vec[j], input, nc, n);
            for (i = 0; i < nc; i++) {
               vec[j][i] = input[worst][i];
            }
         }
      }
   }

   return 0; /* could not converge fast enough */
}


static void
fxt1_quantize_CHROMA (unsigned long *cc,
                      unsigned char input[N_TEXELS][MAX_COMP])
{
   const int n_vect = 4; /* 4 base vectors to find */
   const int n_comp = 3; /* 3 components: R, G, B */
   float vec[MAX_VECT][MAX_COMP];
   int i, j, k;
   Fx64 hi; /* high quadword */
   unsigned long lohi, lolo; /* low quadword: hi dword, lo dword */

   if (fxt1_choose(vec, n_vect, input, n_comp, N_TEXELS) != 0) {
      fxt1_lloyd(vec, n_vect, input, n_comp, N_TEXELS);
   }

   FX64_MOV32(hi, 4); /* cc-chroma = "010" + unused bit */
   for (j = n_vect - 1; j >= 0; j--) {
      for (i = 0; i < n_comp; i++) {
         /* add in colors */
         FX64_SHL(hi, 5);
         FX64_OR32(hi, (unsigned int)(vec[j][i] / 8.0));
      }
   }
   ((Fx64 *)cc)[1] = hi;

   lohi = lolo = 0;
   /* right microtile */
   for (k = N_TEXELS - 1; k >= N_TEXELS/2; k--) {
      lohi <<= 2;
      lohi |= fxt1_bestcol(vec, n_vect, input[k], n_comp);
   }
   /* left microtile */
   for (; k >= 0; k--) {
      lolo <<= 2;
      lolo |= fxt1_bestcol(vec, n_vect, input[k], n_comp);
   }
   cc[1] = lohi;
   cc[0] = lolo;
}


static void
fxt1_quantize_ALPHA0 (unsigned long *cc,
                      unsigned char input[N_TEXELS][MAX_COMP],
                      unsigned char reord[N_TEXELS][MAX_COMP], int n)
{
   const int n_vect = 3; /* 3 base vectors to find */
   const int n_comp = 4; /* 4 components: R, G, B, A */
   float vec[MAX_VECT][MAX_COMP];
   int i, j, k;
   Fx64 hi; /* high quadword */
   unsigned long lohi, lolo; /* low quadword: hi dword, lo dword */

   /* the last vector indicates zero */
   for (i = 0; i < n_comp; i++) {
      vec[n_vect][i] = 0;
   }

   /* the first n texels in reord are guaranteed to be non-zero */
   if (fxt1_choose(vec, n_vect, reord, n_comp, n) != 0) {
      fxt1_lloyd(vec, n_vect, reord, n_comp, n);
   }

   FX64_MOV32(hi, 6); /* alpha = "011" + lerp = 0 */
   for (j = n_vect - 1; j >= 0; j--) {
      /* add in alphas */
      FX64_SHL(hi, 5);
      FX64_OR32(hi, (unsigned int)(vec[j][ACOMP] / 8.0));
   }
   for (j = n_vect - 1; j >= 0; j--) {
      for (i = 0; i < n_comp - 1; i++) {
         /* add in colors */
         FX64_SHL(hi, 5);
         FX64_OR32(hi, (unsigned int)(vec[j][i] / 8.0));
      }
   }
   ((Fx64 *)cc)[1] = hi;

   lohi = lolo = 0;
   /* right microtile */
   for (k = N_TEXELS - 1; k >= N_TEXELS/2; k--) {
      lohi <<= 2;
      lohi |= fxt1_bestcol(vec, n_vect + 1, input[k], n_comp);
   }
   /* left microtile */
   for (; k >= 0; k--) {
      lolo <<= 2;
      lolo |= fxt1_bestcol(vec, n_vect + 1, input[k], n_comp);
   }
   cc[1] = lohi;
   cc[0] = lolo;
}


static void
fxt1_quantize_ALPHA1 (unsigned long *cc,
                      unsigned char input[N_TEXELS][MAX_COMP])
{
   const int n_vect = 3; /* highest vector number in each microtile */
   const int n_comp = 4; /* 4 components: R, G, B, A */
   float vec[1 + 1 + 1][MAX_COMP]; /* 1.5 extrema for each sub-block */
   float b, iv[MAX_COMP]; /* interpolation vector */
   int i, j, k;
   Fx64 hi; /* high quadword */
   unsigned long lohi, lolo; /* low quadword: hi dword, lo dword */

   int minSum;
   int maxSum;
   int minColL = 0, maxColL = 0;
   int minColR = 0, maxColR = 0;
   int sumL = 0, sumR = 0;

   /* Our solution here is to find the darkest and brightest colors in
    * the 4x4 tile and use those as the two representative colors.
    * There are probably better algorithms to use (histogram-based).
    */
   minSum = 1000; /* big enough */
   maxSum = -1; /* small enough */
   for (k = 0; k < N_TEXELS / 2; k++) {
      int sum = 0;
      for (i = 0; i < n_comp; i++) {
         sum += input[k][i];
      }
      if (minSum > sum) {
         minSum = sum;
         minColL = k;
      }
      if (maxSum < sum) {
         maxSum = sum;
         maxColL = k;
      }
      sumL += sum;
   }
   minSum = 1000; /* big enough */
   maxSum = -1; /* small enough */
   for (; k < N_TEXELS; k++) {
      int sum = 0;
      for (i = 0; i < n_comp; i++) {
         sum += input[k][i];
      }
      if (minSum > sum) {
         minSum = sum;
         minColR = k;
      }
      if (maxSum < sum) {
         maxSum = sum;
         maxColR = k;
      }
      sumR += sum;
   }

   /* choose the common vector (yuck!) */
{
   int j1, j2;
   int v1 = 0, v2 = 0;
   float err = 1e9; /* big enough */
   float tv[2 * 2][MAX_COMP]; /* 2 extrema for each sub-block */
   for (i = 0; i < n_comp; i++) {
      tv[0][i] = input[minColL][i];
      tv[1][i] = input[maxColL][i];
      tv[2][i] = input[minColR][i];
      tv[3][i] = input[maxColR][i];
   }
   for (j1 = 0; j1 < 2; j1++) {
      for (j2 = 2; j2 < 4; j2++) {
          float e = 0;
          for (i = 0; i < n_comp; i++) {
             e += (tv[j1][i] - tv[j2][i]) * (tv[j1][i] - tv[j2][i]);
          }
          if (e < err) {
             err = e;
             v1 = j1;
             v2 = j2;
          }
      }
   }
   for (i = 0; i < n_comp; i++) {
      vec[0][i] = tv[1 - v1][i];
      vec[1][i] = (tv[v1][i] * sumL + tv[v2][i] * sumR) / (sumL + sumR);
      vec[2][i] = tv[5 - v2][i];
   }
}

   /* left microtile */
   cc[0] = 0;
   if (minColL != maxColL) {
      /* compute interpolation vector */
      float d2 = 0;
      float rd2;

      for (i = 0; i < n_comp; i++) {
         iv[i] = vec[1][i] - vec[0][i];
         d2 += iv[i] * iv[i];
      }
      rd2 = (float)n_vect / d2;
      b = 0;
      for (i = 0; i < n_comp; i++) {
         b -= iv[i] * vec[0][i];
         iv[i] *= rd2;
      }
      b = b * rd2 + 0.5f;

      /* add in texels */
      lolo = 0;
      for (k = N_TEXELS / 2 - 1; k >= 0; k--) {
         int texel;
         /* interpolate color */
         float dot = 0;
         for (i = 0; i < n_comp; i++) {
            dot += input[k][i] * iv[i];
         }
         texel = (int)(dot + b);
         if (texel < 0) {
            texel = 0;
         } else if (texel > n_vect) {
            texel = n_vect;
         }
         /* add in texel */
         lolo <<= 2;
         lolo |= texel;
      }
      
      cc[0] = lolo;
   }

   /* right microtile */
   cc[1] = 0;
   if (minColR != maxColR) {
      /* compute interpolation vector */
      float d2 = 0;
      float rd2;

      for (i = 0; i < n_comp; i++) {
         iv[i] = vec[1][i] - vec[2][i];
         d2 += iv[i] * iv[i];
      }
      rd2 = (float)n_vect / d2;
      b = 0;
      for (i = 0; i < n_comp; i++) {
         b -= iv[i] * vec[2][i];
         iv[i] *= rd2;
      }
      b = b * rd2 + 0.5f;

      /* add in texels */
      lohi = 0;
      for (k = N_TEXELS - 1; k >= N_TEXELS / 2; k--) {
         int texel;
         /* interpolate color */
         float dot = 0;
         for (i = 0; i < n_comp; i++) {
            dot += input[k][i] * iv[i];
         }
         texel = (int)(dot + b);
         if (texel < 0) {
            texel = 0;
         } else if (texel > n_vect) {
            texel = n_vect;
         }
         /* add in texel */
         lohi <<= 2;
         lohi |= texel;
      }

      cc[1] = lohi;
   }

   FX64_MOV32(hi, 7); /* alpha = "011" + lerp = 1 */
   for (j = n_vect - 1; j >= 0; j--) {
      /* add in alphas */
      FX64_SHL(hi, 5);
      FX64_OR32(hi, (unsigned int)(vec[j][ACOMP] / 8.0));
   }
   for (j = n_vect - 1; j >= 0; j--) {
      for (i = 0; i < n_comp - 1; i++) {
         /* add in colors */
         FX64_SHL(hi, 5);
         FX64_OR32(hi, (unsigned int)(vec[j][i] / 8.0));
      }
   }
   ((Fx64 *)cc)[1] = hi;
}


static void
fxt1_quantize_HI (unsigned long *cc,
                  unsigned char input[N_TEXELS][MAX_COMP],
                  unsigned char reord[N_TEXELS][MAX_COMP], int n)
{
   const int n_vect = 6; /* highest vector number */
   const int n_comp = 3; /* 3 components: R, G, B */
   float b = 0.0;		/* phoudoin: silent compiler! */
   float iv[MAX_COMP]; /* interpolation vector */
   int i, k;
   unsigned long hihi; /* high quadword: hi dword */

   int minSum = 1000; /* big enough */
   int maxSum = -1; /* small enough */
   int minCol = 0;	/* phoudoin: silent compiler! */
   int maxCol = 0;	/* phoudoin: silent compiler! */

   /* Our solution here is to find the darkest and brightest colors in
    * the 8x4 tile and use those as the two representative colors.
    * There are probably better algorithms to use (histogram-based).
    */
   for (k = 0; k < n; k++) {
      int sum = 0;
      for (i = 0; i < n_comp; i++) {
         sum += reord[k][i];
      }
      if (minSum > sum) {
         minSum = sum;
         minCol = k;
      }
      if (maxSum < sum) {
         maxSum = sum;
         maxCol = k;
      }
   }

   hihi = 0; /* cc-hi = "00" */
   for (i = 0; i < n_comp; i++) {
      /* add in colors */
      hihi <<= 5;
      hihi |= reord[maxCol][i] >> 3;
   }
   for (i = 0; i < n_comp; i++) {
      /* add in colors */
      hihi <<= 5;
      hihi |= reord[minCol][i] >> 3;
   }
   cc[3] = hihi;
   cc[0] = cc[1] = cc[2] = 0;

   /* compute interpolation vector */
   if (minCol != maxCol) {
      float d2 = 0;
      float rd2;

      for (i = 0; i < n_comp; i++) {
         iv[i] = reord[maxCol][i] - reord[minCol][i];
         d2 += iv[i] * iv[i];
      }
      rd2 = (float)n_vect / d2;
      b = 0;
      for (i = 0; i < n_comp; i++) {
         b -= iv[i] * reord[minCol][i];
         iv[i] *= rd2;
      }
      b = b * rd2 + 0.5f;
   }

   /* add in texels */
   for (k = N_TEXELS - 1; k >= 0; k--) {
      int t = k * 3;
      unsigned long *kk = (unsigned long *)((unsigned long)cc + t / 8);
      int texel = n_vect + 1; /* transparent black */

      if (!ISTBLACK(input[k])) {
         if (minCol != maxCol) {
            /* interpolate color */
            float dot = 0;
            for (i = 0; i < n_comp; i++) {
               dot += input[k][i] * iv[i];
            }
            texel = (int)(dot + b);
            if (texel < 0) {
               texel = 0;
            } else if (texel > n_vect) {
               texel = n_vect;
            }
            /* add in texel */
            kk[0] |= texel << (t & 7);
         }
      } else {
         /* add in texel */
         kk[0] |= texel << (t & 7);
      }
   }
}


static void
fxt1_quantize_MIXED1 (unsigned long *cc,
                      unsigned char input[N_TEXELS][MAX_COMP])
{
   const int n_vect = 2; /* highest vector number in each microtile */
   const int n_comp = 3; /* 3 components: R, G, B */
   unsigned char vec[2 * 2][MAX_COMP]; /* 2 extrema for each sub-block */
   float b, iv[MAX_COMP]; /* interpolation vector */
   int i, j, k;
   Fx64 hi; /* high quadword */
   unsigned long lohi, lolo; /* low quadword: hi dword, lo dword */

   int minSum;
   int maxSum;
   int minColL = 0, maxColL = -1;
   int minColR = 0, maxColR = -1;

   /* Our solution here is to find the darkest and brightest colors in
    * the 4x4 tile and use those as the two representative colors.
    * There are probably better algorithms to use (histogram-based).
    */
   minSum = 1000; /* big enough */
   maxSum = -1; /* small enough */
   for (k = 0; k < N_TEXELS / 2; k++) {
      if (!ISTBLACK(input[k])) {
         int sum = 0;
         for (i = 0; i < n_comp; i++) {
            sum += input[k][i];
         }
         if (minSum > sum) {
            minSum = sum;
            minColL = k;
         }
         if (maxSum < sum) {
            maxSum = sum;
            maxColL = k;
         }
      }
   }
   minSum = 1000; /* big enough */
   maxSum = -1; /* small enough */
   for (; k < N_TEXELS; k++) {
      if (!ISTBLACK(input[k])) {
         int sum = 0;
         for (i = 0; i < n_comp; i++) {
            sum += input[k][i];
         }
         if (minSum > sum) {
            minSum = sum;
            minColR = k;
         }
         if (maxSum < sum) {
            maxSum = sum;
            maxColR = k;
         }
      }
   }

   /* left microtile */
   if (maxColL == -1) {
      /* all transparent black */
      cc[0] = -1;
      for (i = 0; i < n_comp; i++) {
         vec[0][i] = 0;
         vec[1][i] = 0;
      }
   } else {
      cc[0] = 0;
      for (i = 0; i < n_comp; i++) {
         vec[0][i] = input[minColL][i];
         vec[1][i] = input[maxColL][i];
      }
      if (minColL != maxColL) {
         /* compute interpolation vector */
         float d2 = 0;
         float rd2;
   
         for (i = 0; i < n_comp; i++) {
            iv[i] = vec[1][i] - vec[0][i];
            d2 += iv[i] * iv[i];
         }
         rd2 = (float)n_vect / d2;
         b = 0;
         for (i = 0; i < n_comp; i++) {
            b -= iv[i] * vec[0][i];
            iv[i] *= rd2;
         }
         b = b * rd2 + 0.5f;

         /* add in texels */
         lolo = 0;
         for (k = N_TEXELS / 2 - 1; k >= 0; k--) {
            int texel = n_vect + 1; /* transparent black */
            if (!ISTBLACK(input[k])) {
               /* interpolate color */
               float dot = 0;
               for (i = 0; i < n_comp; i++) {
                  dot += input[k][i] * iv[i];
               }
               texel = (int)(dot + b);
               if (texel < 0) {
                  texel = 0;
               } else if (texel > n_vect) {
                  texel = n_vect;
               }
            }
            /* add in texel */
            lolo <<= 2;
            lolo |= texel;
         }
         cc[0] = lolo;
      }
   }

   /* right microtile */
   if (maxColR == -1) {
      /* all transparent black */
      cc[1] = -1;
      for (i = 0; i < n_comp; i++) {
         vec[2][i] = 0;
         vec[3][i] = 0;
      }
   } else {
      cc[1] = 0;
      for (i = 0; i < n_comp; i++) {
         vec[2][i] = input[minColR][i];
         vec[3][i] = input[maxColR][i];
      }
      if (minColR != maxColR) {
         /* compute interpolation vector */
         float d2 = 0;
         float rd2;
   
         for (i = 0; i < n_comp; i++) {
            iv[i] = vec[3][i] - vec[2][i];
            d2 += iv[i] * iv[i];
         }
         rd2 = (float)n_vect / d2;
         b = 0;
         for (i = 0; i < n_comp; i++) {
            b -= iv[i] * vec[2][i];
            iv[i] *= rd2;
         }
         b = b * rd2 + 0.5f;

         /* add in texels */
         lohi = 0;
         for (k = N_TEXELS - 1; k >= N_TEXELS / 2; k--) {
            int texel = n_vect + 1; /* transparent black */
            if (!ISTBLACK(input[k])) {
               /* interpolate color */
               float dot = 0;
               for (i = 0; i < n_comp; i++) {
                  dot += input[k][i] * iv[i];
               }
               texel = (int)(dot + b);
               if (texel < 0) {
                  texel = 0;
               } else if (texel > n_vect) {
                  texel = n_vect;
               }
            }
            /* add in texel */
            lohi <<= 2;
            lohi |= texel;
         }
         cc[1] = lohi;
      }
   }

   FX64_MOV32(hi, 9 | (vec[3][GCOMP] & 4) | ((vec[1][GCOMP] >> 1) & 2)); /* chroma = "1" */
   for (j = 2 * 2 - 1; j >= 0; j--) {
      for (i = 0; i < n_comp; i++) {
         /* add in colors */
         FX64_SHL(hi, 5);
         FX64_OR32(hi, vec[j][i] >> 3);
      }
   }
   ((Fx64 *)cc)[1] = hi;
}


static void
fxt1_quantize_MIXED0 (unsigned long *cc,
                      unsigned char input[N_TEXELS][MAX_COMP])
{
   const int n_vect = 3; /* highest vector number in each microtile */
   const int n_comp = 3; /* 3 components: R, G, B */
   unsigned char vec[2 * 2][MAX_COMP]; /* 2 extrema for each sub-block */
   float b, iv[MAX_COMP]; /* interpolation vector */
   int i, j, k;
   Fx64 hi; /* high quadword */
   unsigned long lohi, lolo; /* low quadword: hi dword, lo dword */

   int minColL = 0, maxColL = 0;
   int minColR = 0, maxColR = 0;
#if 0
   int minSum;
   int maxSum;

   /* Our solution here is to find the darkest and brightest colors in
    * the 4x4 tile and use those as the two representative colors.
    * There are probably better algorithms to use (histogram-based).
    */
   minSum = 1000; /* big enough */
   maxSum = -1; /* small enough */
   for (k = 0; k < N_TEXELS / 2; k++) {
      int sum = 0;
      for (i = 0; i < n_comp; i++) {
         sum += input[k][i];
      }
      if (minSum > sum) {
         minSum = sum;
         minColL = k;
      }
      if (maxSum < sum) {
         maxSum = sum;
         maxColL = k;
      }
   }
   minSum = 1000; /* big enough */
   maxSum = -1; /* small enough */
   for (; k < N_TEXELS; k++) {
      int sum = 0;
      for (i = 0; i < n_comp; i++) {
         sum += input[k][i];
      }
      if (minSum > sum) {
         minSum = sum;
         minColR = k;
      }
      if (maxSum < sum) {
         maxSum = sum;
         maxColR = k;
      }
   }
#else
   int minVal;
   int maxVal;
   int maxVarL = fxt1_variance(NULL, input, n_comp, N_TEXELS / 2);
   int maxVarR = fxt1_variance(NULL, &input[N_TEXELS / 2], n_comp, N_TEXELS / 2);

   /* Scan the channel with max variance for lo & hi
    * and use those as the two representative colors.
    */
   minVal = 1000; /* big enough */
   maxVal = -1; /* small enough */
   for (k = 0; k < N_TEXELS / 2; k++) {
      int t = input[k][maxVarL];
      if (minVal > t) {
         minVal = t;
         minColL = k;
      }
      if (maxVal < t) {
         maxVal = t;
         maxColL = k;
      }
   }
   minVal = 1000; /* big enough */
   maxVal = -1; /* small enough */
   for (; k < N_TEXELS; k++) {
      int t = input[k][maxVarR];
      if (minVal > t) {
         minVal = t;
         minColR = k;
      }
      if (maxVal < t) {
         maxVal = t;
         maxColR = k;
      }
   }
#endif

   /* left microtile */
   cc[0] = 0;
   for (i = 0; i < n_comp; i++) {
      vec[0][i] = input[minColL][i];
      vec[1][i] = input[maxColL][i];
   }
   if (minColL != maxColL) {
      /* compute interpolation vector */
      float d2 = 0;
      float rd2;

      for (i = 0; i < n_comp; i++) {
         iv[i] = vec[1][i] - vec[0][i];
         d2 += iv[i] * iv[i];
      }
      rd2 = (float)n_vect / d2;
      b = 0;
      for (i = 0; i < n_comp; i++) {
         b -= iv[i] * vec[0][i];
         iv[i] *= rd2;
      }
      b = b * rd2 + 0.5f;

      /* add in texels */
      lolo = 0;
      for (k = N_TEXELS / 2 - 1; k >= 0; k--) {
         int texel;
         /* interpolate color */
         float dot = 0;
         for (i = 0; i < n_comp; i++) {
            dot += input[k][i] * iv[i];
         }
         texel = (int)(dot + b);
         if (texel < 0) {
            texel = 0;
         } else if (texel > n_vect) {
            texel = n_vect;
         }
         /* add in texel */
         lolo <<= 2;
         lolo |= texel;
      }

      /* funky encoding for LSB of green */
      if ((int)((lolo >> 1) & 1) != (((vec[1][GCOMP] ^ vec[0][GCOMP]) >> 2) & 1)) {
         for (i = 0; i < n_comp; i++) {
            vec[1][i] = input[minColL][i];
            vec[0][i] = input[maxColL][i];
         }
         lolo = ~lolo;
      }
      
      cc[0] = lolo;
   }

   /* right microtile */
   cc[1] = 0;
   for (i = 0; i < n_comp; i++) {
      vec[2][i] = input[minColR][i];
      vec[3][i] = input[maxColR][i];
   }
   if (minColR != maxColR) {
      /* compute interpolation vector */
      float d2 = 0;
      float rd2;

      for (i = 0; i < n_comp; i++) {
         iv[i] = vec[3][i] - vec[2][i];
         d2 += iv[i] * iv[i];
      }
      rd2 = (float)n_vect / d2;
      b = 0;
      for (i = 0; i < n_comp; i++) {
         b -= iv[i] * vec[2][i];
         iv[i] *= rd2;
      }
      b = b * rd2 + 0.5f;

      /* add in texels */
      lohi = 0;
      for (k = N_TEXELS - 1; k >= N_TEXELS / 2; k--) {
         int texel;
         /* interpolate color */
         float dot = 0;
         for (i = 0; i < n_comp; i++) {
            dot += input[k][i] * iv[i];
         }
         texel = (int)(dot + b);
         if (texel < 0) {
            texel = 0;
         } else if (texel > n_vect) {
            texel = n_vect;
         }
         /* add in texel */
         lohi <<= 2;
         lohi |= texel;
      }

      /* funky encoding for LSB of green */
      if ((int)((lohi >> 1) & 1) != (((vec[3][GCOMP] ^ vec[2][GCOMP]) >> 2) & 1)) {
         for (i = 0; i < n_comp; i++) {
            vec[3][i] = input[minColR][i];
            vec[2][i] = input[maxColR][i];
         }
         lohi = ~lohi;
      }

      cc[1] = lohi;
   }

   FX64_MOV32(hi, 8 | (vec[3][GCOMP] & 4) | ((vec[1][GCOMP] >> 1) & 2)); /* chroma = "1" */
   for (j = 2 * 2 - 1; j >= 0; j--) {
      for (i = 0; i < n_comp; i++) {
         /* add in colors */
         FX64_SHL(hi, 5);
         FX64_OR32(hi, vec[j][i] >> 3);
      }
   }
   ((Fx64 *)cc)[1] = hi;
}


/* FXT1E-BEGIN ************************************************************\
 * [retro3dfx 0.1.98] FXT1 encoder for the opaque and transparent-black
 * blocks (MIXED, HI, CHROMA). The ALPHA blocks keep Mesa's encoder.
 *
 * Mesa 6.2's MIXED0 took each 4x4 microtile's two endpoints as the texels
 * with the lowest and highest value in the ONE channel of largest variance,
 * truncated them to 5 bits (>> 3) and projected every texel on that line. A
 * tile whose colour moves in two channels at once - any 2D gradient - lost
 * the second channel: a 64x64 R = s, G = t face came back with G constant
 * down each 4-texel column (mean error G -5.35 of 255), and the truncation
 * left R and B about -2 dark everywhere.
 *
 * Here, per microtile (MIXED) or per 8x4 block (HI):
 *  - the endpoints lie on the PRINCIPAL AXIS of the texels' colours
 *    (covariance + power iteration), at the extreme projections, clamped;
 *  - they are ROUNDED to the code the decoder expands nearest (5 bits, or
 *    6 for a MIXED green: the green LSB scheme is satisfied exactly by
 *    swapping the endpoints and inverting the indices, which leaves the
 *    decoded palette unchanged);
 *  - each texel takes the nearest entry of the DECODED palette (the exact
 *    integer arithmetic of fxt1_decode_1MIXED / _1HI / _1CHROMA below);
 *  - a least-squares refit of the endpoints from those indices, then a
 *    +-1 code search per channel, is kept when it lowers the error.
 * An opaque block is stored as MIXED0, HI (one 7-level line over all 32
 * texels; tried when MIXED0 leaves an error) or CHROMA (only a block of at
 * most four distinct colours), whichever decodes nearest; a block with
 * transparent-black texels as MIXED1 or HI. Alpha semantics are Mesa's: a
 * transparent-black texel stays transparent black, every other texel of
 * these modes decodes opaque, and a block with a texel below
 * 255 - ALPHA_TS alpha goes to Mesa's ALPHA encoder exactly as before.
 *
 * Cost (host, i686 build under wine): ~13x Mesa's encoder, ~60 ms per
 * megapixel; fxt1e_fast (RETROGL_FXT1ENC=fast) drops the refinement and HI
 * for ~3.6x. Numbers: retro-agent voodoo-cleanroom/docs/fxt1-encoder.md.
 *
 * Self-contained (MAX_COMP, N_TEXELS and ALPHA_TS from above, memset and
 * memcpy) and 64-bit clean: the block is built in 32-bit words and
 * stored byte by byte, so the host regression test (retro-agent
 * tests/native/test_fxt1_encoder.c) compiles this text as is.
\**************************************************************************/

static const unsigned char fxt1e_up5[32] = {
   0,   8,   16,  25,  33,  41,  49,  58,
   66,  74,  82,  90,  99,  107, 115, 123,
   132, 140, 148, 156, 165, 173, 181, 189,
   197, 206, 214, 222, 230, 239, 247, 255
};

static const unsigned char fxt1e_up6[64] = {
   0,   4,   8,   12,  16,  20,  24,  28,
   32,  36,  40,  45,  49,  53,  57,  61,
   65,  69,  73,  77,  81,  85,  89,  93,
   97,  101, 105, 109, 113, 117, 121, 125,
   130, 134, 138, 142, 146, 150, 154, 158,
   162, 166, 170, 174, 178, 182, 186, 190,
   194, 198, 202, 206, 210, 215, 219, 223,
   227, 231, 235, 239, 243, 247, 251, 255
};

/* refinement passes per fit (each: least squares, +-1 search, indices) */
#ifndef FXT1E_REFINE
#define FXT1E_REFINE 1
#endif

/* 1 = the cheap form: principal-axis endpoints, rounding and the decoded
 * index choice only - no refinement, no HI (set by the caller) */
static int fxt1e_fast;

#define FXT1E_MIXED0 0   /* 4 levels, lerp by thirds, green 6:6 */
#define FXT1E_MIXED1 1   /* 3 levels + transparent, green 5:6 */
#define FXT1E_HI     2   /* 7 levels + transparent, lerp by sixths, 5:5:5 */

/* code bits of endpoint e, channel c (0 = R, 1 = G, 2 = B) */
static int
fxt1e_bits (int kind, int e, int c)
{
   if (c != 1 || kind == FXT1E_HI)
      return 5;
   if (kind == FXT1E_MIXED1 && e == 0)
      return 5;
   return 6;
}

static int
fxt1e_levels (int kind)
{
   return kind == FXT1E_MIXED0 ? 4 : kind == FXT1E_MIXED1 ? 3 : 7;
}

static int
fxt1e_up (int q, int bits)
{
   return bits == 6 ? fxt1e_up6[q & 63] : fxt1e_up5[q & 31];
}

/* the code whose expansion is nearest to v: the expansion tables are
 * increasing, so the nearest code of every 8-bit value is tabulated once */
static unsigned char fxt1e_near5[256], fxt1e_near6[256];
static int fxt1e_ready;

static void
fxt1e_init (void)
{
   int v, q5 = 0, q6 = 0;
   if (fxt1e_ready)
      return;
   for (v = 0; v < 256; v++) {
      while (q5 < 31 && fxt1e_up5[q5 + 1] - v < v - fxt1e_up5[q5])
         q5++;
      while (q6 < 63 && fxt1e_up6[q6 + 1] - v < v - fxt1e_up6[q6])
         q6++;
      fxt1e_near5[v] = (unsigned char)q5;
      fxt1e_near6[v] = (unsigned char)q6;
   }
   fxt1e_ready = 1;
}

static int
fxt1e_near (float v, int bits)
{
   int iv = (int)(v + 0.5f);
   iv = v < 0.0f ? 0 : iv > 255 ? 255 : iv;
   return bits == 6 ? fxt1e_near6[iv] : fxt1e_near5[iv];
}

/* the decoded levels of one channel: exactly what the decoder computes */
static void
fxt1e_chan (int kind, int c, int q0, int q1, int lev[7])
{
   int a = fxt1e_up(q0, fxt1e_bits(kind, 0, c));
   int b = fxt1e_up(q1, fxt1e_bits(kind, 1, c));
   int t;

   if (kind == FXT1E_MIXED0) {
      for (t = 0; t < 4; t++)
         lev[t] = ((3 - t) * a + t * b + 1) / 3;
   } else if (kind == FXT1E_MIXED1) {
      lev[0] = a;
      lev[1] = (a + b) / 2;
      lev[2] = b;
   } else {
      for (t = 0; t < 7; t++)
         lev[t] = ((6 - t) * a + t * b + 3) / 6;
   }
}

/* nearest decoded level per texel; returns the summed squared error */
static int
fxt1e_assign (int kind, const int q[2][3],
              const unsigned char *px[], int n, int idx[])
{
   int pal[3][7];
   int nl = fxt1e_levels(kind);
   int c, k, t, err = 0;

   for (c = 0; c < 3; c++)
      fxt1e_chan(kind, c, q[0][c], q[1][c], pal[c]);
   if (nl == 7) {
      /* HI: the levels are evenly spaced on one line - project to the
       * nearest one, then compare it with its two neighbours */
      int dr = pal[0][6] - pal[0][0], dg = pal[1][6] - pal[1][0];
      int db = pal[2][6] - pal[2][0];
      int dd = dr * dr + dg * dg + db * db;
      float sc = dd ? 6.0f / (float)dd : 0.0f;
      for (k = 0; k < n; k++) {
         const int r = px[k][0], g = px[k][1], b = px[k][2];
         int t0 = (int)(((r - pal[0][0]) * dr + (g - pal[1][0]) * dg +
                         (b - pal[2][0]) * db) * sc + 0.5f), t1, best = 0;
         int be = 1 << 30;
         t0 = t0 < 1 ? 1 : t0 > 5 ? 5 : t0;
         for (t1 = t0 - 1; t1 <= t0 + 1; t1++) {
            int d, e;
            d = pal[0][t1] - r; e = d * d;
            d = pal[1][t1] - g; e += d * d;
            d = pal[2][t1] - b; e += d * d;
            best = e < be ? t1 : best;
            be = e < be ? e : be;
         }
         idx[k] = best;
         err += be;
      }
      return err;
   }
   for (k = 0; k < n; k++) {
      const int r = px[k][0], g = px[k][1], b = px[k][2];
      int best = 0, be, d;
      d = pal[0][0] - r; be = d * d;
      d = pal[1][0] - g; be += d * d;
      d = pal[2][0] - b; be += d * d;
      for (t = 1; t < nl; t++) {
         int e;
         d = pal[0][t] - r; e = d * d;
         d = pal[1][t] - g; e += d * d;
         d = pal[2][t] - b; e += d * d;
         best = e < be ? t : best;
         be = e < be ? e : be;
      }
      idx[k] = best;
      err += be;
   }
   return err;
}

/* fit two endpoints (codes q) and indices to n texels for one mode;
 * returns the summed squared error of the decoded texels */
static int
fxt1e_fit (int kind, const unsigned char *px[], int n,
           int q[2][3], int idx[], int give_up)
{
   const int nl = fxt1e_levels(kind);
   float mean[3], cov[3][3], ax[3], e[2][3];
   float tmin = 0.0f, tmax = 0.0f;
   int tq[2][3], tidx[N_TEXELS];
   int i, j, k, c, it, err;

   /* mean and covariance, from exact integer sums */
   {
      int sx[3] = {0, 0, 0}, sxy[6] = {0, 0, 0, 0, 0, 0};
      float rn = 1.0f / (float)n;
      for (k = 0; k < n; k++) {
         const int r = px[k][0], g = px[k][1], bl = px[k][2];
         sx[0] += r;
         sx[1] += g;
         sx[2] += bl;
         sxy[0] += r * r;
         sxy[1] += r * g;
         sxy[2] += r * bl;
         sxy[3] += g * g;
         sxy[4] += g * bl;
         sxy[5] += bl * bl;
      }
      for (i = 0; i < 3; i++)
         mean[i] = sx[i] * rn;
      cov[0][0] = sxy[0] - sx[0] * mean[0];
      cov[0][1] = cov[1][0] = sxy[1] - sx[0] * mean[1];
      cov[0][2] = cov[2][0] = sxy[2] - sx[0] * mean[2];
      cov[1][1] = sxy[3] - sx[1] * mean[1];
      cov[1][2] = cov[2][1] = sxy[4] - sx[1] * mean[2];
      cov[2][2] = sxy[5] - sx[2] * mean[2];
   }

   /* principal axis: power iteration from the column of largest variance,
    * scaled by its largest component each step */
   j = 0;
   if (cov[1][1] > cov[j][j]) j = 1;
   if (cov[2][2] > cov[j][j]) j = 2;
   for (i = 0; i < 3; i++)
      ax[i] = cov[i][j];
   for (it = 0; it < 4; it++) {
      float v[3], m, a0, a1, a2;
      for (i = 0; i < 3; i++)
         v[i] = cov[i][0] * ax[0] + cov[i][1] * ax[1] + cov[i][2] * ax[2];
      a0 = v[0] < 0 ? -v[0] : v[0];
      a1 = v[1] < 0 ? -v[1] : v[1];
      a2 = v[2] < 0 ? -v[2] : v[2];
      m = a0 > a1 ? a0 : a1;
      m = m > a2 ? m : a2;
      if (m < 1e-6f)
         break;
      m = 1.0f / m;
      for (i = 0; i < 3; i++)
         ax[i] = v[i] * m;
   }
   /* the extreme projections, as multiples of ax (no need to normalise:
    * t = (x - mean).ax / |ax|^2, endpoint = mean + t ax), clamped */
   {
      float m = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
      if (m < 1e-12f) {
         ax[0] = ax[1] = ax[2] = 1.0f;
         m = 3.0f;
      }
      m = 1.0f / m;
      for (k = 0; k < n; k++) {
         float t = ((px[k][0] - mean[0]) * ax[0] + (px[k][1] - mean[1]) * ax[1] +
                    (px[k][2] - mean[2]) * ax[2]) * m;
         if (k == 0 || t < tmin) tmin = t;
         if (k == 0 || t > tmax) tmax = t;
      }
   }
   for (c = 0; c < 3; c++) {
      e[0][c] = mean[c] + tmin * ax[c];
      e[1][c] = mean[c] + tmax * ax[c];
      for (i = 0; i < 2; i++)
         q[i][c] = fxt1e_near(e[i][c], fxt1e_bits(kind, i, c));
   }
   err = fxt1e_assign(kind, q, px, n, idx);

   /* refine: least-squares endpoints for these indices, a +-1 code search
    * per channel (the error separates by channel once the indices are
    * fixed), new indices; kept only while the error drops */
   if (err > give_up)
      return err;   /* the caller has a better encoding already */
   for (it = 0; it < (fxt1e_fast ? 0 : FXT1E_REFINE) && err > n; it++) {
      /* weights w = idx / D, D = levels - 1, kept as integers: with
       * u = D - idx, D^2 * sum (w x) etc. are exact */
      const int D = nl - 1;
      int sA = 0, sB = 0, sC = 0, sX[3] = {0, 0, 0}, sY[3] = {0, 0, 0};
      float A, B, C, det, X[3], Y[3], rD = 1.0f / (float)D;
      int terr;

      for (k = 0; k < n; k++) {
         const int wt = idx[k], u = D - wt;
         sA += u * u;
         sB += u * wt;
         sC += wt * wt;
         for (c = 0; c < 3; c++) {
            sX[c] += u * px[k][c];
            sY[c] += wt * px[k][c];
         }
      }
      A = sA * rD * rD;
      B = sB * rD * rD;
      C = sC * rD * rD;
      for (c = 0; c < 3; c++) {
         X[c] = sX[c] * rD;
         Y[c] = sY[c] * rD;
      }
      det = A * C - B * B;
      for (c = 0; c < 3; c++) {
         if (det > 1e-4f) {
            e[0][c] = (C * X[c] - B * Y[c]) / det;
            e[1][c] = (A * Y[c] - B * X[c]) / det;
         } else {
            e[0][c] = e[1][c] = mean[c];
         }
         for (i = 0; i < 2; i++)
            tq[i][c] = fxt1e_near(e[i][c], fxt1e_bits(kind, i, c));
      }
      for (c = 0; c < 3; c++) {
         int max0 = (1 << fxt1e_bits(kind, 0, c)) - 1;
         int max1 = (1 << fxt1e_bits(kind, 1, c)) - 1;
         int b0 = tq[0][c], b1 = tq[1][c], be = 1 << 30, d0, d1, t;
         int cnt[7], sum[7];
         /* per level: count and sum of this channel; the squared sum
          * is the same for every candidate and is left out */
         for (t = 0; t < nl; t++)
            cnt[t] = sum[t] = 0;
         for (k = 0; k < n; k++) {
            cnt[idx[k]]++;
            sum[idx[k]] += px[k][c];
         }
         for (d0 = -1; d0 <= 1; d0++) {
            int c0 = tq[0][c] + d0;
            if (c0 < 0 || c0 > max0)
               continue;
            for (d1 = -1; d1 <= 1; d1++) {
               int c1 = tq[1][c] + d1, lev[7], s = 0;
               if (c1 < 0 || c1 > max1)
                  continue;
               fxt1e_chan(kind, c, c0, c1, lev);
               for (t = 0; t < nl; t++)
                  s += lev[t] * (cnt[t] * lev[t] - 2 * sum[t]);
               if (s < be) {
                  be = s;
                  b0 = c0;
                  b1 = c1;
               }
            }
         }
         tq[0][c] = b0;
         tq[1][c] = b1;
      }
      terr = fxt1e_assign(kind, tq, px, n, tidx);
      if (terr >= err)
         break;
      err = terr;
      for (c = 0; c < 3; c++) {
         q[0][c] = tq[0][c];
         q[1][c] = tq[1][c];
      }
      for (k = 0; k < n; k++)
         idx[k] = tidx[k];
   }
   return err;
}

/* the block is built in four 32-bit words (bit p of the block = bit p & 31
 * of word p >> 5) and stored little-endian at the end */
static void
fxt1e_put (unsigned int w[4], int pos, int n, unsigned int v)
{
   int s = pos & 31;
   w[pos >> 5] |= v << s;
   if (s + n > 32)
      w[(pos >> 5) + 1] |= v >> (32 - s);
}

static void
fxt1e_store (const unsigned int w[4], unsigned char out[16])
{
   int i;
   for (i = 0; i < 16; i++)
      out[i] = (unsigned char)(w[i >> 2] >> (8 * (i & 3)));
}

/* endpoint colour v (0..3) of a MIXED block: B, G (5 bits), R at 64 + 15v */
static void
fxt1e_put_col (unsigned int b[4], int v, int r5, int g5, int b5)
{
   fxt1e_put(b, 64 + 15 * v, 5, (unsigned int)b5);
   fxt1e_put(b, 64 + 15 * v + 5, 5, (unsigned int)g5);
   fxt1e_put(b, 64 + 15 * v + 10, 5, (unsigned int)r5);
}

/* MIXED0 (opaque) or MIXED1 (transparent black = index 3): two microtiles */
static int
fxt1e_mixed (int kind, unsigned char in[N_TEXELS][MAX_COMP],
             const int tblack[N_TEXELS], unsigned int w[4])
{
   int half, err = 0;

   w[0] = w[1] = w[2] = w[3] = 0;
   for (half = 0; half < 2; half++) {
      const unsigned char *px[N_TEXELS / 2];
      int map[N_TEXELS / 2], sub[N_TEXELS / 2], idx[N_TEXELS / 2];
      int q[2][3], n = 0, k, glsb = 0;
      unsigned int iw = 0;

      for (k = 0; k < N_TEXELS / 2; k++) {
         int t = half * (N_TEXELS / 2) + k;
         idx[k] = 3;
         if (!tblack[t]) {
            px[n] = in[t];
            map[n++] = k;
         }
      }
      if (n == 0) {
         /* all transparent black: indices 3, colours 0 (as Mesa) */
         q[0][0] = q[0][1] = q[0][2] = q[1][0] = q[1][1] = q[1][2] = 0;
      } else {
         err += fxt1e_fit(kind, px, n, q, sub, 1 << 30);
         for (k = 0; k < n; k++)
            idx[map[k]] = sub[k];
         if (kind == FXT1E_MIXED0 &&
             ((idx[0] >> 1) & 1) != ((q[0][1] ^ q[1][1]) & 1)) {
            /* green LSBs: col1's is glsb, col0's is glsb ^ (the index of
             * the tile's first texel >> 1). Swapping the endpoints and
             * inverting the indices keeps the palette and flips that bit. */
            int c, s;
            for (c = 0; c < 3; c++) {
               s = q[0][c];
               q[0][c] = q[1][c];
               q[1][c] = s;
            }
            for (k = 0; k < N_TEXELS / 2; k++)
               idx[k] = 3 - idx[k];
         }
         glsb = q[1][1] & 1;
      }
      for (k = N_TEXELS / 2 - 1; k >= 0; k--)
         iw = (iw << 2) | (unsigned int)idx[k];
      w[half] = iw;
      fxt1e_put_col(w, 2 * half, q[0][0],
                    fxt1e_bits(kind, 0, 1) == 6 ? q[0][1] >> 1 : q[0][1],
                    q[0][2]);
      fxt1e_put_col(w, 2 * half + 1, q[1][0], q[1][1] >> 1, q[1][2]);
      fxt1e_put(w, 125 + half, 1, (unsigned int)glsb);
   }
   fxt1e_put(w, 124, 1, kind == FXT1E_MIXED1 ? 1 : 0);  /* alpha */
   fxt1e_put(w, 127, 1, 1);                              /* mixed */
   return err;
}

/* HI: one line over the whole block, 7 levels, index 7 = transparent black */
static int
fxt1e_hi (unsigned char in[N_TEXELS][MAX_COMP],
          const int tblack[N_TEXELS], unsigned int w[4], int give_up)
{
   const unsigned char *px[N_TEXELS];
   int map[N_TEXELS], sub[N_TEXELS], idx[N_TEXELS], q[2][3], n = 0, k, err;

   for (k = 0; k < N_TEXELS; k++) {
      idx[k] = 7;
      if (!tblack[k]) {
         px[n] = in[k];
         map[n++] = k;
      }
   }
   err = fxt1e_fit(FXT1E_HI, px, n, q, sub, give_up);
   if (err > give_up)
      return err;
   for (k = 0; k < n; k++)
      idx[map[k]] = sub[k];
   w[0] = w[1] = w[2] = w[3] = 0;
   for (k = 0; k < N_TEXELS; k++)
      fxt1e_put(w, 3 * k, 3, (unsigned int)idx[k]);
   fxt1e_put(w, 96, 5, (unsigned int)q[0][2]);
   fxt1e_put(w, 101, 5, (unsigned int)q[0][1]);
   fxt1e_put(w, 106, 5, (unsigned int)q[0][0]);
   fxt1e_put(w, 111, 5, (unsigned int)q[1][2]);
   fxt1e_put(w, 116, 5, (unsigned int)q[1][1]);
   fxt1e_put(w, 121, 5, (unsigned int)q[1][0]);
   /* bits 126, 127 = "00": HI */
   return err;
}

/* CHROMA: four 5:5:5 colours, no interpolation. Tried only on an opaque
 * block of at most four distinct colours (flat-shaded art, UI), where it is
 * exact up to the 5-bit rounding; anything else interpolates better. */
static int
fxt1e_chroma (unsigned char in[N_TEXELS][MAX_COMP], unsigned int w[4])
{
   int col[4][3], ncol = 0, j, k, c, err = 0;

   w[0] = w[1] = w[2] = w[3] = 0;
   for (k = 0; k < N_TEXELS; k++) {
      for (j = 0; j < ncol; j++) {
         if (col[j][0] == in[k][0] && col[j][1] == in[k][1] &&
             col[j][2] == in[k][2])
            break;
      }
      if (j == ncol) {
         if (ncol == 4)
            return -1;
         for (c = 0; c < 3; c++)
            col[ncol][c] = in[k][c];
         ncol++;
      }
      fxt1e_put(w, 2 * k, 2, (unsigned int)j);
   }
   for (j = 0; j < 4; j++) {
      int qq[3];
      for (c = 0; c < 3; c++) {
         qq[c] = j < ncol ? fxt1e_near((float)col[j][c], 5) : 0;
         if (j < ncol) {
            int d = fxt1e_up5[qq[c]] - col[j][c];
            int m = 0;
            for (k = 0; k < N_TEXELS; k++)
               m += in[k][0] == col[j][0] && in[k][1] == col[j][1] &&
                    in[k][2] == col[j][2];
            err += m * d * d;
         }
      }
      fxt1e_put(w, 64 + 15 * j, 5, (unsigned int)qq[2]);
      fxt1e_put(w, 64 + 15 * j + 5, 5, (unsigned int)qq[1]);
      fxt1e_put(w, 64 + 15 * j + 10, 5, (unsigned int)qq[0]);
   }
   fxt1e_put(w, 126, 1, 1);   /* "010": CHROMA */
   return err;
}

/* HI is tried on a block only when MIXED leaves more than this summed
 * squared error (a texel 1 off in every channel scores 3) */
/* ...and refined only when its first fit is within this many quarters of
 * the MIXED error (refining gains less than that) */
#ifndef FXT1E_HI_GIVEUP_NUM
#define FXT1E_HI_GIVEUP_NUM 6
#endif
#ifndef FXT1E_HI_MIN_ERR
#define FXT1E_HI_MIN_ERR 64
#endif

/* Encode one 8x4 block held in Mesa's microtile order (input[0..15] the
 * left 4x4 row by row, input[16..31] the right). comps 3 or 4; with 3 the
 * fourth byte is ignored. Returns 0 with out[] written, or -1 for a block
 * with true alpha, which the caller stores with Mesa's ALPHA encoder. */
static int
fxt1e_encode_block (unsigned char in[N_TEXELS][MAX_COMP], int comps,
                    unsigned char out[16])
{
   int tblack[N_TEXELS];
   int k, l = 0, err, e2;
   unsigned int w[4], tw[4];

   fxt1e_init();
   for (k = 0; k < N_TEXELS; k++) {
      tblack[k] = comps == 4 &&
                  (in[k][0] | in[k][1] | in[k][2] | in[k][3]) == 0;
      if (!tblack[k]) {
         if (comps == 4 && in[k][3] < (255 - ALPHA_TS))
            return -1;   /* true alpha */
         l++;
      }
   }
   if (l == 0) {
      /* all transparent black: as Mesa (HI, every index 7) */
      memset(out, 0xff, 12);
      memset(out + 12, 0, 4);
      return 0;
   }
   err = fxt1e_mixed(l < N_TEXELS ? FXT1E_MIXED1 : FXT1E_MIXED0,
                     in, tblack, w);
   if (!fxt1e_fast && err > FXT1E_HI_MIN_ERR) {
      e2 = fxt1e_hi(in, tblack, tw, err * FXT1E_HI_GIVEUP_NUM / 4);
      if (e2 < err) {
         err = e2;
         memcpy(w, tw, sizeof(w));
      }
   }
   if (err > 0 && l == N_TEXELS) {
      e2 = fxt1e_chroma(in, tw);
      if (e2 >= 0 && e2 < err)
         memcpy(w, tw, sizeof(w));
   }
   fxt1e_store(w, out);
   return 0;
}

/* FXT1E-END */


static void
fxt1_quantize (unsigned long *cc, const unsigned char *lines[], int comps)
{
   int trualpha;
   unsigned char reord[N_TEXELS][MAX_COMP];

   unsigned char input[N_TEXELS][MAX_COMP];
   int i, k, l;

   memset(input, -1, sizeof(input));

   /* 8 texels each line */
   for (l = 0; l < 4; l++) {
      for (k = 0; k < 4; k++) {
         for (i = 0; i < comps; i++) {
            input[k + l * 4][i] = *lines[l]++;
         }
      }
      for (; k < 8; k++) {
         for (i = 0; i < comps; i++) {
            input[k + l * 4 + 12][i] = *lines[l]++;
         }
      }
   }

   /* block layout:
    * 00, 01, 02, 03, 08, 09, 0a, 0b
    * 10, 11, 12, 13, 18, 19, 1a, 1b
    * 04, 05, 06, 07, 0c, 0d, 0e, 0f
    * 14, 15, 16, 17, 1c, 1d, 1e, 1f
    */

#ifndef FXT1_MESA_ENCODER
   /* [retro3dfx 0.1.98] opaque and transparent-black blocks: fxt1e above.
    * RETROGL_FXT1ENC (process environment, read once): "mesa" = Mesa's
    * encoder for every block, "fast" = fxt1e without refinement and HI,
    * anything else = fxt1e in full */
   {
      static int encmode = -1;   /* 0 full, 1 fast, 2 mesa */
      unsigned char blk[16];
      if (encmode < 0) {
         const char *e = getenv("RETROGL_FXT1ENC");
         char w[8];
         int n = 0;
         while (e && *e == ' ')
            e++;
         while (e && *e && *e != ' ' && n < 7) {
            w[n++] = (char)(*e >= 'A' && *e <= 'Z' ? *e + 32 : *e);
            e++;
         }
         w[n] = 0;
         encmode = !strcmp(w, "mesa") ? 2 : !strcmp(w, "fast") ? 1 : 0;
         fxt1e_fast = encmode == 1;
      }
      if (encmode != 2 && fxt1e_encode_block(input, comps, blk) == 0) {
         memcpy(cc, blk, 16);
         return;
      }
   }
#else
   (void)fxt1e_encode_block;
#endif

   /* [dBorca]
    * stupidity flows forth from this
    */
   l = N_TEXELS;
   trualpha = 0;
   if (comps == 4) {
      /* skip all transparent black texels */
      l = 0;
      for (k = 0; k < N_TEXELS; k++) {
         /* test all components against 0 */
         if (!ISTBLACK(input[k])) {
            /* texel is not transparent black */
            COPY_4UBV(reord[l], input[k]);
            if (reord[l][ACOMP] < (255 - ALPHA_TS)) {
               /* non-opaque texel */
               trualpha = !0;
            }
            l++;
         }
      }
   }

#if 0
   if (trualpha) {
      fxt1_quantize_ALPHA0(cc, input, reord, l);
   } else if (l == 0) {
      cc[0] = cc[1] = cc[2] = -1;
      cc[3] = 0;
   } else if (l < N_TEXELS) {
      fxt1_quantize_HI(cc, input, reord, l);
   } else {
      fxt1_quantize_CHROMA(cc, input);
   }
   (void)fxt1_quantize_ALPHA1;
   (void)fxt1_quantize_MIXED1;
   (void)fxt1_quantize_MIXED0;
#else
   if (trualpha) {
      fxt1_quantize_ALPHA1(cc, input);
   } else if (l == 0) {
      cc[0] = cc[1] = cc[2] = -1;
      cc[3] = 0;
   } else if (l < N_TEXELS) {
      fxt1_quantize_MIXED1(cc, input);
   } else {
      fxt1_quantize_MIXED0(cc, input);
   }
   (void)fxt1_quantize_ALPHA0;
   (void)fxt1_quantize_HI;
   (void)fxt1_quantize_CHROMA;
#endif
}


int
fxt1_encode (GLcontext *ctx,
             unsigned int width, unsigned int height,
             int srcFormat,
             const void *source, int srcRowStride,
             void *dest, int destRowStride)
{
   const int comps = (srcFormat == GL_RGB) ? 3 : 4;
   unsigned int x, y;
   const unsigned char *data;
   unsigned long *encoded = dest;
   GLubyte *newSource = NULL;

   (void) ctx;

   /*
    * Rescale image if width is less than 8 or height is less than 4.
    */
   if (width < 8 || height < 4) {
      GLint newWidth = (width + 7) & ~7;
      GLint newHeight = (height + 3) & ~3;
      newSource = MALLOC(comps * newWidth * newHeight * sizeof(GLchan));
      _mesa_upscale_teximage2d(width, height, newWidth, newHeight,
                               comps, source, srcRowStride, newSource);
      source = newSource;
      width = newWidth;
      height = newHeight;
      srcRowStride = comps * newWidth;
   }

   data = source;
   destRowStride = (destRowStride - width * 2) / 4;
   for (y = 0; y < height; y += 4) {
      unsigned int offs = 0 + (y + 0) * srcRowStride;
      for (x = 0; x < width; x += 8) {
         const unsigned char *lines[4];
         lines[0] = &data[offs];
         lines[1] = lines[0] + srcRowStride;
         lines[2] = lines[1] + srcRowStride;
         lines[3] = lines[2] + srcRowStride;
         offs += 8 * comps;
         fxt1_quantize(encoded, lines, comps);
         /* 128 bits per 8x4 block = 4bpp */
         encoded += 4;
      }
      encoded += destRowStride;
   }

   if (newSource != NULL) {
      FREE(newSource);
   }

   return 0;
}


/***************************************************************************\
 * FXT1 decoder
 *
 * The decoder is based on GL_3DFX_texture_compression_FXT1
 * specification and serves as a concept for the encoder.
\***************************************************************************/


/* lookup table for scaling 5 bit colors up to 8 bits */
static unsigned char _rgb_scale_5[] = {
   0,   8,   16,  25,  33,  41,  49,  58,
   66,  74,  82,  90,  99,  107, 115, 123,
   132, 140, 148, 156, 165, 173, 181, 189,
   197, 206, 214, 222, 230, 239, 247, 255
};

/* lookup table for scaling 6 bit colors up to 8 bits */
static unsigned char _rgb_scale_6[] = {
   0,   4,   8,   12,  16,  20,  24,  28,
   32,  36,  40,  45,  49,  53,  57,  61,
   65,  69,  73,  77,  81,  85,  89,  93,
   97,  101, 105, 109, 113, 117, 121, 125,
   130, 134, 138, 142, 146, 150, 154, 158,
   162, 166, 170, 174, 178, 182, 186, 190,
   194, 198, 202, 206, 210, 215, 219, 223,
   227, 231, 235, 239, 243, 247, 251, 255
};


#define CC_SEL(cc, which) ((cc)[(which) / 32] >> ((which) & 31))
#define UP5(c) _rgb_scale_5[(c) & 31]
#define UP6(c, b) _rgb_scale_6[(((c) & 31) << 1) | ((b) & 1)]
#define LERP(n, t, c0, c1) (((n) - (t)) * (c0) + (t) * (c1) + (n) / 2) / (n)
#define ZERO_4UBV(v) *((unsigned long *)(v)) = 0


static void
fxt1_decode_1HI (unsigned long code, int t, unsigned char *rgba)
{
   const unsigned long *cc;

   t *= 3;
   cc = (unsigned long *)(code + t / 8);
   t = (cc[0] >> (t & 7)) & 7;

   if (t == 7) {
      ZERO_4UBV(rgba);
   } else {
      cc = (unsigned long *)(code + 12);
      if (t == 0) {
         rgba[BCOMP] = UP5(CC_SEL(cc, 0));
         rgba[GCOMP] = UP5(CC_SEL(cc, 5));
         rgba[RCOMP] = UP5(CC_SEL(cc, 10));
      } else if (t == 6) {
         rgba[BCOMP] = UP5(CC_SEL(cc, 15));
         rgba[GCOMP] = UP5(CC_SEL(cc, 20));
         rgba[RCOMP] = UP5(CC_SEL(cc, 25));
      } else {
         rgba[BCOMP] = LERP(6, t, UP5(CC_SEL(cc, 0)), UP5(CC_SEL(cc, 15)));
         rgba[GCOMP] = LERP(6, t, UP5(CC_SEL(cc, 5)), UP5(CC_SEL(cc, 20)));
         rgba[RCOMP] = LERP(6, t, UP5(CC_SEL(cc, 10)), UP5(CC_SEL(cc, 25)));
      }
      rgba[ACOMP] = 255;
   }
}


static void
fxt1_decode_1CHROMA (unsigned long code, int t, unsigned char *rgba)
{
   const unsigned long *cc;
   unsigned long kk;

   cc = (unsigned long *)code;
   if (t & 16) {
      cc++;
      t &= 15;
   }
   t = (cc[0] >> (t * 2)) & 3;

   t *= 15;
   cc = (unsigned long *)(code + 8 + t / 8);
   kk = cc[0] >> (t & 7);
   rgba[BCOMP] = UP5(kk);
   rgba[GCOMP] = UP5(kk >> 5);
   rgba[RCOMP] = UP5(kk >> 10);
   rgba[ACOMP] = 255;
}


static void
fxt1_decode_1MIXED (unsigned long code, int t, unsigned char *rgba)
{
   const unsigned long *cc;
   unsigned int col[2][3];
   int glsb, selb;

   cc = (unsigned long *)code;
   if (t & 16) {
      t &= 15;
      t = (cc[1] >> (t * 2)) & 3;
      /* col 2 */
      col[0][BCOMP] = (*(unsigned long *)(code + 11)) >> 6;
      col[0][GCOMP] = CC_SEL(cc, 99);
      col[0][RCOMP] = CC_SEL(cc, 104);
      /* col 3 */
      col[1][BCOMP] = CC_SEL(cc, 109);
      col[1][GCOMP] = CC_SEL(cc, 114);
      col[1][RCOMP] = CC_SEL(cc, 119);
      glsb = CC_SEL(cc, 126);
      selb = CC_SEL(cc, 33);
   } else {
      t = (cc[0] >> (t * 2)) & 3;
      /* col 0 */
      col[0][BCOMP] = CC_SEL(cc, 64);
      col[0][GCOMP] = CC_SEL(cc, 69);
      col[0][RCOMP] = CC_SEL(cc, 74);
      /* col 1 */
      col[1][BCOMP] = CC_SEL(cc, 79);
      col[1][GCOMP] = CC_SEL(cc, 84);
      col[1][RCOMP] = CC_SEL(cc, 89);
      glsb = CC_SEL(cc, 125);
      selb = CC_SEL(cc, 1);
   }

   if (CC_SEL(cc, 124) & 1) {
      /* alpha[0] == 1 */

      if (t == 3) {
         ZERO_4UBV(rgba);
      } else {
         if (t == 0) {
            rgba[BCOMP] = UP5(col[0][BCOMP]);
            rgba[GCOMP] = UP5(col[0][GCOMP]);
            rgba[RCOMP] = UP5(col[0][RCOMP]);
         } else if (t == 2) {
            rgba[BCOMP] = UP5(col[1][BCOMP]);
            rgba[GCOMP] = UP6(col[1][GCOMP], glsb);
            rgba[RCOMP] = UP5(col[1][RCOMP]);
         } else {
            rgba[BCOMP] = (UP5(col[0][BCOMP]) + UP5(col[1][BCOMP])) / 2;
            rgba[GCOMP] = (UP5(col[0][GCOMP]) + UP6(col[1][GCOMP], glsb)) / 2;
            rgba[RCOMP] = (UP5(col[0][RCOMP]) + UP5(col[1][RCOMP])) / 2;
         }
         rgba[ACOMP] = 255;
      }
   } else {
      /* alpha[0] == 0 */

      if (t == 0) {
         rgba[BCOMP] = UP5(col[0][BCOMP]);
         rgba[GCOMP] = UP6(col[0][GCOMP], glsb ^ selb);
         rgba[RCOMP] = UP5(col[0][RCOMP]);
      } else if (t == 3) {
         rgba[BCOMP] = UP5(col[1][BCOMP]);
         rgba[GCOMP] = UP6(col[1][GCOMP], glsb);
         rgba[RCOMP] = UP5(col[1][RCOMP]);
      } else {
         rgba[BCOMP] = LERP(3, t, UP5(col[0][BCOMP]), UP5(col[1][BCOMP]));
         rgba[GCOMP] = LERP(3, t, UP6(col[0][GCOMP], glsb ^ selb),
                                  UP6(col[1][GCOMP], glsb));
         rgba[RCOMP] = LERP(3, t, UP5(col[0][RCOMP]), UP5(col[1][RCOMP]));
      }
      rgba[ACOMP] = 255;
   }
}


static void
fxt1_decode_1ALPHA (unsigned long code, int t, unsigned char *rgba)
{
   const unsigned long *cc;

   cc = (unsigned long *)code;
   if (CC_SEL(cc, 124) & 1) {
      /* lerp == 1 */
      unsigned int col0[4];

      if (t & 16) {
         t &= 15;
         t = (cc[1] >> (t * 2)) & 3;
         /* col 2 */
         col0[BCOMP] = (*(unsigned long *)(code + 11)) >> 6;
         col0[GCOMP] = CC_SEL(cc, 99);
         col0[RCOMP] = CC_SEL(cc, 104);
         col0[ACOMP] = CC_SEL(cc, 119);
      } else {
         t = (cc[0] >> (t * 2)) & 3;
         /* col 0 */
         col0[BCOMP] = CC_SEL(cc, 64);
         col0[GCOMP] = CC_SEL(cc, 69);
         col0[RCOMP] = CC_SEL(cc, 74);
         col0[ACOMP] = CC_SEL(cc, 109);
      }

      if (t == 0) {
         rgba[BCOMP] = UP5(col0[BCOMP]);
         rgba[GCOMP] = UP5(col0[GCOMP]);
         rgba[RCOMP] = UP5(col0[RCOMP]);
         rgba[ACOMP] = UP5(col0[ACOMP]);
      } else if (t == 3) {
         rgba[BCOMP] = UP5(CC_SEL(cc, 79));
         rgba[GCOMP] = UP5(CC_SEL(cc, 84));
         rgba[RCOMP] = UP5(CC_SEL(cc, 89));
         rgba[ACOMP] = UP5(CC_SEL(cc, 114));
      } else {
         rgba[BCOMP] = LERP(3, t, UP5(col0[BCOMP]), UP5(CC_SEL(cc, 79)));
         rgba[GCOMP] = LERP(3, t, UP5(col0[GCOMP]), UP5(CC_SEL(cc, 84)));
         rgba[RCOMP] = LERP(3, t, UP5(col0[RCOMP]), UP5(CC_SEL(cc, 89)));
         rgba[ACOMP] = LERP(3, t, UP5(col0[ACOMP]), UP5(CC_SEL(cc, 114)));
      }
   } else {
      /* lerp == 0 */

      if (t & 16) {
         cc++;
         t &= 15;
      }
      t = (cc[0] >> (t * 2)) & 3;

      if (t == 3) {
         ZERO_4UBV(rgba);
      } else {
         unsigned long kk;
         cc = (unsigned long *)code;
         rgba[ACOMP] = UP5(cc[3] >> (t * 5 + 13));
         t *= 15;
         cc = (unsigned long *)(code + 8 + t / 8);
         kk = cc[0] >> (t & 7);
         rgba[BCOMP] = UP5(kk);
         rgba[GCOMP] = UP5(kk >> 5);
         rgba[RCOMP] = UP5(kk >> 10);
      }
   }
}


void
fxt1_decode_1 (const void *texture, int width,
               int i, int j, unsigned char *rgba)
{
   static void (*decode_1[]) (unsigned long, int, unsigned char *) = {
      fxt1_decode_1HI,     /* cc-high   = "00?" */
      fxt1_decode_1HI,     /* cc-high   = "00?" */
      fxt1_decode_1CHROMA, /* cc-chroma = "010" */
      fxt1_decode_1ALPHA,  /* alpha     = "011" */
      fxt1_decode_1MIXED,  /* mixed     = "1??" */
      fxt1_decode_1MIXED,  /* mixed     = "1??" */
      fxt1_decode_1MIXED,  /* mixed     = "1??" */
      fxt1_decode_1MIXED   /* mixed     = "1??" */
   };

   unsigned long code = (unsigned long)texture +
                        ((j / 4) * (width / 8) + (i / 8)) * 16;
   int mode = CC_SEL((unsigned long *)code, 125);
   int t = i & 7;

   if (t & 4) {
      t += 12;
   }
   t += (j & 3) * 4;

   decode_1[mode](code, t, rgba);
}
