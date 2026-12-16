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
 * \file t_array_api.c
 * \brief Vertex array API functions (glDrawArrays, etc)
 * \author Keith Whitwell
 */

#include "glheader.h"
#include "api_validate.h"
#include "context.h"
#include "imports.h"
#include "macros.h"
#include "mtypes.h"
#include "state.h"

#include "array_cache/acache.h"

#include "t_array_api.h"
#include "t_array_import.h"
#include "t_save_api.h"
#include "t_context.h"
#include "t_pipeline.h"

static void fallback_drawarrays( GLcontext *ctx, GLenum mode, GLint start,
				 GLsizei count )
{
   GLint i;

   assert(!ctx->CompileFlag);
   assert(ctx->Driver.CurrentExecPrimitive == GL_POLYGON+1);

   GL_CALL(Begin)(mode);
   for (i = 0; i < count; i++) 
       GL_CALL(ArrayElement)( start + i );
   GL_CALL(End)();
}


static void fallback_drawelements( GLcontext *ctx, GLenum mode, GLsizei count,
				   const GLuint *indices)
{
   GLint i;

   assert(!ctx->CompileFlag);
   assert(ctx->Driver.CurrentExecPrimitive == GL_POLYGON+1);

   /* Here, indices will already reflect the buffer object if active */

   GL_CALL(Begin)(mode);
   for (i = 0 ; i < count ; i++) {
      GL_CALL(ArrayElement)( indices[i] );
   }
   GL_CALL(End)();
}


/* =====================================================================
 * [retro3dfx 0.1.94] RETROGL_TNL_REUSE (t_reuse.h: the reasoning, the key,
 * the decisions): the transformed positions of one draw reused by the next
 * draw that transforms the same vertices the same way - DOOM 3's two or three
 * light-interaction passes of a surface (research voodoo-cleanroom/docs/
 * research/doom3-v5/ r07 T4a, r14). Each array path below ARMS the pipeline
 * run it makes with a key describing its position input (a buffer object's
 * array, its data generation, the VB's first vertex and count, or a gathered
 * source-index list) and the transform; the vertex stage (t_vb_vertex.c)
 * compares it with what its store holds. A locked range (Mesa's own replay),
 * a vertex program, or positions in client memory are never keyed. Off (the
 * default) nothing here runs: every call site tests tnl_reuse_mode first.
 * ===================================================================== */
int tnl_reuse_mode = -1;                /* set by the driver (fx: RETROGL_TNL_REUSE,
                                         * read with its other switches at the first
                                         * board open, t_reuse.h tnlr_active); <= 0 off -
                                         * a driver that never sets it never gets it.
                                         * The counters are per context: TNLcontext
                                         * reuse_n */

/* the FPU controls the transform and the clip test run under: they are inputs */
static void
tnlr_fpenv(GLuint *x87, GLuint *sse)
{
   *x87 = 0;
   *sse = 0;
#if defined(__GNUC__) && (defined(__i386__) || defined(__x86_64__))
   {
      unsigned short cw = 0;
      __asm__ __volatile__ ("fnstcw %0" : "=m" (cw));
      *x87 = cw;
   }
#if defined(__SSE__)
   {
      unsigned int csr = 0;
      __asm__ __volatile__ ("stmxcsr %0" : "=m" (csr));
      *sse = csr;
   }
#endif
#endif
}

/* Arm the pipeline run this draw is about to make with its key. pos = the
 * position array as the GL state has it (before a rebase or a gather swapped
 * it), first = the VB's first vertex in that array, src = the gathered
 * source-index list (NULL: the VB is the contiguous vertices [first, first +
 * count)). The VB is bound: tnl->vb.Count is this draw's. */
