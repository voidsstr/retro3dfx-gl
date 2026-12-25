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


/* fxapi.c - public interface to FX/Mesa functions (fxmesa.h) */


#ifdef HAVE_CONFIG_H
#include "conf.h"
#endif

#if defined(FX)
#include <math.h>
#include "fxdrv.h"
#include "fxrlog.h"   /* [retro3dfx] C:\retrogl.log context-creation tracer */
#include "fxcaps.h"   /* [retro3dfx 0.1.93] capability markers for the 3dfx Control Panel */
#include "tnl/t_context.h" /* [retro3dfx 0.1.94] RETROGL_TNL_REUSE: TNLcontext reuse_n, t_reuse.h */
#include "fxcube.h"   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face (FXCF_SPLIT_BIAS) */

#include "drivers/common/driverfuncs.h"

#ifndef TDFX_DEBUG
int TDFX_DEBUG = (0
/*		  | VERBOSE_VARRAY */
/*		  | VERBOSE_TEXTURE */
/*		  | VERBOSE_IMMEDIATE */
/*		  | VERBOSE_PIPELINE */
/*		  | VERBOSE_DRIVER */
/*		  | VERBOSE_STATE */
/*		  | VERBOSE_API */
/*		  | VERBOSE_DISPLAY_LIST */
/*		  | VERBOSE_LIGHTING */
/*		  | VERBOSE_PRIMS */
/*		  | VERBOSE_VERTS */
   );
#endif

static fxMesaContext fxMesaCurrentCtx = NULL;

/* [retro3dfx] windowed-render request: wglCreateContext's windowed branch calls
 * fxMesaRequestWindowed(w,h) just before fxMesaCreateContext; the create path
 * consumes and clears it, and falls back to fullscreen grSstWinOpen if the
 * windowed surface path is unavailable. */
static int fxWinReq = 0, fxWinReqW = 0, fxWinReqH = 0;
void fxMesaRequestWindowed(int w, int h) { fxWinReq = 1; fxWinReqW = w; fxWinReqH = h; }

/*
 * Status of 3Dfx hardware initialization
 */

static int glbGlideInitialized = 0;
static int glb3DfxPresent = 0;
static int glbTotNumCtx = 0;

static GrHwConfiguration glbHWConfig;
static int glbCurrentBoard = 0;


/* [retro3dfx 0.1.62] Set by the process-exit handler. fxCloseHardware keeps
 * Glide initialised across a context destroy (vid_restart safety, 0.1.31), but
 * at PROCESS EXIT that left grGlideShutdown uncalled, so the board was never
 * released through Glide - the process teardown was left to reclaim it.
 * Found while chasing an intermittent dead board mapping in AmigaMerlin's
 * grGlideInit on the Voodoo 5 6000 (.124, 2026-09-24). An interleaved A/B on a
 * fresh boot (10 launches each) did NOT reproduce that fault with either
 * build, so this is hygiene - release what we acquired - not a proven cure. */
static int glbProcessExiting = 0;

#if defined(__WIN32__)
static int
cleangraphics(void)
{
   glbProcessExiting = 1;
   fxProfStop();   /* [retro3dfx] 0.1.67: writes RETROGL_PROF, if armed */
   if (fxcull_on)   /* [retro3dfx 0.1.101 candidate] RETROGL_CULL */
      rgl_log("cull totals: %lu of %lu triangles dropped in the ICD",
              fxcull_dropped, fxcull_tris);
   if (fxstrip_min)   /* [retro3dfx 0.1.102 candidate] RETROGL_STRIPS */
      rgl_log("strip totals: %lu of %lu listed triangles sent in %lu strip(s), the rest"
              " in %lu list call(s)", fxstrip_stripped, fxstrip_tris, fxstrip_strips,
              fxstrip_lists);
   if (fxMesaCurrentCtx) {
      glbTotNumCtx = 1;
      fxMesaDestroyContext(fxMesaCurrentCtx);   /* -> fxCloseHardware */
   }
   /* The game may already have deleted its context (wglDeleteContext before
    * exit), in which case nothing above reached fxCloseHardware. */
   if (glbGlideInitialized) {
      rgl_log("cleangraphics: process exit -> grGlideShutdown()");
      grGlideShutdown();
      rgl_log("cleangraphics: grGlideShutdown returned");
      glbGlideInitialized = 0;
   }
   return 0;
}
#elif defined(__linux__)
static void
cleangraphics(void)
{
   glbTotNumCtx = 1;
   fxMesaDestroyContext(fxMesaCurrentCtx);
}

static void
cleangraphics_handler(int s)
{
   fprintf(stderr, "fxmesa: ERROR: received a not handled signal %d\n", s);

   cleangraphics();
/*    abort(); */
   exit(1);
}
#endif


/* [retro3dfx] 0.1.67: Glide's default error callback reports a FATAL error
 * with MessageBox(NULL, ...) + exit(1). Behind a game's fullscreen window
 * nobody can see or dismiss that box, and the game waits forever - the
 * intermittent Quake III "hang in grGlideInit" on the V5 6000 (.124,
 * 2026-09-25) was exactly that: ntsd put the thread in USER32!MessageBoxA
 * called from glide3x!_grErrorDefaultCallback, the text in minihwc's
 * errorString. Log it and RETURN instead: Glide then skips the board,
 * FX_grSstQueryHardware finds none, and the context fails cleanly - a
 * failure the game can report and a runner can retry. Our h5 Glide keeps a
 * callback installed before grGlideInit (fork, gpci.c); a Glide that resets
 * it (AmigaMerlin's) simply behaves as before. */
static int glbGlideErrors = 0;
static int glbGlideFatal = 0;

static void   /* cdecl: GrErrorCallbackFnc_t has no FX_CALL */
fxGlideErrorCallback(const char *string, FxBool fatal)
{
   if (fatal)
      glbGlideFatal++;
   if (glbGlideErrors++ < 32)
      rgl_log("GLIDE %s ERROR: %s", fatal ? "FATAL" : "non-fatal",
              string ? string : "(null)");
}

/*
 * Query 3Dfx hardware presence/kind
 */
static GLboolean GLAPIENTRY fxQueryHardware (void)
{
 if (TDFX_DEBUG & VERBOSE_DRIVER) {
    fprintf(stderr, "fxQueryHardware()\n");
 }

 if (!glbGlideInitialized) {
#if defined(__WIN32__)
    /* [retro3dfx] performance defaults: don't stall in grBufferSwap waiting
     * on vsync, and allow a 2-deep swap queue. Measured on Voodoo3/P3-845
     * (Q3 1.32 timedemo four, 16bpp): 640x480 +7%, 1024x768 +32% vs Glide's
     * wait-on-vidsync defaults. Set through BOTH the CRT env (_putenv - seen
     * by a glide3x sharing msvcrt) and the Win32 env (seen by
     * GetEnvironmentVariable readers), only when the user hasn't set them -
     * an explicit user environment always wins. */
    {
       static const char *fx_perf_defaults[][2] = {
          { "FX_GLIDE_SWAPINTERVAL",       "0" },
          { "SST_SWAP_EN_WAIT_ON_VIDSYNC", "0" },
          { "FX_GLIDE_SWAPPENDINGCOUNT",   "2" },
       };
       int i;
       for (i = 0; i < 3; i++) {
          if (!getenv(fx_perf_defaults[i][0])) {
             char buf[64];
             _snprintf(buf, sizeof(buf), "%s=%s",
                       fx_perf_defaults[i][0], fx_perf_defaults[i][1]);
             buf[sizeof(buf) - 1] = '\0';
             _putenv(buf);
             SetEnvironmentVariableA(fx_perf_defaults[i][0],
                                     fx_perf_defaults[i][1]);
          }
       }
    }
#endif
    rgl_log("fxQueryHardware: FIRST init -> calling grGlideInit() ...");
    grErrorSetCallback(fxGlideErrorCallback);
    grGlideInit();
    rgl_log("fxQueryHardware: grGlideInit() RETURNED (%d fatal Glide error(s)); "
            "calling FX_grSstQueryHardware() ...", glbGlideFatal);
    glb3DfxPresent = FX_grSstQueryHardware(&glbHWConfig);
    rgl_log("fxQueryHardware: FX_grSstQueryHardware -> present=%d num_sst=%d type0=%d",
            (int)glb3DfxPresent, (int)glbHWConfig.num_sst,
            glbHWConfig.num_sst > 0 ? (int)glbHWConfig.SSTs[0].type : -1);

    glbGlideInitialized = 1;

#if defined(__WIN32__)
    _onexit((_onexit_t) cleangraphics);
#elif defined(__linux__)
    /* Only register handler if environment variable is not defined. */
    if (!getenv("MESA_FX_NO_SIGNALS")) {
       atexit(cleangraphics);
    }
#endif
 }

 return glb3DfxPresent;
}


/*
 * Select the Voodoo board to use when creating
 * a new context.
 */
GLint GLAPIENTRY fxMesaSelectCurrentBoard (int n)
{
   fxQueryHardware();

   if ((n < 0) || (n >= glbHWConfig.num_sst))
      return -1;

   return glbHWConfig.SSTs[glbCurrentBoard = n].type;
}


fxMesaContext GLAPIENTRY fxMesaGetCurrentContext (void)
{
 return fxMesaCurrentCtx;
}


void GLAPIENTRY fxGetScreenGeometry (GLint *w, GLint *h)
{
 GLint width = 0;
 GLint height = 0;
 
 if (fxMesaCurrentCtx != NULL) {
    width = fxMesaCurrentCtx->screen_width;
    height = fxMesaCurrentCtx->screen_height;
 }

 if (w != NULL) {
    *w = width;
 }
 if (h != NULL) {
    *h = height;
 }
}


/*
 * The 3Dfx Global Palette extension for GLQuake.
 * More a trick than a real extesion, use the shared global
 * palette extension. 
 */
extern void GLAPIENTRY gl3DfxSetPaletteEXT(GLuint * pal);	/* silence warning */
void GLAPIENTRY
gl3DfxSetPaletteEXT(GLuint * pal)
{
   fxMesaContext fxMesa = fxMesaCurrentCtx;

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      int i;

      fprintf(stderr, "gl3DfxSetPaletteEXT(...)\n");

      for (i = 0; i < 256; i++) {
	 fprintf(stderr, "\t%x\n", pal[i]);
      }
   }

   if (fxMesa) {
      fxMesa->haveGlobalPaletteTexture = 1;
      /* [retro3dfx 0.1.94] this replaces any DOT3 palette in the table: it
       * must not be taken for one that is still there (fxd3pal.h) */
      fxMesa->d3palInHw = GL_FALSE;

      grTexDownloadTable(GR_TEXTABLE_PALETTE, (GuTexPalette *) pal);
   }
}


/* [retro3dfx] glide resolution enum -> pixel dims. Moved to file scope (was a
 * function-local static in fxBestResolution) so the C:\retrogl.log tracer can
 * map a GR_RESOLUTION_* enum back to its WxH at the grSstWinOpen call site.
 * The table is indexed by the enum value itself (GR_RESOLUTION_320x200==0,
 * ..._640x480==7, ..._1024x768==0xC, etc.), so row index == enum. Behavior of
 * fxBestResolution is unchanged. */
static const int fxResolutions[][3] = {
        { GR_RESOLUTION_320x200,    320,  200 },
        { GR_RESOLUTION_320x240,    320,  240 },
        { GR_RESOLUTION_400x256,    400,  256 },
        { GR_RESOLUTION_512x384,    512,  384 },
        { GR_RESOLUTION_640x200,    640,  200 },
        { GR_RESOLUTION_640x350,    640,  350 },
        { GR_RESOLUTION_640x400,    640,  400 },
        { GR_RESOLUTION_640x480,    640,  480 },
        { GR_RESOLUTION_800x600,    800,  600 },
        { GR_RESOLUTION_960x720,    960,  720 },
        { GR_RESOLUTION_856x480,    856,  480 },
        { GR_RESOLUTION_512x256,    512,  256 },
        { GR_RESOLUTION_1024x768,  1024,  768 },
        { GR_RESOLUTION_1280x1024, 1280, 1024 },
        { GR_RESOLUTION_1600x1200, 1600, 1200 },
        { GR_RESOLUTION_400x300,    400,  300 },
        { GR_RESOLUTION_1152x864,  1152,  864 },
        { GR_RESOLUTION_1280x960,  1280,  960 },
        { GR_RESOLUTION_1600x1024, 1600, 1024 },
        { GR_RESOLUTION_1792x1344, 1792, 1344 },
        { GR_RESOLUTION_1856x1392, 1856, 1392 },
        { GR_RESOLUTION_1920x1440, 1920, 1440 },
        { GR_RESOLUTION_2048x1536, 2048, 1536 },
        { GR_RESOLUTION_2048x2048, 2048, 2048 }
};

