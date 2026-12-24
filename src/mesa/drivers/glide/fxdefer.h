/*
 * fxdefer.h - [retro3dfx 0.1.108-defer candidate] RETROGL_DEFER=<bytes>, lever D
 * (retro-agent voodoo-cleanroom/vcr-kmd/evidence/perf_1223/rtlevers/interleave/
 * README.md, "Call deferral" and "Build plan" D1): at the end of a large draw
 * the ICD holds its last Glide draw calls, at least <bytes> of expected
 * packets, and makes them just before its next Glide call - so the bus drains
 * them while the CPU does the next draw's setup, where it idles today. The
 * triangle stream is unchanged; only the calls move (and a long list call is
 * split in two, so that only its tail is held).
 *
 * Unset or 0 = off, which never holds anything: every macro below then costs
 * one load and one untaken branch, and no Glide call changes. 940 = on.
 *
 * THE GATE. This header is included at the end of fxg.h, so every ICD file
 * that calls Glide sees it. For each Glide function the ICD imports it
 * defines a function-like macro of the same name that first makes whatever
 * is held (fxdf_flush_site), then calls the import: a macro does not expand
 * again inside its own replacement, so the inner name is the real function.
 * The delay line itself (fxtris.c) makes its held calls as
 * (grDrawVertexArray)(...) and (grDrawTriangle)(...): a name in parentheses
 * is no macro call. Extension calls go through fxMesa->Glide's pointers,
 * which fxdf_hook_ext() (fxtris.c) points at flushing thunks while the switch
 * is on (and at the TEST_WHITE rewrites below while that knob is on); with
 * both off the pointers are left alone. The three gu* fog-table helpers
 * compute a table in memory and send nothing: they are not gated.
 * retro-agent tests/python/test_icd_defer_source.py holds every Glide name
 * the ICD imports to this list, and every direct call site in the driver to
 * it or to its reviewed list.
 *
 * THE TEST KNOBS (bytes/README.md "Next step"; environment only, never a
 * default, a registry value or a launcher setting; the pictures are wrong on
 * purpose - they measure the byte slope of the vertex packet):
 *   RETROGL_TEST_WDEPTH=1  the depth buffer in W mode where the ICD sets Z
 *                          mode (fxdd.c fxDDInitFxMesaContext), with no
 *                          emulation: Glide then sends no Z word;
 *   RETROGL_TEST_WHITE=1   constant white colour and alpha in every combine
 *                          (the classic and the COMBINE-extension calls, and
 *                          every constant colour white): Glide then sends no
 *                          PARGB word.
 * Our own code (MIT, as the ICD). No Glide source is copied here.
 */
#ifndef FXDEFER_H
#define FXDEFER_H

/* the kinds of site a flush comes from (FX_PROFILE's DEFER line, the totals
 * at context destruction) */
enum {
   FXDF_K_PIPE,     /* fxRunPipeline's entry: the next draw's work */
   FXDF_K_STATE,    /* a state call */
   FXDF_K_DRAW,     /* a draw call that is not held */
   FXDF_K_CLEAR,    /* grBufferClear */
   FXDF_K_SWAP,     /* grBufferSwap */
   FXDF_K_LFB,      /* an LFB lock, unlock, region read (glReadPixels) or write format */
   FXDF_K_TEXDL,    /* a texture level, palette or NCC table download */
   FXDF_K_FLUSH,    /* glFinish (fxDDFinish's grFlush) and glFlush (fxDDFlush, no Glide call) */
   FXDF_K_CTX,      /* make-current, destroy, open, close, select, get/set state */
   FXDF_K_QUERY,    /* grGet, grGetString, a texture memory query */
   FXDF_K_FULL,     /* the line's own store was full */
   FXDF_NKINDS
};
/* an extension call through fxMesa->Glide counts under its own kind
 * (grBufferClearExt a clear, grTexDownloadTableExt a download, ...) */

