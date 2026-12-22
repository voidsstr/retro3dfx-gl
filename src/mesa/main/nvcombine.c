/**
 * \file nvcombine.c
 * [retro3dfx 0.1.107-nv10] GL_NV_register_combiners, step S1 of retro-agent
 * voodoo-cleanroom/docs/research/doom3-v5/impl-nv10-design.md: the state and
 * the 13 entry points. Our own code (MIT).
 *
 * Each entry point: the extension check (off: INVALID_OPERATION, nothing
 * changes), the Begin/End check, then drivers/glide/fxnv10.h - which validates
 * and says whether the call changes anything. A call that changes nothing
 * returns there, before any flush: DOOM 3 re-issues its whole program on every
 * pass (5-14 calls a pass, about 20 thousand a frame). A real change flushes
 * the vertices, raises _NEW_TEXTURE (the driver's hardware decision reads the
 * state) and bumps the serial.
 *
 * Nothing here runs unless the driver installed the entry points
 * (_mesa_nvcombine_install, called only when RETROGL_NV10 names a mode).
 */

/*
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
 * THE AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
 * AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include "glheader.h"
#include "imports.h"
#include "context.h"
#include "macros.h"
#include "mtypes.h"
#include "dlist.h"
#include "nvcombine.h"

/* fxnv10.h carries its own copies of the enums (it is compiled on its own by
 * the host test): they must be GL's */
#if FXNV_REGISTER_COMBINERS != GL_REGISTER_COMBINERS_NV \
 || FXNV_VARIABLE_A != GL_VARIABLE_A_NV || FXNV_VARIABLE_G != GL_VARIABLE_G_NV \
 || FXNV_CONSTANT_COLOR0 != GL_CONSTANT_COLOR0_NV || FXNV_CONSTANT_COLOR1 != GL_CONSTANT_COLOR1_NV \
 || FXNV_PRIMARY_COLOR != GL_PRIMARY_COLOR_NV || FXNV_SECONDARY_COLOR != GL_SECONDARY_COLOR_NV \
 || FXNV_SPARE0 != GL_SPARE0_NV || FXNV_SPARE1 != GL_SPARE1_NV || FXNV_DISCARD != GL_DISCARD_NV \
 || FXNV_E_TIMES_F != GL_E_TIMES_F_NV \
 || FXNV_SPARE0_PLUS_SECONDARY_COLOR != GL_SPARE0_PLUS_SECONDARY_COLOR_NV \
 || FXNV_UNSIGNED_IDENTITY != GL_UNSIGNED_IDENTITY_NV || FXNV_SIGNED_NEGATE != GL_SIGNED_NEGATE_NV \
 || FXNV_SCALE_BY_TWO != GL_SCALE_BY_TWO_NV || FXNV_SCALE_BY_FOUR != GL_SCALE_BY_FOUR_NV \
 || FXNV_SCALE_BY_ONE_HALF != GL_SCALE_BY_ONE_HALF_NV \
 || FXNV_BIAS_BY_NEGATIVE_ONE_HALF != GL_BIAS_BY_NEGATIVE_ONE_HALF_NV \
 || FXNV_COMBINER_INPUT != GL_COMBINER_INPUT_NV || FXNV_COMBINER_SUM_OUTPUT != GL_COMBINER_SUM_OUTPUT_NV \
 || FXNV_MAX_GENERAL_COMBINERS != GL_MAX_GENERAL_COMBINERS_NV \
 || FXNV_NUM_GENERAL_COMBINERS != GL_NUM_GENERAL_COMBINERS_NV \
 || FXNV_COLOR_SUM_CLAMP != GL_COLOR_SUM_CLAMP_NV || FXNV_COMBINER0 != GL_COMBINER0_NV \
 || FXNV_COMBINER7 != GL_COMBINER7_NV || FXNV_GL_FOG != GL_FOG || FXNV_GL_BLUE != GL_BLUE \
 || FXNV_GL_ALPHA != GL_ALPHA || FXNV_GL_RGB != GL_RGB || FXNV_GL_TEXTURE0 != GL_TEXTURE0_ARB \
 || FXNV_GL_ZERO != GL_ZERO || FXNV_GL_NONE != GL_NONE || FXNV_INVALID_ENUM != GL_INVALID_ENUM \
 || FXNV_INVALID_VALUE != GL_INVALID_VALUE || FXNV_INVALID_OPERATION != GL_INVALID_OPERATION