/* [retro3dfx] map a GR_RESOLUTION_* enum to its pixel WxH for the trace log. */
static void rgl_res_dims(int res, int *w, int *h)
{
   if (res >= 0 && res < (int)(sizeof(fxResolutions) / sizeof(fxResolutions[0]))) {
      *w = fxResolutions[res][1];
      *h = fxResolutions[res][2];
   } else {
      *w = -1;
      *h = -1;
   }
}

static GrScreenResolution_t fxBestResolution (int width, int height)
{
 int i, size;
 int lastvalidres = GR_RESOLUTION_640x480;
 int min = 2048 * 2048; /* max is GR_RESOLUTION_2048x2048 */
 GrResolution resTemplate = {
              GR_QUERY_ANY,
              GR_QUERY_ANY,
              2 /*GR_QUERY_ANY */,
              GR_QUERY_ANY
 };
 GrResolution *presSupported;

 if (!fxQueryHardware()) {
     rgl_log("fxBestResolution: HW query FAILED for %dx%d -> default GR_RESOLUTION_640x480", width, height);
     return lastvalidres;
 }

 size = grQueryResolutions(&resTemplate, NULL);
 presSupported = malloc(size);

 size /= sizeof(GrResolution);
 grQueryResolutions(&resTemplate, presSupported);

 for (i = 0; i < size; i++) {
     int r = presSupported[i].resolution;
     if ((width <= fxResolutions[r][1]) && (height <= fxResolutions[r][2])) {
        if (min > (fxResolutions[r][1] * fxResolutions[r][2])) {
           min = fxResolutions[r][1] * fxResolutions[r][2];
           lastvalidres = r;
        }
     }
 }

 free(presSupported);

 rgl_log("fxBestResolution: request %dx%d -> res enum %d (%dx%d), %d supported modes queried",
         width, height, lastvalidres, fxResolutions[lastvalidres][1],
         fxResolutions[lastvalidres][2], size);
 return fxResolutions[lastvalidres][0];
}


/* [retro3dfx 0.1.64] Fullscreen refresh. Re-implements the 0.1.34 fix, which
 * was lost from every source (README §15.4) while its test survived
 * (tests/native/test_fx_best_refresh.c, which this mirrors exactly).
 * Glide programs the video timing itself, so GDI/-freq cannot override it; the
 * old code passed GR_REFRESH_60Hz to every fullscreen game - visible flicker on
 * a CRT. Choose: env override (FX_GLIDE_REFRESH_RATE / SSTV2_REFRESH_RATE /
 * MESA_FX_REFRESH, in Hz) else the highest rate the display driver enumerates
 * for WxH, snapped DOWN to a GR_REFRESH_* timing Glide has; below 60 or no
 * answer -> 60. */
static GrScreenRefresh_t
fxSnapRefresh(int hz)
{
   static const struct { int hz; GrScreenRefresh_t ref; } tbl[] = {
      {120, GR_REFRESH_120Hz}, {100, GR_REFRESH_100Hz}, {90, GR_REFRESH_90Hz},
      {85, GR_REFRESH_85Hz},   {80, GR_REFRESH_80Hz},   {75, GR_REFRESH_75Hz},
      {72, GR_REFRESH_72Hz},   {70, GR_REFRESH_70Hz},   {60, GR_REFRESH_60Hz},
   };
   unsigned i;
   for (i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++)
      if (tbl[i].hz <= hz)
         return tbl[i].ref;
   return GR_REFRESH_60Hz;
}

static GrScreenRefresh_t
fxBestRefresh(int width, int height)
{
   int hz = 0;
   const char *src = "none";
   const char *env = getenv("FX_GLIDE_REFRESH_RATE");
   if (!env) env = getenv("SSTV2_REFRESH_RATE");
   if (!env) env = getenv("MESA_FX_REFRESH");
   if (env) {
      hz = atoi(env);
      src = "env";
   }
#if defined(__WIN32__)
   else {
      DEVMODEA dm;
      DWORD i;
      memset(&dm, 0, sizeof(dm));
      dm.dmSize = sizeof(dm);
      for (i = 0; EnumDisplaySettingsA(NULL, i, &dm); i++) {
         /* 0 and 1 Hz are the driver's "default" sentinels, never a rate */
         if ((int)dm.dmPelsWidth == width && (int)dm.dmPelsHeight == height &&
             dm.dmDisplayFrequency > 1 && (int)dm.dmDisplayFrequency > hz)
            hz = (int)dm.dmDisplayFrequency;
      }
      src = "EnumDisplaySettings";
   }
#endif
   rgl_log("fxBestRefresh: %dx%d max %d Hz (%s) -> GR_REFRESH enum %d",
           width, height, hz, src, (int)fxSnapRefresh(hz));
   return fxSnapRefresh(hz);
}


fxMesaContext GLAPIENTRY
fxMesaCreateBestContext(GLuint win, GLint width, GLint height,
			const GLint attribList[])
{
 /* fxMesaCreateContext() handles fxQueryHardware() error returns */
 int res = fxBestResolution(width, height);
 GrScreenRefresh_t ref = fxBestRefresh(width, height);
 rgl_log("fxMesaCreateBestContext: win=%lu %dx%d -> res enum %d, ref enum %d",
         (unsigned long)win, width, height, res, (int)ref);
 return fxMesaCreateContext(win, res, ref, attribList);
}


/* [retro3dfx 0.1.82] how many colour buffers to open the board with: two,
 * unless RETROGL_COLOR_BUFFERS=3 asks for three. 0.1.81 opened three
 * whenever the swaps waited for the retrace, to keep an 85 Hz CRT from
 * dropping straight to 42.5 fps when a frame misses a refresh - and it bought
 * nothing on the V5 6000: Quake III demo four, 1280x960x32, vsync on, 55.9
 * fps with two buffers and 56.0 with three (vsync off 65.0 / 64.7,
 * 2026-10-02). The swap evidently still holds the command stream until the
 * retrace, so a third buffer never gets drawn into early. Kept as an
 * explicit switch for that investigation; the default does not spend the
 * memory. cb = getenv("RETROGL_COLOR_BUFFERS"); si is the swap interval,
 * no longer consulted. */
static int
rgl_color_buffers_for(const char *cb, const char *si)
{
   (void)si;
   if (cb && (cb[0] == '2' || cb[0] == '3') && cb[1] == '\0')
      return cb[0] - '0';
   return 2;
}


/* [retro3dfx 0.1.95] tnl/t_array_api.c calls this for the FIRST draw of each
 * kind its vertex-buffer guard catches (tnl/t_vboguard.h): array = the guard's
 * table index (position, normal, colour, secondary colour, fog, index, edge
 * flag, then the texture units). Later ones are only counted (the totals line
 * at context destruction). */
static void
fx_vboguard_note(int what, unsigned int array, unsigned int hi,
                 unsigned long long need, unsigned long long size,
                 unsigned int name, int has_data)
{
   static const char *const names[7] = {
      "position", "normal", "colour", "secondary colour", "fog coordinate",
      "colour index", "edge flag"
   };
   char an[48];
   if (array < 7)
      sprintf(an, "%s", names[array]);
   else
      sprintf(an, "texture unit %u coordinate", array - 7u);
   rgl_log("vbo guard: FIRST %s - the %s array of a draw reading vertices 0..%u "
           "needed %.0f bytes of buffer object %u, which holds %.0f%s: %s (tnl/t_vboguard.h)",
           what == TNLV_DROP ? "draw DROPPED" : "array past its buffer",
           an, hi, (double) need, name, (double) size,
           has_data ? "" : " (no store: glBufferData never ran)",
           what == TNLV_DROP
           ? "the positions run past their buffer, so the draw was skipped"
           : "for that draw it read its current value (glColor & co); more are counted, not logged");
}


/*
 * Create a new FX/Mesa context and return a handle to it.
 */
