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


#ifndef FXDRV_H
#define FXDRV_H

/* If you comment out this define, a variable takes its place, letting
 * you turn debugging on/off from the debugger.
 */

#include "glheader.h"


#if defined(__linux__)
#include <signal.h>
#endif

#include "context.h"
#include "imports.h"
#include "macros.h"
#include "matrix.h"
#include "mtypes.h"

#include "GL/fxmesa.h"
#include "fxglidew.h"

#include "math/m_vector.h"


/* Define some shorter names for these things.
 */
#define XCOORD   GR_VERTEX_X_OFFSET
#define YCOORD   GR_VERTEX_Y_OFFSET
#define ZCOORD   GR_VERTEX_OOZ_OFFSET
#define OOWCOORD GR_VERTEX_OOW_OFFSET

#define S0COORD  GR_VERTEX_SOW_TMU0_OFFSET
#define T0COORD  GR_VERTEX_TOW_TMU0_OFFSET
#define S1COORD  GR_VERTEX_SOW_TMU1_OFFSET
#define T1COORD  GR_VERTEX_TOW_TMU1_OFFSET



#ifdef __i386__
#define FXCOLOR4( c )  (* (int *)c)
#else
#define FXCOLOR4( c ) (      \
  ( ((unsigned int)(c[3]))<<24 ) | \
  ( ((unsigned int)(c[2]))<<16 ) | \
  ( ((unsigned int)(c[1]))<<8 )  | \
  (  (unsigned int)(c[0])) )
#endif

#define TDFXPACKCOLOR1555( r, g, b, a )					   \
   ((((r) & 0xf8) << 7) | (((g) & 0xf8) << 2) | (((b) & 0xf8) >> 3) |	   \
    ((a) ? 0x8000 : 0))