#error "fxnv10.h's enums are not GL's"
#endif

/* every entry point: the extension first (off: INVALID_OPERATION and nothing
 * changes - the design's rule, section 5.3), then Begin/End */
#define NVC_ENTER(ctx, name)                                              \
do {                                                                      \
   if (!(ctx)->Extensions.NV_register_combiners) {                        \
      _mesa_error(ctx, GL_INVALID_OPERATION,                              \
                  name "(GL_NV_register_combiners is not advertised)");   \
      return;                                                             \
   }                                                                      \
   ASSERT_OUTSIDE_BEGIN_END(ctx);                                         \
} while (0)

static int
nvc_units(const GLcontext *ctx)
{
   return (int) ctx->Const.MaxTextureUnits;
}

/* the four glCombinerParameter forms, their values as floats (vec: the v
 * forms) */
static void
nvc_param(GLcontext *ctx, const char *name, GLenum pname, const GLfloat *v, int vec)
{
   int changed;
   GLuint err = fxnv_set_param(&ctx->NVCombine, pname, v, vec, 0, &changed);

   if (err) {
      _mesa_error(ctx, err, "%s(pname=0x%x)", name, pname);
      return;
   }
   if (!changed)
      return;
   FLUSH_VERTICES(ctx, _NEW_TEXTURE);
   (void) fxnv_set_param(&ctx->NVCombine, pname, v, vec, 1, &changed);
}

void GLAPIENTRY
_mesa_CombinerParameterfvNV(GLenum pname, const GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   NVC_ENTER(ctx, "glCombinerParameterfvNV");
   nvc_param(ctx, "glCombinerParameterfvNV", pname, params, 1);
}

void GLAPIENTRY
_mesa_CombinerParameterfNV(GLenum pname, GLfloat param)
{
   GET_CURRENT_CONTEXT(ctx);
   GLfloat v[4];
   NVC_ENTER(ctx, "glCombinerParameterfNV");
   v[0] = param;
   v[1] = v[2] = v[3] = 0.0F;
   nvc_param(ctx, "glCombinerParameterfNV", pname, v, 0);
}

void GLAPIENTRY
_mesa_CombinerParameterivNV(GLenum pname, const GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   GLfloat v[4];
   NVC_ENTER(ctx, "glCombinerParameterivNV");
   if (pname == GL_CONSTANT_COLOR0_NV || pname == GL_CONSTANT_COLOR1_NV) {
      /* an integer colour: GL's linear mapping, then fxnv10.h's clamp */
      v[0] = INT_TO_FLOAT(params[0]);
      v[1] = INT_TO_FLOAT(params[1]);
      v[2] = INT_TO_FLOAT(params[2]);
      v[3] = INT_TO_FLOAT(params[3]);
   }
   else {
      v[0] = (GLfloat) params[0];
      v[1] = v[2] = v[3] = 0.0F;
   }
   nvc_param(ctx, "glCombinerParameterivNV", pname, v, 1);
}

void GLAPIENTRY
_mesa_CombinerParameteriNV(GLenum pname, GLint param)
{
   GET_CURRENT_CONTEXT(ctx);
   GLfloat v[4];
   NVC_ENTER(ctx, "glCombinerParameteriNV");
   v[0] = (GLfloat) param;
   v[1] = v[2] = v[3] = 0.0F;
   nvc_param(ctx, "glCombinerParameteriNV", pname, v, 0);
}

