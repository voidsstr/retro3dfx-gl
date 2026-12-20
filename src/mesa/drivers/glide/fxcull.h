/* fxcull.h - [retro3dfx 0.1.101 candidate] RETROGL_CULL: drop a back face in
 * the ICD instead of in Glide's triangle setup.
 *
 * WHY: Wicked3D GL beats us by ~1.4 ms a frame in RtCW at 1024x768x16 on the
 * V5 6000. Counted by one Glide build (retro-agent voodoo-cleanroom/vcr-kmd/
 * evidence/perf_1219/rtcw), it sends 7356 front faces a frame and Glide culls
 * none; we send all 9693 through grDrawVertexArray and Glide's setup discards
 * 2302 of them, 2275 as back faces. Each one still costs a pointer push, a
 * trip through the array loop and the setup's own area test.
 *
 * EXACTLY GLIDE'S ANSWER, NEVER MORE: Glide (gxdraw.c _grTriCull) culls when
 *    area = (xa - xb) * (yb - yc) - (xb - xc) * (ya - yb)
 * is negative under GR_CULL_NEGATIVE, positive under GR_CULL_POSITIVE, and
 * drops a zero area always. The ICD is built with -ffast-math and SSE, Glide
 * with x87, so the two can round a near-zero area to different signs. A
 * triangle is therefore dropped here only when its area is clearly on the
 * culled side - |area| above 2^-16 of the size of its two products, far past
 * any rounding of either build - and everything else goes to Glide, which
 * decides as before. What this drops is a subset of what Glide drops, so the
 * picture cannot change.
 *
 * Opt-in (fxdoom3.h fxdm_offon: only an on word turns it on).
 */
#ifndef FXCULL_H
#define FXCULL_H

/* Glide's GrCullMode_t values (glide.h) - repeated so a host test can include
 * this file without the Glide headers */
#define FXCULL_DISABLE  0   /* GR_CULL_DISABLE */
#define FXCULL_NEGATIVE 1   /* GR_CULL_NEGATIVE */
#define FXCULL_POSITIVE 2   /* GR_CULL_POSITIVE */

/* 1 = Glide would cull this triangle and the sign is beyond doubt; 0 = draw it
 * (or let Glide decide). a/b/c point at each vertex's x, y (window floats,
 * GrVertex offset 0). */
static __inline int
fxcull_drop(const float *a, const float *b, const float *c, int mode)
{
   const float dxAB = a[0] - b[0], dxBC = b[0] - c[0];
   const float dyAB = a[1] - b[1], dyBC = b[1] - c[1];
   const float p = dxAB * dyBC, q = dxBC * dyAB;
   const float area = p - q;
   const float tol = ((p < 0.0f ? -p : p) + (q < 0.0f ? -q : q)) * (1.0f / 65536.0f);

   if (mode == FXCULL_NEGATIVE)
      return area < -tol;
   if (mode == FXCULL_POSITIVE)
      return area > tol;
   return 0;
}

#endif /* FXCULL_H */
