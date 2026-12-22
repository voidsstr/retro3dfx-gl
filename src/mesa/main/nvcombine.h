/**
 * \file nvcombine.h
 * [retro3dfx 0.1.107-nv10] GL_NV_register_combiners: the 13 entry points, the
 * glGet hook and the installer. Our own code (MIT). The rules - validation,
 * initial state, queries - are drivers/glide/fxnv10.h's, pure C, pinned by a
 * host test (retro-agent tests/native/fxnv10_pin.h).
 *
 * The entry points are installed into the dispatch tables only when the
 * driver asks for it (RETROGL_NV10 names a mode: _mesa_nvcombine_install), so
 * without the switch every slot stays the no-op 0.1.105 had there.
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

#ifndef NVCOMBINE_H
#define NVCOMBINE_H

#include "mtypes.h"

/* the spec's initial state into ctx->NVCombine, and the 13 entry points into
 * ctx->Exec and ctx->Save (dlist.c _mesa_dlist_init_nvcombine) */
extern void
_mesa_nvcombine_install(GLcontext *ctx);

/* main/get.c: the six NV state values. The number of values written to out
 * (1, or 4 for a constant colour), and *color = 1 for the constants; 0 when
 * the extension is off (the caller raises its own default error then). */
extern GLint
_mesa_nvcombine_get(GLcontext *ctx, GLenum pname, GLfloat out[4], GLint *color);

extern void GLAPIENTRY
_mesa_CombinerParameterfvNV(GLenum pname, const GLfloat *params);
extern void GLAPIENTRY
_mesa_CombinerParameterfNV(GLenum pname, GLfloat param);
extern void GLAPIENTRY
_mesa_CombinerParameterivNV(GLenum pname, const GLint *params);
extern void GLAPIENTRY
_mesa_CombinerParameteriNV(GLenum pname, GLint param);
extern void GLAPIENTRY
_mesa_CombinerInputNV(GLenum stage, GLenum portion, GLenum variable, GLenum input,
                      GLenum mapping, GLenum componentUsage);
extern void GLAPIENTRY
_mesa_CombinerOutputNV(GLenum stage, GLenum portion, GLenum abOutput, GLenum cdOutput,
                       GLenum sumOutput, GLenum scale, GLenum bias, GLboolean abDotProduct,
                       GLboolean cdDotProduct, GLboolean muxSum);
extern void GLAPIENTRY
_mesa_FinalCombinerInputNV(GLenum variable, GLenum input, GLenum mapping,
                           GLenum componentUsage);
extern void GLAPIENTRY
_mesa_GetCombinerInputParameterfvNV(GLenum stage, GLenum portion, GLenum variable,
                                    GLenum pname, GLfloat *params);
extern void GLAPIENTRY
_mesa_GetCombinerInputParameterivNV(GLenum stage, GLenum portion, GLenum variable,
                                    GLenum pname, GLint *params);
extern void GLAPIENTRY
_mesa_GetCombinerOutputParameterfvNV(GLenum stage, GLenum portion, GLenum pname,
                                     GLfloat *params);
extern void GLAPIENTRY
_mesa_GetCombinerOutputParameterivNV(GLenum stage, GLenum portion, GLenum pname,
                                     GLint *params);
extern void GLAPIENTRY
_mesa_GetFinalCombinerInputParameterfvNV(GLenum variable, GLenum pname, GLfloat *params);
extern void GLAPIENTRY
_mesa_GetFinalCombinerInputParameterivNV(GLenum variable, GLenum pname, GLint *params);

#endif /* NVCOMBINE_H */