static void
tnlr_arm(GLcontext *ctx, const struct gl_client_array *pos, GLuint first,
         const GLuint *src)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct tnlr_pending *p = &tnl->reuse;
   const struct gl_buffer_object *b;
   GLuint x87, sse;
   int why;

   p->armed = 0;
   if (!pos)
      return;                     /* a locked range: Mesa's own replay */
   b = pos->BufferObj;
   why = tnlr_nokey(tnl_reuse_mode, ctx->Array.LockCount != 0,
                    ctx->VertexProgram._Enabled, pos->Enabled,
                    b ? b->Name : 0, b && b->Pointer != NULL,
                    tnl->vb.Count, tnl->vb.Size);
   if (why) {
      tnl->reuse_n[why == TNLR_NOKEY_CLIENT ? TNLR_N_CLIENT : TNLR_N_OTHER]++;
      return;
   }
   tnlr_key_clear(&p->key);
   tnlr_key_source(&p->key, b, b->Data, b->Name, b->RetroGen, pos->Ptr,
                   (GLuint) pos->StrideB, (GLuint) pos->Size, pos->Type,
                   first, tnl->vb.Count, src != NULL);
   tnlr_fpenv(&x87, &sse);
   tnlr_key_transform(&p->key, ctx->_ModelProjectMatrix.m,
                      (GLuint) ctx->_ModelProjectMatrix.type,
                      ctx->_NeedEyeCoords != 0,
                      ctx->ModelviewMatrixStack.Top->m,
                      (GLuint) ctx->ModelviewMatrixStack.Top->type,
                      tnl->NeedNdcCoords != 0, ctx->Transform.ClipPlanesEnabled,
                      (const float (*)[4]) ctx->Transform._ClipUserPlane,
                      ctx->Viewport._WindowMap.m, ctx->RenderMode, x87, sse);
   p->src = src;
   p->armed = 1;
   tnl->reuse_n[TNLR_N_ARMED]++;
}


/* Note this function no longer takes a 'start' value, the range is
 * assumed to start at zero.  The old trick of subtracting 'start'
 * from each index won't work if the indices are not in writeable
 * memory.
 * [retro3dfx 0.1.94] pos/first/src: what RETROGL_TNL_REUSE keys the run on
 * (tnlr_arm); pos = NULL for a locked range.
 */
static void _tnl_draw_range_elements( GLcontext *ctx, GLenum mode,
				      GLuint max_index,
				      GLsizei index_count, GLuint *indices,
				      const struct gl_client_array *pos,
				      GLuint first, const GLuint *src )

{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct tnl_prim prim;
   FLUSH_CURRENT( ctx, 0 );
   
   if (tnl->pipeline.build_state_changes)
      _tnl_validate_pipeline( ctx );

   _tnl_vb_bind_arrays( ctx, 0, max_index );

   tnl->vb.Primitive = &prim;
   tnl->vb.Primitive[0].mode = mode | PRIM_BEGIN | PRIM_END;
   tnl->vb.Primitive[0].start = 0;
   tnl->vb.Primitive[0].count = index_count;
   tnl->vb.PrimitiveCount = 1;

   tnl->vb.Elts = (GLuint *)indices;

   if (ctx->Array.LockCount)
      tnl->Driver.RunPipeline( ctx );
   else {
      /* The lower 16 bits represent the conventional arrays while the
       * upper 16 bits represent the generic arrays.  OR those bits
       * together to indicate which vertex attribs are in effect.
       */
      GLuint enabledArrays = ctx->Array._Enabled | (ctx->Array._Enabled >> 16);
      /* Note that arrays may have changed before/after execution.
       */
      tnl->pipeline.run_input_changes |= enabledArrays & 0xffff;
      if (tnl_reuse_mode > 0)
         tnlr_arm(ctx, pos, first, src);
      tnl->Driver.RunPipeline( ctx );
      if (tnl_reuse_mode > 0)
         tnl->reuse.armed = 0;
      tnl->pipeline.run_input_changes |= enabledArrays & 0xffff;
   }
}



/**
 * Called via the GL API dispatcher.
 */