extern int fxdf_n;          /* calls held now: 0 = nothing (the gate's one test) */
extern int fxdf_flushing;   /* 1 while the line makes its own calls (the debug build checks it) */
extern int fxdf_budget;     /* RETROGL_DEFER bytes, 0 = off */
extern int fxdf_white;      /* RETROGL_TEST_WHITE=1 */
extern int fxdf_wdepth;     /* RETROGL_TEST_WDEPTH=1 */
extern void fxdf_read_switches(void);                 /* once a process */
extern void fxdf_flush_site(int kind);                /* the gate's flush */
extern void fxdf_flush_ctx(void);                     /* make-current, destroy */
extern void fxdf_layout_note(unsigned param, unsigned mode);
extern void fxdf_reset_note(unsigned what);
struct tdfx_glide;
extern void fxdf_hook_ext(struct tdfx_glide *g);      /* fxglidew.c, after tdfx_hook_glide */
extern void fxdf_prof_report(unsigned long frames);   /* FX_PROFILE, fxapi.c */
extern void fxdf_log_totals(void);                    /* context destruction, fxapi.c */
extern void fxb0_emit_add(unsigned long long cyc);    /* FX_PROFILE, fxvb.c */

/* The gate and the knobs' rewrites below are compiled out under the
 * FX_TRAP_GLIDE trace shim, whose own macros take these names; the switches
 * then read as off (fxtris.c fxdf_read_switches). */
#if !FX_TRAP_GLIDE

#define FXDF_GATE(k) ((void) (fxdf_n ? (fxdf_flush_site(k), 0) : 0))

/* TEST_WHITE: the classic combines' iterated sources become the constant one,
 * and every constant colour is white (one evaluation of each argument) */
static __inline__ GrCombineLocal_t
fxdf_wl(GrCombineLocal_t l)
{
   return (fxdf_white && l == GR_COMBINE_LOCAL_ITERATED) ? GR_COMBINE_LOCAL_CONSTANT : l;
}
static __inline__ GrCombineOther_t
fxdf_wo(GrCombineOther_t o)
{
   return (fxdf_white && o == GR_COMBINE_OTHER_ITERATED) ? GR_COMBINE_OTHER_CONSTANT : o;
}
static __inline__ GrColor_t
fxdf_wc(GrColor_t c)
{
   return fxdf_white ? (GrColor_t) 0xffffffff : c;
}

