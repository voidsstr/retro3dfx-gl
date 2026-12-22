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
#include "api_arrayelt.h"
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
#include "t_vboguard.h"   /* [retro3dfx 0.1.95] the vertex-buffer guard */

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



/* =====================================================================
 * [retro3dfx 0.1.95] the vertex-buffer guard (t_vboguard.h: the defect -
 * DOOM 3's vertex-colour pointer into the wrong buffer - the reasoning and
 * the decisions): no draw reads past the end of a buffer object. The three
 * entry points below run it before ANY array path reads a vertex (Mesa's
 * range import, the compaction's rebase and gather, the glArrayElement
 * loopback): an array that would run past its buffer reads its current value
 * for that draw (tnlv_restore puts it back at every way out), and a position
 * array that would drops the draw. Not checked: a locked range
 * (glLockArraysEXT: Mesa imports it once for every draw inside it), a vertex
 * program's generic arrays (advertised only with MESA_FX_ALLOW_VP), and the
 * application's own glArrayElement - immediate mode, or a draw compiled into
 * a display list (t_save_api.c), which reads through that loopback.
 * ===================================================================== */
unsigned long long tnl_vboguard_n[2];   /* draws: [0] an array read its current
                                         * value, [1] dropped (positions past) */
/* set by the driver (fx: fxapi.c): called once per process for the FIRST draw
 * of each kind, so C:\retrogl.log names the array and the numbers */
void (*tnl_vboguard_note)(int what, unsigned int array, unsigned int hi,
                          unsigned long long need, unsigned long long size,
                          unsigned int name, int has_data) = NULL;

#define TNLV_NARR (7 + MAX_TEXTURE_COORD_UNITS)

static struct {
   GLuint n;                                  /* arrays switched for this draw */
   struct gl_client_array *a[TNLV_NARR];      /* which */
   struct gl_client_array saved[TNLV_NARR];   /* as they were */
   int noted[2];                              /* the first of each kind was named */
} tnlv;

/* The conventional arrays a draw may read, each with what it reads when
 * disabled - its current value, as array_cache/ac_context.c
 * _ac_fallbacks_init points the fallbacks (the same storage, the same types;
 * the component count is the array's own, which the storage always holds).
 * cur = NULL: the position, which has no current value. */
static GLuint
tnlv_arrays(GLcontext *ctx, struct gl_client_array **a, const GLubyte **cur,
            GLenum *type)
{
   GLuint n = 0, i;
#define TNLV_A(arr, c, t) (a[n] = (arr), cur[n] = (const GLubyte *) (c), type[n++] = (t))
   TNLV_A(&ctx->Array.Vertex, NULL, GL_FLOAT);
   TNLV_A(&ctx->Array.Normal, ctx->Current.Attrib[VERT_ATTRIB_NORMAL], GL_FLOAT);
   TNLV_A(&ctx->Array.Color, ctx->Current.Attrib[VERT_ATTRIB_COLOR0], GL_FLOAT);
   TNLV_A(&ctx->Array.SecondaryColor, ctx->Current.Attrib[VERT_ATTRIB_COLOR1], GL_FLOAT);
   TNLV_A(&ctx->Array.FogCoord, &ctx->Current.Attrib[VERT_ATTRIB_FOG][0], GL_FLOAT);
   TNLV_A(&ctx->Array.Index, &ctx->Current.Index, GL_FLOAT);
   TNLV_A(&ctx->Array.EdgeFlag, &ctx->Current.EdgeFlag, GL_UNSIGNED_BYTE);
   for (i = 0; i < MAX_TEXTURE_COORD_UNITS; i++)
      TNLV_A(&ctx->Array.TexCoord[i], ctx->Current.Attrib[VERT_ATTRIB_TEX0 + i], GL_FLOAT);
#undef TNLV_A
   return n;
}

/* the bytes the draw needed from an array's buffer, for the log */
static tnlv_u64
tnlv_need_of(const struct gl_client_array *x, GLuint hi)
{
   return tnlv_need((tnlv_u64) (unsigned long) x->Ptr, hi, (GLuint) x->StrideB,
                    (GLuint) x->Size * tnlv_type_size(x->Type));
}