void GLAPIENTRY
_tnl_DrawArrays(GLenum mode, GLint start, GLsizei count)
{
   GET_CURRENT_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   GLuint thresh = (ctx->Driver.NeedFlush & FLUSH_STORED_VERTICES) ? 30 : 10;
   GLuint enabledArrays;
   
   if (MESA_VERBOSE & VERBOSE_API)
      _mesa_debug(NULL, "_tnl_DrawArrays %d %d\n", start, count); 
   
   /* Check arguments, etc.
    */
   if (!_mesa_validate_DrawArrays( ctx, mode, start, count ))
      return;

   if (tnl->pipeline.build_state_changes)
      _tnl_validate_pipeline( ctx );

   assert(!ctx->CompileFlag);

   if (!ctx->Array.LockCount && (GLuint) count < thresh) {
      /* Small primitives: attempt to share a vb (at the expense of
       * using the immediate interface).
      */
      fallback_drawarrays( ctx, mode, start, count );
   } 
   else if (start >= (GLint) ctx->Array.LockFirst &&
	    start + count <= (GLint)(ctx->Array.LockFirst + ctx->Array.LockCount)) {
      
      struct tnl_prim prim;

      /* Locked primitives which can fit in a single vertex buffer:
       */
      FLUSH_CURRENT( ctx, 0 );

      /* Locked drawarrays.  Reuse any previously transformed data.
       */
      _tnl_vb_bind_arrays( ctx, ctx->Array.LockFirst, 
			   ctx->Array.LockFirst + ctx->Array.LockCount );

      tnl->vb.Primitive = &prim;
      tnl->vb.Primitive[0].mode = mode | PRIM_BEGIN | PRIM_END;
      tnl->vb.Primitive[0].start = start;
      tnl->vb.Primitive[0].count = count;
      tnl->vb.PrimitiveCount = 1;

      tnl->Driver.RunPipeline( ctx );
   } 
   else {
      int bufsz = 256;		/* Use a small buffer for cache goodness */
      int j, nr;
      int minimum, modulo, skip;

      /* Large primitives requiring decomposition to multiple vertex
       * buffers:
       */
      switch (mode) {
      case GL_POINTS:
	 minimum = 0;
	 modulo = 1;
	 skip = 0;
	 break;
      case GL_LINES:
	 minimum = 1;
	 modulo = 2;
	 skip = 1;
	 break;
      case GL_LINE_STRIP:
	 minimum = 1;
	 modulo = 1;
	 skip = 0;
	 break;
      case GL_TRIANGLES:
	 minimum = 2;
	 modulo = 3;
	 skip = 2;
	 break;
      case GL_TRIANGLE_STRIP:
	 minimum = 2;
	 modulo = 1;
	 skip = 0;
	 break;
      case GL_QUADS:
	 minimum = 3;
	 modulo = 4;
	 skip = 3;
	 break;
      case GL_QUAD_STRIP:
	 minimum = 3;
	 modulo = 2;
	 skip = 0;
	 break;
      case GL_LINE_LOOP:
      case GL_TRIANGLE_FAN:
      case GL_POLYGON:
      default:
	 /* Primitives requiring a copied vertex (fan-like primitives)
	  * must use the slow path if they cannot fit in a single
	  * vertex buffer.  
	  */
	 if (count <= (GLint) ctx->Const.MaxArrayLockSize) {
	    bufsz = ctx->Const.MaxArrayLockSize;
	    minimum = 0;
	    modulo = 1;
	    skip = 0;
	 }
	 else {
	    fallback_drawarrays( ctx, mode, start, count );
	    return;
	 }
      }

      FLUSH_CURRENT( ctx, 0 );

      bufsz -= bufsz % modulo;
      bufsz -= minimum;
      count += start;

      for (j = start + minimum ; j < count ; j += nr + skip ) {

	 struct tnl_prim prim;

	 nr = MIN2( bufsz, count - j );

         /* XXX is the last parameter a count or index into the array??? */
	 _tnl_vb_bind_arrays( ctx, j - minimum, j + nr );

	 tnl->vb.Primitive = &prim;
	 tnl->vb.Primitive[0].mode = mode;

	 if (j == start + minimum)
	    tnl->vb.Primitive[0].mode |= PRIM_BEGIN;

	 if (j + nr + skip >= count)
	    tnl->vb.Primitive[0].mode |= PRIM_END;

	 tnl->vb.Primitive[0].start = 0;
	 tnl->vb.Primitive[0].count = nr + minimum;
	 tnl->vb.PrimitiveCount = 1;

         /* The lower 16 bits represent the conventional arrays while the
          * upper 16 bits represent the generic arrays.  OR those bits
          * together to indicate which vertex attribs are in effect.
          */
         enabledArrays = ctx->Array._Enabled | (ctx->Array._Enabled >> 16);
         /* Note that arrays may have changed before/after execution.
          */
	 tnl->pipeline.run_input_changes |= enabledArrays;
	 if (tnl_reuse_mode > 0)   /* [retro3dfx 0.1.94] RETROGL_TNL_REUSE */
	    tnlr_arm(ctx, &ctx->Array.Vertex, j - minimum, NULL);
	 tnl->Driver.RunPipeline( ctx );
	 if (tnl_reuse_mode > 0)
	    tnl->reuse.armed = 0;
	 tnl->pipeline.run_input_changes |= enabledArrays;
      }
   }
}