fxMesaContext GLAPIENTRY
fxMesaCreateContext(GLuint win,
		    GrScreenResolution_t res,
		    GrScreenRefresh_t ref, const GLint attribList[])
{
 fxMesaContext fxMesa = NULL;
 GLcontext *ctx = NULL, *shareCtx = NULL;
 struct dd_function_table functions;

 int i;
 const char *str;
 int sliaa, numSLI, samplesPerChip;
 struct SstCard_St *voodoo;
 struct tdfx_glide *Glide;

 GLboolean aux;
 GLboolean doubleBuffer;
 GLuint colDepth;
 GLuint depthSize, alphaSize, stencilSize, accumSize;
 GLuint redBits, greenBits, blueBits, alphaBits;
 GrPixelFormat_t pixFmt;
   
 if (TDFX_DEBUG & VERBOSE_DRIVER) {
    fprintf(stderr, "fxMesaCreateContext(...)\n");
 }

 {
    int rw = -1, rh = -1;
    rgl_res_dims((int)res, &rw, &rh);
    rgl_log("fxMesaCreateContext: ENTER win=%lu res=%d (%dx%d) ref=%d",
            (unsigned long)win, (int)res, rw, rh, (int)ref);
 }

 /* Okay, first process the user flags */
 aux = GL_FALSE;
 doubleBuffer = GL_FALSE;
 colDepth = 16;
 depthSize = alphaSize = stencilSize = accumSize = 0;

 i = 0;
 while (attribList[i] != FXMESA_NONE) {
       switch (attribList[i]) {
              case FXMESA_COLORDEPTH:
	           colDepth = attribList[++i];
	           break;
              case FXMESA_DOUBLEBUFFER:
	           doubleBuffer = GL_TRUE;
	           break;
              case FXMESA_ALPHA_SIZE:
	           if ((alphaSize = attribList[++i])) {
	              aux = GL_TRUE;
                   }
	           break;
              case FXMESA_DEPTH_SIZE:
	           if ((depthSize = attribList[++i])) {
	              aux = GL_TRUE;
                   }
	           break;
              case FXMESA_STENCIL_SIZE:
	           stencilSize = attribList[++i];
	           break;
              case FXMESA_ACCUM_SIZE:
	           accumSize = attribList[++i];
	           break;
              /* XXX ugly hack here for sharing display lists */
              case FXMESA_SHARE_CONTEXT:
                   shareCtx = (GLcontext *)attribList[++i];
	           break;
              default:
                   rgl_log("fxMesaCreateContext: BAIL -> NULL (bad attrib %d in attribList)", attribList[i]);
                   fprintf(stderr, "fxMesaCreateContext: ERROR: wrong parameter (%d) passed\n", attribList[i]);
	           return NULL;
       }
       i++;
 }

 if (!fxQueryHardware()) {
    rgl_log("fxMesaCreateContext: no Voodoo hardware (fxQueryHardware failed) -> errorhandler");
    str = "no Voodoo hardware!";
    goto errorhandler;
 }

 grSstSelect(glbCurrentBoard);
 /*grEnable(GR_OPENGL_MODE_EXT);*/ /* [koolsmoky] */
 voodoo = &glbHWConfig.SSTs[glbCurrentBoard];

 fxMesa = (fxMesaContext)CALLOC_STRUCT(tfxMesaContext);
 if (!fxMesa) {
    str = "private context";
    goto errorhandler;
 }

 if (getenv("MESA_FX_INFO")) {
    fxMesa->verbose = GL_TRUE;
 }

 fxMesa->type = voodoo->type;
 fxMesa->HavePalExt = voodoo->HavePalExt && !getenv("MESA_FX_IGNORE_PALEXT");
 fxMesa->HavePixExt = voodoo->HavePixExt && !getenv("MESA_FX_IGNORE_PIXEXT");
 fxMesa->HaveTexFmt = voodoo->HaveTexFmt && !getenv("MESA_FX_IGNORE_TEXFMT");
 fxMesa->HaveCmbExt = voodoo->HaveCmbExt && !getenv("MESA_FX_IGNORE_CMBEXT");
 fxMesa->HaveMirExt = voodoo->HaveMirExt && !getenv("MESA_FX_IGNORE_MIREXT");
 fxMesa->HaveTexUma = voodoo->HaveTexUma && !getenv("MESA_FX_IGNORE_TEXUMA");
 fxMesa->Glide = glbHWConfig.Glide;
 Glide = &fxMesa->Glide;
 fxMesa->HaveTexus2 = Glide->txImgQuantize &&
                      Glide->txMipQuantize &&
                      Glide->txPalToNcc && !getenv("MESA_FX_IGNORE_TEXUS2");

 /* Determine if we need vertex swapping, RGB order and SLI/AA */
 sliaa = 0;
 switch (fxMesa->type) {
        case GR_SSTTYPE_VOODOO:
        case GR_SSTTYPE_SST96:
        case GR_SSTTYPE_Banshee:
             fxMesa->bgrOrder = GL_TRUE;
             fxMesa->snapVertices = (getenv("MESA_FX_NOSNAP") == NULL);
             break;
        case GR_SSTTYPE_Voodoo2:
             fxMesa->bgrOrder = GL_TRUE;
             fxMesa->snapVertices = GL_FALSE;
             break;
        case GR_SSTTYPE_Voodoo4:
        case GR_SSTTYPE_Voodoo5:
             /* number of SLI units and AA Samples per chip */
             if ((str = Glide->grGetRegistryOrEnvironmentStringExt("SSTH3_SLI_AA_CONFIGURATION")) != NULL) {
                sliaa = atoi(str);
             }
        case GR_SSTTYPE_Voodoo3:
        default:
             fxMesa->bgrOrder = GL_FALSE;
             fxMesa->snapVertices = GL_FALSE;
             break;
 }
 /* XXX todo - Add the old SLI/AA settings for Napalm. */
 switch(voodoo->numChips) {
 case 4: /* 4 chips */
   switch(sliaa) {
   case 8: /* 8 Sample AA */
     numSLI         = 1;
     samplesPerChip = 2;
     break;
   case 7: /* 4 Sample AA */
     numSLI         = 1;
     samplesPerChip = 1;
     break;
   case 6: /* 2 Sample AA */
     numSLI         = 2;
     samplesPerChip = 1;
     break;
   default:
     numSLI         = 4;
     samplesPerChip = 1;
   }
   break;
 case 2: /* 2 chips */
   switch(sliaa) {
   case 4: /* 4 Sample AA */
     numSLI         = 1;
     samplesPerChip = 2;
     break;
   case 3: /* 2 Sample AA */
     numSLI         = 1;
     samplesPerChip = 1;
     break;
   default:
     numSLI         = 2;
     samplesPerChip = 1;
   }
   break;
 default: /* 1 chip */
   switch(sliaa) {
   case 1: /* 2 Sample AA */
     numSLI         = 1;
     samplesPerChip = 2;
     break;
   default:
     numSLI         = 1;
     samplesPerChip = 1;
   }
 }

 fxMesa->fsaa = samplesPerChip * voodoo->numChips / numSLI; /* 1:noFSAA, 2:2xFSAA, 4:4xFSAA, 8:8xFSAA */

 switch (fxMesa->colDepth = colDepth) {
   case 15:
     redBits   = 5;
     greenBits = 5;
     blueBits  = 5;
     alphaBits = depthSize ? 1 : 8;
     switch(fxMesa->fsaa) {
       case 8:
         pixFmt = GR_PIXFMT_AA_8_ARGB_1555;
         break;
       case 4:
         pixFmt = GR_PIXFMT_AA_4_ARGB_1555;
         break;
       case 2:
         pixFmt = GR_PIXFMT_AA_2_ARGB_1555;
         break;
       default:
         pixFmt = GR_PIXFMT_ARGB_1555;
     }
     break;
   case 16:
     redBits   = 5;
     greenBits = 6;
     blueBits  = 5;
     alphaBits = depthSize ? 0 : 8;
     switch(fxMesa->fsaa) {
       case 8:
         pixFmt = GR_PIXFMT_AA_8_RGB_565;
         break;
       case 4:
         pixFmt = GR_PIXFMT_AA_4_RGB_565;
         break;
       case 2:
         pixFmt = GR_PIXFMT_AA_2_RGB_565;
         break;
       default:
         pixFmt = GR_PIXFMT_RGB_565;
     }
     break;
   case 24:
     fxMesa->colDepth = 32;
   case 32:
     redBits   = 8;
     greenBits = 8;
     blueBits  = 8;
     alphaBits = 8;
     switch(fxMesa->fsaa) {
       case 8:
         pixFmt = GR_PIXFMT_AA_8_ARGB_8888;
         break;
       case 4:
         pixFmt = GR_PIXFMT_AA_4_ARGB_8888;
         break;
       case 2:
         pixFmt = GR_PIXFMT_AA_2_ARGB_8888;
         break;
       default:
         pixFmt = GR_PIXFMT_ARGB_8888;
     }
     break;
   default:
     rgl_log("fxMesaCreateContext: BAIL -> errorhandler (unsupported colDepth=%d)", colDepth);
     str = "pixelFormat";
     goto errorhandler;
 }
 rgl_log("fxMesaCreateContext: colDepth=%d fsaa=%d -> pixFmt=%d (RGB_565=%d ARGB_1555=%d ARGB_8888=%d)",
         colDepth, (int)fxMesa->fsaa, (int)pixFmt,
         (int)GR_PIXFMT_RGB_565, (int)GR_PIXFMT_ARGB_1555, (int)GR_PIXFMT_ARGB_8888);

 /* Tips:
  * 1. we don't bother setting/checking AUX for stencil, because we'll decide
  *    later whether we have HW stencil, based on depth buffer (thus AUX is
  *    properly set)
  * 2. when both DEPTH and ALPHA are enabled, depth should win. However, it is
  *    not clear whether 15bpp and 32bpp require AUX alpha buffer. Furthermore,
  *    alpha buffering is required only if destination alpha is used in alpha
  *    blending; alpha blending modes that do not use destination alpha can be
  *    used w/o alpha buffer.
  * 3. `alphaBits' is what we can provide
  *    `alphaSize' is what app requests
  *    if we cannot provide enough bits for alpha buffer, we should fallback to
  *    SW alpha. However, setting `alphaBits' to `alphaSize' might confuse some
  *    of the span functions...
  */

 fxMesa->haveHwAlpha = GL_FALSE;
 if (alphaSize && (alphaSize <= alphaBits)) {
    alphaSize = alphaBits;
    fxMesa->haveHwAlpha = GL_TRUE;
 }

 fxMesa->haveHwStencil = (fxMesa->HavePixExt && stencilSize && depthSize == 24);

 fxMesa->haveZBuffer = depthSize > 0;
 fxMesa->haveDoubleBuffer = doubleBuffer;
 fxMesa->haveGlobalPaletteTexture = GL_FALSE;
 fxMesa->board = glbCurrentBoard;

 fxMesa->haveTwoTMUs = (voodoo->nTexelfx > 1);

 if ((str = Glide->grGetRegistryOrEnvironmentStringExt("FX_GLIDE_NUM_TMU"))) {
    if (atoi(str) <= 1) {
       fxMesa->haveTwoTMUs = GL_FALSE;
    }
 }

 if ((str = Glide->grGetRegistryOrEnvironmentStringExt("FX_GLIDE_SWAPPENDINGCOUNT"))) {
    fxMesa->maxPendingSwapBuffers = atoi(str);
    if (fxMesa->maxPendingSwapBuffers > 6) {
       fxMesa->maxPendingSwapBuffers = 6;
    } else if (fxMesa->maxPendingSwapBuffers < 0) {
       fxMesa->maxPendingSwapBuffers = 0;
    }
 } else {
    fxMesa->maxPendingSwapBuffers = 2;
 }

 /* [retro3dfx] read the swap interval from the PROCESS env with our own CRT,
  * not via Glide's grGetRegistryOrEnvironmentStringExt: when the user set
  * nothing, that callback returns Glide's own vsync-on default, so the
  * else-branch (interval 0) never ran - measured cost up to 32% at
  * fillrate-bound resolutions (Q3 1024x768: 38.7 vs 51.3 fps, Voodoo3).
  * An explicit user environment value still wins. */
 if ((str = getenv("FX_GLIDE_SWAPINTERVAL"))) {
    fxMesa->swapInterval = atoi(str);
 } else {
    fxMesa->swapInterval = 0;
 }

 if (TDFX_DEBUG & VERBOSE_DRIVER) {
    fprintf(stderr, "[retro3dfx] pre grSstWinOpen win=%lx res=%d ref=%d HavePixExt=%d pixFmt=%d aux=%d "
                    "vis=%d fg=%d\n",
            (unsigned long)win, (int)res, (int)ref, (int)fxMesa->HavePixExt, (int)pixFmt, (int)aux,
            (int)IsWindowVisible((HWND)(UINT_PTR)win),
            (int)(GetForegroundWindow() == (HWND)(UINT_PTR)win)); fflush(stderr);
 }
 {
    int rw = -1, rh = -1;
    rgl_res_dims((int)res, &rw, &rh);
    rgl_log("fxMesaCreateContext: about to open board: win=%lu res=%d (%dx%d) ref=%d "
            "HavePixExt=%d pixFmt=%d aux=%d fxWinReq=%d",
            (unsigned long)win, (int)res, rw, rh, (int)ref,
            (int)fxMesa->HavePixExt, (int)pixFmt, (int)(aux ? 1 : 0), fxWinReq);
 }
#if defined(__WIN32__)
 /* [retro3dfx] windowed render path first, if the caller asked for it. Falls
  * through to fullscreen grSstWinOpen if unavailable (fxWinOpen returns 0). */
 if (fxWinReq) {
    int wReqW = fxWinReqW, wReqH = fxWinReqH;
    fxWinReq = 0;
    rgl_log("grSstWinOpen[windowed]: -> fxWinOpen(win=%lu, %dx%d, aux=%d)",
            (unsigned long)win, wReqW, wReqH, (int)(aux ? 1 : 0));
    BEGIN_BOARD_LOCK();
    fxMesa->glideContext = fxWinOpen(fxMesa, (FxU32)win, wReqW, wReqH, aux ? 1 : 0);
    END_BOARD_LOCK();
    rgl_log("grSstWinOpen[windowed]: fxWinOpen returned glideContext=%lu (0 == failed, falls back to fullscreen)",
            (unsigned long)fxMesa->glideContext);
    if (!fxMesa->glideContext && (TDFX_DEBUG & VERBOSE_DRIVER))
       fprintf(stderr, "[retro3dfx] windowed open failed; falling back to fullscreen\n");
 }
#endif
 if (!fxMesa->glideContext) {
    BEGIN_BOARD_LOCK();
    int ncol = rgl_color_buffers_for(getenv("RETROGL_COLOR_BUFFERS"),
                                     getenv("FX_GLIDE_SWAPINTERVAL"));
    if (fxMesa->HavePixExt) {
       int rw = -1, rh = -1;
       rgl_res_dims((int)res, &rw, &rh);
       rgl_log("grSstWinOpenExt: win=%lu res=%d (%dx%d) ref=%d colorformat=%d(ABGR) "
               "origin=%d(LOWER_LEFT) pixFmt=%d nColBuffers=%d nAuxBuffers=%d  [Napalm PIXEXT path]",
               (unsigned long)win, (int)res, rw, rh, (int)ref,
               (int)GR_COLORFORMAT_ABGR, (int)GR_ORIGIN_LOWER_LEFT, (int)pixFmt, ncol,
               (int)(aux ? 1 : 0));
       fxMesa->glideContext = Glide->grSstWinOpenExt((FxU32)win, res, ref,
                                                     GR_COLORFORMAT_ABGR, GR_ORIGIN_LOWER_LEFT,
                                                     pixFmt,
                                                     ncol, aux);
       rgl_log("grSstWinOpenExt: returned glideContext=%lu (0 == FAILED)",
               (unsigned long)fxMesa->glideContext);
    } else if (pixFmt == GR_PIXFMT_RGB_565) {
       int rw = -1, rh = -1;
       rgl_res_dims((int)res, &rw, &rh);
       /* THE key line: fullscreen Voodoo3 board open. These are the EXACT args
        * passed to glide3x's grSstWinOpen. */
       rgl_log("grSstWinOpen: win=%lu res=%d (%dx%d) ref=%d colorformat=%d(ABGR) "
               "origin=%d(LOWER_LEFT) nColBuffers=%d nAuxBuffers=%d  [Voodoo3 RGB_565 fullscreen path]",
               (unsigned long)win, (int)res, rw, rh, (int)ref,
               (int)GR_COLORFORMAT_ABGR, (int)GR_ORIGIN_LOWER_LEFT, ncol, (int)(aux ? 1 : 0));
       fxMesa->glideContext = grSstWinOpen((FxU32)win, res, ref,
                                           GR_COLORFORMAT_ABGR, GR_ORIGIN_LOWER_LEFT,
                                           ncol, aux);
       rgl_log("grSstWinOpen: returned glideContext=%lu (0 == FAILED)",
               (unsigned long)fxMesa->glideContext);
    } else {
       rgl_log("fxMesaCreateContext: NO board-open path taken (HavePixExt=0 and "
               "pixFmt=%d != GR_PIXFMT_RGB_565=%d) -> glideContext forced to 0",
               (int)pixFmt, (int)GR_PIXFMT_RGB_565);
       fxMesa->glideContext = 0;
    }
    END_BOARD_LOCK();
 }
 if (TDFX_DEBUG & VERBOSE_DRIVER) {
    fprintf(stderr, "[retro3dfx] post board-open ctx=%p windowed=%d\n",
            (void*)fxMesa->glideContext, (int)fxMesa->windowed); fflush(stderr);
 }
 rgl_log("fxMesaCreateContext: board-open complete: glideContext=%lu windowed=%d (0 == open FAILED)",
         (unsigned long)fxMesa->glideContext, (int)fxMesa->windowed);
 if (!fxMesa->glideContext) {
    rgl_log("fxMesaCreateContext: BAIL -> errorhandler 'grSstWinOpen' (board open returned 0)");
    str = "grSstWinOpen";
    goto errorhandler;
 }
 fxSetupShadowReset();   /* [retro3dfx] fresh Glide context = fresh registers */
 /* [retro3dfx 0.1.88/0.1.89] say which switches this process runs with (read
  * once, inside the first fxSetupShadowReset) - every context, since the
  * shadow is on and texture compression honoured by default. A value a
  * switch does not know is named with the default it fell back to, and the
  * shadow's line names its off switch, so ruling the shadow out of a
  * mis-render takes only RETROGL_EXT_SHADOW=0. Below a Voodoo4 no compression
  * extension is advertised, so RETROGL_TEXCOMPRESS has nothing to decide
  * there. */
 rgl_log("statetex: RETROGL_EXT_SHADOW=%d%s%s RETROGL_EAGER_TEX=%d (fxstatetex.h)",
         fxst_on > 0,
         fxst_on > 0 ? " (on by default; 0/off/false/no = the 0.1.86 combine path)"
                     : " [off: the 0.1.86 combine path]",
         fxst_known ? "" : " [the variable holds none of 0/off/false/no/1/on/true/yes:"
                           " the default (on) applies]",
         fxst_eager > 0);
 rgl_log("texcompress: RETROGL_TEXCOMPRESS=%s%s (fxtexcomp.h)",
         fxMesa->type < GR_SSTTYPE_Voodoo4
            ? "n/a - this board advertises no texture compression (only a Voodoo4/5 does)"
            : fxtc_mode_cur == FXTC_OFF
            ? "off - a compressed internal format from glTexImage is stored uncompressed (GL_RGB/GL_RGBA)"
            : fxtc_mode_cur == FXTC_FORCE
            ? "force - as game, and a plain RGB/RGBA 2D glTexImage level is stored as FXT1 too;"
              " a texture the game updates in place (glTexSubImage2D/glCopyTexSubImage2D into it,"
              " glCopyTexImage2D, a same-size re-upload) goes back to uncompressed and stays so"
              " while the writes keep coming - one specified anew more than 64 swaps after its"
              " last write (a reload, e.g. a map's lightmaps) may be FXT1 again"
            : "game - a compressed RGB/RGBA internal format from a 2D glTexImage is stored as FXT1"
              " (S3TC/DXTn, FXT1, GL_COMPRESSED_RGB[A]); generic alpha/luminance/intensity stay"
              " uncompressed",
         fxtc_known ? "" : " [the variable holds none of 0/off/1/game/force: the default applies]");
 /* [retro3dfx 0.1.93] fxdoom3.h: who gets the DOOM 3-class extensions and how
  * they are done, then the capability markers (fxcaps.h) the 3dfx Control
  * Panel reads - logging them also keeps the table in the image */
 rgl_log("doom3: RETROGL_EMULATE=%s%s -> this process (%s) %s the emulated extensions",
         fxem_mode_cur == FXEM_ALL ? "all" : fxem_mode_cur == FXEM_NONE ? "0" : "doom3",
         fxem_known ? "" : " [unknown value: the default (doom3) applies]",
         fxem_exe_d3 ? "a doom3*.exe" : "not doom3*.exe",
         fxem_scope ? "GETS" : "does not get");
 rgl_log("doom3: RETROGL_DOT3=%s%s RETROGL_CUBEMAP=%s%s RETROGL_STENCIL2S=%d%s%s "
         "RETROGL_ZBIAS=%d%s (fxdoom3.h)",
         fxd3_mode_cur == FXD3_SKIP ? "skip" : fxd3_mode_cur == FXD3_OFF ? "0"
         : fxd3_mode_cur == FXD3_DRAW ? "draw" : "vertex",
         fxd3_known ? "" : " [unknown: vertex]",
         /* [retro3dfx 0.1.99] the value, and for "doom3" the mode it runs in */
         fxcm_cfg == FXCM_DOOM3
         ? (fxcm_mode_cur == FXCM_FACE ? "doom3 (face: in RETROGL_EMULATE's scope)"
                                       : "doom3 (skip: not in RETROGL_EMULATE's scope)")
         : fxcm_mode_cur == FXCM_OFF ? "0" : fxcm_mode_cur == FXCM_FACE ? "face" : "skip",
         fxcm_known ? "" : " [unknown: the default (doom3) applies]",
         fxs2_mode_cur == FXDM_ON, fxs2_known ? "" : " [unknown: 1]",
         fxMesa->haveHwStencil ? "" : " (no hardware stencil in this pixel format: not advertised)",
         fxzb_mode_cur == FXDM_ON, fxzb_known ? "" : " [unknown: 1]");
 /* [retro3dfx 0.1.94] fxd3pal.h: how the DOT3 palette is built and sent */
 rgl_log("doom3: RETROGL_DOT3PAL=%s%s (fxd3pal.h) - %s", fxd3p_mode_name(fxd3p_mode_cur),
         fxd3p_known ? "" : " [unknown value: fast applies]",
         fxd3p_mode_cur == FXD3P_REF
         ? "0.1.93's palette builders, a download whenever the light texel (or the"
           " source table) changes"
         : fxd3p_mode_cur == FXD3P_NODL
         ? "MEASUREMENT ONLY: built as fast, but sent only when no DOT3 palette is in the"
           " table - the bump shading is WRONG"
         : "each palette from cached decoded normals in integer arithmetic (bit-exact to"
           " 0.1.93's), a flat palette keyed without its light texel, and not sent when"
           " the table holds it at the card's 6-bit precision");
 /* [retro3dfx 0.1.105 candidate] fxd3psse.h: who builds those palettes */
 rgl_log("d3palsse: RETROGL_D3PALSSE=%d%s (fxd3psse.h) - %s", fxd3s_cfg == FXDM_ON,
         fxd3s_known ? "" : " [unknown value: 1 applies]",
         fxd3p_mode_cur == FXD3P_REF
         ? "RETROGL_DOT3PAL=0 builds with 0.1.93's builders: the switch does not apply"
         : fxd3s_on
         ? "each palette's entries four at a time with SSE (bit-exact to fxd3pal.h's"
           " integer builders)"
         : fxd3s_cfg == FXDM_ON
         ? "CPUID reports no SSE on this CPU: fxd3pal.h's integer builders"
         : "fxd3pal.h's integer builders (0.1.104), one entry at a time");
 /* [retro3dfx 0.1.101 candidate] fxtrilin.h */
 rgl_log("trilinear: RETROGL_TRILINEAR=%s%s (fxtrilin.h) - %s",
         fxtri_mode_cur == FXTRI_DITHER ? "dither" : "0",
         fxtri_known ? "" : " [unknown value: 0 applies]",
         !fxMesa->HaveCmbExt ? "this board takes the two-TMU trilinear path; the switch does not apply"
         : fxtri_mode_cur == FXTRI_DITHER ? "a *_MIPMAP_LINEAR request is drawn with the chip's LOD dither"
         : "a *_MIPMAP_LINEAR request is drawn from the nearest mip level");
 /* [retro3dfx 0.1.101 candidate] fxcull.h */
 rgl_log("cull: RETROGL_CULL=%d%s (fxcull.h) - %s", fxcull_on,
         fxcull_known ? "" : " [unknown value: 0 applies]",
         fxcull_on ? "a back face Glide would drop is dropped in the ICD when its"
                     " sign is beyond doubt"
                   : "every triangle goes to Glide, which culls");
 /* [retro3dfx 0.1.102 candidate] fxstrip.h */
 rgl_log("strips: RETROGL_STRIPS=%d%s (fxstrip.h) - %s", fxstrip_min,
         fxstrip_known ? "" : " [unknown value: 0 applies]",
         !fxstrip_min ? "an indexed GL_TRIANGLES list goes to Glide as a list"
         : fxcull_on ? "an indexed GL_TRIANGLES list goes to Glide as a list while"
                       " RETROGL_CULL is on (the two do not combine)"
         : "an indexed GL_TRIANGLES list goes to Glide as strips wherever this many"
           " triangles in a row chain, the rest as lists");
 /* [retro3dfx 0.1.105 candidate] main/texround16.h */
 rgl_log("texround: RETROGL_TEXROUND=%d%s (texround16.h) - %s", _mesa_texstore_round16 ? 1 : 0,
         fxtexrnd_known ? "" : " [unknown value: 1 applies]",
         _mesa_texstore_round16 ? "a 16-bit texel is stored as the code nearest its source"
                                  " under the TMU's MSB replication"
                                : "a 16-bit texel keeps its source's top bits (truncated)");
 /* [retro3dfx 0.1.104] fxubcol.h, on by default */
 rgl_log("ubcolor: RETROGL_UBCOLOR=%d%s (fxubcol.h) - %s", fxubcol_on,
         fxubcol_known ? "" : " [unknown value: 1 applies]",
         fxubcol_on ? "a GL_UNSIGNED_BYTE colour array goes into the vertex as its own bytes"
                      " when only the emit reads it (floats made otherwise)"
                    : "every colour array is converted to floats and packed back");
 /* [retro3dfx 0.1.110-c36 candidate] fxc36.h, opt-in */
 rgl_log("c36: RETROGL_C36=%d%s (fxc36.h) - %s", fxc36_on,
         fxc36_known ? "" : " [unknown value: 0 applies]",
         fxc36_on ? "a two-unit draw whose byte colours are all one value takes them from the"
                    " constant register, chosen in a texture setup that is pending anyway"
                  : "every draw reads the iterated colour (0.1.109-border)");
 /* [retro3dfx 0.1.100] fxlsplit.h: the vertex mode's light term cut where the
  * chip's interpolation of it is off */
 rgl_log("doom3: RETROGL_LIGHTSPLIT=%d%s (fxlsplit.h) - %s", fxls_mode_cur == FXDM_ON,
         fxls_known ? "" : " [unknown value: 0 applies]",
         fxls_mode_cur == FXDM_ON
         ? "a vertex-mode DOT3 triangle whose per-vertex light term the chip would"
           " interpolate badly is drawn whole and then cut at its edge midpoints, each new"
           " vertex given the term of its own light vector"
         : "0.1.99: the per-vertex light term interpolated by the chip across every"
           " triangle");
 /* [retro3dfx 0.1.94] fxdoom3.h fxzb_exact: is Glide's depth bias one step of
  * this context's Z? Not when FX_GLIDE_BPP=32 promoted a 16-bit open (our h5
  * Glide, as 3dfx's, then multiplies the level by 256) - read back from Glide
  * after the open, so a Glide that ignores FX_GLIDE_BPP is judged as it is */
 {
    FxI32 gbits = FX_grGetInteger(GR_BITS_DEPTH);
    fxMesa->zbiasExact = (GLboolean) fxzb_exact((int) depthSize, (int) gbits);
    if (fxzb_mode_cur == FXDM_ON && !fxMesa->zbiasExact)
       rgl_log("doom3: RETROGL_ZBIAS: %s - Glide's depth bias would not be one depth step "
               "of this %d-bit depth context, so its polygon offsets take Mesa's per-triangle "
               "path (fxdoom3.h fxzb_exact)",
               gbits > 0 ? "Glide renders it at 32 bits per pixel (FX_GLIDE_BPP=32 promoted"
                           " the 16-bit open: grDepthBiasLevel x256)"
                         : "Glide did not report its depth (grGet GR_BITS_DEPTH failed)",
               (int) depthSize);
 }
 /* [retro3dfx 0.1.105 candidate] tnl/t_array_api.c RETROGL_COMPACT2: how
  * RETROGL_TNL_COMPACT's compaction runs (the same draws either way) */
 {
    extern int tnl_compact_mode, tnl_compact2_mode;
    rgl_log("compact2: RETROGL_COMPACT2=%d%s (tnl/t_array_api.c) - %s", tnl_compact2_mode != 0,
            fxtnlc2_known ? "" : " [unknown value: 1 applies]",
            tnl_compact_mode == 0
            ? "RETROGL_TNL_COMPACT=0: glDrawElements is not compacted, the switch does not apply"
            : tnl_compact2_mode != 0
            ? "on: one pass over the indices finds their range and unique vertices and numbers"
              " a one-chunk gather, the gather copies every array in prefetched blocks, and only"
              " the enabled arrays are saved (0.1.104's draws, byte for byte)"
            : "off: 0.1.104's compaction passes");
 }
 /* [retro3dfx 0.1.94] tnl/t_reuse.h RETROGL_TNL_REUSE: the value, and whether
  * this process keys draws ("doom3": only in RETROGL_EMULATE's scope) */
 {
    extern int tnl_reuse_mode;
    rgl_log("tnl reuse: RETROGL_TNL_REUSE=%s%s - %s: %s (tnl/t_reuse.h)",
            fxtnlr_cfg == TNLR_ON ? "1" : fxtnlr_cfg == TNLR_DOOM3 ? "doom3" : "0",
            fxtnlr_known ? "" : " [unknown value: the default (0) applies]",
            tnl_reuse_mode > 0
            ? (fxtnlr_cfg == TNLR_DOOM3 ? "on (this process is in RETROGL_EMULATE's scope)"
                                        : "on in every process")
            : (fxtnlr_cfg == TNLR_DOOM3 ? "off (this process is not in RETROGL_EMULATE's scope)"
                                        : "off"),
            tnl_reuse_mode > 0 && !fxvbo_offered
            ? "but nothing can be keyed: RETROGL_VBO withholds vertex buffers from this "
              "process, so its vertices are in its own memory, and only buffer-object "
              "vertices are keyed (RETROGL_VBO=1 offers them, with DOOM 3's colour slip)"
            : tnl_reuse_mode > 0
            ? "a draw that transforms the same buffer-object vertices with the same "
              "transform, clip planes and viewport as the draw before it reuses that "
              "draw's clip coordinates, projected coordinates and clip codes (exact: "
              "the same bits); everything after the transform runs as before"
            : "every draw transforms its vertices (0.1.93's path)");
 }
 /* [retro3dfx 0.1.95] tnl/t_vboguard.h RETROGL_VBO: whether this process is
  * offered vertex buffers; the guard runs whatever the answer */
 rgl_log("vbo: RETROGL_VBO=%s%s -> GL_ARB_vertex_buffer_object %s this process%s; every "
         "process: no draw reads past the end of a buffer object (tnl/t_vboguard.h)",
         fxvbo_cfg == TNLV_VBO_ON ? "1" : fxvbo_cfg == TNLV_VBO_OFF ? "0" : "doom3",
         fxvbo_known ? "" : " [unknown value: the default (doom3) applies]",
         fxvbo_offered ? "OFFERED to" : "WITHHELD from",
         fxvbo_cfg != TNLV_VBO_DOOM3 ? ""
         : fxem_scope ? " (in RETROGL_EMULATE's scope: DOOM 3 keeps its vertices in its own "
                        "memory, where its vertex colours come from the right array)"
                      : " (not in RETROGL_EMULATE's scope)");
 tnl_vboguard_note = fx_vboguard_note;
 /* [retro3dfx 0.1.94] the decision fxForcedLodBias takes, not whether the
  * variable exists: FX_LOD_BIAS unset, "0" or anything atof reads as 0 is no
  * bias of its own (since 0.1.86) and does not win - RETROGL_AA_LOD_BIAS then
  * applies under AA. 0.1.93 said "FX_LOD_BIAS is set and wins" for any value,
  * the panel's "Neutral - 0" included, while the AA bias was forced. */
 {
    const float own_lb = fxForcedLodBias(NULL);
    rgl_log("aa lod bias: RETROGL_AA_LOD_BIAS=%g%s - this context renders %d sample(s): %s%s",
            (double) fxaalb_cur, fxaalb_known ? "" : " [unknown value: none applies]",
            (int) fxMesa->fsaa,
            own_lb != 0.0f ? "a non-zero FX_LOD_BIAS is set and wins"
            : (fxMesa->fsaa > 1 && fxaalb_cur != 0.0f) ? "forced at every texture setup"
            : "no bias forced",
            (own_lb == 0.0f && getenv("FX_LOD_BIAS"))
               ? " (FX_LOD_BIAS is set but reads 0, the same as unset: it does not win)" : "");
 }
 /* [retro3dfx 0.1.94] the whole table on ONE line, whatever its length
  * (fxrlog.h rgl_log_list): 0.1.93 joined it into a 1 KB buffer and stopped
  * at the first marker that did not fit - 7 of 38 never reached the log
  * (RETROGL_AA_LOD_BIAS -1.0 on, every RETROGL_TNL_COMPACT marker), unsaid */
 /* [retro3dfx 0.1.107-nv10 candidate] fxnv10.h RETROGL_NV10: the mode, this
  * process's image and what the switch does in this context (the extension
  * itself is turned on in fxdd.c fxDDInitExtensions from the same facts) */
 {
    const int nv_cube = fxem_scope && fxcm_mode_cur != FXCM_OFF;
    const int nv_dot3 = fxem_scope && fxd3_mode_cur != FXD3_OFF && fxMesa->HaveCmbExt;
    rgl_log("nv10: mode %s%s, scope %s (%s RETROGL_EMULATE's scope) - %s (fxnv10.h)",
            fxnv10_mode_name(fxnv10_mode_cur),
            fxnv10_known ? "" : " [unknown value: 0 applies]",
            fxnv10_exe_name(fxwgl_exe_path()),
            fxem_scope ? "in" : "not in",
            !fxnv10_installs(fxnv10_mode_cur)
            ? "GL_NV_register_combiners not advertised, none of its entry points installed"
              " (0.1.105)"
            : fxnv10_advertise(fxnv10_mode_cur, fxem_scope, nv_cube, nv_dot3)
            ? "GL_NV_register_combiners ADVERTISED. S4: every draw under combiners is"
              " classified and counted (fxnvmatch.h); P1, A and P3/P5 are drawn with programs"
              " of their own and P2 as the DOT3 pass (fxnvhw.h), and P4 in the flat mode"
              " with the true lobe (fxnvspec.h); P4 in the other modes and any unknown"
              " program are not yet: one that writes R, G or B is dropped, any other is"
              " drawn untextured with source alpha 0"
            : !fxem_scope
            ? "GL_NV_register_combiners not advertised (out of scope); its entry points raise"
              " GL_INVALID_OPERATION"
            : !nv_cube
            ? "GL_NV_register_combiners not advertised (cube maps are not: RETROGL_CUBEMAP=0);"
              " its entry points raise GL_INVALID_OPERATION"
            : "GL_NV_register_combiners not advertised (DOT3 is not: RETROGL_DOT3=0, or no"
              " combine extension on this board); its entry points raise GL_INVALID_OPERATION");
 }
 rgl_log_list("caps: ", rgl_caps);
 /* [retro3dfx 0.1.90] RETROGL_COLOR16 (fxcolor16.h): read here if no 24/32-bit
  * request reached wglChoosePixelFormat first. On, say what it did in this
  * process, and when nothing reached the remap - a game that picks its format
  * itself (Quake III), or opengl32 choosing for the system ICD - that it had
  * no effect; this context's own depth is the colDepth/pixFmt line above. */
 if (fxColor16Switch() <= 0)
    rgl_log("color16: RETROGL_COLOR16=off - a 24/32-bit pixel-format request is 32-bit on a "
            "Voodoo4/5 whatever the display (0.1.89)%s (fxcolor16.h)",
            fxc16_known ? "" : " [the variable holds a value other than 0/1: off applies]");
 else if (!fxc16_asked)
    rgl_log("color16: RETROGL_COLOR16=1, but no 24/32-bit request has reached this ICD's "
            "wglChoosePixelFormat (the game picked its format itself, or opengl32 did for the "
            "system ICD): no effect on this context's format (fxcolor16.h)");
 else
    rgl_log("color16: RETROGL_COLOR16=1 - a 24/32-bit pixel-format request on a display of 16 bpp "
            "or less is matched as 16-bit (RGB565, 16-bit Z): %lu request(s) judged, %lu matched "
            "16-bit, the last on a %d-bpp display (fxcolor16.h)",
            fxc16_asked, fxc16_to16, fxc16_last_bpp);

 /* [retro3dfx] Quality defaults the stock init never sets (both free on this
  * present-bound card — see retro3dfx/REVIEW-FINDINGS.md):
  *  - Gamma: nothing else loads a gamma ramp, so 16-bit output looks dark. Load
  *    a pow(1/g) ramp (default g=1.3, env FX_GAMMA, "1.0"/"0" = identity/off).
  *    The DAC ramp is global; fxMesaDestroyContext restores identity.
  *  - Dither: Glide resets to GR_DITHER_2x2 (GSST.C), and Mesa only sets 4x4 on a
  *    live glEnable(GL_DITHER) transition, so games that never toggle it band at
  *    2x2. Force 4x4 once here (env FX_DITHER=0 keeps the 2x2 default). */
 {
    const char *gs = getenv("FX_GAMMA");
    double g = gs ? atof(gs) : 1.3;
    if (g >= 0.1 && g != 1.0) {
       FxU32 rr[256], gg[256], bb[256];
       int n = FX_grGetInteger(GR_GAMMA_TABLE_ENTRIES);
       int inc, i, idx;
       if (n <= 0 || n > 256) n = 256;
       inc = 256 / n;
       for (i = 0, idx = 0; i < n; i++, idx += inc) {
          int v = (int)(pow((double)idx / 255.0, 1.0 / g) * 255.0 + 0.5);
          if (v > 255) v = 255; if (v < 0) v = 0;
          rr[i] = gg[i] = bb[i] = (FxU32)v;
       }
       BEGIN_BOARD_LOCK();
       grLoadGammaTable(n, rr, gg, bb);
       END_BOARD_LOCK();
       fxMesa->haveDefaultGamma = GL_TRUE;
#if defined(__WIN32__)
       fxWglNoteGamma(n, rr, gg, bb);   /* 0.1.77: what Get3DFX must report */
#endif
    }
    /* [retro3dfx 0.1.80] QUIT-TRACE: the steps after the board open - the
     * window in which 8x AA froze .124 (2026-09-30) */
    rgl_sync("ctx-create: gamma loaded -> dither, renderer string, Mesa context");
    if (!getenv("FX_DITHER") || atoi(getenv("FX_DITHER")) != 0) {
       BEGIN_BOARD_LOCK();
       grDitherMode(GR_DITHER_4x4);
       END_BOARD_LOCK();
    }
 }

   /* screen */
#if defined(__WIN32__)
   if (fxMesa->windowed) {
      /* [retro3dfx] the render target is our offscreen surface, sized to the
       * window client rect, not the whole board scanout. */
      fxMesa->screen_width = fxMesa->winW;
      fxMesa->screen_height = fxMesa->winH;
   } else
#endif
   {
      fxMesa->screen_width = FX_grSstScreenWidth();
      fxMesa->screen_height = FX_grSstScreenHeight();
   }

   /* window inside screen */
   fxMesa->width = fxMesa->screen_width;
   fxMesa->height = fxMesa->screen_height;

   /* scissor inside window */
   fxMesa->clipMinX = 0;
   fxMesa->clipMaxX = fxMesa->width;
   fxMesa->clipMinY = 0;
   fxMesa->clipMaxY = fxMesa->height;

   if (fxMesa->verbose) {
      FxI32 tmuRam, fbRam;

      /* Not that it matters, but tmuRam and fbRam change after grSstWinOpen. */
      tmuRam = voodoo->tmuConfig[GR_TMU0].tmuRam;
      fbRam  = voodoo->fbRam;
      BEGIN_BOARD_LOCK();
      grGet(GR_MEMORY_TMU, 4, &tmuRam);
      grGet(GR_MEMORY_FB, 4, &fbRam);
      END_BOARD_LOCK();

      fprintf(stderr, "Voodoo Using Glide %s\n", grGetString(GR_VERSION));
      fprintf(stderr, "Voodoo Board: %d/%d, %s, %d GPU\n",
                      fxMesa->board + 1,
                      glbHWConfig.num_sst,
                      grGetString(GR_HARDWARE),
                      voodoo->numChips);
      fprintf(stderr, "Voodoo Memory: FB = %ld, TM = %d x %ld\n",
                      fbRam,
                      voodoo->nTexelfx,
                      tmuRam);
      fprintf(stderr, "Voodoo Screen: %dx%d:%d %s, %svertex snapping\n",
	              fxMesa->screen_width,
                      fxMesa->screen_height,
                      colDepth,
                      fxMesa->bgrOrder ? "BGR" : "RGB",
                      fxMesa->snapVertices ? "" : "no ");
   }

  sprintf(fxMesa->rendererString, "Mesa %s v0.62 %s%s",
          grGetString(GR_RENDERER),
          grGetString(GR_HARDWARE),
          ((fxMesa->type < GR_SSTTYPE_Voodoo4) && (voodoo->numChips > 1)) ? " SLI" : "");

   fxMesa->glVis = _mesa_create_visual(GL_TRUE,		/* RGB mode */
				       doubleBuffer,
				       GL_FALSE,	/* stereo */
				       redBits,		/* RGBA.R bits */
				       greenBits,	/* RGBA.G bits */
				       blueBits,	/* RGBA.B bits */
				       alphaSize,	/* RGBA.A bits */
				       0,		/* index bits */
				       depthSize,	/* depth_size */
				       stencilSize,	/* stencil_size */
				       accumSize,
				       accumSize,
				       accumSize,
				       alphaSize ? accumSize : 0,
                                       1);
   if (!fxMesa->glVis) {
      rgl_log("fxMesaCreateContext: BAIL -> errorhandler (_mesa_create_visual failed)");
      str = "_mesa_create_visual";
      goto errorhandler;
   }

   _mesa_init_driver_functions(&functions);
   ctx = fxMesa->glCtx = _mesa_create_context(fxMesa->glVis, shareCtx,
					      &functions, (void *) fxMesa);
   if (!ctx) {
      rgl_log("fxMesaCreateContext: BAIL -> errorhandler (_mesa_create_context failed)");
      str = "_mesa_create_context";
      goto errorhandler;
   }


   rgl_sync("ctx-create: Mesa context made -> fxDDInitFxMesaContext");
   if (!fxDDInitFxMesaContext(fxMesa)) {
      rgl_log("fxMesaCreateContext: BAIL -> errorhandler (fxDDInitFxMesaContext failed)");
      str = "fxDDInitFxMesaContext";
      goto errorhandler;
   }
   /* [retro3dfx 0.1.92] RETROGL_TEXCOMPRESS=force only: the in-place-update
    * wrappers into this context's execute table (fxddtex.c fxtcForceInstall);
    * in every other mode the table stays exactly as Mesa built it */
   if (fxtc_mode_cur == FXTC_FORCE && fxMesa->type >= GR_SSTTYPE_Voodoo4)
      fxtcForceInstall(ctx);


   fxMesa->glBuffer = _mesa_create_framebuffer(fxMesa->glVis,
					       GL_FALSE,	/* no software depth */
					       stencilSize && !fxMesa->haveHwStencil,
					       fxMesa->glVis->accumRedBits > 0,
					       alphaSize && !fxMesa->haveHwAlpha);
   if (!fxMesa->glBuffer) {
      rgl_log("fxMesaCreateContext: BAIL -> errorhandler (_mesa_create_framebuffer failed)");
      str = "_mesa_create_framebuffer";
      goto errorhandler;
   }

   glbTotNumCtx++;

   /* install signal handlers */
#if defined(__linux__)
   /* Only install if environment var. is not set. */
   if (!getenv("MESA_FX_NO_SIGNALS")) {
      signal(SIGINT, cleangraphics_handler);
      signal(SIGHUP, cleangraphics_handler);
      signal(SIGPIPE, cleangraphics_handler);
      signal(SIGFPE, cleangraphics_handler);
      signal(SIGBUS, cleangraphics_handler);
      signal(SIGILL, cleangraphics_handler);
      signal(SIGSEGV, cleangraphics_handler);
      signal(SIGTERM, cleangraphics_handler);
   }
#endif

   rgl_sync("ctx-create: SUCCESS (%dx%d colDepth %d)", fxMesa->screen_width, fxMesa->screen_height,
            colDepth);
   rgl_log("fxMesaCreateContext: SUCCESS glideContext=%lu screen=%dx%d colDepth=%d windowed=%d",
           (unsigned long)fxMesa->glideContext, fxMesa->screen_width, fxMesa->screen_height,
           colDepth, (int)fxMesa->windowed);
   return fxMesa;

errorhandler:
 if (fxMesa) {
    if (fxMesa->glideContext) {
       grSstWinClose(fxMesa->glideContext);
       fxMesa->glideContext = 0;
    }

    if (fxMesa->state) {
       FREE(fxMesa->state);
    }
    if (fxMesa->fogTable) {
       FREE(fxMesa->fogTable);
    }
    if (fxMesa->glBuffer) {
       _mesa_destroy_framebuffer(fxMesa->glBuffer);
    }
    if (fxMesa->glVis) {
       _mesa_destroy_visual(fxMesa->glVis);
    }
    if (fxMesa->glCtx) {
       _mesa_destroy_context(fxMesa->glCtx);
    }
    FREE(fxMesa);
 }

 rgl_log("fxMesaCreateContext: RETURN NULL (errorhandler): %s", str);
 fprintf(stderr, "fxMesaCreateContext: ERROR: %s\n", str);
 return NULL;
}


