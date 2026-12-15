/* fxstrips.c - [retro3dfx 0.1.87] RETROGL_STRIPS: shared-vertex submission
 * for indexed triangle lists.
 *
 * fxstrips.h has the what and the why. In short: each chunk of a
 * glDrawElements(GL_TRIANGLES) list is classified (fxs_classify: may this
 * triangle share vertices without changing what is culled?), turned into
 * strips, fans and independent triangles (fxs_build: the same triangles, in
 * the same order, with the same winding) and handed to Glide one run per
 * grDrawVertexArray call.
 *
 * OFF MEANS OFF. This file is its own translation unit so that nothing that
 * was compiled before moves: fxtris.c changes in fxDDInitTriFuncs only - the
 * last function of fxtris.o - which, at the first context, after installing
 * fx_render_triangles_elts_batched as always, asks fxStripsInit() and puts
 * fxStripsRenderTriangles in its place only when RETROGL_STRIPS is exactly
 * "1" or "2". Unset, the default renderer stays in the table and no code in
 * this file ever runs again: no branch is added to any per-primitive path.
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
static void        (*fxs_render_primitive)( GLcontext *, GLenum );
static unsigned char fxs_cls[FXS_CHUNK];
static unsigned char fxs_lnk[FXS_CHUNK];
static unsigned int  fxs_nxt[FXS_CHUNK];
static unsigned char fxs_kind[FXS_CHUNK];
static unsigned int  fxs_len[FXS_CHUNK];
static unsigned int  fxs_vtx[3 * FXS_CHUNK];
static void         *fxs_ptrs[3 * FXS_CHUNK];

extern unsigned long rgl_swaps;   /* fxwgl.c: wglSwapBuffers calls so far */

/* what the runs did since the last report - the numbers a RETROGL_STRIPS
 * A/B needs: how much of the command stream the sharing saved */
static struct {
   unsigned long swaps0, tris, dropped, alone, indep;
   unsigned long strip_tris, fan_tris, strip_runs, fan_runs;
   unsigned long run_verts, run_packets, calls, exact;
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

/* per frame, averaged over the swaps since the last line:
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
   const unsigned long fr = rgl_swaps - fxs_sum.swaps0;
   const unsigned long shared = fxs_sum.strip_tris + fxs_sum.fan_tris;
   const unsigned long saved = 3 * shared - fxs_sum.run_verts;
   const unsigned long drawn = fxs_sum.tris - fxs_sum.dropped;
   const unsigned long most = 3 * drawn;

   if (fr) {
      fxs_log("STRIPS mode=%d over %lu frames, per frame: %lu tris -> "
              "%lu culled in the ICD, %lu in %lu strips, %lu in %lu fans, "
              "%lu independent (%lu thin/degenerate); %lu grDrawVertexArray "
              "calls; FIFO vertices saved %lu of <= %lu (%lu%%), packet "
              "headers saved %lu; windows as today %lu%%",
              fxs_mode, fr, fxs_sum.tris / fr, fxs_sum.dropped / fr,
              fxs_sum.strip_tris / fr, fxs_sum.strip_runs / fr,
              fxs_sum.fan_tris / fr, fxs_sum.fan_runs / fr,
              fxs_sum.indep / fr, fxs_sum.alone / fr, fxs_sum.calls / fr,
              saved / fr, most / fr, most ? (100 * saved) / most : 0,
              (shared - fxs_sum.run_packets) / fr,
              drawn ? (100 * fxs_sum.exact) / drawn : 100);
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
   (void) flags;

   fxs_render_primitive( ctx, GL_TRIANGLES );   /* fxRenderPrimitive */

   while (j < end) {
      const GLuint *idx = elt + j;
      /* the mode Glide culls with: fxSetupCull is the only grCullMode
       * caller and keeps fxMesa->cullMode equal to it */
      const int cull = (int) fxMesa->cullMode;
      GLuint ntri = (end - j) / 3, t, r, off = 0;
      fxs_stats st;

      if (ntri > FXS_CHUNK)
         ntri = FXS_CHUNK;
      for (t = 0; t < ntri; t++) {
         const GrVertex *a = vertptr + idx[3 * t];
         const GrVertex *b = vertptr + idx[3 * t + 1];
         const GrVertex *c = vertptr + idx[3 * t + 2];
         const int k = fxs_classify(a->x, a->y, b->x, b->y, c->x, c->y,
                                    cull);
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
   if (rgl_swaps - fxs_sum.swaps0 >= FXS_REPORT)
      fxs_report();
}

/* fxDDInitTriFuncs, once, at the first context: read RETROGL_STRIPS and
 * return the mode (0 = off: leave the batched renderer installed).
 * render_primitive is fxtris.c's fxRenderPrimitive, which this file cannot
 * name (it is static there). */
int
fxStripsInit( void (*render_primitive)( GLcontext *, GLenum ) )
{
   static const char *const what[] = {
      "off", "strips and fans (GL winding)",
      "fans whose windows are the triangles as given (bit-identical)"
   };
   const char *e = getenv("RETROGL_STRIPS");

   fxs_mode = fxs_mode_from_env(e);
   fxs_render_primitive = render_primitive;
   memset(&fxs_sum, 0, sizeof fxs_sum);
   fxs_sum.swaps0 = rgl_swaps;
   if (e && *e && !(e[0] == '0' && e[1] == '\0'))
      fxs_log("STRIPS: RETROGL_STRIPS=%.16s -> %s%s", e, what[fxs_mode],
              fxs_mode == FXS_MODE_OFF ? " (only \"1\" or \"2\" switch it on)"
                                       : "");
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