/**
 * Called via the GL API dispatcher.
 */
void GLAPIENTRY
_tnl_DrawRangeElements(GLenum mode,
		       GLuint start, GLuint end,
		       GLsizei count, GLenum type, const GLvoid *indices)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint *ui_indices;

   if (MESA_VERBOSE & VERBOSE_API)
      _mesa_debug(NULL, "_tnl_DrawRangeElements %d %d %d\n", start, end, count); 

   if (ctx->Array.ElementArrayBufferObj->Name) {
      /* use indices in the buffer object */
      if (!ctx->Array.ElementArrayBufferObj->Data) {
         _mesa_warning(ctx,
                       "DrawRangeElements with empty vertex elements buffer!");
         return;
      }
      /* actual address is the sum of pointers */
      indices = (const GLvoid *)
         ADD_POINTERS(ctx->Array.ElementArrayBufferObj->Data,
                      (const GLubyte *) indices);
   }

   /* Check arguments, etc.
    */
   if (!_mesa_validate_DrawRangeElements( ctx, mode, start, end, count,
                                          type, indices ))
      return;

   ui_indices = (GLuint *)_ac_import_elements( ctx, GL_UNSIGNED_INT,
					       count, type, indices );


   assert(!ctx->CompileFlag);

   if (ctx->Array.LockCount) {
      /* Are the arrays already locked?  If so we currently have to look
       * at the whole locked range.
       */

      if (start == 0 && ctx->Array.LockFirst == 0 && 
	  end < (ctx->Array.LockFirst + ctx->Array.LockCount))
	 _tnl_draw_range_elements( ctx, mode,
				   ctx->Array.LockCount,
				   count, ui_indices, NULL, 0, NULL );
      else {
	 fallback_drawelements( ctx, mode, count, ui_indices );
      }
   }
   else if (start == 0 && end < ctx->Const.MaxArrayLockSize) {
      /* The arrays aren't locked but we can still fit them inside a
       * single vertexbuffer.
       */
      _tnl_draw_range_elements( ctx, mode, end + 1, count, ui_indices,
                                &ctx->Array.Vertex, 0, NULL );
   }
   else {
      /* Range is too big to optimize:
       */
      fallback_drawelements( ctx, mode, count, ui_indices );
   }
}



/* =====================================================================
 * [retro3dfx 0.1.93] RETROGL_TNL_COMPACT: glDrawElements without the
 * immediate-mode loopback (research voodoo-cleanroom/docs/research/doom3-v5/
 * r07 T1; Mesa 7's vbo_rebase / vbo_split_copy did the same).
 *
 * Mesa 6.2 takes the indexed range path only when the largest index is below
 * MaxArrayLockSize (3000) AND below the index count; anything else goes to
 * fallback_drawelements, one glArrayElement per INDEX - every shared vertex
 * transformed, clip-tested, texgen'd and emitted once per reference, plus
 * ~100 cycles of loopback per index. DOOM 3's light-culled interaction lists
 * and its capless shadow volumes are exactly that case (a subset of a big
 * surface). Instead, with the switch on (the default; "0" restores 0.1.92):
 *   - REBASE: the referenced range [min, max] is dense (range <= 1.25 x the
 *     unique vertices) and fits a vertex buffer: every enabled array is
 *     pointed at vertex `min` (no copy) and the indices are rebased into a
 *     scratch list;
 *   - GATHER: otherwise the referenced vertices of every enabled array are
 *     copied into compact scratch arrays and the indices remapped - in chunks
 *     of whole triangles under the vertex-buffer size for GL_TRIANGLES (any
 *     mode in one chunk when it fits);
 *   - anything else (a vertex program's generic arrays, a locked range, an
 *     array type it cannot size, a non-triangle list too big for one chunk)
 *     takes 0.1.92's path. Mesa's own zero-based path is kept when it applies
 *     and is dense.
 * The same transform runs on the same floats, so the picture is the same.
 * ===================================================================== */