/*
 * Function to set the new window size in the context (mainly for the Voodoo Rush)
 */
void GLAPIENTRY
fxMesaUpdateScreenSize(fxMesaContext fxMesa)
{
   fxMesa->width = FX_grSstScreenWidth();
   fxMesa->height = FX_grSstScreenHeight();
}


/*
 * Destroy the given FX/Mesa context.
 */
void GLAPIENTRY
fxMesaDestroyContext(fxMesaContext fxMesa)
{
   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxMesaDestroyContext(...)\n");
   }

   if (!fxMesa)
      return;

   /* [retro3dfx 0.1.79] QUIT-TRACE (fxrlog.h) */
   rgl_sync("fxMesaDestroyContext: enter at swap %lu", rgl_swaps);
   /* [retro3dfx 0.1.94] this context's global palette address may be the next
    * context's: no decoded normals (fxd3pal.h) may be found under it */
   fxd3p_gen++;

   if (fxMesa->verbose) {
      fprintf(stderr, "Misc Stats:\n");
      fprintf(stderr, "  # swap buffer: %u\n", fxMesa->stats.swapBuffer);

      if (!fxMesa->stats.swapBuffer)
	 fxMesa->stats.swapBuffer = 1;

      fprintf(stderr, "Textures Stats:\n");
      fprintf(stderr, "  Free texture memory on TMU0: %d\n",
	      fxMesa->freeTexMem[FX_TMU0]);
      if (fxMesa->haveTwoTMUs)
	 fprintf(stderr, "  Free texture memory on TMU1: %d\n",
		 fxMesa->freeTexMem[FX_TMU1]);
      fprintf(stderr, "  # request to TMM to upload a texture objects: %u\n",
	      fxMesa->stats.reqTexUpload);
      fprintf(stderr,
	      "  # request to TMM to upload a texture objects per swapbuffer: %.2f\n",
	      fxMesa->stats.reqTexUpload / (float) fxMesa->stats.swapBuffer);
      fprintf(stderr, "  # texture objects uploaded: %u\n",
	      fxMesa->stats.texUpload);
      fprintf(stderr, "  # texture objects uploaded per swapbuffer: %.2f\n",
	      fxMesa->stats.texUpload / (float) fxMesa->stats.swapBuffer);
      fprintf(stderr, "  # MBs uploaded to texture memory: %.2f\n",
	      fxMesa->stats.memTexUpload / (float) (1 << 20));
      fprintf(stderr,
	      "  # MBs uploaded to texture memory per swapbuffer: %.2f\n",
	      (fxMesa->stats.memTexUpload /
	       (float) fxMesa->stats.swapBuffer) / (float) (1 << 20));
   }

   glbTotNumCtx--;

   if (!glbTotNumCtx && getenv("MESA_FX_INFO")) {
      GrSstPerfStats_t st;

      FX_grSstPerfStats(&st);

      fprintf(stderr, "Pixels Stats:\n");
      fprintf(stderr, "  # pixels processed (minus buffer clears): %u\n",
              (unsigned) st.pixelsIn);
      fprintf(stderr, "  # pixels not drawn due to chroma key test failure: %u\n",
              (unsigned) st.chromaFail);
      fprintf(stderr, "  # pixels not drawn due to depth test failure: %u\n",
              (unsigned) st.zFuncFail);
      fprintf(stderr,
              "  # pixels not drawn due to alpha test failure: %u\n",
              (unsigned) st.aFuncFail);
      fprintf(stderr, "  # pixels drawn (including buffer clears and LFB writes): %u\n",
              (unsigned) st.pixelsOut);
   }

   /* [retro3dfx] restore an identity DAC gamma ramp if we loaded a non-identity
    * one at context create — the ramp is global, so leaving it would brighten
    * the desktop after the game exits. */
   if (fxMesa->haveDefaultGamma) {
      FxU32 rr[256], gg[256], bb[256];
      int n = FX_grGetInteger(GR_GAMMA_TABLE_ENTRIES);
      int inc, i, idx;
      if (n <= 0 || n > 256) n = 256;
      inc = 256 / n;
      for (i = 0, idx = 0; i < n; i++, idx += inc)
         rr[i] = gg[i] = bb[i] = (FxU32)idx;
      rgl_sync("fxMesaDestroyContext: identity gamma grLoadGammaTable(%d) ->", n);
      BEGIN_BOARD_LOCK();
      grLoadGammaTable(n, rr, gg, bb);
      END_BOARD_LOCK();
      rgl_sync("fxMesaDestroyContext: identity gamma returned");
#if defined(__WIN32__)
      fxWglNoteGamma(n, rr, gg, bb);    /* 0.1.77: identity is back in the DAC */
#endif
   }

   /* close the hardware first,
    * so we can debug atexit problems (memory leaks, etc).
    */
   /* [retro3dfx] 0.1.67 teardown breadcrumbs. Quake II never reaches the end
    * of its own quit on the all-ours V5 6000 stack (the runner force-kills it
    * 10 s later), and a force-kill is what leaves the display driver's stale
    * per-PID slot behind; a log line per step names the step that stops. */
   /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX: the textures are about to go;
    * a pending one is dropped, never downloaded during the teardown */
   if (fxst_eager > 0)
      fxst_pend_drop(&fxst_pend);
   /* [retro3dfx 0.1.88/0.1.89] totals of each switch that is on (the shadow
    * by default), and of what RETROGL_TEXCOMPRESS decided, when it met any
    * compressed request - each one is counted once: stored as FXT1, kept
    * uncompressed by "off", or one FXT1 has no form for (stored as asked in
    * either mode) */
   if (fxst_on > 0)
      rgl_log("statetex totals: issued/skipped cc %lu/%lu ac %lu/%lu tpair %lu/%lu "
              "ccv %lu/%lu hint %lu/%lu",
              fxst.issued[FXST_F_CC], fxst.skipped[FXST_F_CC],
              fxst.issued[FXST_F_AC], fxst.skipped[FXST_F_AC],
              fxst.issued[FXST_F_TPAIR], fxst.skipped[FXST_F_TPAIR],
              fxst.issued[FXST_F_CCV], fxst.skipped[FXST_F_CCV],
              fxst.issued[FXST_F_HINT], fxst.skipped[FXST_F_HINT]);
   /* [retro3dfx 0.1.92] "force" says, on the same line, what it did to the
    * plain RGB/RGBA levels: forced to FXT1, kept uncompressed (by reason,
    * fxtexcomp.h FXTC_WHY_*), and converted back when their texture was
    * updated in place - the other modes' line is 0.1.91's */
   if (fxtc_mode_cur == FXTC_FORCE) {
      const unsigned long fk = fxtc_fkept[FXTC_WHY_TARGET] + fxtc_fkept[FXTC_WHY_INPLACE] +
                               fxtc_fkept[FXTC_WHY_COPY] + fxtc_fkept[FXTC_WHY_RESPEC] +
                               fxtc_fkept[FXTC_WHY_SIZE] + fxtc_fkept[FXTC_WHY_MIXED];
      if (fxtc_stored || fxtc_nofxt1 || fxtc_forced || fk || fxtc_unforced || fxtc_unforce_fail)
         rgl_log("texcompress totals: RETROGL_TEXCOMPRESS=force: %lu plain RGB/RGBA glTexImage "
                 "level(s) forced to FXT1 (%lu of them specified again more than %lu swaps after "
                 "the texture's last write - a reload), %lu kept uncompressed (texture updated in "
                 "place %lu, framebuffer copy %lu, same-size re-upload %lu, mixed with another "
                 "storage %lu, 1D %lu, size %lu), %lu forced level(s) back to uncompressed in %lu "
                 "turn-back(s)%s; %lu compressed request(s) stored compressed (FXT1), %lu FXT1 has "
                 "no form for stored uncompressed",
                 fxtc_forced, fxtc_reforced, FXTC_QUICK_SWAPS, fk,
                 fxtc_fkept[FXTC_WHY_INPLACE], fxtc_fkept[FXTC_WHY_COPY],
                 fxtc_fkept[FXTC_WHY_RESPEC], fxtc_fkept[FXTC_WHY_MIXED],
                 fxtc_fkept[FXTC_WHY_TARGET], fxtc_fkept[FXTC_WHY_SIZE],
                 fxtc_unforced, fxtc_unforced_tex,
                 fxtc_unforce_fail ? " [some could not get the memory and stayed FXT1]" : "",
                 fxtc_stored, fxtc_nofxt1);
   }
   else if (fxtc_stored || fxtc_kept || fxtc_nofxt1)
      rgl_log("texcompress totals: RETROGL_TEXCOMPRESS=%s: %lu glTexImage level(s) stored "
              "compressed (FXT1), %lu compressed request(s) stored uncompressed by \"off\", "
              "%lu compressed request(s) FXT1 has no form for (generic alpha/luminance/"
              "intensity, or 1D) stored uncompressed",
              fxtc_mode_cur == FXTC_OFF ? "off" : "game", fxtc_stored, fxtc_kept, fxtc_nofxt1);
   /* [retro3dfx 0.1.93] tnl/t_array_api.c RETROGL_TNL_COMPACT. [0.1.94] The
    * counters are 64-bit (the 32-bit index sum wrapped after about an hour of
    * DOOM 3). This extern is block-scope, so the compiler cannot check it
    * against the definition: keep the two types the same. Printed as doubles
    * (exact below 2^53) because the msvcrt of Windows 98 and XP has no %llu. */
   {
      extern int tnl_compact_mode;
      extern unsigned long long tnl_compact_n[5];
      extern unsigned long long tnl_compact_idx, tnl_compact_uniq, tnl_compact_range;
      if (tnl_compact_mode >= 0)
         rgl_log("tnl compact totals: RETROGL_TNL_COMPACT=%d%s - glDrawElements: %.0f on Mesa's "
                 "own range path, %.0f rebased, %.0f gathered (%.0f chunk(s)), %.0f per-index "
                 "loopback; compacted draws: %.0f indices, %.0f unique vertices, %.0f in their "
                 "index ranges",
                 tnl_compact_mode, fxtnlc_known ? "" : " [unknown value: on]",
                 (double) tnl_compact_n[0], (double) tnl_compact_n[1], (double) tnl_compact_n[2],
                 (double) tnl_compact_n[4], (double) tnl_compact_n[3], (double) tnl_compact_idx,
                 (double) tnl_compact_uniq, (double) tnl_compact_range);
   }
   /* [retro3dfx 0.1.105 candidate] RETROGL_COMPACT2: how its gathers were
    * numbered (the extern's type is the definition's: keep them the same) */
   {
      extern int tnl_compact_mode, tnl_compact2_mode;
      extern unsigned long long tnl_compact2_n[5];
      if (tnl_compact_mode > 0 && tnl_compact2_mode != 0)
         rgl_log("compact2 totals: RETROGL_COMPACT2=1 - of the gathered draws above, %.0f "
                 "drawn from the one pass's numbering, %.0f numbered chunk by chunk; %.0f "
                 "pass(es) ran again after the map grew; %.0f draw(s) numbered by the one "
                 "pass then went to Mesa's range path or a rebase (%.0f indices numbered "
                 "for nothing)",
                 (double) tnl_compact2_n[0], (double) tnl_compact2_n[1],
                 (double) tnl_compact2_n[2], (double) tnl_compact2_n[3],
                 (double) tnl_compact2_n[4]);
   }
   /* [retro3dfx 0.1.94] tnl/t_reuse.h RETROGL_TNL_REUSE: THIS context's
    * counters (TNLcontext reuse_n, 64-bit), before the tnl context goes
    * (fxDDDestroyFxMesaContext below); a draw keyed but neither reused nor
    * transformed was dropped before the transform */
   {
      extern int tnl_reuse_mode;
      if (tnl_reuse_mode > 0 && fxMesa->glCtx && TNL_CONTEXT(fxMesa->glCtx)) {
         const tnlr_u64 *n = TNL_CONTEXT(fxMesa->glCtx)->reuse_n;
         const int sane = n[TNLR_N_HIT] + n[TNLR_N_MISS] <= n[TNLR_N_ARMED];
         char d[9][TNLR_DEC_LEN];
         rgl_log("tnl reuse totals: RETROGL_TNL_REUSE=%s (this context) - %s draw(s) keyed: %s "
                 "reused the draw before's transformed positions (%s vertices not transformed "
                 "again), %s transformed (a new key), %s dropped before the transform (the "
                 "RETROGL_DOT3/CUBEMAP skips)%s; not keyed: %s with positions in client memory, "
                 "%s other (mapped buffer, vertex program, no position array, size); a "
                 "1024-slot table of recent keys held %s of the transformed ones (%s "
                 "vertices) - what a multi-entry cache could add (research r07 T4b)",
                 fxtnlr_cfg == TNLR_DOOM3 ? "doom3" : "1",
                 tnlr_u64_dec(d[0], n[TNLR_N_ARMED]), tnlr_u64_dec(d[1], n[TNLR_N_HIT]),
                 tnlr_u64_dec(d[2], n[TNLR_N_HITVERTS]), tnlr_u64_dec(d[3], n[TNLR_N_MISS]),
                 tnlr_u64_dec(d[4], sane ? n[TNLR_N_ARMED] - n[TNLR_N_HIT] - n[TNLR_N_MISS] : 0),
                 sane ? "" : " [COUNTS DISAGREE: more reused + transformed than keyed]",
                 tnlr_u64_dec(d[5], n[TNLR_N_CLIENT]), tnlr_u64_dec(d[6], n[TNLR_N_OTHER]),
                 tnlr_u64_dec(d[7], n[TNLR_N_RECENT]), tnlr_u64_dec(d[8], n[TNLR_N_RECENTV]));
      }
   }
   /* [retro3dfx 0.1.103 candidate] fxubcol.h RETROGL_UBCOLOR: THIS context's
    * draws whose colour array was left as bytes, and those of them whose
    * floats were made after all (something else read them) */
   if (fxubcol_on && fxMesa->glCtx && TNL_CONTEXT(fxMesa->glCtx)) {
      const TNLcontext *tnl = TNL_CONTEXT(fxMesa->glCtx);
      rgl_log("ubcolor totals: %lu draw(s) left their GL_UNSIGNED_BYTE colours as bytes;"
              " %lu of them had the floats made (lighting, a vertex program, a fallback,"
              " feedback or a DOOM 3 state), %lu went to the emit as bytes",
              (unsigned long) tnl->ColorUBDeferred, (unsigned long) tnl->ColorUBMade,
              (unsigned long) (tnl->ColorUBDeferred >= tnl->ColorUBMade
                               ? tnl->ColorUBDeferred - tnl->ColorUBMade : 0));
   }
   /* [retro3dfx 0.1.110-c36 candidate] fxc36.h RETROGL_C36: the process totals */
   if (fxc36_on)
      rgl_log("c36 totals: %lu pipeline run(s), %lu eligible, %lu of them one colour; %lu setup(s)"
              " asked for the constant, %lu put it in force; %lu setup(s) redone for a draw that"
              " was not one colour (the validations C36 adds), %lu constant rewrite(s); %lu draw(s)"
              " with the constant in force",
              fxc36_draws, fxc36_eligible_n, fxc36_const_n, fxc36_armed, fxc36_chosen,
              fxc36_forced, fxc36_revalued, fxc36_cdraws);
   /* [retro3dfx 0.1.95] tnl/t_vboguard.h: the vertex-buffer guard's process
    * totals (always printed: "0, 0" says it caught nothing) */
   rgl_log("vbo guard totals: RETROGL_VBO=%s (vertex buffers %s) - %.0f draw(s) read the "
           "current value for an array that ran past its buffer object, %.0f dropped (the "
           "positions ran past theirs) (tnl/t_vboguard.h)",
           fxvbo_cfg == TNLV_VBO_ON ? "1" : fxvbo_cfg == TNLV_VBO_OFF ? "0" : "doom3",
           fxvbo_offered ? "offered" : "withheld",
           (double) tnl_vboguard_n[0], (double) tnl_vboguard_n[1]);
   /* [retro3dfx 0.1.93] fxdoom3.h ([0.1.94] + the audit fixes' counters) */
   if (fxem_scope || fxzb_states || fxzb_inexact)
      rgl_log("doom3 totals: DOT3 draws %lu with %lu palette download(s), %lu kept the last "
              "palette (no usable light), %lu dropped by RETROGL_DOT3=skip, %lu dropped "
              "(normal map not paletted: set image_useNormalCompression 1), %lu drawn with the "
              "per-vertex term alone (an unpaletted normal map, vertex mode), %lu dropped (a "
              "unit-0 env, colour mask or lighting the emulation does not reproduce), %lu with "
              "a primary colour that is not white (drawn as if white); cube faces stored "
              "%lu (%lu too large, dimensions only; %lu given no texels, zeroed for their "
              "sub-images), cube objects classified %lu "
              "normalisation / %lu one colour / %lu per-vertex lookup, %lu cube object(s) "
              "freed, %lu cube draw(s) dropped; %lu DOT3-state change(s) raised the texture "
              "setup themselves; two-sided "
              "stencil draws %lu walked twice over one transform (%lu point/line run(s) in them "
              "given the front state once), %lu state(s) sent to "
              "software; constant polygon offsets in hardware: %lu state(s), %lu left to the "
              "per-triangle path (Glide's bias x256 in this context)",
              fxd3_draws, fxd3_pals, fxd3_noL, fxd3_skipped, fxd3_nopal, fxd3_vonly,
              fxd3_unserved, fxd3_tinted,
              fxcm_faces, fxcm_big, fxcm_nulls, fxcm_kinds[1], fxcm_kinds[2], fxcm_kinds[0],
              fxcm_freed, fxcm_skipped, fxd3_resetups,
              fxs2_draws, fxs2_prims, fxs2_soft, fxzb_states, fxzb_inexact);
   /* [retro3dfx 0.1.107-nv10 candidate] fxnvdraw.c, only where RETROGL_NV10
    * names a mode: the "nv10 totals" line where the extension was advertised
    * (per kind, per reason, the first 8 unknown programs, the classifier's
    * cache, soft - which must read 0 in DOOM 3), the matcher's memory, the
    * trace to its file */
   if (fxnv10_installs(fxnv10_mode_cur))
      fxnvDestroy(fxMesa);
   /* [retro3dfx 0.1.94] fxdoom3.h fxcb_sub_addsigned */
   if (fxcb_soft)
      rgl_log("combine totals: %lu texture-combine state(s) sent to software: GL_ADD_SIGNED "
              "of two ONE_MINUS operands with a scale of 2 or 4 has no Napalm combiner setting",
              fxcb_soft);
   /* [retro3dfx 0.1.94] fxd3pal.h: what the DOT3 palettes cost */
   if (fxem_scope && (fxd3_draws || fxd3p_kept || fxd3p_built))
      rgl_log("d3pal totals: RETROGL_DOT3PAL=%s - %lu palette request(s) the table already "
              "held by key (nothing built; %lu of them a flat palette, which 0.1.93 keyed "
              "by its light texel and sent again), %lu palette(s) built (%lu source "
              "palette(s) decoded), %lu built but not sent (%s), %lu sent (= the downloads "
              "above); %lu DOT3 draw(s) with the flat palette (light vectors disagreed), "
              "%lu with one constant light vector (a stride-0 array: 0.1.93 kept the last "
              "palette for them)",
              fxd3p_mode_name(fxd3p_mode_cur), fxd3p_kept, fxd3p_flatkept, fxd3p_built,
              fxd3p_decodes, fxd3p_same,
              fxd3p_mode_cur == FXD3P_NODL ? "nodl: a DOT3 palette was in the table - "
              "the picture is WRONG" : "the table held it at 6666 precision",
              fxd3_pals, fxd3p_flats, fxd3p_constL);
   /* [retro3dfx 0.1.105 candidate] fxd3psse.h: how many of them it built */
   if (fxem_scope && fxd3p_built)
      rgl_log("d3palsse totals: RETROGL_D3PALSSE=%d - %lu of the %lu palette(s) built above "
              "were built with SSE (fxd3psse.h); the rest are flat palettes, fxd3pal.h's "
              "integer builders' or RETROGL_DOT3PAL=0's", fxd3s_on, fxd3s_built, fxd3p_built);
   /* [retro3dfx 0.1.94] RETROGL_CUBEMAP=face (fxcube.c): what the face binner
    * drew, and every draw or primitive it did not */
   if (fxem_scope && fxcm_mode_cur == FXCM_FACE)
      rgl_log("cubeface totals: RETROGL_CUBEMAP=face - %lu cube draw(s) drawn on the card face "
              "by face (%lu in submission order: a blend whose order matters), %lu triangle(s), "
              "%lu of them split along the face boundaries into %lu piece(s), %lu face texture "
              "switch(es), %lu split batch(es) drawn LEQUAL %d steps nearer with depth writes off "
              "(GL_EQUAL, GL_LEQUAL), %lu split triangle(s) drawn whole first, depth only "
              "(GL_LEQUAL with depth writes), %lu time(s) the bins were drawn early, under the "
              "triangles' cull mode and depth bias, as a draw went on from triangles to points or "
              "lines; %lu "
              "face level(s) stored as hidden 2D textures, %lu left stale; dropped: %lu draw(s) "
              "whose faces were not all stored, %lu flat/two-side-lit/offset/unfilled/stippled, "
              "%lu needing software for another reason, %lu whose vertex layout did not "
              "carry the cube's unit where its TMU reads it, %lu of a paletted cube with "
              "the shared palette off (its faces do not carry its palette), %lu "
              "point/line(s), %lu triangle(s) without a face texture",
              fxcf_draws, fxcf_ordered, fxcf_tris, fxcf_split, fxcf_pieces, fxcf_switches,
              fxcf_relaxed, FXCF_SPLIT_BIAS, fxcf_primed, fxcf_early, fxcf_levels, fxcf_stale,
              fxcf_notready, fxcf_noraster, fxcf_soft, fxcf_layout, fxcf_paletted, fxcf_prims,
              fxcf_lost);
   /* [retro3dfx 0.1.100] RETROGL_LIGHTSPLIT (fxlsplit.c) */
   if (fxd3_mode_cur == FXD3_VERTEX && fxls_mode_cur == FXDM_ON)
      fxlsLogTotals();
   if (fxst_eager > 0) {
      rgl_log("statetex totals: eager noted %lu (%lu coalesced), decided %lu, "
              "forgotten %lu (a bind downloaded it first, or deleted)",
              fxst_pend.noted, fxst_pend.repeats, fxst_pend.flushed, fxst_pend.forgotten);
      rgl_log("statetex totals: eager loaded %lu (%lu KB); stayed lazy: target %lu "
              "resident %lu no-pixels %lu genmip %lu incomplete %lu levels %lu "
              "split %lu rescale %lu no-room %lu",
              fxst_eager_reason[0], fxst_eager_bytes >> 10,
              fxst_eager_reason[-FXST_EAGER_TARGET], fxst_eager_reason[-FXST_EAGER_RESIDENT],
              fxst_eager_reason[-FXST_EAGER_NOPIXELS], fxst_eager_reason[-FXST_EAGER_GENMIP],
              fxst_eager_reason[-FXST_EAGER_INCOMPLETE], fxst_eager_reason[-FXST_EAGER_LEVELS],
              fxst_eager_reason[-FXST_EAGER_SPLIT], fxst_eager_reason[-FXST_EAGER_RESCALE],
              fxst_eager_reason[-FXST_EAGER_NOROOM]);
   }
   rgl_log("fxMesaDestroyContext: closing board (windowed=%d)", (int) fxMesa->windowed);
   rgl_sync("fxMesaDestroyContext: closing board (windowed=%d) -> grSstWinClose",
            (int) fxMesa->windowed);