/* ---- the gate: the 64 grFoo the ICD imports from glide3x.dll ---- */
/* draws (a held draw is made as (grDrawVertexArray)/(grDrawTriangle) instead) */
#define grAADrawTriangle(...)            (FXDF_GATE(FXDF_K_DRAW), grAADrawTriangle(__VA_ARGS__))
#define grDrawLine(...)                  (FXDF_GATE(FXDF_K_DRAW), grDrawLine(__VA_ARGS__))
#define grDrawPoint(...)                 (FXDF_GATE(FXDF_K_DRAW), grDrawPoint(__VA_ARGS__))
#define grDrawTriangle(...)              (FXDF_GATE(FXDF_K_DRAW), grDrawTriangle(__VA_ARGS__))
#define grDrawVertexArray(...)           (FXDF_GATE(FXDF_K_DRAW), grDrawVertexArray(__VA_ARGS__))
#define grDrawVertexArrayContiguous(...) (FXDF_GATE(FXDF_K_DRAW), grDrawVertexArrayContiguous(__VA_ARGS__))
/* the frame */
#define grBufferClear(...)               (FXDF_GATE(FXDF_K_CLEAR), grBufferClear(__VA_ARGS__))
#define grBufferSwap(...)                (FXDF_GATE(FXDF_K_SWAP), grBufferSwap(__VA_ARGS__))
#define grFlush(...)                     (FXDF_GATE(FXDF_K_FLUSH), grFlush(__VA_ARGS__))
/* the LFB */
#define grLfbLock(...)                   (FXDF_GATE(FXDF_K_LFB), grLfbLock(__VA_ARGS__))
#define grLfbReadRegion(...)             (FXDF_GATE(FXDF_K_LFB), grLfbReadRegion(__VA_ARGS__))
#define grLfbUnlock(...)                 (FXDF_GATE(FXDF_K_LFB), grLfbUnlock(__VA_ARGS__))
#define grLfbWriteColorFormat(...)       (FXDF_GATE(FXDF_K_LFB), grLfbWriteColorFormat(__VA_ARGS__))
/* texture downloads */
#define grTexDownloadMipMapLevel(...)        (FXDF_GATE(FXDF_K_TEXDL), grTexDownloadMipMapLevel(__VA_ARGS__))
#define grTexDownloadMipMapLevelPartial(...) (FXDF_GATE(FXDF_K_TEXDL), grTexDownloadMipMapLevelPartial(__VA_ARGS__))
#define grTexDownloadTable(...)          (FXDF_GATE(FXDF_K_TEXDL), grTexDownloadTable(__VA_ARGS__))
#define grTexDownloadTablePartial(...)   (FXDF_GATE(FXDF_K_TEXDL), grTexDownloadTablePartial(__VA_ARGS__))
#define grTexNCCTable(...)               (FXDF_GATE(FXDF_K_TEXDL), grTexNCCTable(__VA_ARGS__))
/* the context */
#define grErrorSetCallback(...)          (FXDF_GATE(FXDF_K_CTX), grErrorSetCallback(__VA_ARGS__))
#define grGlideGetState(...)             (FXDF_GATE(FXDF_K_CTX), grGlideGetState(__VA_ARGS__))
#define grGlideInit(...)                 (FXDF_GATE(FXDF_K_CTX), grGlideInit(__VA_ARGS__))
#define grGlideSetState(...)             (FXDF_GATE(FXDF_K_CTX), grGlideSetState(__VA_ARGS__))
#define grGlideShutdown(...)             (FXDF_GATE(FXDF_K_CTX), grGlideShutdown(__VA_ARGS__))
#define grReset(w)                       (FXDF_GATE(FXDF_K_CTX), fxdf_reset_note(w), grReset(w))
#define grSelectContext(...)             (FXDF_GATE(FXDF_K_CTX), grSelectContext(__VA_ARGS__))
#define grSstSelect(...)                 (FXDF_GATE(FXDF_K_CTX), grSstSelect(__VA_ARGS__))
#define grSstWinClose(...)               (FXDF_GATE(FXDF_K_CTX), grSstWinClose(__VA_ARGS__))
#define grSstWinOpen(...)                (FXDF_GATE(FXDF_K_CTX), grSstWinOpen(__VA_ARGS__))
/* queries */
#define grGet(...)                       (FXDF_GATE(FXDF_K_QUERY), grGet(__VA_ARGS__))
#define grGetProcAddress(...)            (FXDF_GATE(FXDF_K_QUERY), grGetProcAddress(__VA_ARGS__))
#define grGetString(...)                 (FXDF_GATE(FXDF_K_QUERY), grGetString(__VA_ARGS__))
#define grQueryResolutions(...)          (FXDF_GATE(FXDF_K_QUERY), grQueryResolutions(__VA_ARGS__))
#define grTexMaxAddress(...)             (FXDF_GATE(FXDF_K_QUERY), grTexMaxAddress(__VA_ARGS__))
#define grTexMinAddress(...)             (FXDF_GATE(FXDF_K_QUERY), grTexMinAddress(__VA_ARGS__))
#define grTexTextureMemRequired(...)     (FXDF_GATE(FXDF_K_QUERY), grTexTextureMemRequired(__VA_ARGS__))
/* state */
#define grAlphaBlendFunction(...)        (FXDF_GATE(FXDF_K_STATE), grAlphaBlendFunction(__VA_ARGS__))
#define grAlphaTestFunction(...)         (FXDF_GATE(FXDF_K_STATE), grAlphaTestFunction(__VA_ARGS__))
#define grAlphaTestReferenceValue(...)   (FXDF_GATE(FXDF_K_STATE), grAlphaTestReferenceValue(__VA_ARGS__))
#define grClipWindow(...)                (FXDF_GATE(FXDF_K_STATE), grClipWindow(__VA_ARGS__))
#define grColorMask(...)                 (FXDF_GATE(FXDF_K_STATE), grColorMask(__VA_ARGS__))
#define grCoordinateSpace(...)           (FXDF_GATE(FXDF_K_STATE), grCoordinateSpace(__VA_ARGS__))
#define grCullMode(...)                  (FXDF_GATE(FXDF_K_STATE), grCullMode(__VA_ARGS__))
#define grDepthBiasLevel(...)            (FXDF_GATE(FXDF_K_STATE), grDepthBiasLevel(__VA_ARGS__))
#define grDepthBufferFunction(...)       (FXDF_GATE(FXDF_K_STATE), grDepthBufferFunction(__VA_ARGS__))
#define grDepthBufferMode(...)           (FXDF_GATE(FXDF_K_STATE), grDepthBufferMode(__VA_ARGS__))
#define grDepthMask(...)                 (FXDF_GATE(FXDF_K_STATE), grDepthMask(__VA_ARGS__))
#define grDisable(...)                   (FXDF_GATE(FXDF_K_STATE), grDisable(__VA_ARGS__))
#define grDitherMode(...)                (FXDF_GATE(FXDF_K_STATE), grDitherMode(__VA_ARGS__))
#define grEnable(...)                    (FXDF_GATE(FXDF_K_STATE), grEnable(__VA_ARGS__))
#define grFogColorValue(...)             (FXDF_GATE(FXDF_K_STATE), grFogColorValue(__VA_ARGS__))
#define grFogMode(...)                   (FXDF_GATE(FXDF_K_STATE), grFogMode(__VA_ARGS__))
#define grFogTable(...)                  (FXDF_GATE(FXDF_K_STATE), grFogTable(__VA_ARGS__))
#define grLoadGammaTable(...)            (FXDF_GATE(FXDF_K_STATE), grLoadGammaTable(__VA_ARGS__))
#define grRenderBuffer(...)              (FXDF_GATE(FXDF_K_STATE), grRenderBuffer(__VA_ARGS__))
#define grTexClampMode(...)              (FXDF_GATE(FXDF_K_STATE), grTexClampMode(__VA_ARGS__))
#define grTexCombine(...)                (FXDF_GATE(FXDF_K_STATE), grTexCombine(__VA_ARGS__))
#define grTexFilterMode(...)             (FXDF_GATE(FXDF_K_STATE), grTexFilterMode(__VA_ARGS__))
#define grTexLodBiasValue(...)           (FXDF_GATE(FXDF_K_STATE), grTexLodBiasValue(__VA_ARGS__))
#define grTexMipMapMode(...)             (FXDF_GATE(FXDF_K_STATE), grTexMipMapMode(__VA_ARGS__))
#define grTexSource(...)                 (FXDF_GATE(FXDF_K_STATE), grTexSource(__VA_ARGS__))
/* the layout also sizes the line's expected packets */
#define grVertexLayout(p, o, m) \
   (FXDF_GATE(FXDF_K_STATE), fxdf_layout_note((p), (m)), grVertexLayout((p), (o), (m)))
/* TEST_WHITE's three classic calls */
#define grColorCombine(f, fa, l, o, inv) \
   (FXDF_GATE(FXDF_K_STATE), grColorCombine((f), (fa), fxdf_wl(l), fxdf_wo(o), (inv)))
#define grAlphaCombine(f, fa, l, o, inv) \
   (FXDF_GATE(FXDF_K_STATE), grAlphaCombine((f), (fa), fxdf_wl(l), fxdf_wo(o), (inv)))
#define grConstantColorValue(c) \
   (FXDF_GATE(FXDF_K_STATE), grConstantColorValue(fxdf_wc(c)))

#else  /* FX_TRAP_GLIDE */

#define FXDF_GATE(k) ((void) 0)

#endif /* !FX_TRAP_GLIDE */

#endif /* FXDEFER_H */