#define TDFXPACKCOLOR565( r, g, b )					   \
   ((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | (((b) & 0xf8) >> 3))
#define TDFXPACKCOLOR8888( r, g, b, a )					   \
   (((a) << 24) | ((r) << 16) | ((g) << 8) | (b))



/* fastpath flags first
 */
#define SETUP_TMU0 0x1
#define SETUP_TMU1 0x2
#define SETUP_RGBA 0x4
#define SETUP_SNAP 0x8
#define SETUP_XYZW 0x10
#define SETUP_PTEX 0x20
#define SETUP_PSIZ 0x40
#define SETUP_SPEC 0x80
#define SETUP_FOGC 0x100
#define MAX_SETUP  0x200


#define FX_NUM_TMU 2

#define FX_TMU0      GR_TMU0
#define FX_TMU1      GR_TMU1
#define FX_TMU_SPLIT 98
#define FX_TMU_BOTH  99
#define FX_TMU_NONE  100

/* Used for fxMesa->lastUnitsMode */

#define FX_UM_NONE                  0x00000000

#define FX_UM_E0_REPLACE            0x00000001
#define FX_UM_E0_MODULATE           0x00000002
#define FX_UM_E0_DECAL              0x00000004
#define FX_UM_E0_BLEND              0x00000008
#define FX_UM_E0_ADD		    0x00000010

#define FX_UM_E1_REPLACE            0x00000020
#define FX_UM_E1_MODULATE           0x00000040
#define FX_UM_E1_DECAL              0x00000080
#define FX_UM_E1_BLEND              0x00000100
#define FX_UM_E1_ADD		    0x00000200

#define FX_UM_E_ENVMODE             0x000003ff

#define FX_UM_E0_ALPHA              0x00001000
#define FX_UM_E0_LUMINANCE          0x00002000
#define FX_UM_E0_LUMINANCE_ALPHA    0x00004000
#define FX_UM_E0_INTENSITY          0x00008000
#define FX_UM_E0_RGB                0x00010000
#define FX_UM_E0_RGBA               0x00020000

#define FX_UM_E1_ALPHA              0x00040000
#define FX_UM_E1_LUMINANCE          0x00080000
#define FX_UM_E1_LUMINANCE_ALPHA    0x00100000
#define FX_UM_E1_INTENSITY          0x00200000
#define FX_UM_E1_RGB                0x00400000
#define FX_UM_E1_RGBA               0x00800000

#define FX_UM_E_IFMT                0x00fff000

#define FX_UM_COLOR_ITERATED        0x01000000
#define FX_UM_COLOR_CONSTANT        0x02000000
#define FX_UM_ALPHA_ITERATED        0x04000000
#define FX_UM_ALPHA_CONSTANT        0x08000000


/* for Voodoo3/Banshee's grColorCombine() and grAlphaCombine() */
struct tdfx_combine {
   GrCombineFunction_t Function;	/* Combine function */
   GrCombineFactor_t Factor;		/* Combine scale factor */
   GrCombineLocal_t Local;		/* Local combine source */
   GrCombineOther_t Other;		/* Other combine source */
   FxBool Invert;			/* Combine result inversion flag */
};

/* for Voodoo3's grTexCombine() */
struct tdfx_texcombine {
   GrCombineFunction_t FunctionRGB;
   GrCombineFactor_t FactorRGB;
   GrCombineFunction_t FunctionAlpha;
   GrCombineFactor_t FactorAlpha;
   FxBool InvertRGB;
   FxBool InvertAlpha;
};


/* for Voodoo5's grColorCombineExt() */
struct tdfx_combine_color_ext {
   GrCCUColor_t SourceA;
   GrCombineMode_t ModeA;
   GrCCUColor_t SourceB;
   GrCombineMode_t ModeB;
   GrCCUColor_t SourceC;
   FxBool InvertC;
   GrCCUColor_t SourceD;
   FxBool InvertD;
   FxU32 Shift;
   FxBool Invert;
};

/* for Voodoo5's grAlphaCombineExt() */
struct tdfx_combine_alpha_ext {
   GrACUColor_t SourceA;
   GrCombineMode_t ModeA;
   GrACUColor_t SourceB;
   GrCombineMode_t ModeB;
   GrACUColor_t SourceC;
   FxBool InvertC;
   GrACUColor_t SourceD;
   FxBool InvertD;
   FxU32 Shift;
   FxBool Invert;
};

/* for Voodoo5's grTexColorCombineExt() */
struct tdfx_color_texenv {
   GrTCCUColor_t SourceA;
   GrCombineMode_t ModeA;
   GrTCCUColor_t SourceB;
   GrCombineMode_t ModeB;
   GrTCCUColor_t SourceC;
   FxBool InvertC;
   GrTCCUColor_t SourceD;
   FxBool InvertD;
   FxU32 Shift;
   FxBool Invert;
};

/* for Voodoo5's grTexAlphaCombineExt() */
struct tdfx_alpha_texenv {
   GrTACUColor_t SourceA;
   GrCombineMode_t ModeA;
   GrTACUColor_t SourceB;
   GrCombineMode_t ModeB;
   GrTACUColor_t SourceC;
   FxBool InvertC;
   GrTCCUColor_t SourceD;
   FxBool InvertD;
   FxU32 Shift;
   FxBool Invert;
};

/* Voodoo5's texture combine environment */
struct tdfx_texcombine_ext {
   struct tdfx_alpha_texenv Alpha;
   struct tdfx_color_texenv Color;
   GrColor_t EnvColor;
};


/*
  Memory range from startAddr to endAddr-1
*/
typedef struct MemRange_t
{
   struct MemRange_t *next;
   FxU32 startAddr, endAddr;
}
MemRange;

typedef struct
{
   GLsizei width, height;	/* image size */
   GLint wScale, hScale;	/* image scale factor */
   GrTextureFormat_t glideFormat;	/* Glide image format */
   GLboolean fxstTexels;	/* [retro3dfx 0.1.88] RETROGL_EAGER_TEX only - never
				 * read or written when it is off: the level's storage
				 * holds texels (a glTexImage / glCompressedTexImage
				 * carried data, or a glTexSubImage covered the whole
				 * level), so an eager download would not send garbage
				 * (fxstatetex.h fxst_eager_levels) */
   /* [retro3dfx 0.1.92] RETROGL_TEXCOMPRESS=force only - never written in any
    * other mode (0 from the CALLOC): the level holds a plain RGB/RGBA image
    * force stored as FXT1, and what turning it back needs - the glTexImage2D's
    * internal format and source format/type (fxDDChooseTextureFormat reads
    * all three) and the MesaFormat that choice gave (fxtexcomp.h fxtc_peers) */
   GLboolean fxtcForced;
   GLint fxtcAsked;
   GLenum fxtcSrcFormat, fxtcSrcType;
   GLuint fxtcPlain;
   /* [retro3dfx 0.1.92 review] force only, like the fields above: rgl_swaps at
    * the level's last write - its glTexImage2D / glCopyTexImage2D /
    * glCompressedTexImage2D specification, and in a texture carrying the
    * in-place mark a glTexSubImage2D / glCopyTexSubImage2D into it - which
    * tells an update in place from a reload (fxtexcomp.h FXTC_QUICK_SWAPS).
    * Kept here, not in tfxTexInfo, whose size the 0.1.92 flag left unchanged
    * (it took a padding byte): no function outside force mode changes. */
   unsigned long fxtcWriteSwap;
}
tfxMipMapLevel;

/*
 * TDFX-specific texture object data.  This hangs off of the
 * struct gl_texture_object DriverData pointer.
 */
typedef struct tfxTexInfo_t
{
   struct tfxTexInfo_t *next;
   struct gl_texture_object *tObj;

   GLuint lastTimeUsed;
   FxU32 whichTMU;
   GLboolean isInTM;

   MemRange *tm[FX_NUM_TMU];

   GLint minLevel, maxLevel;
   GLint baseLevelInternalFormat;

   GrTexInfo info;

   GrTextureFilterMode_t minFilt;
   GrTextureFilterMode_t maxFilt;
   FxBool LODblend;

   GrTextureClampMode_t sClamp;
   GrTextureClampMode_t tClamp;

   GrMipMapMode_t mmMode;

   GLfloat sScale, tScale;

   GrTexTable_t paltype;
   GuTexPalette palette;

   GLboolean fixedPalette;
   GLboolean validated;

   GLboolean padded;

   GLboolean fxtcInplace;	/* [retro3dfx 0.1.92] RETROGL_TEXCOMPRESS=force only:
				 * the application updates this texture in place
				 * (fxtexcomp.h) - no level of it is forced while
				 * the writes keep coming; [0.1.92 review] a
				 * specification more than FXTC_QUICK_SWAPS swaps
				 * after its last write clears it (a reload) */
   void *nvrTex;		/* [retro3dfx 0.1.107-nv10] S5, RETROGL_NV10=ratio only:
				 * its facts as a bump map (fxnvratio.h struct
				 * fxnvr_tex, fxnvsetup.h), freed by fxnvdraw.c's
				 * DeleteTexture hook; NULL from the CALLOC in
				 * every other mode. Last, so nothing above moves */
}
tfxTexInfo;

typedef struct
{
   GLuint swapBuffer;
   GLuint reqTexUpload;
   GLuint texUpload;
   GLuint memTexUpload;
}
tfxStats;



typedef struct
{
   /* Alpha test */

   GLboolean alphaTestEnabled;
   GrCmpFnc_t alphaTestFunc;
   GLfloat alphaTestRefValue;

   /* Blend function */

   GLboolean blendEnabled;
   GrAlphaBlendFnc_t blendSrcFuncRGB;
   GrAlphaBlendFnc_t blendDstFuncRGB;
   GrAlphaBlendFnc_t blendSrcFuncAlpha;
   GrAlphaBlendFnc_t blendDstFuncAlpha;
   GrAlphaBlendOp_t blendEqRGB;
   GrAlphaBlendOp_t blendEqAlpha;

   /* Depth test */

   GLboolean depthTestEnabled;
   GLboolean depthMask;
   GrCmpFnc_t depthTestFunc;
   FxI32 depthBias;

   /* Stencil */

   GLboolean stencilEnabled;
   GrCmpFnc_t stencilFunction;		/* Stencil function */
   GrStencil_t stencilRefValue;		/* Stencil reference value */
   GrStencil_t stencilValueMask;	/* Value mask */
   GrStencil_t stencilWriteMask;	/* Write mask */
   GrCmpFnc_t stencilFailFunc;		/* Stencil fail function */
   GrCmpFnc_t stencilZFailFunc;		/* Stencil pass, depth fail function */
   GrCmpFnc_t stencilZPassFunc;		/* Stencil pass, depth pass function */
   GrStencil_t stencilClear;		/* Buffer clear value */
}
tfxUnitsState;




/* Flags for fxMesa->new_state
 */
#define FX_NEW_TEXTURING      0x1
#define FX_NEW_BLEND          0x2
#define FX_NEW_ALPHA          0x4
#define FX_NEW_DEPTH          0x8
#define FX_NEW_FOG            0x10
#define FX_NEW_SCISSOR        0x20
#define FX_NEW_COLOR_MASK     0x40
#define FX_NEW_CULL           0x80
#define FX_NEW_STENCIL        0x100


#define FX_CONTEXT(ctx) ((fxMesaContext)((ctx)->DriverCtx))

#define FX_TEXTURE_DATA(texUnit) fxTMGetTexInfo((texUnit)->_Current)

#define fxTMGetTexInfo(o) ((tfxTexInfo*)((o)->DriverData))

#define FX_MIPMAP_DATA(img)  ((tfxMipMapLevel *) (img)->DriverData)

#define BEGIN_BOARD_LOCK()
#define END_BOARD_LOCK()
#define BEGIN_CLIP_LOOP()
#define END_CLIP_LOOP()




/* Covers the state referenced by IsInHardware:
 */
#define _FX_NEW_IS_IN_HARDWARE (_NEW_TEXTURE|		\
			        _NEW_HINT|		\
			        _NEW_STENCIL|		\
			        _NEW_BUFFERS|		\
			        _NEW_COLOR|		\
			        _NEW_LIGHT|		\
			        _NEW_DEPTH|		\
			        _NEW_POLYGON)	/* [retro3dfx 0.1.93] the two-sided\
				 * stencil split reads depth writes and the\
				 * polygon mode (fx_check_IsInHardware) */

/* Covers the state referenced by fxDDChooseRenderState
 */
#define _FX_NEW_RENDERSTATE (_FX_NEW_IS_IN_HARDWARE |   \
			     _DD_NEW_FLATSHADE |	\
			     _DD_NEW_TRI_LIGHT_TWOSIDE| \
			     _DD_NEW_TRI_OFFSET |	\
			     _DD_NEW_TRI_UNFILLED |	\
			     _DD_NEW_TRI_SMOOTH |	\
			     _DD_NEW_TRI_STIPPLE |	\
			     _DD_NEW_LINE_SMOOTH |	\
			     _DD_NEW_LINE_STIPPLE |	\
			     _DD_NEW_LINE_WIDTH |	\
			     _DD_NEW_POINT_SMOOTH |	\
			     _DD_NEW_POINT_SIZE |	\
			     _NEW_LINE)


/* Covers the state referenced by fxDDChooseSetupFunction.
 */
#define _FX_NEW_SETUP_FUNCTION (_NEW_LIGHT|	\
			        _NEW_FOG|	\
			        _NEW_TEXTURE|	\
			        _NEW_COLOR)	\


/* lookup table for scaling y bit colors up to 8 bits */
extern GLuint FX_rgb_scale_4[16];
extern GLuint FX_rgb_scale_5[32];
extern GLuint FX_rgb_scale_6[64];

