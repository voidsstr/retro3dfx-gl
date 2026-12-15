/* fxstrips.c - [retro3dfx 0.1.87] RETROGL_STRIPS: shared-vertex submission
 * for indexed triangle lists.
 *
 * fxstrips.h has the what and the why. In short: each chunk of a
 * glDrawElements(GL_TRIANGLES) list is classified (fxs_classify: may this
 * triangle share vertices without changing what is culled?), turned into
 * strips, fans and independent triangles (fxs_build: the same triangles, in
 * the same order, with the same winding) and handed to Glide one run per
 * grDrawVertexArray call. RETROGL_STRIPS=1 is for measurement only: its
 * pixels can differ from off (fxstrips.h, THE TWO MODES).
 *
 * OFF MEANS OFF. fxDDInitTriFuncs (fxtris.c) installs
 * fx_render_triangles_elts_batched at the first context as always, then asks
 * fxStripsInit() and puts fxStripsRenderTriangles in its place only when
 * RETROGL_STRIPS is exactly "1" or "2". Unset, the default renderer stays in
 * the table and no code in this file ever runs again: no branch is added to
 * any per-primitive path.
 * This file is its own translation unit so that no other function's CODE
 * changes: against 0.1.86, with addresses masked, only fxDDInitTriFuncs
 * differs. The LAYOUT is not kept: fxDDInitTriFuncs grew, so every object
 * linked after fxtris.o (fxvb.o's per-vertex emitters among them) sits 0x20
 * bytes later, and the CRT after this file further still. A baseline for a
 * RETROGL_STRIPS A/B is therefore this DLL with the variable unset - never
 * 0.1.86's numbers.
 *
 * Thread safety: as fxtris.c's batched renderer - static scratch buffers,
 * one rendering thread.
 */

#include "glheader.h"

#ifdef FX

#include "mtypes.h"
#include "tnl/t_context.h"

#include "fxdrv.h"
#include "fxstrips.h"

typedef char fxs_glide_abi_check[(FXS_STRIP == GR_TRIANGLE_STRIP &&
                                  FXS_FAN == GR_TRIANGLE_FAN &&
                                  FXS_TRIS == GR_TRIANGLES &&
                                  FXS_CULL_NONE == GR_CULL_DISABLE &&
                                  FXS_CULL_NEG == GR_CULL_NEGATIVE &&
                                  FXS_CULL_POS == GR_CULL_POSITIVE) ? 1 : -1];

/* triangles per classify / build / submit pass: 256, so that no
 * grDrawVertexArray call carries more than 768 vertices - fxtris.c's
 * FX_ELT_CHUNK, the batched renderer's limit (a run cannot cross a pass) */
#define FXS_CHUNK  256
#define FXS_REPORT 500    /* swaps between two C:\retrogl.log lines       */

static int           fxs_mode;                 /* FXS_MODE_*, read once    */
static int           fxs_logging;              /* RETROGL_STRIPS_LOG != "0" */
static void        (*fxs_render_primitive)( GLcontext *, GLenum );
static unsigned char fxs_cls[FXS_CHUNK];
static unsigned char fxs_lnk[FXS_CHUNK];
static unsigned int  fxs_nxt[FXS_CHUNK];
static unsigned char fxs_kind[FXS_CHUNK];
static unsigned int  fxs_len[FXS_CHUNK];
static unsigned int  fxs_vtx[3 * FXS_CHUNK];
static void         *fxs_ptrs[3 * FXS_CHUNK];

extern unsigned long rgl_swaps;   /* fxwgl.c: wglSwapBuffers calls so far */

/* THE CULL MODE THE RUNS RELY ON. FXS_DROP leaves a triangle out on the
 * strength of the ICD's copy, fxMesa->cullMode, which fxSetupCull pushes to
 * Glide only when it changes. Two things can leave Glide culling with another
 * mode than that copy:
 *   - a grCullMode that arrives while a fullscreen Glide context is lost is
 *     dropped: the h5 Glide is built with GLIDE_ALT_TAB, and its
 *     GR_BEGIN_NOFIFOCHECK returns before cull_mode is stored;
 *   - fxMesaMakeCurrent's grGlideSetState restores a context's saved state.
 * Today's path then culls with Glide's mode while FXS_DROP would follow the
 * copy. So the strips path asserts the copy to Glide itself, before it
 * classifies: at its first draw of every frame, and whenever the context or
 * the mode is not the one it last asserted. Glide then culls - in its
 * software cull and in the setup unit - with the mode the classifier used.
 * Where Glide had been left with another mode, the strips path therefore
 * culls with the ICD's (the GL state's) and today's path with the stale one:
 * it differs from today only where today is wrong, and a change behind the
 * ICD's back in the middle of a frame is put right at the next frame's first
 * strips draw. On the h5 grCullMode writes no register (it only rebuilds the
 * packet-3 headers), so a redundant call puts nothing in the command FIFO;
 * a steady frame makes one call, at its first strips draw. */