/* the first draw of each kind is named (tnl_vboguard_note) */
static void
tnlv_tell(int what, GLuint k, GLuint hi, const struct gl_client_array *x)
{
   const struct gl_buffer_object *b = x->BufferObj;
   const int i = (what == TNLV_DROP);
   if (tnlv.noted[i] || !tnl_vboguard_note)
      return;
   tnlv.noted[i] = 1;
   tnl_vboguard_note(what, k, hi, tnlv_need_of(x, hi), (unsigned long long) b->Size,
                     b->Name, b->Data != NULL);
}

/* Put back the arrays tnlv_guard switched; nothing switched, nothing done -
 * so every way out of an entry point may call it. */
static void
tnlv_restore(GLcontext *ctx)
{
   GLuint i;
   if (!tnlv.n)
      return;
   for (i = 0; i < tnlv.n; i++)
      *tnlv.a[i] = tnlv.saved[i];
   tnlv.n = 0;
   _ae_invalidate_state(ctx, ~0u);   /* the loopback picks its functions by type */
}

/* Check a draw that reads the vertices [0, hi] (t_vboguard.h tnlv_check).
 * TNLV_DROP: draw nothing (no array is left switched). Else the draw goes
 * ahead, with tnlv.n arrays reading their current value until tnlv_restore. */
static int
tnlv_guard(GLcontext *ctx, GLuint hi)
{
   struct gl_client_array *a[TNLV_NARR];
   const GLubyte *cur[TNLV_NARR];
   GLenum type[TNLV_NARR];
   GLuint na, k;

   if (tnlv.n)
      tnlv_restore(ctx);              /* never left switched: put back, not forgotten */
   na = tnlv_arrays(ctx, a, cur, type);
   for (k = 0; k < na; k++) {
      struct gl_client_array *x = a[k];
      const struct gl_buffer_object *b = x->BufferObj;
      int what;
      if (!x->Enabled || !b || !b->Name)
         continue;
      what = tnlv_check(b->Name, b->Data != NULL, (tnlv_u64) b->Size,
                        (tnlv_u64) (unsigned long) x->Ptr, hi, (GLuint) x->StrideB,
                        (GLuint) x->Size * tnlv_type_size(x->Type), cur[k] == NULL);
      if (what == TNLV_OK)
         continue;
      tnlv_tell(what, k, hi, x);
      if (what == TNLV_DROP) {
         tnlv_restore(ctx);
         tnl_vboguard_n[1]++;
         return TNLV_DROP;
      }
      tnlv.a[tnlv.n] = x;
      tnlv.saved[tnlv.n] = *x;
      tnlv.n++;
      x->Ptr = cur[k];
      x->Type = type[k];
      x->Stride = 0;
      x->StrideB = 0;
      x->Normalized = GL_FALSE;
      x->BufferObj = ctx->Array.NullBufferObj;
   }
   if (tnlv.n) {
      tnl_vboguard_n[0]++;
      FLUSH_CURRENT(ctx, 0);          /* the switched arrays read the current values */
      _ae_invalidate_state(ctx, ~0u);
   }
   return TNLV_OK;
}

/* Whether any enabled conventional array is in a buffer object: only then is
 * an indexed draw's largest index worth finding. */
static GLboolean
tnlv_any(const GLcontext *ctx)
{
   GLuint i;
#define TNLV_VBO(arr) ((arr).Enabled && (arr).BufferObj && (arr).BufferObj->Name)
   if (TNLV_VBO(ctx->Array.Vertex) || TNLV_VBO(ctx->Array.Normal)
       || TNLV_VBO(ctx->Array.Color) || TNLV_VBO(ctx->Array.SecondaryColor)
       || TNLV_VBO(ctx->Array.FogCoord) || TNLV_VBO(ctx->Array.Index)
       || TNLV_VBO(ctx->Array.EdgeFlag))
      return GL_TRUE;
   for (i = 0; i < MAX_TEXTURE_COORD_UNITS; i++)
      if (TNLV_VBO(ctx->Array.TexCoord[i]))
         return GL_TRUE;
#undef TNLV_VBO
   return GL_FALSE;
}