typedef void (*fx_tri_func) (fxMesaContext, GrVertex *, GrVertex *, GrVertex *);
typedef void (*fx_line_func) (fxMesaContext, GrVertex *, GrVertex *);
typedef void (*fx_point_func) (fxMesaContext, GrVertex *);

struct fxnvm_ctx;   /* [retro3dfx 0.1.107-nv10 candidate] fxnvmatch.h */
struct fxnvr_ctx;   /* [retro3dfx 0.1.107-nv10] S5: fxnvratio.h */

struct tfxMesaContext
{
   GrTexTable_t glbPalType;
   GuTexPalette glbPalette;

   GLcontext *glCtx;		/* the core Mesa context */
   GLvisual *glVis;		/* describes the color buffer */
   GLframebuffer *glBuffer;	/* the ancillary buffers */

   GLint board;			/* the board used for this context */
   GLint width, height;		/* size of color buffer */

   GrBuffer_t currentFB;

   GLboolean bgrOrder;
   GrColor_t color;
   GrColor_t clearC;
   GrAlpha_t clearA;
   GLuint constColor;
   GrCullMode_t cullMode;

   tfxUnitsState unitsState;
   tfxUnitsState restoreUnitsState;	/* saved during multipass */


   GLuint new_state;
   GLuint new_gl_state;

   /* Texture Memory Manager Data 
    */
   GLuint texBindNumber;
   GLint tmuSrc;
   GLuint lastUnitsMode;
   /* [retro3dfx 0.1.110-c36 candidate] RETROGL_C36 (fxc36.h): c36arm/c36armval -
    * what fxRunPipeline asks the texture setup it is about to run for (the
    * constant, and its colour; 0 at every other setup); c36cur/c36val - the
    * last texture setup put the constant in force, with that colour, on the
    * classic path or (Napalm) on TMU c36tmu; c36use - set only while the
    * Napalm double setup builds the iterated TMU's environment */
   GLuint c36arm, c36armval, c36cur, c36val, c36use, c36prev;
   GLint c36tmu;
   GLuint freeTexMem[FX_NUM_TMU];
   MemRange *tmPool;
   MemRange *tmFree[FX_NUM_TMU];

   GLenum fogTableMode;
   GLfloat fogDensity;
   GLfloat fogStart, fogEnd;
   GrFog_t *fogTable;
   GLint textureAlign;
   GLint textureMaxLod;

   /* Vertex building and storage:
    */
   GLuint tmu_source[FX_NUM_TMU];
   GLuint SetupIndex;
   GLuint stw_hint_state;	/* for grHints */
   GrVertex *verts;
   GLboolean snapVertices;      /* needed for older Voodoo hardware */

   /* Rasterization:
    */
   GLuint render_index;
   GLuint fallback;
   GLenum render_primitive;
   GLenum raster_primitive;

   /* Current rasterization functions 
    */
   fx_point_func draw_point;
   fx_line_func draw_line;
   fx_tri_func draw_tri;


   /* Keep texture scales somewhere handy:
    */
   GLfloat s0scale;
   GLfloat s1scale;
   GLfloat t0scale;
   GLfloat t1scale;

   GLfloat inv_s0scale;
   GLfloat inv_s1scale;
   GLfloat inv_t0scale;
   GLfloat inv_t1scale;

   /* Glide stuff
    */
   tfxStats stats;
   void *state;

   /* Options */

   GLboolean verbose;
   GLboolean haveDefaultGamma;	/* [retro3dfx] we loaded a non-identity gamma ramp -> restore on destroy */
   /* [retro3dfx] windowed-Glide rendering (DDraw cooperative surface + Blt present),
    * for desktop-fullscreen engines (GoldSrc/Half-Life/CS) that own the mode via
    * ChangeDisplaySettings and conflict with grSstWinOpen's exclusive board grab.
    * void* to avoid pulling ddraw.h into this header (see fxwindow.c). */
   GLboolean windowed;
   void *winDDObj;		/* LPDIRECTDRAW */
   void *winFront, *winBack, *winAux, *winClip;
   unsigned long winHwnd;	/* HWND */
   int winW, winH;
   GLboolean haveTwoTMUs;	/* True if we really have 2 tmu's  */
   GLboolean haveHwAlpha;
   GLboolean haveHwStencil;
   GLboolean haveZBuffer;
   GLboolean haveDoubleBuffer;
   GLboolean haveGlobalPaletteTexture;

   /* [retro3dfx 0.1.93] DOOM 3-class emulation (fxdoom3.h). d3state is what
    * fx_check_IsInHardware decided for the current state: FXD3S_NONE, a DOT3
    * draw done with a palette (FXD3S_DOT3), or a draw to drop before T&L
    * (FXD3S_SKIP). d3palInHw: a DOT3 palette replaced the texture table in
    * hardware (the next ordinary paletted setup puts the real one back);
    * d3palKey/d3palSrc: what that palette was built from (cube texel RGB |
    * FXD3_KEY_VALID, and the source table). s2pass: the two-sided stencil
    * walk in progress (0 = none);
    * s2cullOverride: -1, or the Glide cull mode fxSetupCull uses for
    * triangles during that walk. zbiasLevel: the depth bias programmed
    * (RETROGL_ZBIAS), zbiasValid = 0 until the first program. */
   GLuint d3state;
   GLuint d3why;		/* FXD3S_SKIP: 1 RETROGL_DOT3=skip, 2 DOT3 on an
				 * unpaletted texture, 3 another cube/DOT3 use,
				 * [0.1.94] RETROGL_CUBEMAP=face: 4 the cube's
				 * faces are not all stored, 5 software needed
				 * for another reason, 6 a paletted cube with
				 * the shared palette off; 7 a DOT3 state the
				 * emulation does not reproduce (fxdoom3.h
				 * fxd3_state_served) - FXD3_WHY_* below, one
				 * counter each (fxtris.c fxRunPipeline) */
   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face (fxcube.c): cfUnit = the GL unit
    * whose cube an FXD3S_CUBE draw samples; cfRasterOK = fxDDChooseRenderState
    * could route its triangles to the face binner (no flat shading, two-sided
    * lighting, software offset, unfilled or stippled/smooth polygons);
    * cfFaceSetup = a face's texture setup is running (fxSetupTextureFace) */
   GLint cfUnit;
   GLboolean cfRasterOK;
   GLboolean cfFaceSetup;
   /* [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT: fxDDChooseRenderState found a
    * vertex-mode DOT3 state the fast path draws (index 0), so the render
    * start (fxvb.c fxCheckTexSizes) asks fxlsplit.c whether this draw is cut;
    * only a draw that is gets the light split's tables (FX_LSPLIT_BIT) */
   GLboolean lsCandidate;
   GLboolean d3palInHw;
   GLuint d3palKey;
   const void *d3palSrc;
   /* [retro3dfx 0.1.94] fxd3pal.h: the source palette generation (fxd3p_gen)
    * the table's DOT3 palette was built at - compared in every RETROGL_DOT3PAL
    * mode, so a source table changed in place or freed since is not taken for
    * it (0.1.93's serial count of global palette changes was never read:
    * gone) - and, fast/nodl, the entries last SENT (the table at 6666
    * precision; valid while d3palInHw) - a palette equal to them is not sent
    * again */
   unsigned long d3palGen;
   GLuint d3palHw[256];
   GLint s2pass;
   GLint s2cullOverride;
   GLboolean s2split;
   FxI32 zbiasLevel;
   GLboolean zbiasValid;
   /* [retro3dfx 0.1.94] zbiasOn/zbiasWant: the level the render state wants
    * (fxtris.c fxDDChooseRenderState); fxSetupZBias gives it to triangles
    * only. zbiasExact: Glide's bias is one depth step of this context's Z
    * (fxdoom3.h fxzb_exact, decided after the board open) */
   GLboolean zbiasOn;
   FxI32 zbiasWant;
   GLboolean zbiasExact;