static fxMesaContext fxs_cull_ctx;             /* NULL: none asserted yet  */
static GrContext_t   fxs_cull_glide;
static GrCullMode_t  fxs_cull_mode;
static unsigned long fxs_cull_frame;

/* what the runs did since the last report - the numbers a RETROGL_STRIPS
 * A/B needs: how much of the command stream the sharing saved. 32-bit, like
 * unsigned long on the ICD's i686 build; fxs_tenths()/fxs_percent() take the
 * products in 64 bits. */
static struct {
   unsigned long swaps0;
   unsigned int tris, dropped, alone, indep;
   unsigned int strip_tris, fan_tris, strip_runs, fan_runs;
   unsigned int run_verts, run_packets, calls, exact;
} fxs_sum;

static void
fxs_log(const char *fmt, ...)
{
   /* one appended, closed line, like fxrlog.h's rgl_log (RGL_LOGFILE) */
   va_list ap;
   FILE *f = fopen("C:\\retrogl.log", "a");
   if (!f)
      return;
   va_start(ap, fmt);
   vfprintf(f, fmt, ap);
   va_end(ap);
   fputc('\n', f);
   fflush(f);
   fclose(f);
}

/* a per-frame average to one decimal: "%u.%u" from fxs_tenths() */
#define FXS_PF(n)  fxs_tenths((n), fr) / 10u, fxs_tenths((n), fr) % 10u

/* per frame, averaged over the whole frames since the last line (the counts
 * stop at the swap that makes the line due: it is written at the next
 * frame's first strips draw, before that draw is counted):
 *   tris        triangles that came through glDrawElements(GL_TRIANGLES)
 *   culled      left out here (FXS_DROP): today Glide's software cull drops
 *               them before they reach the FIFO
 *   strips/fans triangles drawn in shared-vertex runs, and the runs
 *   independent sent as today (FXS_ALONE, or no neighbour to share with)
 *   FIFO vertices saved: 3 per shared triangle minus the runs' vertices -
 *               exactly what the command FIFO does not carry; "of <= N" is
 *               what today's path would put there at most
 *   headers saved: today one packet-3 header per triangle, a run one per
 *               15 vertices
 *   windows as today: triangles the setup unit receives exactly as it does
 *               today (same vertex order, parity 0) */
static void
fxs_report( void )
{
   const unsigned int fr = (unsigned int) (rgl_swaps - fxs_sum.swaps0);
   const unsigned int shared = fxs_sum.strip_tris + fxs_sum.fan_tris;
   const unsigned int saved = 3u * shared - fxs_sum.run_verts;
   const unsigned int drawn = fxs_sum.tris - fxs_sum.dropped;
   const unsigned int most = 3u * drawn;

   if (fr) {
      fxs_log("STRIPS mode=%d over %u frames, per frame: %u.%u tris -> "
              "%u.%u culled in the ICD, %u.%u in %u.%u strips, %u.%u in "
              "%u.%u fans, %u.%u independent (%u.%u thin/degenerate); "
              "%u.%u grDrawVertexArray calls; FIFO vertices saved %u.%u of "
              "<= %u.%u (%u%%), packet headers saved %u.%u; windows as "
              "today %u%%",
              fxs_mode, fr, FXS_PF(fxs_sum.tris), FXS_PF(fxs_sum.dropped),
              FXS_PF(fxs_sum.strip_tris), FXS_PF(fxs_sum.strip_runs),
              FXS_PF(fxs_sum.fan_tris), FXS_PF(fxs_sum.fan_runs),
              FXS_PF(fxs_sum.indep), FXS_PF(fxs_sum.alone),
              FXS_PF(fxs_sum.calls), FXS_PF(saved), FXS_PF(most),
              fxs_percent(saved, most, 0),
              FXS_PF(shared - fxs_sum.run_packets),
              fxs_percent(fxs_sum.exact, drawn, 100));
   }
   memset(&fxs_sum, 0, sizeof fxs_sum);
   fxs_sum.swaps0 = rgl_swaps;
}

/* fx_render_tab_elts[GL_TRIANGLES] when RETROGL_STRIPS is "1" or "2": the
 * same contract as fxtris.c's fx_render_triangles_elts_batched (elts
 * [start, count), whole triangles, no clipped vertex, render index 0) */