void GLAPIENTRY
_mesa_CombinerInputNV(GLenum stage, GLenum portion, GLenum variable, GLenum input,
                      GLenum mapping, GLenum componentUsage)
{
   GET_CURRENT_CONTEXT(ctx);
   int changed;
   GLuint err;
   NVC_ENTER(ctx, "glCombinerInputNV");
   err = fxnv_set_input(&ctx->NVCombine, nvc_units(ctx), stage, portion, variable, input,
                        mapping, componentUsage, 0, &changed);
   if (err) {
      _mesa_error(ctx, err, "glCombinerInputNV");
      return;
   }
   if (!changed)
      return;
   FLUSH_VERTICES(ctx, _NEW_TEXTURE);
   (void) fxnv_set_input(&ctx->NVCombine, nvc_units(ctx), stage, portion, variable, input,
                         mapping, componentUsage, 1, &changed);
}

void GLAPIENTRY
_mesa_CombinerOutputNV(GLenum stage, GLenum portion, GLenum abOutput, GLenum cdOutput,
                       GLenum sumOutput, GLenum scale, GLenum bias, GLboolean abDotProduct,
                       GLboolean cdDotProduct, GLboolean muxSum)
{
   GET_CURRENT_CONTEXT(ctx);
   int changed;
   GLuint err;
   NVC_ENTER(ctx, "glCombinerOutputNV");
   err = fxnv_set_output(&ctx->NVCombine, nvc_units(ctx), stage, portion, abOutput, cdOutput,
                         sumOutput, scale, bias, abDotProduct, cdDotProduct, muxSum, 0,
                         &changed);
   if (err) {
      _mesa_error(ctx, err, "glCombinerOutputNV");
      return;
   }
   if (!changed)
      return;
   FLUSH_VERTICES(ctx, _NEW_TEXTURE);
   (void) fxnv_set_output(&ctx->NVCombine, nvc_units(ctx), stage, portion, abOutput, cdOutput,
                          sumOutput, scale, bias, abDotProduct, cdDotProduct, muxSum, 1,
                          &changed);
}

void GLAPIENTRY
_mesa_FinalCombinerInputNV(GLenum variable, GLenum input, GLenum mapping,
                           GLenum componentUsage)
{
   GET_CURRENT_CONTEXT(ctx);
   int changed;
   GLuint err;
   NVC_ENTER(ctx, "glFinalCombinerInputNV");
   err = fxnv_set_final(&ctx->NVCombine, nvc_units(ctx), variable, input, mapping,
                        componentUsage, 0, &changed);
   if (err) {
      _mesa_error(ctx, err, "glFinalCombinerInputNV");
      return;
   }
   if (!changed)
      return;
   FLUSH_VERTICES(ctx, _NEW_TEXTURE);
   (void) fxnv_set_final(&ctx->NVCombine, nvc_units(ctx), variable, input, mapping,
                         componentUsage, 1, &changed);
}

/* ---- the getters: they run at once, also while a list is compiled -------- */

void GLAPIENTRY
_mesa_GetCombinerInputParameterfvNV(GLenum stage, GLenum portion, GLenum variable,
                                    GLenum pname, GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint v, err;
   NVC_ENTER(ctx, "glGetCombinerInputParameterfvNV");
   err = fxnv_get_input(&ctx->NVCombine, stage, portion, variable, pname, &v);
   if (err)
      _mesa_error(ctx, err, "glGetCombinerInputParameterfvNV");
   else
      params[0] = (GLfloat) v;
}

void GLAPIENTRY
_mesa_GetCombinerInputParameterivNV(GLenum stage, GLenum portion, GLenum variable,
                                    GLenum pname, GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint v, err;
   NVC_ENTER(ctx, "glGetCombinerInputParameterivNV");
   err = fxnv_get_input(&ctx->NVCombine, stage, portion, variable, pname, &v);
   if (err)
      _mesa_error(ctx, err, "glGetCombinerInputParameterivNV");
   else
      params[0] = (GLint) v;
}