   GLint swapInterval;
   GLint maxPendingSwapBuffers;

   GrContext_t glideContext;

   int screen_width;
   int screen_height;
   int clipMinX;
   int clipMaxX;
   int clipMinY;
   int clipMaxY;

   int colDepth;
   GLboolean fsaa;
   /* [retro3dfx 0.1.106 I4] lodBiasSet[u]: the application has set a
    * GL_TEXTURE_LOD_BIAS_EXT on texture unit u in this context (fxDDTexEnv);
    * from then on that unit's own bias is the one its TMU gets (fxlodbias.h) */
   GLboolean lodBiasSet[2];
   /* lodBiasWritten: fxSetupLodBias has sent a grTexLodBiasValue in this
    * context. Until it has, a shadow reset leaves the board's open-time bias
    * in every TMU (fxlodbias.h fxlb_changed), so nothing is written.
    * [0.1.106] Both sit in the three bytes of padding after fsaa, so no
    * field of 0.1.105's context moves. 0.1.106-quality declared them after
    * haveGlobalPaletteTexture, where two bytes of padding could not hold
    * three, and every later field moved 4 bytes (40 fields, five of them
    * onto the next 64-byte line; perf_1223/icd0106 checks/ctxlayout.py). */
   GLboolean lodBiasWritten;

   /* Glide (per card) capabilities. These get mirrored
    * from `glbHWConfig' when creating a new context...
    */
   GrSstType type;
   FxBool HavePalExt;	/* PALETTE6666 */
   FxBool HavePixExt;	/* PIXEXT */
   FxBool HaveTexFmt;	/* TEXFMT */
   FxBool HaveCmbExt;	/* COMBINE */
   FxBool HaveMirExt;	/* TEXMIRROR */
   FxBool HaveTexUma;	/* TEXUMA */
   FxBool HaveTexus2;	/* Texus 2 - FXT1 */
   struct tdfx_glide Glide;
   char rendererString[96];
   /* [retro3dfx 0.1.107-nv10 candidate] GL_NV_register_combiners, S2: the
    * matcher's cache and the current draw's decision (fxnvmatch.h), made by
    * fxnvdraw.c fxnvInstall only where RETROGL_NV10 names a mode, freed by
    * fxnvDestroy; NULL (the context's calloc) everywhere else. Last, so
    * nothing above moves */
   struct fxnvm_ctx *nvm;
   /* [0.1.107-nv10] S3, the palette owner (fxnvhw.h): the last DOT3 key the
    * record held when an NV table replaced it, A's light (fxnvh_lq, valid
    * while d3palKey is FXNVH_PAL_AMB), and the combiner serial the texture
    * setup last saw (fxnvdraw.c fxnvHwState: a changed constant or variant
    * sets the texture state up again). Zero from the context's calloc */
   GLuint d3palDot3Key;
   int d3palNvLq[3];
   GLuint nvSerial;
   /* [0.1.107-nv10] S4, P4: the lobe tables made so far (fxnvsetup.h
    * fxnv_lobe; fxnvspec.h's lobes 0-3, the flat mode reads 0), freed by
    * fxnvSpecFree. NULL from the context's calloc */
   struct gl_texture_object *nvLobe[4];
   /* [0.1.107-nv10] S4 review: P4's coordinates (VB->Size entries) and the
    * zero corner's one entry, this context's own (fxnvsetup.h
    * fxnvSpecRenderStart; freed by fxnvSpecFree), and TMU0's scale as it was
    * before a P4 draw set it to the lobe's (s0scale, t0scale, inv_s0scale,
    * inv_t0scale; nvP4Put while it is held), put back by fxnvdraw.c
    * fxnv_run once the draw is done. Zero from the context's calloc */
   GLvector4f nvP4Vec, nvP4Zero;
   GLuint nvP4Cap;
   GLfloat nvP4Zc[4];
   GLfloat nvP4Scale[4];
   GLboolean nvP4Put;
   /* [0.1.107-nv10] S5: P4 in the ratio mode (fxnvratio.h; fxnvdraw.c
    * fxnvInstall makes it where RETROGL_NV10=ratio, fxnvsetup.h
    * fxnvRatioFree frees it); NULL from the context's calloc in every other
    * mode. Last, so nothing above moves */
   struct fxnvr_ctx *nvr;
};


extern void fxSetupFXUnits(GLcontext *);
extern void fxSetupShadowReset(void); /* [retro3dfx] drop Glide state shadow */
/* [retro3dfx 0.1.106] fxDDTexEnv: the application set a LOD bias - every
 * TMU's next setup runs the bias rule (fxsetup.c fxSetupLodBias) */
extern void fxSetupLodBiasChanged(void);

/* [retro3dfx 0.1.88] RETROGL_EXT_SHADOW / RETROGL_EAGER_TEX (fxstatetex.h;
 * defined in fxsetup.c, read once at the first board open: -1 = not read yet,
 * 0 = off, 1 = on - every user tests `> 0`). 0.1.89: RETROGL_EXT_SHADOW is
 * on unless set to "0" / "off" / "false" / "no"; fxst_known = 0 when the
 * value was none of its words (named in the log). */
#include "fxstatetex.h"
extern fxst_shadow fxst;
extern int fxst_on;
extern int fxst_known;
extern int fxst_eager;
extern unsigned long fxst_eager_reason[FXST_EAGER_NREASON];
extern unsigned long fxst_eager_bytes;
extern fxst_pending fxst_pend;
/* specification hook / bind-or-swap / lazy-download-or-delete (fxsetup.c) */
extern void fxTMEagerNote(GLcontext *ctx, struct gl_texture_object *tObj);
extern void fxTMEagerFlush(GLcontext *ctx, struct gl_texture_object *keep);
extern void fxTMEagerForget(struct gl_texture_object *tObj);

/* [retro3dfx 0.1.89] RETROGL_TEXCOMPRESS (fxtexcomp.h; defined in fxsetup.c,
 * read once with the switches above). fxtc_mode_cur: -1 = not read yet,
 * FXTC_OFF, FXTC_GAME, FXTC_FORCE (0.1.92); fxtc_known = 0 when the value was
 * none of the words;
 * fxtc_stored / fxtc_kept / fxtc_nofxt1 count the compressed requests
 * glTexImage stored as FXT1 / kept uncompressed by "off" / stored
 * uncompressed in either mode because FXT1 has no form for them
 * (fxDDTexImage2D, for the log) */
#include "fxtexcomp.h"
extern int fxtc_mode_cur;
extern unsigned long fxtc_nofxt1;
extern int fxtc_known;
extern unsigned long fxtc_stored, fxtc_kept;
/* [retro3dfx 0.1.92] RETROGL_TEXCOMPRESS=force (FXTC_FORCE): fxtc_forced counts
 * the plain RGB/RGBA glTexImage levels stored as FXT1, fxtc_fkept[why] the ones
 * left uncompressed by reason (fxtexcomp.h FXTC_WHY_*; [0] unused),
 * fxtc_unforced the forced levels that went back to uncompressed when their
 * texture was updated in place or mixed (decoded, or - [0.1.92 review] - the
 * forced level itself re-specified uncompressed as an update in place),
 * fxtc_unforced_tex those turn-backs (one per texture each time),
 * fxtc_unforce_fail the levels that could not get the memory to go back (left
 * FXT1), and [0.1.92 review] fxtc_reforced the forced levels that the first
 * 0.1.92 build would have kept (a reload after FXTC_QUICK_SWAPS).
 * fxtcForceInstall (fxddtex.c) puts the in-place wrappers in the context's
 * dispatch - called only in force mode, on a Voodoo4/5. */