void
fxStripsRenderTriangles( GLcontext *ctx, GLuint start, GLuint count,
                         GLuint flags )
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GrVertex *vertptr = fxMesa->verts;
   const GLuint * const elt = TNL_CONTEXT(ctx)->vb.Elts;
   GLuint j = start;
   GLuint end = start + (count - start) / 3 * 3;
   GrCullMode_t cull;
   (void) flags;

   /* fxRenderPrimitive runs fxSetupCull when the raster primitive changes,
    * so the mode is read after it */
   fxs_render_primitive( ctx, GL_TRIANGLES );
   cull = fxMesa->cullMode;
   if (rgl_swaps != fxs_cull_frame || fxMesa != fxs_cull_ctx ||
       fxMesa->glideContext != fxs_cull_glide || cull != fxs_cull_mode) {
      /* the line is due once FXS_REPORT swaps have passed: written here,
       * at the next frame's first strips draw, before it is counted */
      if (fxs_logging && rgl_swaps - fxs_sum.swaps0 >= FXS_REPORT)
         fxs_report();
      grCullMode(cull);                  /* see THE CULL MODE, above */
      fxs_cull_frame = rgl_swaps;
      fxs_cull_ctx = fxMesa;
      fxs_cull_glide = fxMesa->glideContext;
      fxs_cull_mode = cull;
   }

   while (j < end) {
      const GLuint *idx = elt + j;
      GLuint ntri = (end - j) / 3, t, r, off = 0;
      fxs_stats st;

      if (ntri > FXS_CHUNK)
         ntri = FXS_CHUNK;
      for (t = 0; t < ntri; t++) {
         const GrVertex *a = vertptr + idx[3 * t];
         const GrVertex *b = vertptr + idx[3 * t + 1];
         const GrVertex *c = vertptr + idx[3 * t + 2];
         const int k = fxs_classify(a->x, a->y, b->x, b->y, c->x, c->y,
                                    (int) cull);
         fxs_cls[t] = (unsigned char) k;
         fxs_sum.alone += (k == FXS_ALONE);
      }
      fxs_build(idx, ntri, fxs_cls, fxs_mode, 3 * FXS_CHUNK,
                fxs_lnk, fxs_nxt, fxs_kind, fxs_len, fxs_vtx, &st);
      for (r = 0; r < st.runs; r++) {
         const GLuint n = fxs_len[r];
         GLuint i;
         for (i = 0; i < n; i++)
            fxs_ptrs[i] = vertptr + fxs_vtx[off + i];
         grDrawVertexArray(fxs_kind[r], n, fxs_ptrs);
         off += n;
      }
      fxs_sum.tris += ntri;
      fxs_sum.dropped += st.dropped;
      fxs_sum.indep += st.tris;
      fxs_sum.strip_tris += st.strip_tris;
      fxs_sum.fan_tris += st.fan_tris;
      fxs_sum.strip_runs += st.strip_runs;
      fxs_sum.fan_runs += st.fan_runs;
      fxs_sum.run_verts += st.strip_verts + st.fan_verts;
      fxs_sum.run_packets += st.packets - st.tris;
      fxs_sum.calls += st.runs;
      fxs_sum.exact += st.exact;
      j += 3 * ntri;
   }
}

/* fxDDInitTriFuncs, once, at the first context: read RETROGL_STRIPS and
 * RETROGL_STRIPS_LOG and return the mode (0 = off: leave the batched
 * renderer installed). render_primitive is fxtris.c's fxRenderPrimitive,
 * which this file cannot name (it is static there). */
int
fxStripsInit( void (*render_primitive)( GLcontext *, GLenum ) )
{
   static const char *const what[] = {
      "off",
      "strips and fans (GL winding) - MEASUREMENT ONLY, its pixels can "
      "differ from off",
      "fans whose windows are the triangles as given (bit-identical)"
   };
   const char *e = getenv("RETROGL_STRIPS");
   const char *lg = getenv("RETROGL_STRIPS_LOG");

   fxs_mode = fxs_mode_from_env(e);
   /* exactly "0": no STRIPS line every FXS_REPORT swaps (a timing run with
    * no file I/O in it); anything else, unset included: the lines */
   fxs_logging = !(lg && lg[0] == '0' && lg[1] == '\0');
   fxs_render_primitive = render_primitive;
   fxs_cull_ctx = NULL;
   memset(&fxs_sum, 0, sizeof fxs_sum);
   fxs_sum.swaps0 = rgl_swaps;
   if (e && *e && !(e[0] == '0' && e[1] == '\0'))
      fxs_log("STRIPS: RETROGL_STRIPS=%.16s -> %s%s", e, what[fxs_mode],
              fxs_mode == FXS_MODE_OFF
                 ? " (only \"1\" or \"2\" switch it on)"
                 : fxs_logging
                    ? "; a STRIPS line every 500 swaps (RETROGL_STRIPS_LOG=0: "
                      "none)"
                    : "; RETROGL_STRIPS_LOG=0: no STRIPS lines");
   return fxs_mode;
}

#else

/*
 * Need this to provide at least one external definition.
 */
extern int gl_fx_dummy_function_strips(void);
int
gl_fx_dummy_function_strips(void)
{
   return 0;
}

#endif /* FX */