int tnl_compact_mode = -1;      /* set by the driver (fx: RETROGL_TNL_COMPACT, read with
                                 * its other switches at the first board open); 0 off,
                                 * anything else on - a driver that never sets it gets it */
/* [0.1.94] 64-bit: one DOOM 3 demo1 run adds 206 M indices to the index sum,
 * so a 32-bit sum wrapped after about an hour of play (0.1.93 audit) - and the
 * totals line (fx: fxapi.c) printed the wrapped value as if it were real. The
 * sums count only draws this code really drew (rebased or gathered). */
unsigned long long tnl_compact_n[5]; /* draws: 0 Mesa's own range, 1 rebase, 2 gather,
                                      * 3 loopback (fallback), 4 gather chunks */
unsigned long long tnl_compact_idx, tnl_compact_uniq, tnl_compact_range;

#define TNLC_NARR (8 + MAX_TEXTURE_COORD_UNITS)

static struct {
   GLuint *stamp, *map;         /* per source index: generation, new index */
   GLuint mapsize, gen;
   GLuint *src;                 /* new index -> source index */
   GLuint *elts;                /* remapped / rebased indices */
   GLuint eltsize, srcsize;
   GLubyte *data[TNLC_NARR];    /* gathered attribute data */
   GLuint datasize[TNLC_NARR];
} tnlc;

static GLuint
tnlc_type_size(GLenum type)
{
   switch (type) {
   case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
   case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
   case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
   case GL_DOUBLE: return 8;
   default: return 0;
   }
}

/* the conventional arrays the pipeline reads, in a fixed order */
static GLuint
tnlc_arrays(GLcontext *ctx, struct gl_client_array **a)
{
   GLuint n = 0, i;
   a[n++] = &ctx->Array.Vertex;
   a[n++] = &ctx->Array.Normal;
   a[n++] = &ctx->Array.Color;
   a[n++] = &ctx->Array.SecondaryColor;
   a[n++] = &ctx->Array.FogCoord;
   a[n++] = &ctx->Array.Index;
   a[n++] = &ctx->Array.EdgeFlag;
   for (i = 0; i < MAX_TEXTURE_COORD_UNITS; i++)
      a[n++] = &ctx->Array.TexCoord[i];
   return n;
}

/* [0.1.94] _mesa_realloc (main/imports.c) frees the old block even when its
 * malloc fails, and returns NULL. The grows below keep their pointer and size
 * when a grow fails (that draw takes 0.1.92's path), so with _mesa_realloc a
 * failed grow left a FREED block in use: the next draw that fitted the old
 * size wrote into it, and the next grow freed it again (0.1.93 audit, major).
 * They need C realloc's contract instead: on failure the old block is
 * untouched and still owned. */
static void *
tnlc_realloc(void *old, size_t oldsize, size_t newsize)
{
   void *p = _mesa_malloc(newsize);
   if (!p)
      return NULL;
   if (old && oldsize)
      _mesa_memcpy(p, old, oldsize < newsize ? oldsize : newsize);
   _mesa_free(old);
   return p;
}

static GLboolean
tnlc_grow(GLuint **p, GLuint *size, GLuint need)
{
   if (*size >= need)
      return GL_TRUE;
   need += need / 2 + 64;
   {
      GLuint *q = (GLuint *) tnlc_realloc(*p, *size * sizeof(GLuint), need * sizeof(GLuint));
      if (!q)
         return GL_FALSE;
      *p = q;
      *size = need;
   }
   return GL_TRUE;
}