#if defined(__WIN32__)
   if (fxMesa->windowed)
      fxWinClose(fxMesa);   /* grSurfaceReleaseContext + release DDraw surfaces */
   else
#endif
      grSstWinClose(fxMesa->glideContext);
   rgl_log("fxMesaDestroyContext: board closed; fxCloseHardware");
   rgl_sync("fxMesaDestroyContext: board closed -> fxCloseHardware");
   fxCloseHardware();

   fxDDDestroyFxMesaContext(fxMesa); /* must be before _mesa_destroy_context */
   _mesa_destroy_visual(fxMesa->glVis);
   _mesa_destroy_context(fxMesa->glCtx);
   _mesa_destroy_framebuffer(fxMesa->glBuffer);
   fxTMClose(fxMesa); /* must be after _mesa_destroy_context */

   FREE(fxMesa);

   if (fxMesa == fxMesaCurrentCtx)
      fxMesaCurrentCtx = NULL;
   rgl_log("fxMesaDestroyContext: done");
}


/*
 * Make the specified FX/Mesa context the current one.
 */
void GLAPIENTRY
fxMesaMakeCurrent(fxMesaContext fxMesa)
{
   if (!fxMesa) {
      _mesa_make_current(NULL, NULL);
      fxMesaCurrentCtx = NULL;

      if (TDFX_DEBUG & VERBOSE_DRIVER) {
	 fprintf(stderr, "fxMesaMakeCurrent(NULL)\n");
      }

      return;
   }

   /* if this context is already the current one, we can return early */
   if (fxMesaCurrentCtx == fxMesa
       && fxMesaCurrentCtx->glCtx == _mesa_get_current_context()) {
      if (TDFX_DEBUG & VERBOSE_DRIVER) {
	 fprintf(stderr, "fxMesaMakeCurrent(NOP)\n");
      }

      return;
   }

   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxMesaMakeCurrent(...)\n");
   }

   if (fxMesaCurrentCtx)
      grGlideGetState((GrState *) fxMesaCurrentCtx->state);

   fxMesaCurrentCtx = fxMesa;

   grSstSelect(fxMesa->board);
   rgl_sync("fxMesaMakeCurrent: grGlideSetState -> (T-buffer mask, state to hw)");
   grGlideSetState((GrState *) fxMesa->state);
   rgl_sync("fxMesaMakeCurrent: grGlideSetState returned");
   fxSetupShadowReset();   /* [retro3dfx] SetState rewrote the real registers */

   _mesa_make_current(fxMesa->glCtx, fxMesa->glBuffer);

   fxSetupDDPointers(fxMesa->glCtx);

   /* The first time we call MakeCurrent we set the initial viewport size */
   if (fxMesa->glCtx->Viewport.Width == 0)
      _mesa_set_viewport(fxMesa->glCtx, 0, 0, fxMesa->width, fxMesa->height);
}