extern unsigned long fxtc_forced, fxtc_fkept[FXTC_WHY_N];
extern unsigned long fxtc_unforced, fxtc_unforced_tex, fxtc_unforce_fail;
extern unsigned long fxtc_reforced;
extern void fxtcForceInstall(GLcontext *ctx);

/* [retro3dfx 0.1.90] RETROGL_COLOR16 (fxcolor16.h; defined in fxsetup.c).
 * fxColor16Switch() reads it ONCE, at its first use - the first 24/32-bit
 * request in wglChoosePixelFormat, else the first board open's log line:
 * fxc16_on_cur -1 = not read yet, FXC16_OFF, FXC16_ON; fxc16_known = 0 when
 * the value was not understood (off applies). fxc16_asked / fxc16_to16 count
 * the 24/32-bit requests the switch judged and the ones it matched 16-bit,
 * fxc16_last_bpp is the display depth it read last (for the log) */
#include "fxcolor16.h"
extern int fxc16_on_cur;
extern int fxc16_known;
extern unsigned long fxc16_asked, fxc16_to16;
extern int fxc16_last_bpp;
extern int fxColor16Switch(void);

/* [retro3dfx] windowed-Glide rendering (fxwindow.c) */
#if defined(__WIN32__)
extern GrContext_t fxWinOpen(fxMesaContext fxMesa, FxU32 hWnd, int w, int h, int wantAux);
extern void fxWinSwap(fxMesaContext fxMesa);
extern void fxWinClose(fxMesaContext fxMesa);
extern void fxMesaRequestWindowed(int w, int h);  /* fxapi.c; set before create */
/* [retro3dfx] 0.1.77: tell WGL_3DFX_gamma_control which ramp the ICD itself
 * just loaded, so wglGetDeviceGammaRamp3DFX reports the DAC, not zeros */
extern void fxWglNoteGamma(int n, const FxU32 *r, const FxU32 *g, const FxU32 *b);
#endif
extern void fxSetupDDPointers(GLcontext *);

/* fxvb.c:
 */
extern void fxAllocVB(GLcontext * ctx);
extern void fxFreeVB(GLcontext * ctx);
#if 0
extern void fxPrintSetupFlags(char *msg, GLuint flags );
#endif
extern void fxCheckTexSizes( GLcontext *ctx );
extern void fxBuildVertices( GLcontext *ctx, GLuint start, GLuint count,
			     GLuint newinputs );
extern void fxChooseVertexState( GLcontext *ctx );






/* fxtrifuncs:
 */
extern void fxDDInitTriFuncs(GLcontext *);
extern void fxDDChooseRenderState(GLcontext * ctx);


extern void fxUpdateDDSpanPointers(GLcontext *);
extern void fxSetupDDSpanPointers(GLcontext *);

extern void fxPrintTextureData(tfxTexInfo * ti);

extern const struct gl_texture_format *
fxDDChooseTextureFormat( GLcontext *ctx, GLint internalFormat,
                         GLenum srcFormat, GLenum srcType );
extern void fxDDTexImage2D(GLcontext * ctx, GLenum target, GLint level,
			   GLint internalFormat, GLint width, GLint height,
			   GLint border, GLenum format, GLenum type,
			   const GLvoid * pixels,
			   const struct gl_pixelstore_attrib *packing,
			   struct gl_texture_object *texObj,
			   struct gl_texture_image *texImage);
extern void fxDDTexSubImage2D(GLcontext * ctx, GLenum target, GLint level,
			      GLint xoffset, GLint yoffset,
			      GLsizei width, GLsizei height,
			      GLenum format, GLenum type,
			      const GLvoid * pixels,
			      const struct gl_pixelstore_attrib *packing,
			      struct gl_texture_object *texObj,
			      struct gl_texture_image *texImage);
extern void fxDDCompressedTexImage2D(GLcontext *ctx, GLenum target,
                                     GLint level, GLint internalFormat,
                                     GLsizei width, GLsizei height, GLint border,
                                     GLsizei imageSize, const GLvoid *data,
                                     struct gl_texture_object *texObj,
                                     struct gl_texture_image *texImage);
extern void fxDDCompressedTexSubImage2D(GLcontext *ctx, GLenum target,
                                        GLint level, GLint xoffset,
                                        GLint yoffset, GLsizei width,
                                        GLint height, GLenum format,
                                        GLsizei imageSize, const GLvoid *data,
                                        struct gl_texture_object *texObj,
                                        struct gl_texture_image *texImage);
extern void fxDDTexImage1D(GLcontext * ctx, GLenum target, GLint level,
			   GLint internalFormat, GLint width,
			   GLint border, GLenum format, GLenum type,
			   const GLvoid * pixels,
			   const struct gl_pixelstore_attrib *packing,
			   struct gl_texture_object *texObj,
			   struct gl_texture_image *texImage);
extern void fxDDTexSubImage1D(GLcontext * ctx, GLenum target, GLint level,
			      GLint xoffset, GLint width,
			      GLenum format, GLenum type,
			      const GLvoid * pixels,
			      const struct gl_pixelstore_attrib *packing,
			      struct gl_texture_object *texObj,
			      struct gl_texture_image *texImage);
extern GLboolean fxDDTestProxyTexImage (GLcontext *ctx, GLenum target,
                                        GLint level, GLint internalFormat,
                                        GLenum format, GLenum type,
                                        GLint width, GLint height,
                                        GLint depth, GLint border);
extern void fxDDTexEnv(GLcontext *, GLenum, GLenum, const GLfloat *);
extern void fxDDTexParam(GLcontext *, GLenum, struct gl_texture_object *,
			 GLenum, const GLfloat *);
extern void fxDDTexBind(GLcontext *, GLenum, struct gl_texture_object *);
extern struct gl_texture_object *fxDDNewTextureObject( GLcontext *ctx, GLuint name, GLenum target );
extern void fxDDTexDel(GLcontext *, struct gl_texture_object *);
extern GLboolean fxDDIsTextureResident(GLcontext *, struct gl_texture_object *);
extern void fxDDTexPalette(GLcontext *, struct gl_texture_object *);
extern void fxDDTexUseGlbPalette(GLcontext *, GLboolean);

extern void fxDDEnable(GLcontext *, GLenum, GLboolean);
extern void fxDDAlphaFunc(GLcontext *, GLenum, GLfloat);
extern void fxDDBlendFuncSeparate(GLcontext *, GLenum, GLenum, GLenum, GLenum);
extern void fxDDBlendEquationSeparate(GLcontext *, GLenum, GLenum);
extern void fxDDDepthMask(GLcontext *, GLboolean);
extern void fxDDDepthFunc(GLcontext *, GLenum);
extern void fxDDStencilFunc (GLcontext *ctx, GLenum func, GLint ref, GLuint mask);
extern void fxDDStencilMask (GLcontext *ctx, GLuint mask);
extern void fxDDStencilOp (GLcontext *ctx, GLenum sfail, GLenum zfail, GLenum zpass);

extern void fxDDInitExtensions(GLcontext * ctx);

extern void fxTMInit(fxMesaContext ctx);
extern void fxTMClose(fxMesaContext ctx);
extern void fxTMRestoreTextures_NoLock(fxMesaContext ctx);
extern void fxTMMoveInTM(fxMesaContext, struct gl_texture_object *, GLint);
extern void fxTMMoveOutTM(fxMesaContext, struct gl_texture_object *);
#define fxTMMoveOutTM_NoLock fxTMMoveOutTM
extern void fxTMFreeTexture(fxMesaContext, struct gl_texture_object *);
extern void fxTMReloadMipMapLevel(fxMesaContext, struct gl_texture_object *,
				  GLint);
extern GLboolean fxTMReloadSubRect(fxMesaContext, struct gl_texture_object *,
                                   GLint, GLint, GLint, GLint, GLint);