/* stamp[] and map[] grow together; a NEW stamp must be 0 (realloc does not
 * clear) - a garbage stamp equal to the live generation would remap a vertex
 * to a stale index. If stamp grows and map then fails, both blocks stay live
 * and mapsize stays the old size: stamp merely has room it does not use, and
 * the next grow copies mapsize entries and zeroes the rest. */
static GLboolean
tnlc_grow_map(GLuint need)
{
   GLuint n, i, *s, *m;
   if (tnlc.mapsize >= need)
      return GL_TRUE;
   n = need + need / 2 + 64;
   s = (GLuint *) tnlc_realloc(tnlc.stamp, tnlc.mapsize * sizeof(GLuint), n * sizeof(GLuint));
   if (!s)
      return GL_FALSE;
   tnlc.stamp = s;
   m = (GLuint *) tnlc_realloc(tnlc.map, tnlc.mapsize * sizeof(GLuint), n * sizeof(GLuint));
   if (!m)
      return GL_FALSE;
   tnlc.map = m;
   for (i = tnlc.mapsize; i < n; i++)
      tnlc.stamp[i] = 0;
   tnlc.mapsize = n;
   return GL_TRUE;
}

/* [retro3dfx 0.1.94] pos/first/src: the RETROGL_TNL_REUSE key's position
 * source - the ORIGINAL array (saved[0], before the swap), the rebase's first
 * vertex, or the gather's source-index list */
static void
tnlc_draw(GLcontext *ctx, GLenum mode, GLuint nverts, GLsizei count, GLuint *elts,
          struct gl_client_array **a, GLuint na, const struct gl_client_array *saved,
          const struct gl_client_array *pos, GLuint first, const GLuint *src)
{
   GLuint k;
   _tnl_draw_range_elements(ctx, mode, nverts, count, elts, pos, first, src);
   for (k = 0; k < na; k++)
      *a[k] = saved[k];
}