/*
 * Swap front/back buffers for current context if double buffered.
 */
void GLAPIENTRY
fxMesaSwapBuffers(void)
{
   /* [retro3dfx] FX_PROFILE=1: per-frame cost report, every 100 frames. */
   {
      extern unsigned long fxp_setup_calls, fxp_dbl_calls, fxp_single_calls;
      extern unsigned long fxp_texcomb_issued, fxp_texcomb_skipped, fxp_texsource_issued;
      extern unsigned long long fxp_setup_cycles;
      extern unsigned long fxp_pipeline_runs, fxp_verts;
      extern unsigned long long fxp_swap_cycles;
      extern unsigned long fxp_fixup, fxp_choose, fxp_begins, fxp_vsize;
      extern unsigned long long fxp_imm_cycles;
      extern unsigned long long fxp_pipeline_cycles;
      extern int fxp_enabled;
      static unsigned long frames = 0;
      if (fxp_enabled < 0) fxp_enabled = getenv("FX_PROFILE") ? 1 : 0;
      if (fxp_enabled > 0 && ++frames % 100 == 0) {
         rgl_log("PROF f=%lu setup/f=%lu dbl/f=%lu pipe/f=%lu verts/f=%lu "
                 "kcyc_pipe/f=%lu kcyc_setup/f=%lu KCYC_SWAP/f=%lu FIXUP/f=%lu BEGINS/f=%lu VSZ=%lu KCYC_IMM/f=%lu",
                 frames, fxp_setup_calls/100, fxp_dbl_calls/100,
                 fxp_pipeline_runs/100, fxp_verts/100,
                 (unsigned long)(fxp_pipeline_cycles/100/1000),
                 (unsigned long)(fxp_setup_cycles/100/1000),
                 (unsigned long)(fxp_swap_cycles/100/1000),
                 fxp_fixup/100, fxp_begins/100, fxp_vsize,
                 (unsigned long)(fxp_imm_cycles/100/1000));
         fxp_setup_calls = fxp_dbl_calls = fxp_single_calls = 0;
         fxp_texcomb_issued = fxp_texcomb_skipped = fxp_texsource_issued = 0;
         fxp_setup_cycles = 0;
         fxp_pipeline_runs = fxp_verts = 0; fxp_pipeline_cycles = 0;
         fxp_swap_cycles = 0;
         fxp_fixup = fxp_choose = fxp_begins = 0; fxp_imm_cycles = 0;
         /* [retro3dfx 0.1.88] with RETROGL_EXT_SHADOW (on by default since
          * 0.1.89) and/or RETROGL_EAGER_TEX on (never otherwise, so FX_PROFILE
          * output is 0.1.86's when both are off): per 100 frames, the
          * combine/hint calls that reached Glide vs
          * the ones the shadow skipped, the eager whole-texture downloads, and
          * every other texture upload: whole textures a bind moved in
          * (fxTMMoveInTM) plus sub-image reloads - the uploads a timedemo pays
          * for mid-frame. The first line also holds everything since the
          * process started (the level load). */
         if (fxst_on > 0 || fxst_eager > 0) {
            static unsigned long li[FXST_NFAM], lsk[FXST_NFAM];
            static unsigned long lload, lbytes, lup, lmem;
            const unsigned long up = fxMesaCurrentCtx ? fxMesaCurrentCtx->stats.texUpload : 0;
            const unsigned long mem = fxMesaCurrentCtx ? fxMesaCurrentCtx->stats.memTexUpload : 0;
            unsigned long d[2 * FXST_NFAM], dld, dby, dup, dmem;
            int k;
            for (k = 0; k < FXST_NFAM; k++) {
               d[2 * k] = fxst.issued[k] - li[k];
               d[2 * k + 1] = fxst.skipped[k] - lsk[k];
               li[k] = fxst.issued[k];
               lsk[k] = fxst.skipped[k];
            }
            if (up < lup || mem < lmem)    /* a new context restarted its stats */
               lup = lmem = 0;
            dld = fxst_eager_reason[0] - lload;
            dby = fxst_eager_bytes - lbytes;
            dup = up - lup;
            dmem = mem - lmem;
            rgl_log("STATETEX f=%lu issued/skipped per 100 f: cc %lu/%lu ac %lu/%lu "
                    "tpair %lu/%lu ccv %lu/%lu hint %lu/%lu | eager downloads %lu (%lu KB) | "
                    "other uploads %lu (whole textures moved in at a bind: %lu KB; "
                    "plus sub-image reloads)",
                    frames, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9],
                    dld, dby >> 10, (dup > dld) ? dup - dld : 0,
                    ((dmem > dby) ? dmem - dby : 0) >> 10);
            lload = fxst_eager_reason[0];
            lbytes = fxst_eager_bytes;
            lup = up;
            lmem = mem;
         }
      }
   }
   if (TDFX_DEBUG & VERBOSE_DRIVER) {
      fprintf(stderr, "fxMesaSwapBuffers()\n");
   }

   if (fxMesaCurrentCtx) {
      _mesa_notifySwapBuffers(fxMesaCurrentCtx->glCtx);

      if (fxMesaCurrentCtx->haveDoubleBuffer) {

#if defined(__WIN32__)
	 if (fxMesaCurrentCtx->windowed) {
	    /* [retro3dfx] present the offscreen surface to the window (no page
	     * flip in windowed mode). grBufferSwap is completed first inside the
	     * board so the render is finished before we Blt it out. */
	    {
	       /* [retro3dfx] FX_PROFILE: everything Mesa does is identical between
	        * single- and multi-textured frames (TNL 5.39 vs 5.55ms, same vertex
	        * count, 0 texture downloads), yet the frame is 14ms longer. If that
	        * time is the hardware, it shows up as a blocking swap. */
	       extern int fxp_enabled; extern unsigned long long fxp_swap_cycles;
	       unsigned long _l0,_h0,_l1,_h1;
	       if (fxp_enabled > 0) __asm__ __volatile__("rdtsc":"=a"(_l0),"=d"(_h0));
	       grBufferSwap(0);
	       if (fxp_enabled > 0) {
	          __asm__ __volatile__("rdtsc":"=a"(_l1),"=d"(_h1));
	          fxp_swap_cycles += (((unsigned long long)_h1<<32)|_l1)
	                           - (((unsigned long long)_h0<<32)|_l0);
	       }
	    }
	    fxWinSwap(fxMesaCurrentCtx);
	 } else
#endif
	 grBufferSwap(fxMesaCurrentCtx->swapInterval);

#if 0
	 /*
	  * Don't allow swap buffer commands to build up!
	  */
	 while (FX_grGetInteger(GR_PENDING_BUFFERSWAPS) >
		fxMesaCurrentCtx->maxPendingSwapBuffers)
	    /* The driver is able to sleep when waiting for the completation
	       of multiple swapbuffer operations instead of wasting
	       CPU time (NOTE: you must uncomment the following line in the
	       in order to enable this option) */
	    /* usleep(10000); */
	    ;
#endif

	 fxMesaCurrentCtx->stats.swapBuffer++;
      }

      /* [retro3dfx 0.1.88] RETROGL_EAGER_TEX=1: a frame is done - nothing
       * specified before it stays pending into the next one; decide about its
       * download now, after the swap went out (fxsetup.c fxTMEagerFlush) */
      if (fxst_eager > 0)
         fxTMEagerFlush(fxMesaCurrentCtx->glCtx, NULL);
   }
}