extern void fxTMReloadSubMipMapLevel(fxMesaContext,
				     struct gl_texture_object *, GLint, GLint,
				     GLint);
extern int fxTMCheckStartAddr (fxMesaContext fxMesa, GLint tmu, tfxTexInfo *ti);

extern void fxTexGetFormat(GLcontext *, GLenum, GrTextureFormat_t *, GLint *); /* [koolsmoky] */

extern int fxTexGetInfo(int, int, GrLOD_t *, GrAspectRatio_t *,
			float *, float *, int *, int *);

extern void fxDDScissor(GLcontext * ctx,
			GLint x, GLint y, GLsizei w, GLsizei h);
extern void fxDDFogfv(GLcontext * ctx, GLenum pname, const GLfloat * params);
extern void fxDDColorMask(GLcontext * ctx,
			  GLboolean r, GLboolean g, GLboolean b, GLboolean a);

extern void fxDDWriteDepthSpan(GLcontext * ctx, GLuint n, GLint x, GLint y,
			       const GLdepth depth[], const GLubyte mask[]);

extern void fxDDReadDepthSpan(GLcontext * ctx, GLuint n, GLint x, GLint y,
			      GLdepth depth[]);

extern void fxDDWriteDepthPixels(GLcontext * ctx, GLuint n,
				 const GLint x[], const GLint y[],
				 const GLdepth depth[], const GLubyte mask[]);

extern void fxDDReadDepthPixels(GLcontext * ctx, GLuint n,
				const GLint x[], const GLint y[],
				GLdepth depth[]);

extern void fxDDShadeModel(GLcontext * ctx, GLenum mode);

extern void fxDDCullFace(GLcontext * ctx, GLenum mode);
extern void fxDDFrontFace(GLcontext * ctx, GLenum mode);

extern void fxPrintRenderState(const char *msg, GLuint state);
extern void fxPrintHintState(const char *msg, GLuint state);

extern int fxDDInitFxMesaContext(fxMesaContext fxMesa);
extern void fxDDDestroyFxMesaContext(fxMesaContext fxMesa);


extern void fxSetScissorValues(GLcontext * ctx);
extern void fxTMMoveInTM_NoLock(fxMesaContext fxMesa,
				struct gl_texture_object *tObj, GLint where);

extern void fxCheckIsInHardware(GLcontext *ctx);

/* fxsetup:
 * semi-private functions
 */
void fxSetupCull (GLcontext * ctx);
void fxSetupScissor (GLcontext * ctx);
void fxSetupColorMask (GLcontext * ctx);
void fxSetupBlend (GLcontext *ctx);
void fxSetupDepthTest (GLcontext *ctx);
void fxSetupTexture (GLcontext *ctx);
void fxSetupStencil (GLcontext *ctx);

/* Flags for software fallback cases */
#define FX_FALLBACK_TEXTURE_MAP		0x0001
#define FX_FALLBACK_DRAW_BUFFER		0x0002
#define FX_FALLBACK_SPECULAR		0x0004
#define FX_FALLBACK_STENCIL		0x0008
#define FX_FALLBACK_RENDER_MODE		0x0010
#define FX_FALLBACK_LOGICOP		0x0020
#define FX_FALLBACK_TEXTURE_ENV		0x0040
#define FX_FALLBACK_TEXTURE_BORDER	0x0080
#define FX_FALLBACK_COLORMASK		0x0100
#define FX_FALLBACK_BLEND		0x0200
#define FX_FALLBACK_TEXTURE_MULTI	0x0400

extern GLuint fx_check_IsInHardware(GLcontext *ctx);

/***
 *** CNORM: clamp float to [0,1] and map to float in [0,255]
 ***/
#if defined(USE_IEEE) && !defined(DEBUG)
#define IEEE_0996 0x3f7f0000	/* 0.996 or so */
#define CNORM(N, F)				\
        do {					\
           fi_type __tmp;			\
           __tmp.f = (F);			\
           if (__tmp.i < 0)			\
              N = 0;				\
           else if (__tmp.i >= IEEE_0996)	\
              N = 255.0f;			\
           else {				\
              N = (F) * 255.0f;			\
           }					\
        } while (0)
#else
#define CNORM(n, f) \
	n = (CLAMP((f), 0.0F, 1.0F) * 255.0F)
#endif

/* run-time debugging */
#ifndef FX_DEBUG
#define FX_DEBUG 0
#endif
#if FX_DEBUG
extern int TDFX_DEBUG;
#else
#define TDFX_DEBUG		0
#endif

/* dirty hacks */
#define FX_RESCALE_BIG_TEXURES_HACK   1
#define FX_COMPRESS_S3TC_AS_FXT1_HACK 1

/* [retro3dfx 0.1.93] DOOM 3-class emulation (fxdoom3.h; switches read once in
 * fxsetup.c fxSetupShadowReset with the others, -1 = not read yet).
 * fxem_scope: this process gets the emulated extensions (RETROGL_EMULATE and
 * the image name); fxd3_mode_cur / fxcm_mode_cur / fxs2_mode_cur /
 * fxzb_mode_cur: RETROGL_DOT3 / _CUBEMAP / _STENCIL2S / _ZBIAS; *_known = 0
 * for a value that is none of the words. The counters are for the totals line
 * at context destruction (fxapi.c). */
#include "fxdoom3.h"
#include "fxubcol.h"    /* [retro3dfx 0.1.103 candidate] RETROGL_UBCOLOR: colour bytes into the vertex */
#include "tnl/t_vboguard.h"   /* [retro3dfx 0.1.95] RETROGL_VBO and the vertex-buffer guard */
#include "fxd3pal.h"    /* [retro3dfx 0.1.94] RETROGL_DOT3PAL: the DOT3 palette made cheap */
#define FXD3S_NONE 0
#define FXD3S_DOT3 1
#define FXD3S_SKIP 2
#define FXD3S_DOT3V 3   /* RETROGL_DOT3=vertex on an UNPALETTED normal map: the
                         * per-vertex term alone, drawn untextured */
#define FXD3S_CUBE 4    /* [0.1.94] RETROGL_CUBEMAP=face: a cube sampled any other
                         * way, drawn face by face (fxcube.c) */
#define FXD3_WHY_CF_NOTREADY 4
#define FXD3_WHY_CF_SOFT     5
#define FXD3_WHY_CF_PALETTE  6   /* a paletted cube, shared palette off (fxcf_palette_ok) */
/* [0.1.94] a DOT3 state the emulation does not reproduce (fxdoom3.h
 * fxd3_state_served, the auditfix group). Its own code: the auditfix and
 * cube tracks both took 4, and a shared code counted one reason as the other */
#define FXD3_WHY_D3_UNSERVED 7
/* [retro3dfx 0.1.107-nv10 candidate] GL_NV_register_combiners, S1 (fxnv10.h
 * fxnv_s1_fallback; no classifier yet): a draw under combiners that writes no
 * R, G or B is drawn untextured with source alpha 0 (FXD3S_NV_ZERO); one that
 * writes them is dropped - FXD3_WHY_NV_UNKNOWN when the combiner block of
 * fx_check_IsInHardware decided it, FXD3_WHY_NV_SOFT when it would otherwise
 * have gone to software (fxCheckIsInHardware: swrast has no combiners).
 * [S2] The name is S1's: S2 classifies first, yet still drops by S1's rule
 * alone, so FXD3_WHY_NV_UNKNOWN marks every draw under combiners that writes
 * R, G or B - a COLOR one too - and means "dropped by S1's colour-mask rule",
 * not "an unknown program". fxtris.c counts it in fxnv_unknown, which
 * fxnvdraw.c's totals line prints as that (with fxnv_zero and fxnv_softdrop,
 * S1's other counters). [S3] A P3/P5 draw with a program (FXD3S_NV_COLOR) no
 * longer reaches it: it marks a draw that writes R, G or B and has no program
 * - an unknown one, or a P3/P5 whose textures do not fit (fxnvhw.h) */