/* GL_TRUE when it drew the elements; GL_FALSE = the caller takes 0.1.92's path */
static GLboolean
tnl_compact_drawelements(GLcontext *ctx, GLenum mode, GLsizei count, const GLuint *ind)
{
   struct gl_client_array *a[TNLC_NARR];
   struct gl_client_array saved[TNLC_NARR];
   GLuint na, k, i, minv = ~0u, maxv = 0, uniq = 0, range;
   const GLuint lim = ctx->Const.MaxArrayLockSize;

   if (tnl_compact_mode == 0 || count <= 0 || ctx->VertexProgram._Enabled
       || ctx->Array.LockCount || !ctx->Array.Vertex.Enabled)
      return GL_FALSE;

   for (i = 0; i < (GLuint) count; i++) {
      GLuint v = ind[i];
      if (v < minv) minv = v;
      if (v > maxv) maxv = v;
   }
   if (maxv >= (1u << 22))                /* 4M vertices: not a sane index */
      return GL_FALSE;
   range = maxv - minv + 1;

   /* unique vertices (generation stamps: nothing to clear per draw) */
   if (!tnlc_grow_map(maxv + 1))
      return GL_FALSE;
   if (++tnlc.gen == 0) {                 /* wrapped: clear once */
      for (i = 0; i < tnlc.mapsize; i++)
         tnlc.stamp[i] = 0;
      tnlc.gen = 1;
   }
   for (i = 0; i < (GLuint) count; i++) {
      GLuint v = ind[i];
      if (tnlc.stamp[v] != tnlc.gen) {
         tnlc.stamp[v] = tnlc.gen;
         uniq++;
      }
   }

   /* Mesa's own zero-based path when it applies and is dense */
   if (maxv < lim && maxv < (GLuint) count && maxv + 1 <= uniq + uniq / 4) {
      tnl_compact_n[0]++;
      _tnl_draw_range_elements(ctx, mode, maxv + 1, count, (GLuint *) ind,
                               &ctx->Array.Vertex, 0, NULL);
      return GL_TRUE;
   }

   na = tnlc_arrays(ctx, a);
   for (k = 0; k < na; k++) {
      saved[k] = *a[k];
      if (a[k]->Enabled && !tnlc_type_size(a[k]->Type))
         return GL_FALSE;
   }
   if (!tnlc_grow(&tnlc.elts, &tnlc.eltsize, (GLuint) count))
      return GL_FALSE;

   /* REBASE: dense and small enough - point every array at vertex minv */
   if (range <= lim && range <= uniq + uniq / 4) {
      for (i = 0; i < (GLuint) count; i++)
         tnlc.elts[i] = ind[i] - minv;
      for (k = 0; k < na; k++) {
         if (!a[k]->Enabled)
            continue;
         a[k]->Ptr = ADD_POINTERS(a[k]->BufferObj->Data, a[k]->Ptr)
                   + (GLsizeiptr) minv * a[k]->StrideB;
         a[k]->BufferObj = ctx->Array.NullBufferObj;
      }
      tnl_compact_n[1]++;
      tnl_compact_idx += (GLuint) count;
      tnl_compact_uniq += uniq;
      tnl_compact_range += range;
      tnlc_draw(ctx, mode, range, count, tnlc.elts, a, na, saved, &saved[0], minv, NULL);
      return GL_TRUE;
   }

   /* GATHER: whole triangles per chunk, under the vertex-buffer size; any
    * other mode only when its unique vertices fit one chunk */
   if (mode != GL_TRIANGLES && uniq > lim)
      return GL_FALSE;
   {
      const GLuint step = (mode == GL_TRIANGLES) ? (lim / 3) * 3 : (GLuint) count;
      GLuint first;
      if (!tnlc_grow(&tnlc.src, &tnlc.srcsize, lim))
         return GL_FALSE;
      for (k = 0; k < na; k++) {
         GLuint esz;
         if (!a[k]->Enabled)
            continue;
         esz = a[k]->Size * tnlc_type_size(a[k]->Type);
         if (tnlc.datasize[k] < esz * lim) {
            GLubyte *q = (GLubyte *) tnlc_realloc(tnlc.data[k], tnlc.datasize[k], esz * lim);
            if (!q)
               return GL_FALSE;
            tnlc.data[k] = q;
            tnlc.datasize[k] = esz * lim;
         }
      }
      tnl_compact_n[2]++;
      tnl_compact_idx += (GLuint) count;
      tnl_compact_uniq += uniq;
      tnl_compact_range += range;
      for (first = 0; first < (GLuint) count; first += step) {
         GLuint n = (GLuint) count - first < step ? (GLuint) count - first : step;
         GLuint nv = 0;
         if (++tnlc.gen == 0) {
            for (i = 0; i < tnlc.mapsize; i++)
               tnlc.stamp[i] = 0;
            tnlc.gen = 1;
         }
         for (i = 0; i < n; i++) {
            GLuint v = ind[first + i];
            if (tnlc.stamp[v] != tnlc.gen) {
               tnlc.stamp[v] = tnlc.gen;
               tnlc.map[v] = nv;
               tnlc.src[nv++] = v;
            }
            tnlc.elts[i] = tnlc.map[v];
         }
         for (k = 0; k < na; k++) {
            const GLubyte *base;
            GLubyte *dst;
            GLuint esz, sb, j;
            if (!a[k]->Enabled)
               continue;
            esz = a[k]->Size * tnlc_type_size(a[k]->Type);
            sb = a[k]->StrideB;
            base = ADD_POINTERS(saved[k].BufferObj->Data, saved[k].Ptr);
            dst = tnlc.data[k];
            /* [0.1.94] the same bytes, without an out-of-line _mesa_memcpy call
             * per vertex per array (0.1.93 audit): a constant-size copy is a
             * few moves. Other sizes keep the call. */
#define TNLC_GATHER(N) \
            for (j = 0; j < nv; j++) \
               __builtin_memcpy(dst + j * (N), base + (GLsizeiptr) tnlc.src[j] * sb, (N))
            switch (esz) {
            case 4:  TNLC_GATHER(4);  break;   /* 4ub colour, 1f fog */
            case 8:  TNLC_GATHER(8);  break;   /* 2f texcoord */
            case 12: TNLC_GATHER(12); break;   /* 3f position, normal, texcoord */
            case 16: TNLC_GATHER(16); break;   /* 4f position (shadow volumes), colour */
            default:
               for (j = 0; j < nv; j++)
                  _mesa_memcpy(dst + j * esz, base + (GLsizeiptr) tnlc.src[j] * sb, esz);
               break;
            }
#undef TNLC_GATHER
            a[k]->Ptr = tnlc.data[k];
            a[k]->Stride = esz;
            a[k]->StrideB = esz;
            a[k]->BufferObj = ctx->Array.NullBufferObj;
         }
         tnl_compact_n[4]++;
         tnlc_draw(ctx, mode, nv, (GLsizei) n, tnlc.elts, a, na, saved, &saved[0], 0,
                   tnlc.src);
      }
   }
   return GL_TRUE;
}