/*
 * Shutdown Glide library
 */
void GLAPIENTRY
fxCloseHardware(void)
{
   if (glbGlideInitialized) {
      if (glbTotNumCtx == 0) {
	 /* [retro3dfx] Keep Glide INITIALIZED across a context destroy by default.
	  * A game's in-engine resolution change (idTech `vid_restart`) destroys the
	  * GL context and immediately recreates it at the new mode. The stock path
	  * did grSstWinClose -> grGlideShutdown -> grGlideInit -> grSstWinOpen(newRes)
	  * — a full Glide teardown+reinit with a hardware mode-change mid-flight,
	  * which WEDGES the Voodoo3 board and hangs the whole box (see
	  * DEBUGGING-NOTES 2026-07-20). Leaving Glide initialized turns the switch
	  * into the far less disruptive grSstWinClose -> grSstWinOpen(newRes). The
	  * board is still released by grSstWinClose, and the process teardown (atexit
	  * cleangraphics / OS) reclaims Glide on final exit. FX_GLIDE_SHUTDOWN=1
	  * restores the old shutdown-on-last-context behaviour for A/B testing. */
	 if (glbProcessExiting || getenv("FX_GLIDE_SHUTDOWN")) {
	    rgl_log("fxCloseHardware: grGlideShutdown()");
	    rgl_sync("fxCloseHardware: grGlideShutdown ->");
	    grGlideShutdown();
	    rgl_sync("fxCloseHardware: grGlideShutdown returned");
	    rgl_log("fxCloseHardware: grGlideShutdown returned");
	    glbGlideInitialized = 0;
	 }
      }
   }
}


#else


/*
 * Need this to provide at least one external definition.
 */
extern int gl_fx_dummy_function_api(void);
int
gl_fx_dummy_function_api(void)
{
   return 0;
}

#endif /* FX */