#define FXD3S_NV_ZERO 5
/* [0.1.107-nv10] S3: the kinds drawn with a program of their own (fxnvhw.h,
 * fxnvsetup.h): P1, A with a paletted bump map, A with an unpaletted one, and
 * P3/P5. P2 is FXD3S_DOT3 / FXD3S_DOT3V (0.1.105's DOT3 pass) */
#define FXD3S_NV_FALLOFF 6
#define FXD3S_NV_AMB     7
#define FXD3S_NV_AMBV    8
#define FXD3S_NV_COLOR   9
/* [0.1.107-nv10] S4: P4 in the flat mode, the true lobe (fxnvspec.h) */
#define FXD3S_NV_SPEC   10
/* every NV state (S2: FXD3S_NV_ZERO only; S3: and the four above):
 * fx_check_IsInHardware's texture rules exempt them all (design 5.4) */
#define FXD3S_IS_NV(st) ((st) >= FXD3S_NV_ZERO)
#define FXD3_WHY_NV_UNKNOWN 8
#define FXD3_WHY_NV_SOFT    9
#define FXD3_WHY_NV_CULL   10   /* [S5] RETROGL_NV10=ratio: a P4 whose F is 0 on every
                                 * pixel, or a P5 after it (fxnvratio.h) - not drawn */
/* fxtris.c render_index bit of a face draw (beside FX_FALLBACK_BIT & co) */
#define FX_CUBE_BIT 0x20
/* [retro3dfx 0.1.100] render_index bit of a vertex-mode DOT3 draw whose
 * triangles go to fxlsplit.c (RETROGL_LIGHTSPLIT) */
#define FX_LSPLIT_BIT 0x40
#define FXD3_KEY_VALID 0x1000000u
extern int fxem_mode_cur, fxem_known, fxem_exe_d3, fxem_scope;
extern int fxd3_mode_cur, fxd3_known, fxcm_mode_cur, fxcm_known;
extern int fxcm_cfg;         /* [0.1.99] RETROGL_CUBEMAP as written; fxcm_mode_cur is the mode it runs in */
extern int fxs2_mode_cur, fxs2_known, fxzb_mode_cur, fxzb_known;
extern float fxaalb_cur;     /* RETROGL_AA_LOD_BIAS: the bias forced under AA (0 = none) */
extern int fxaalb_known;
extern float fxForcedLodBias(fxMesaContext fxMesa);
extern int fxtnlc_known;     /* RETROGL_TNL_COMPACT held a known word (tnl_compact_mode) */
extern int fxtnlc2_known;    /* [0.1.105 candidate] RETROGL_COMPACT2 held a known word (tnl_compact2_mode) */
extern int fxtnlr_known;     /* [0.1.94] RETROGL_TNL_REUSE held a known word (tnl_reuse_mode) */
extern int fxtnlr_cfg;       /* [0.1.94] RETROGL_TNL_REUSE's value (t_reuse.h TNLR_*) before the scope */
extern int fxvbo_known;      /* [0.1.95] RETROGL_VBO held a known word */
extern int fxvbo_cfg;        /* [0.1.95] its value (tnl/t_vboguard.h TNLV_VBO_*) */
extern int fxvbo_offered;    /* [0.1.95] GL_ARB_vertex_buffer_object is offered to this process */
extern unsigned long fxd3_draws, fxd3_pals, fxd3_nopal, fxd3_skipped, fxd3_noL, fxd3_vonly;
extern unsigned long fxcm_skipped, fxcm_faces, fxcm_big;
/* [0.1.94] cube faces given storage without texels (zeroed, for their sub-images),
 * cube texture objects freed (0.1.93 leaked every one), d3state changes that
 * raised the texture setup themselves (fxCheckIsInHardware) */
extern unsigned long fxcm_nulls, fxcm_freed, fxd3_resetups;
extern unsigned long fxcm_kinds[3];   /* cube objects classified: per-vertex, normalisation, one colour */
extern void fxcmForget(const struct gl_texture_object *cube);
extern unsigned long fxs2_draws, fxs2_soft, fxzb_states;
/* [retro3dfx 0.1.94] the 0.1.93 audit's fixes (fxsetup.c) */
extern unsigned long fxs2_prims, fxzb_inexact, fxd3_unserved, fxd3_tinted, fxcb_soft;
/* [retro3dfx 0.1.94] RETROGL_DOT3PAL (fxd3pal.h; read with the others) and the
 * source-palette generation every palette change bumps (fxddtex.c, fxapi.c) */
extern int fxd3p_mode_cur, fxd3p_known;
extern unsigned long fxd3p_gen;
extern unsigned long fxd3p_kept, fxd3p_built, fxd3p_same, fxd3p_decodes, fxd3p_flats;
extern unsigned long fxd3p_flatkept, fxd3p_constL;
/* [retro3dfx 0.1.105 candidate] RETROGL_D3PALSSE (fxd3psse.h, read with the
 * others): the switch as written (FXDM_*), CPUID's SSE + MMX, and both = the
 * palettes are built by fxd3psse.h; fxd3s_built counts those palettes */
extern int fxd3s_on, fxd3s_known, fxd3s_cfg, fxd3s_cpu;
extern unsigned long fxd3s_built;
extern void fxDoom3ReadSwitches(void);
extern const char *fxwgl_exe_path(void);
/* [retro3dfx 0.1.107-nv10 candidate] RETROGL_NV10 (fxnv10.h, read with the
 * others): the mode (FXNV_*), whether the variable held a known word, and
 * whether GL_NV_register_combiners was advertised in a context of this
 * process (fxdd.c fxDDInitExtensions); the S1 counters for the totals line:
 * states drawn with source alpha 0, draws dropped (they write R, G or B), and
 * software-fallback bits converted (and of those, the draws dropped) */
#include "fxnv10.h"
#include "fxnvhw.h"     /* [S3] the states' programs and the palette owner's keys (pure C) */
extern int fxnv10_mode_cur, fxnv10_known, fxnv10_adv;
extern unsigned long fxnv_zero, fxnv_unknown, fxnv_soft, fxnv_softdrop;
/* [S5] RETROGL_NV10=ratio (fxnvratio.h): the runs not drawn (fxsetup.c, counted
 * by fxtris.c), the "nv10 ratio" counters (FXNVR_NC of them, fxnvsetup.h), and
 * what fxnvdraw.c calls in fxnvsetup.h - a P4 run's decision and the partner
 * skip, the end of a run, the context's teardown */
extern unsigned long fxnv_culled;
extern unsigned long fxnvr_n[];
extern int fxnvRatioRun(GLcontext *ctx, GLuint st);
extern void fxnvRatioDrawn(GLcontext *ctx);
extern void fxnvRatioFree(GLcontext *ctx);
extern void fxnvRatioHooks(GLcontext *ctx);   /* from fxdd.c fxSetupDDPointers */
/* [retro3dfx 0.1.107-nv10 candidate] S2 (fxnvdraw.c, fxnvmatch.h): the
 * matcher in the place of fxd3_classify under combiners (fxnvClassify, from
 * fx_check_IsInHardware), the fallback bits it saw (fxnvNoteFallback, from
 * fxCheckIsInHardware), the per-draw counts, RETROGL_NV10_TRACE and the
 * "nv10 totals" line (fxnvDestroy). None of them runs unless RETROGL_NV10
 * names a mode: fxnvInstall is called from fxdd.c fxDDInitExtensions only
 * then, and the other three only under combiners or where it ran */