/**
 * Called via the GL API dispatcher.
 */
void GLAPIENTRY
_tnl_DrawElements(GLenum mode, GLsizei count, GLenum type,
		  const GLvoid *indices)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint *ui_indices;

   if (MESA_VERBOSE & VERBOSE_API)
      _mesa_debug(NULL, "_tnl_DrawElements %d\n", count); 

   /* Check arguments, etc. */
   if (!_mesa_validate_DrawElements( ctx, mode, count, type, indices ))
      return;

   if (ctx->Array.ElementArrayBufferObj->Name) {
      /* actual address is the sum of pointers */
      indices = (const GLvoid *)
         ADD_POINTERS(ctx->Array.ElementArrayBufferObj->Data,
                      (const GLubyte *) indices);
   }

   ui_indices = (GLuint *)_ac_import_elements( ctx, GL_UNSIGNED_INT,
					       count, type, indices );

   assert(!ctx->CompileFlag);

   if (ctx->Array.LockCount) {
      if (ctx->Array.LockFirst == 0)
	 _tnl_draw_range_elements( ctx, mode,
				   ctx->Array.LockCount,
				   count, ui_indices, NULL, 0, NULL );
      else
	 fallback_drawelements( ctx, mode, count, ui_indices );
   }
   else if (tnl_compact_drawelements( ctx, mode, count, ui_indices )) {
      /* [retro3dfx 0.1.93] RETROGL_TNL_COMPACT drew it (above) */
   }
   else {
      /* Scan the index list and see if we can use the locked path anyway.
       */
      GLuint max_elt = 0;
      GLint i;

      for (i = 0 ; i < count ; i++)
	 if (ui_indices[i] > max_elt)
            max_elt = ui_indices[i];

      if (max_elt < ctx->Const.MaxArrayLockSize && /* can we use it? */
	  max_elt < (GLuint) count) 	           /* do we want to use it? */
	 _tnl_draw_range_elements( ctx, mode, max_elt+1, count, ui_indices,
                                   &ctx->Array.Vertex, 0, NULL );
      else {
         tnl_compact_n[3]++;
	 fallback_drawelements( ctx, mode, count, ui_indices );
      }
   }
}


/**
 * Initialize context's vertex array fields.  Called during T 'n L context
 * creation.
 */
void _tnl_array_init( GLcontext *ctx )
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct tnl_vertex_arrays *tmp = &tnl->array_inputs;
   GLvertexformat *vfmt = &(TNL_CONTEXT(ctx)->exec_vtxfmt);
   GLuint i;

   vfmt->DrawArrays = _tnl_DrawArrays;
   vfmt->DrawElements = _tnl_DrawElements;
   vfmt->DrawRangeElements = _tnl_DrawRangeElements;

   /* Setup vector pointers that will be used to bind arrays to VB's.
    */
   _mesa_vector4f_init( &tmp->Obj, 0, 0 );
   _mesa_vector4f_init( &tmp->Normal, 0, 0 );   
   _mesa_vector4f_init( &tmp->FogCoord, 0, 0 );
   _mesa_vector4f_init( &tmp->Index, 0, 0 );

   for (i = 0; i < ctx->Const.MaxTextureUnits; i++)
      _mesa_vector4f_init( &tmp->TexCoord[i], 0, 0);
}


/**
 * Destroy the context's vertex array stuff.
 * Called during T 'n L context destruction.
 */
void _tnl_array_destroy( GLcontext *ctx )
{
   (void) ctx;
}