/* The guard for an indexed draw: hi = the largest index, found only when
 * some array is in a buffer object - and then also stored in *top (when
 * given), so glDrawRangeElements' range path reads [0, hi] and no further. */
static int
tnlv_guard_elts(GLcontext *ctx, GLsizei count, const GLuint *ind, GLuint *top)
{
   GLuint hi = 0;
   GLsizei i;
   if (tnlv.n)
      tnlv_restore(ctx);
   if (!tnlv_any(ctx))
      return TNLV_OK;
   for (i = 0; i < count; i++)
      if (ind[i] > hi)
         hi = ind[i];
   if (top)
      *top = hi;
   return tnlv_guard(ctx, hi);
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

   /* [retro3dfx 0.1.95] the vertex-buffer guard (above): the vertices
    * [0, start + count - 1]; a negative start reads before the arrays, which
    * no buffer object holds (hi = ~0: past any buffer). count 0 reads none.
    * Every way out below puts the switched arrays back (tnlv_restore). */
   if (!ctx->Array.LockCount && count > 0
       && tnlv_guard(ctx, start < 0 ? ~0u : (GLuint) start + (GLuint) count - 1u)
          == TNLV_DROP)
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
	    tnlv_restore(ctx);   /* [retro3dfx 0.1.95] */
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
   tnlv_restore(ctx);   /* [retro3dfx 0.1.95] the vertex-buffer guard */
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
   GLuint top = end;     /* [retro3dfx 0.1.95] the range path reads [0, top] */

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

   /* [retro3dfx 0.1.95] the vertex-buffer guard (above). Mesa's range path
    * below (start 0, end inside one vertex buffer) reads the vertices [0, end]
    * whatever the indices are. With an array in a buffer object it reads
    * [0, top] instead, top = the largest index - every vertex the draw can use:
    * a legal end past a buffer whose indices all lie inside it then reads
    * nothing past the store and draws exactly, where checking [0, end] dropped
    * the draw or gave an array its current value (0.1.95 review). An index
    * past end - outside the GL's rules - is read and checked like any other;
    * a top too big for one vertex buffer takes the loopback. */
   if (!ctx->Array.LockCount
       && tnlv_guard_elts(ctx, count, ui_indices, &top) == TNLV_DROP)
      return;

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
   else if (start == 0 && end < ctx->Const.MaxArrayLockSize
            && top < ctx->Const.MaxArrayLockSize) {
      /* The arrays aren't locked but we can still fit them inside a
       * single vertexbuffer.
       */
      _tnl_draw_range_elements( ctx, mode, top + 1, count, ui_indices,
                                &ctx->Array.Vertex, 0, NULL );
   }
   else {
      /* Range is too big to optimize:
       */
      fallback_drawelements( ctx, mode, count, ui_indices );
   }
   tnlv_restore(ctx);   /* [retro3dfx 0.1.95] the vertex-buffer guard */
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

/* GL_TRUE when it drew the elements; GL_FALSE = the caller takes 0.1.92's path.
 * [retro3dfx 0.1.105 candidate] RETROGL_COMPACT2=0 runs this, 0.1.104's code
 * unchanged but for its name (tnl_compact_drawelements, below, chooses) */
static GLboolean
tnl_compact_drawelements_0104(GLcontext *ctx, GLenum mode, GLsizei count, const GLuint *ind)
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


/* =====================================================================
 * [retro3dfx 0.1.105 candidate] RETROGL_COMPACT2: the compaction above in
 * fewer passes over memory. On .124 DOOM 3's timedemo spent 8.05 % of its
 * samples in tnl_compact_drawelements, about 140 cycles an index (retro-agent
 * voodoo-cleanroom/vcr-kmd/evidence/perf_1221/d3stk): the min/max pass, the
 * unique-vertex pass, the gather's second numbering pass, a gather loop per
 * array, and all 15 arrays saved and put back around every draw. This does the
 * same work - the same decisions on the same numbers, and the same draws
 * handed to _tnl_draw_range_elements byte for byte:
 *   - ONE pass over the indices finds the smallest and largest index and the
 *     unique vertices, and numbers those in first-occurrence order (map, src,
 *     elts) for a gather drawn in one chunk; 0.1.104 read the list twice for
 *     the numbers and a third time to number a gather's chunk;
 *   - the map grows only when an index is past it - with 0.1.104's grow, the
 *     same size at the same draw, and its 4M-vertex limit - and the pass then
 *     runs again on the grown map; it numbers only into scratch that already
 *     holds the list, so every grow stays where 0.1.104 makes it;
 *   - a gather in several chunks (GL_TRIANGLES past the vertex-buffer size)
 *     numbers chunk by chunk as 0.1.104 did;
 *   - the gather copies every enabled array a block of 32 vertices at a time,
 *     the next block's source vertices prefetched while this one copies, with
 *     0.1.94's inline copies for 4/8/12/16 bytes (0.1.104 walked the source
 *     list once per array);
 *   - only the enabled arrays are saved and put back - nothing a draw runs
 *     writes ctx->Array, so the disabled ones never change - and a gather in
 *     several chunks swaps them in once and puts them back once.
 * 0 or an off word: tnl_compact_drawelements_0104, 0.1.104's code.
 * ===================================================================== */
int tnl_compact2_mode = -1;     /* set by the driver (fx: RETROGL_COMPACT2, read with
                                 * its other switches at the first board open); 0 =
                                 * 0.1.104's passes, anything else these - a driver
                                 * that never sets it gets these */
unsigned long long tnl_compact2_n[5];   /* gathers drawn from the one pass's numbering,
                                         * gathers numbered chunk by chunk, passes run
                                         * again after the map grew; draws the one pass
                                         * numbered that then went to Mesa's range path
                                         * or a REBASE, which throw the numbering away,
                                         * and the indices those passes numbered */

#define TNLC_VMAX (1u << 22)    /* 4M vertices: not a sane index (0.1.104's limit) */
#define TNLC_BLK 32             /* vertices a gather block copies, array by array */
#if defined(__GNUC__)
#define TNLC_PREFETCH(addr) __builtin_prefetch((const void *) (addr))
/* tnlc_prefetch is inlined where it is called, always: GCC 13 - the ICD's
 * compiler - finds a function that only prefetches free of side effects (its
 * mod/ref analysis) and deletes every call to it, so the first build of this
 * gather carried no prefetch instruction at all */
#define TNLC_ALWAYS_INLINE __inline__ __attribute__((always_inline))
#else
#define TNLC_PREFETCH(addr) ((void) 0)
#define TNLC_ALWAYS_INLINE
#endif

/* one enabled array of a gather: its vertex 0, its scratch, its sizes */
struct tnlc_garr {
   const GLubyte *base;
   GLubyte *dst;
   GLuint esz, sb;
};

/* a prefetch stream: enabled arrays with one source stride that lie within
 * one vertex of each other (an interleaved vertex), from the first byte of
 * vertex 0 (lo) to its last (lo + span) */
struct tnlc_gpf {
   unsigned long lo;
   GLuint span, sb;
};

static void
tnlc_stream(struct tnlc_gpf *pf, GLuint *npf, const GLubyte *base, GLuint esz, GLuint sb)
{
   const unsigned long lo = (unsigned long) base, hi = lo + esz - 1;
   GLuint s;
   if (!sb || !esz)
      return;                   /* one vertex for every index: nothing to fetch ahead */
   for (s = 0; s < *npf; s++) {
      if (pf[s].sb == sb) {
         const unsigned long slo = pf[s].lo, shi = slo + pf[s].span;
         const unsigned long nlo = lo < slo ? lo : slo, nhi = hi > shi ? hi : shi;
         if (nhi - nlo < sb) {  /* one vertex holds both */
            pf[s].lo = nlo;
            pf[s].span = (GLuint) (nhi - nlo);
            return;
         }
      }
   }
   pf[*npf].lo = lo;
   pf[*npf].span = esz - 1;
   pf[*npf].sb = sb;
   (*npf)++;
}

/* the source vertices src[j0 .. j1) of every stream, ahead of their copies
 * (a prefetch never faults, and every address is a vertex the draw reads) */
static TNLC_ALWAYS_INLINE void
tnlc_prefetch(const struct tnlc_gpf *pf, GLuint npf, const GLuint *src, GLuint j0, GLuint j1)
{
   GLuint s, j;
   for (s = 0; s < npf; s++) {
      const unsigned long lo = pf[s].lo, sb = pf[s].sb, span = pf[s].span;
      for (j = j0; j < j1; j++) {
         const unsigned long p = lo + (unsigned long) src[j] * sb;
         TNLC_PREFETCH(p);
         TNLC_PREFETCH(p + span);
      }
   }
}

/* the nv vertices src[] names, of every enabled array, into its scratch:
 * the bytes 0.1.104's per-array loops copied, in blocks of TNLC_BLK */
static void
tnlc_gather2(const struct tnlc_garr *g, GLuint ng, const struct tnlc_gpf *pf, GLuint npf,
             const GLuint *src, GLuint nv)
{
   GLuint j0, j1, k, j;

   tnlc_prefetch(pf, npf, src, 0, nv < TNLC_BLK ? nv : TNLC_BLK);
   for (j0 = 0; j0 < nv; j0 = j1) {
      j1 = nv - j0 > TNLC_BLK ? j0 + TNLC_BLK : nv;
      if (j1 < nv)
         tnlc_prefetch(pf, npf, src, j1, nv - j1 > TNLC_BLK ? j1 + TNLC_BLK : nv);
      for (k = 0; k < ng; k++) {
         const GLubyte *const base = g[k].base;
         GLubyte *const dst = g[k].dst;
         const GLuint esz = g[k].esz, sb = g[k].sb;
#define TNLC_GATHER2(N) \
         for (j = j0; j < j1; j++) \
            __builtin_memcpy(dst + j * (N), base + (GLsizeiptr) src[j] * sb, (N))
         switch (esz) {
         case 4:  TNLC_GATHER2(4);  break;   /* 4ub colour, 1f fog */
         case 8:  TNLC_GATHER2(8);  break;   /* 2f texcoord */
         case 12: TNLC_GATHER2(12); break;   /* 3f position, normal, texcoord */
         case 16: TNLC_GATHER2(16); break;   /* 4f position (shadow volumes), colour */
         default:
            for (j = j0; j < j1; j++)
               _mesa_memcpy(dst + j * esz, base + (GLsizeiptr) src[j] * sb, esz);
            break;
         }
#undef TNLC_GATHER2
      }
   }
}

/* the enabled arrays as they were before the draw */
static void
tnlc_put_back(struct gl_client_array **ea, const struct gl_client_array *saved, GLuint ne)
{
   GLuint e;
   for (e = 0; e < ne; e++)
      *ea[e] = saved[e];
}

/* a new generation for the stamps; wrapped: cleared once, as 0.1.104 does */
static GLuint
tnlc_next_gen(void)
{
   GLuint i;
   if (++tnlc.gen == 0) {
      for (i = 0; i < tnlc.mapsize; i++)
         tnlc.stamp[i] = 0;
      tnlc.gen = 1;
   }
   return tnlc.gen;
}

/* RETROGL_COMPACT2: tnl_compact_drawelements_0104's answer and draws, in
 * fewer passes (above) */
static GLboolean
tnl_compact2_drawelements(GLcontext *ctx, GLenum mode, GLsizei count, const GLuint *ind)
{
   struct gl_client_array *a[TNLC_NARR], *ea[TNLC_NARR];
   struct gl_client_array saved[TNLC_NARR];   /* saved[e] = *ea[e]; e = 0 is the position */
   GLuint ek[TNLC_NARR];                      /* ea[e] is tnlc_arrays' a[ek[e]] */
   GLuint na, ne, k, e, i, n, minv, maxv, uniq, range, gen, vlim;
   GLboolean numbered;
   const GLuint lim = ctx->Const.MaxArrayLockSize;

   if (tnl_compact_mode == 0 || count <= 0 || ctx->VertexProgram._Enabled
       || ctx->Array.LockCount || !ctx->Array.Vertex.Enabled)
      return GL_FALSE;
   n = (GLuint) count;

   /* The one pass also numbers the vertices for a gather drawn in one chunk
    * (0.1.104's chunks: whole triangles under the vertex-buffer size for
    * GL_TRIANGLES, one chunk for any other mode) - when the scratch already
    * holds the list, so no grow moves: a draw that takes another way leaves
    * only numbers nobody reads, under a stamp generation no later pass uses.
    * The draws that take Mesa's range path or a REBASE after numbering are
    * counted (tnl_compact2_n[3], their indices [4]): what those stores cost. */
   numbered = (mode != GL_TRIANGLES || n <= (lim / 3) * 3)
              && n <= tnlc.eltsize && n <= tnlc.srcsize;
   for (;;) {
      GLuint *const stamp = tnlc.stamp;
      gen = tnlc_next_gen();
      vlim = tnlc.mapsize < TNLC_VMAX ? tnlc.mapsize : TNLC_VMAX;
      minv = ~0u;
      maxv = 0;
      uniq = 0;
      if (numbered) {
         GLuint *const map = tnlc.map, *const src = tnlc.src, *const elts = tnlc.elts;
         for (i = 0; i < n; i++) {
            const GLuint v = ind[i];
            if (v >= vlim)
               break;
            if (v < minv) minv = v;
            if (v > maxv) maxv = v;
            if (stamp[v] != gen) {
               stamp[v] = gen;
               map[v] = uniq;
               src[uniq++] = v;
            }
            elts[i] = map[v];
         }
      }
      else {
         for (i = 0; i < n; i++) {
            const GLuint v = ind[i];
            if (v >= vlim)
               break;
            if (v < minv) minv = v;
            if (v > maxv) maxv = v;
            if (stamp[v] != gen) {
               stamp[v] = gen;
               uniq++;
            }
         }
      }
      if (i == n)
         break;
      /* an index past the map, or past 4M: 0.1.104's limit and grow (its
       * size for the largest index), then the pass again on the grown map */
      minv = ~0u;
      maxv = 0;
      for (i = 0; i < n; i++) {
         const GLuint v = ind[i];
         if (v < minv) minv = v;
         if (v > maxv) maxv = v;
      }
      if (maxv >= TNLC_VMAX)
         return GL_FALSE;
      if (!tnlc_grow_map(maxv + 1))
         return GL_FALSE;
      tnl_compact2_n[2]++;
   }
   range = maxv - minv + 1;

   /* Mesa's own zero-based path when it applies and is dense */
   if (maxv < lim && maxv < n && maxv + 1 <= uniq + uniq / 4) {
      tnl_compact_n[0]++;
      if (numbered) {           /* the one pass numbered for nothing */
         tnl_compact2_n[3]++;
         tnl_compact2_n[4] += n;
      }
      _tnl_draw_range_elements(ctx, mode, maxv + 1, count, (GLuint *) ind,
                               &ctx->Array.Vertex, 0, NULL);
      return GL_TRUE;
   }

   na = tnlc_arrays(ctx, a);
   for (ne = 0, k = 0; k < na; k++) {
      if (!a[k]->Enabled)
         continue;
      if (!tnlc_type_size(a[k]->Type))
         return GL_FALSE;
      ea[ne] = a[k];
      ek[ne] = k;
      saved[ne] = *a[k];
      ne++;
   }
   if (!tnlc_grow(&tnlc.elts, &tnlc.eltsize, n))
      return GL_FALSE;

   /* REBASE: dense and small enough - point every array at vertex minv */
   if (range <= lim && range <= uniq + uniq / 4) {
      GLuint *const elts = tnlc.elts;
      for (i = 0; i < n; i++)
         elts[i] = ind[i] - minv;
      for (e = 0; e < ne; e++) {
         ea[e]->Ptr = ADD_POINTERS(ea[e]->BufferObj->Data, ea[e]->Ptr)
                    + (GLsizeiptr) minv * ea[e]->StrideB;
         ea[e]->BufferObj = ctx->Array.NullBufferObj;
      }
      tnl_compact_n[1]++;
      tnl_compact_idx += n;
      tnl_compact_uniq += uniq;
      tnl_compact_range += range;
      if (numbered) {           /* the one pass numbered for nothing */
         tnl_compact2_n[3]++;
         tnl_compact2_n[4] += n;
      }
      _tnl_draw_range_elements(ctx, mode, range, count, elts, &saved[0], minv, NULL);
      tnlc_put_back(ea, saved, ne);
      return GL_TRUE;
   }

   /* GATHER: whole triangles per chunk, under the vertex-buffer size; any
    * other mode only when its unique vertices fit one chunk */
   if (mode != GL_TRIANGLES && uniq > lim)
      return GL_FALSE;
   {
      const GLuint step = (mode == GL_TRIANGLES) ? (lim / 3) * 3 : n;
      struct tnlc_garr g[TNLC_NARR];
      struct tnlc_gpf pf[TNLC_NARR];
      GLuint npf = 0;
      if (!tnlc_grow(&tnlc.src, &tnlc.srcsize, lim))
         return GL_FALSE;
      for (e = 0; e < ne; e++) {
         const GLuint kk = ek[e];
         const GLuint esz = saved[e].Size * tnlc_type_size(saved[e].Type);
         if (tnlc.datasize[kk] < esz * lim) {
            GLubyte *q = (GLubyte *) tnlc_realloc(tnlc.data[kk], tnlc.datasize[kk], esz * lim);
            if (!q)
               return GL_FALSE;
            tnlc.data[kk] = q;
            tnlc.datasize[kk] = esz * lim;
         }
      }
      tnl_compact_n[2]++;
      tnl_compact_idx += n;
      tnl_compact_uniq += uniq;
      tnl_compact_range += range;
      for (e = 0; e < ne; e++) {
         g[e].base = ADD_POINTERS(saved[e].BufferObj->Data, saved[e].Ptr);
         g[e].dst = tnlc.data[ek[e]];
         g[e].esz = saved[e].Size * tnlc_type_size(saved[e].Type);
         g[e].sb = (GLuint) saved[e].StrideB;
         tnlc_stream(pf, &npf, g[e].base, g[e].esz, g[e].sb);
         ea[e]->Ptr = g[e].dst;
         ea[e]->Stride = g[e].esz;
         ea[e]->StrideB = g[e].esz;
         ea[e]->BufferObj = ctx->Array.NullBufferObj;
      }
      if (numbered) {
         /* one chunk, numbered by the one pass */
         tnlc_gather2(g, ne, pf, npf, tnlc.src, uniq);
         tnl_compact_n[4]++;
         tnl_compact2_n[0]++;
         _tnl_draw_range_elements(ctx, mode, uniq, count, tnlc.elts, &saved[0], 0, tnlc.src);
      }
      else {
         GLuint first;
         tnl_compact2_n[1]++;
         for (first = 0; first < n; first += step) {
            const GLuint m = n - first < step ? n - first : step;
            GLuint *const stamp = tnlc.stamp, *const map = tnlc.map;
            GLuint *const src = tnlc.src, *const elts = tnlc.elts;
            GLuint nv = 0;
            gen = tnlc_next_gen();
            for (i = 0; i < m; i++) {
               const GLuint v = ind[first + i];
               if (stamp[v] != gen) {
                  stamp[v] = gen;
                  map[v] = nv;
                  src[nv++] = v;
               }
               elts[i] = map[v];
            }
            tnlc_gather2(g, ne, pf, npf, src, nv);
            tnl_compact_n[4]++;
            _tnl_draw_range_elements(ctx, mode, nv, (GLsizei) m, elts, &saved[0], 0, src);
         }
      }
      tnlc_put_back(ea, saved, ne);
   }
   return GL_TRUE;
}

/* GL_TRUE when it drew the elements; GL_FALSE = the caller takes 0.1.92's path */
static GLboolean
tnl_compact_drawelements(GLcontext *ctx, GLenum mode, GLsizei count, const GLuint *ind)
{
   if (tnl_compact2_mode == 0)
      return tnl_compact_drawelements_0104(ctx, mode, count, ind);
   return tnl_compact2_drawelements(ctx, mode, count, ind);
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
   /* [retro3dfx 0.1.95] the vertex-buffer guard (above): every path below
    * reads the vertices [0, largest index] */
   else if (tnlv_guard_elts( ctx, count, ui_indices, NULL ) == TNLV_DROP) {
      /* the positions run past their buffer: nothing to draw */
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
   tnlv_restore(ctx);   /* [retro3dfx 0.1.95] the vertex-buffer guard */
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