extern void fxnvInstall(GLcontext *ctx, int advertised);
extern void fxnvClassify(GLcontext *ctx);
extern void fxnvNoteFallback(GLcontext *ctx, GLuint raw, int act);
extern void fxnvDestroy(fxMesaContext fxMesa);
/* [retro3dfx 0.1.107-nv10 candidate] S3: the state each draw under combiners
 * takes (fxnvdraw.c fxnvHwState, from fx_check_IsInHardware after
 * fxnvClassify: fxnvhw.h fxnvh_state), the vertex units re-chosen when a state
 * change raised no vertex-setup bit (fxvb.c, from fxtris.c), and the S3
 * counters (fxsetup.c / fxnvsetup.h): A's tables sent and kept, DOT3 setups
 * (P2 or ARB) that found an NV table, DOT3 render starts with no light that
 * sent the saved key, P2 draws whose primary colour was not white (fxd3_tinted
 * counts ARB's), P2 render starts with no light in the vertex mode, drawn
 * white (fxsetup.c) */
extern GLuint fxnvHwState(GLcontext *ctx, GLuint *why);
extern GLuint fxnvEmitUnits(GLcontext *ctx, GLuint st, GLuint enabled);   /* [S5] ctx */
extern GLboolean fxnvVertexUnits(GLcontext *ctx);
extern unsigned long fxnv_amb_sent, fxnv_amb_kept, fxnv_p2_defer, fxnv_p2_nolight,
                     fxnv_p2tint, fxnv_p2_white_n,
                     fxnv_setups[5];   /* [0..3] P1, A, A unpaletted, P3/P5; [4] P2 */
/* [retro3dfx 0.1.107-nv10 candidate] S4 (fxnvsetup.h, fxnvspec.h): P4 in the
 * flat mode - TMU0's scale put back once a P4 draw is done (fxnvdraw.c
 * fxnv_run; the draw's render start set it to the lobe's), the lobes freed
 * (fxnvdraw.c fxnvDestroy), and its counters for the "nv10 p4" line */
extern void fxnvSpecDrawn(GLcontext *ctx);
extern void fxnvSpecFree(GLcontext *ctx);
extern unsigned long fxnv_p4_setups, fxnv_p4_built, fxnv_p4_loads, fxnv_p4_tmu1,
                     fxnv_p4_starts, fxnv_p4_fb[3], fxnv_p4_noscale;
extern void fxd3PaletteForDraw(GLcontext *ctx);
extern GLboolean fxMultipass_TwoSide(GLcontext *ctx, GLuint pass);
extern void fxs2Begin(GLcontext *ctx);
extern void fxs2ProgramForPrim(GLcontext *ctx);
extern void fxSetupZBias(GLcontext *ctx);
extern void fxs2ProgramFace(GLcontext *ctx, GLint f);
extern void fxShadowInvalidateTexSource(void);

/* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face (fxcube.h decisions, fxcube.c
 * driver; the counters for the totals line, fxapi.c) */
extern unsigned long fxcf_draws, fxcf_ordered, fxcf_tris, fxcf_split, fxcf_pieces;
extern unsigned long fxcf_switches, fxcf_relaxed, fxcf_primed, fxcf_levels, fxcf_stale;
extern unsigned long fxcf_notready, fxcf_noraster, fxcf_soft, fxcf_prims, fxcf_lost;
extern unsigned long fxcf_layout, fxcf_paletted, fxcf_early;
extern GLboolean fxcfReady(GLcontext *ctx, GLuint unit);
extern void fxcfInstallRender(GLcontext *ctx);
extern void fxcfRenderStart(GLcontext *ctx);
extern void fxcfLeaveTriangles(GLcontext *ctx);   /* [0.1.94 review] fxtris.c fxRasterPrimitive */
extern void fxcfRenderFinish(GLcontext *ctx);
/* [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT (fxlsplit.h decisions, fxlsplit.c
 * driver and its counters). fxd3_vterms_norm:
 * fxsetup.c fxd3PaletteForDraw put a normalisation-cube term per vertex in
 * this draw's colour array. */
extern int fxls_mode_cur, fxls_known, fxd3_vterms_norm;
/* [retro3dfx 0.1.101 candidate] RETROGL_CULL (fxcull.h, fxtris.c) */
extern int fxcull_on, fxcull_known;
extern int fxtexrnd_known;   /* [retro3dfx 0.1.105 candidate] main/texround16.h */
extern GLboolean _mesa_texstore_round16;   /* main/texstore.c; also in texstore.h */
extern int fxubcol_on, fxubcol_known;   /* [retro3dfx 0.1.103 candidate] fxubcol.h */
/* [retro3dfx 0.1.110-c36 candidate] RETROGL_C36 (fxc36.h; fxsetup.c, fxtris.c) */
extern int fxc36_on, fxc36_known;
extern unsigned long fxc36_draws, fxc36_eligible_n, fxc36_const_n, fxc36_armed, fxc36_chosen;
extern unsigned long fxc36_forced, fxc36_revalued, fxc36_cdraws;
void fxc36Revalue(fxMesaContext fxMesa, GLuint abgr);
extern unsigned long fxcull_tris, fxcull_dropped;
extern int fxtri_mode_cur, fxtri_known;   /* [retro3dfx 0.1.101 candidate] fxtrilin.h */
/* [retro3dfx 0.1.102 candidate] RETROGL_STRIPS (fxstrip.h, fxtris.c) */
extern int fxstrip_min, fxstrip_known;
extern unsigned long fxstrip_tris, fxstrip_stripped, fxstrip_strips, fxstrip_lists;
#ifndef FXTRI_NEAREST
#define FXTRI_NEAREST 0
#define FXTRI_DITHER  1
#endif
extern void fxlsLogTotals(void);   /* the totals line, at context destruction (fxapi.c) */
extern void fxlsInstallRender(GLcontext *ctx,
                              void (*points)(GLcontext *ctx, GLuint first, GLuint last),
                              void (*line)(GLcontext *ctx, GLuint v1, GLuint v2));
extern GLboolean fxlsRenderStart(GLcontext *ctx);
extern void fxlsTryRender(GLcontext *ctx);        /* fxtris.c, from fxvb.c fxCheckTexSizes */
extern void fxlsLeaveTriangles(GLcontext *ctx);
extern void fxlsRenderFinish(GLcontext *ctx);
extern void fxlsFreeAll(void);
extern void fxcfTexImage(GLcontext *ctx, struct gl_texture_object *cube, GLenum target,
                         GLint level, GLint internalFormat, GLint width, GLint height,
                         GLint border, GLenum format, GLenum type, const GLvoid *pixels,
                         const struct gl_pixelstore_attrib *packing);
extern void fxcfCompressedTexImage(GLcontext *ctx, struct gl_texture_object *cube,
                                   GLenum target, GLint level, GLint internalFormat,
                                   GLsizei width, GLsizei height, GLint border,
                                   GLsizei imageSize, const GLvoid *data);
extern void fxcfTexSubImage(GLcontext *ctx, struct gl_texture_object *cube, GLenum target,
                            GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                            GLsizei height, GLenum format, GLenum type,
                            const GLvoid *pixels, const struct gl_pixelstore_attrib *packing);
extern void fxcfCompressedTexSubImage(GLcontext *ctx, struct gl_texture_object *cube,
                                      GLenum target, GLint level);
extern void fxcfCubeDeleted(GLcontext *ctx, struct gl_texture_object *cube);
extern void fxcfFreeAll(GLcontext *ctx);
extern void fxSetupTextureFace(GLcontext *ctx, GLuint unit, struct gl_texture_object *face);

/* [retro3dfx] 0.1.67 fxprof.c: opt-in render-thread sampler (RETROGL_PROF) */
extern void fxProfStart(void);
extern void fxProfFrame(void);
extern void fxProfStop(void);

#endif