void GLAPIENTRY
_mesa_GetCombinerOutputParameterfvNV(GLenum stage, GLenum portion, GLenum pname,
                                     GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint v, err;
   NVC_ENTER(ctx, "glGetCombinerOutputParameterfvNV");
   err = fxnv_get_output(&ctx->NVCombine, stage, portion, pname, &v);
   if (err)
      _mesa_error(ctx, err, "glGetCombinerOutputParameterfvNV");
   else
      params[0] = (GLfloat) v;
}

void GLAPIENTRY
_mesa_GetCombinerOutputParameterivNV(GLenum stage, GLenum portion, GLenum pname,
                                     GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint v, err;
   NVC_ENTER(ctx, "glGetCombinerOutputParameterivNV");
   err = fxnv_get_output(&ctx->NVCombine, stage, portion, pname, &v);
   if (err)
      _mesa_error(ctx, err, "glGetCombinerOutputParameterivNV");
   else
      params[0] = (GLint) v;
}

void GLAPIENTRY
_mesa_GetFinalCombinerInputParameterfvNV(GLenum variable, GLenum pname, GLfloat *params)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint v, err;
   NVC_ENTER(ctx, "glGetFinalCombinerInputParameterfvNV");
   err = fxnv_get_final(&ctx->NVCombine, variable, pname, &v);
   if (err)
      _mesa_error(ctx, err, "glGetFinalCombinerInputParameterfvNV");
   else
      params[0] = (GLfloat) v;
}

void GLAPIENTRY
_mesa_GetFinalCombinerInputParameterivNV(GLenum variable, GLenum pname, GLint *params)
{
   GET_CURRENT_CONTEXT(ctx);
   GLuint v, err;
   NVC_ENTER(ctx, "glGetFinalCombinerInputParameterivNV");
   err = fxnv_get_final(&ctx->NVCombine, variable, pname, &v);
   if (err)
      _mesa_error(ctx, err, "glGetFinalCombinerInputParameterivNV");
   else
      params[0] = (GLint) v;
}

/* ---- glGet ---------------------------------------------------------------- */

GLint
_mesa_nvcombine_get(GLcontext *ctx, GLenum pname, GLfloat out[4], GLint *color)
{
   int c = 0, n;

   *color = 0;
   if (!ctx->Extensions.NV_register_combiners)
      return 0;
   n = fxnv_get_state(&ctx->NVCombine, pname, out, &c);
   *color = c;
   return n;
}

/* ---- the installer ---------------------------------------------------------- */

void
_mesa_nvcombine_install(GLcontext *ctx)
{
   struct _glapi_table *exec = ctx->Exec;

   fxnv_init(&ctx->NVCombine);
   exec->CombinerParameterfvNV = _mesa_CombinerParameterfvNV;
   exec->CombinerParameterfNV = _mesa_CombinerParameterfNV;
   exec->CombinerParameterivNV = _mesa_CombinerParameterivNV;
   exec->CombinerParameteriNV = _mesa_CombinerParameteriNV;
   exec->CombinerInputNV = _mesa_CombinerInputNV;
   exec->CombinerOutputNV = _mesa_CombinerOutputNV;
   exec->FinalCombinerInputNV = _mesa_FinalCombinerInputNV;
   exec->GetCombinerInputParameterfvNV = _mesa_GetCombinerInputParameterfvNV;
   exec->GetCombinerInputParameterivNV = _mesa_GetCombinerInputParameterivNV;
   exec->GetCombinerOutputParameterfvNV = _mesa_GetCombinerOutputParameterfvNV;
   exec->GetCombinerOutputParameterivNV = _mesa_GetCombinerOutputParameterivNV;
   exec->GetFinalCombinerInputParameterfvNV = _mesa_GetFinalCombinerInputParameterfvNV;
   exec->GetFinalCombinerInputParameterivNV = _mesa_GetFinalCombinerInputParameterivNV;
   if (ctx->Save)
      _mesa_dlist_init_nvcombine(ctx->Save);
}
