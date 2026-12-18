/* fxcube.c - [retro3dfx 0.1.94] RETROGL_CUBEMAP=face: cube maps drawn on the
 * card face by face. The decisions (which face, the projective coordinates,
 * the split, the batching order, the depth rule of a split piece) are in
 * fxcube.h, which the host tests compile; this file is the driver around
 * them. On where RETROGL_CUBEMAP resolves to face (fxdoom3.h fxcm_active:
 * "face", or since 0.1.99 the default "doom3" inside RETROGL_EMULATE's scope);
 * under "skip" none of it runs - no hidden texture is made, no draw reaches
 * the binner. Design note: voodoo-cleanroom/docs/research/doom3-v5/
 * impl-cubeface.md.
 *
 * Storage. Each face of a cube texture is ALSO stored as a hidden 2D texture
 * object (name 0: on the shared texture list, which the texture manager's
 * eviction walks, never in the name table), level by level as the game
 * specifies it, through the ordinary 2D path - fxDDTexImage2D picks its
 * format, compresses it when the game asked for compression (and under
 * RETROGL_TEXCOMPRESS=force), and it reaches texture memory only at its first
 * face draw, evicted later like any texture. The cube keeps 0.1.93's system
 * copy of its base level for the DOT3 lookups (fxsetup.c fxcm_sample),
 * unchanged. The hidden objects are freed with the cube (fxDDTexDel), or at
 * context teardown.
 *
 * Drawing. fx_check_IsInHardware classifies a draw that samples a cube any
 * way other than DOOM 3's DOT3 bump pattern as FXD3S_CUBE when all six faces
 * are stored; fxDDChooseRenderState routes every triangle of it to this
 * file's binner through tnl's generic tables (unclipped triangles, quads,
 * and frustum-clipped polygons alike). The render start (fxvb.c
 * fxCheckTexSizes) reads the draw's directions - (s, t, r) of the cube unit's
 * coordinates after texgen and the texture matrix, q ignored as a cube-mapping
 * GPU does - and wraps tnl's clip interpolation so a clipped vertex gets its
 * direction too. Each triangle is put into a per-face bin as GrVertex copies
 * with the face's projective (s_h, t_h, q) in the cube TMU's slot, split along
 * the face boundaries first when its directions disagree. The render finish
 * draws the bins: each face's hidden texture set up through the normal path
 * (fxsetup.c fxSetupTextureFace), one grDrawVertexArrayContiguous per bin -
 * at most six texture switches a draw when the state makes the order of
 * the triangles irrelevant (fxcube.h fxcf_order_free), else in submission
 * order, switching as the face changes.
 *
 * Depth. An unsplit triangle keeps its vertices and their order, so it
 * rasterises the depth an earlier pass of the same surface stored, bit for
 * bit; a split piece's depth comes from new vertices and may miss it by a few
 * steps. Under GL_EQUAL and GL_LEQUAL a piece is therefore drawn LEQUAL
 * FXCF_SPLIT_BIAS steps nearer with depth writes off, and a GL_LEQUAL draw that
 * writes depth first draws each split triangle WHOLE, depth only, so the depth
 * it writes is the original triangle's (fxcube.h fxcf_relax, fxcf_prime;
 * fxcf_chip_state).
 */

#ifdef HAVE_CONFIG_H
#include "conf.h"
#endif

#if defined(FX)

#include "glheader.h"
#include "imports.h"
#include "mtypes.h"
#include "macros.h"
#include "colormac.h"
#include "texobj.h"
#include "teximage.h"
#include "tnl/t_context.h"
#include "tnl/t_pipeline.h"

#include "fxdrv.h"
#include "fxcube.h"

/* [retro3dfx 0.1.79] QUIT-TRACE log (fxwgl.c; this file does not include
 * windows.h) */
extern void rgl_log_x(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* the totals at context destruction (fxapi.c) */
unsigned long fxcf_draws;     /* cube draws drawn on the card, face by face */
unsigned long fxcf_ordered;   /* ... of them in submission order */
unsigned long fxcf_tris;      /* triangles binned */
unsigned long fxcf_split;     /* ... of them split along the face boundaries */
unsigned long fxcf_pieces;    /* pieces those splits made */
unsigned long fxcf_switches;  /* face texture switches (a texture setup each) */
unsigned long fxcf_relaxed;   /* split batches drawn LEQUAL + bias, depth writes off */
unsigned long fxcf_primed;    /* split triangles drawn whole first, depth only */
unsigned long fxcf_levels;    /* face levels stored as hidden 2D textures */
unsigned long fxcf_stale;     /* face levels left stale (a compressed level updated in part) */
unsigned long fxcf_notready;  /* draws dropped: a face not stored, incomplete or stale */
unsigned long fxcf_noraster;  /* draws dropped: flat/two-side lit/offset/unfilled/stippled */
unsigned long fxcf_soft;      /* draws dropped: software needed for another reason */
unsigned long fxcf_prims;     /* points and lines dropped from face draws */
unsigned long fxcf_lost;      /* triangles a face without storage could not draw */
unsigned long fxcf_layout;    /* draws dropped: the vertex emit did not carry the cube's
                               * unit in the slot its TMU reads (fxcf_slot vs tmu_source) */
unsigned long fxcf_paletted;  /* draws dropped: a paletted cube with the shared palette off
                               * (fxcube.h fxcf_palette_ok) */
unsigned long fxcf_early;     /* [0.1.94 review] bins drawn before the render finish because
                               * the draw went on from triangles to points or lines
                               * (fxcfLeaveTriangles) */

/* ------------------------------------------------------------------ */
/* the hidden face textures of each cube                                */
/* ------------------------------------------------------------------ */

typedef struct fxcf_cube_t {
   struct fxcf_cube_t *next;
   const struct gl_texture_object *cube;
   struct gl_texture_object *face[FXCF_NFACES];
   GLuint stale[FXCF_NFACES];          /* a bit per level that could not be updated */
} fxcf_cube;

static fxcf_cube *fxcf_list;

/* the entry for cube (moved to the front), made when create is set */
static fxcf_cube *
fxcf_find(const struct gl_texture_object *cube, GLboolean create)
{
   fxcf_cube *c, *prev = NULL;

   for (c = fxcf_list; c; prev = c, c = c->next)
      if (c->cube == cube) {
         if (prev) {
            prev->next = c->next;
            c->next = fxcf_list;
            fxcf_list = c;
         }
         return c;
      }
   if (!create)
      return NULL;
   c = (fxcf_cube *) CALLOC(sizeof(fxcf_cube));
   if (!c)
      return NULL;
   c->cube = cube;
   c->next = fxcf_list;
   fxcf_list = c;
   return c;
}

/* face f's hidden 2D texture, made on its first level. Its parameters start
 * as values no cube has, so the first fxcf_sync pushes every one through
 * fxDDTexParam. */
static struct gl_texture_object *
fxcf_face_obj(GLcontext *ctx, fxcf_cube *c, GLuint f)
{
   struct gl_texture_object *fo = c->face[f];

   if (fo)
      return fo;
   fo = _mesa_new_texture_object(ctx, 0, GL_TEXTURE_2D);
   if (!fo)
      return NULL;
   fo->MinFilter = 0;
   fo->MagFilter = 0;
   fo->WrapS = 0;
   fo->WrapT = 0;
   fo->BaseLevel = -1;
   fo->MaxLevel = -1;
   /* on the shared list (the eviction walk), not in the name table */
   _mesa_save_texture_object(ctx, fo);
   c->face[f] = fo;
   return fo;
}

static void
fxcf_free_face(GLcontext *ctx, struct gl_texture_object *fo)
{
   _mesa_remove_texture_object(ctx, fo);
   if (fo->DriverData)
      fxDDTexDel(ctx, fo);      /* texture memory, driver data, images, object */
   else
      _mesa_delete_texture_object(ctx, fo);
}

static void
fxcf_free_entry(GLcontext *ctx, fxcf_cube *c)
{
   int f;
   for (f = 0; f < FXCF_NFACES; f++)
      if (c->face[f])
         fxcf_free_face(ctx, c->face[f]);
   FREE(c);
}

/* glDeleteTextures of a cube (fxddtex.c fxDDTexDel): its faces go with it */
void
fxcfCubeDeleted(GLcontext *ctx, struct gl_texture_object *cube)
{
   fxcf_cube *c, *prev = NULL;

   for (c = fxcf_list; c; prev = c, c = c->next)
      if (c->cube == cube) {
         if (prev)
            prev->next = c->next;
         else
            fxcf_list = c->next;
         fxcf_free_entry(ctx, c);
         return;
      }
}

/* the per-draw arrays (below) */
static float (*fxcf_dir)[3];
static GLubyte *fxcf_vface;
static GLuint fxcf_size;
/* bins 2f (face f's whole triangles), 2f + 1 (its split pieces) and
 * FXCF_PRIME (the split triangles whole, for their depth-only pass) */
#define FXCF_PRIME (2 * FXCF_NFACES)
#define FXCF_KEYS (2 * FXCF_NFACES + 1)
#define FXCF_BIN  384      /* vertices per bin: 128 triangles */
static GrVertex *fxcf_binmem;
static GrVertex *fxcf_bin[FXCF_KEYS];
static GLuint fxcf_bin_n[FXCF_KEYS];

/* Context teardown (fxdd.c fxDDDestroyFxMesaContext), BEFORE Mesa frees the
 * shared state: that frees the named textures without unlinking them from
 * the shared list, so a cube deleted there must not have to walk it. Every
 * hidden face goes now, while the list is whole. */
void
fxcfFreeAll(GLcontext *ctx)
{
   while (fxcf_list) {
      fxcf_cube *c = fxcf_list;
      fxcf_list = c->next;
      fxcf_free_entry(ctx, c);
   }
   if (fxcf_dir) {
      FREE(fxcf_dir);
      fxcf_dir = NULL;
   }
   if (fxcf_vface) {
      FREE(fxcf_vface);
      fxcf_vface = NULL;
   }
   fxcf_size = 0;
   if (fxcf_binmem) {
      ALIGN_FREE(fxcf_binmem);
      fxcf_binmem = NULL;
   }
}

static GLuint
fxcf_face_of_target(GLenum target)
{
   return (GLuint) target - (GLuint) GL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB;
}

/* the level image of a hidden face, emptied for a new specification */
static struct gl_texture_image *
fxcf_level(GLcontext *ctx, struct gl_texture_object *fo, GLint level)
{
   struct gl_texture_image *img = fo->Image[0][level];

   if (!img) {
      img = ctx->Driver.NewTextureImage(ctx);
      if (!img)
         return NULL;
      _mesa_set_tex_image(fo, GL_TEXTURE_2D, level, img);
   }
   else if (img->Data && !img->IsClientData) {
      MESA_PBUFFER_FREE(img->Data);
   }
   img->Data = NULL;
   img->FetchTexelc = NULL;
   img->FetchTexelf = NULL;
   return img;
}

static void
fxcf_fetch_defaults(struct gl_texture_image *img)
{
   if (img->TexFormat) {
      if (!img->FetchTexelc)
         img->FetchTexelc = img->TexFormat->FetchTexel2D;
      if (!img->FetchTexelf)
         img->FetchTexelf = img->TexFormat->FetchTexel2Df;
   }
}

/* glTexImage2D of a cube face (fxddtex.c fxDDTexImage2D, after 0.1.93's own
 * system copy): the level, as the game gave it, into the face's hidden 2D
 * texture through the ordinary 2D path. RETROGL_EAGER_TEX is held off for
 * it - a face that is never drawn as one (DOOM 3's normalisation and ambient
 * cubes) never takes texture memory. */
void
fxcfTexImage(GLcontext *ctx, struct gl_texture_object *cube, GLenum target,
             GLint level, GLint internalFormat, GLint width, GLint height,
             GLint border, GLenum format, GLenum type, const GLvoid *pixels,
             const struct gl_pixelstore_attrib *packing)
{
   GLuint f = fxcf_face_of_target(target);
   fxcf_cube *c;
   struct gl_texture_object *fo;
   struct gl_texture_image *img;
   int eager = fxst_eager;

   if (f >= FXCF_NFACES || level < 0 || level >= MAX_TEXTURE_LEVELS || border)
      return;
   c = fxcf_find(cube, GL_TRUE);
   fo = c ? fxcf_face_obj(ctx, c, f) : NULL;
   img = fo ? fxcf_level(ctx, fo, level) : NULL;
   if (!img) {
      _mesa_error(ctx, GL_OUT_OF_MEMORY, "glTexImage2D(cube face texture)");
      return;
   }
   _mesa_init_teximage_fields(ctx, GL_TEXTURE_2D, img, width, height, 1,
                              border, internalFormat);
   fxst_eager = 0;
   fxDDTexImage2D(ctx, GL_TEXTURE_2D, level, internalFormat, width, height,
                  border, format, type, pixels, packing, fo, img);
   fxst_eager = eager;
   fxcf_fetch_defaults(img);
   fo->Complete = GL_FALSE;
   c->stale[f] &= ~(1u << level);
   fxcf_levels++;
}

/* glCompressedTexImage2D of a cube face (fxDDCompressedTexImage2D) */
void
fxcfCompressedTexImage(GLcontext *ctx, struct gl_texture_object *cube,
                       GLenum target, GLint level, GLint internalFormat,
                       GLsizei width, GLsizei height, GLint border,
                       GLsizei imageSize, const GLvoid *data)
{
   GLuint f = fxcf_face_of_target(target);
   fxcf_cube *c;
   struct gl_texture_object *fo;
   struct gl_texture_image *img;
   int eager = fxst_eager;

   if (f >= FXCF_NFACES || level < 0 || level >= MAX_TEXTURE_LEVELS || border)
      return;
   c = fxcf_find(cube, GL_TRUE);
   fo = c ? fxcf_face_obj(ctx, c, f) : NULL;
   img = fo ? fxcf_level(ctx, fo, level) : NULL;
   if (!img) {
      _mesa_error(ctx, GL_OUT_OF_MEMORY, "glCompressedTexImage2D(cube face texture)");
      return;
   }
   _mesa_init_teximage_fields(ctx, GL_TEXTURE_2D, img, width, height, 1,
                              border, internalFormat);
   if (!img->IsCompressed) {           /* not a format this board stores */
      c->stale[f] |= 1u << level;
      fxcf_stale++;
      return;
   }
   fxst_eager = 0;
   fxDDCompressedTexImage2D(ctx, GL_TEXTURE_2D, level, internalFormat, width,
                            height, border, imageSize, data, fo, img);
   fxst_eager = eager;
   fxcf_fetch_defaults(img);
   fo->Complete = GL_FALSE;
   c->stale[f] &= ~(1u << level);
   fxcf_levels++;
}

/* a face level updated in part where its hidden copy cannot follow: the
 * cube's face draws drop until that level is specified again (counted, and
 * the first few logged - never a face drawn from texels the game replaced) */
static void
fxcf_mark_stale(fxcf_cube *c, GLuint f, GLint level, const char *why)
{
   c->stale[f] |= 1u << level;
   fxcf_stale++;
   if (fxcf_stale <= 4)
      rgl_log_x("cubeface: cube %u face %u level %d %s - its face draws are dropped until "
                "the level is specified again", (unsigned) c->cube->Name, f, level, why);
}

/* glTexSubImage2D / glCopyTexSubImage2D into a cube face (fxDDTexSubImage2D) */
void
fxcfTexSubImage(GLcontext *ctx, struct gl_texture_object *cube, GLenum target,
                GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                GLsizei height, GLenum format, GLenum type,
                const GLvoid *pixels, const struct gl_pixelstore_attrib *packing)
{
   GLuint f = fxcf_face_of_target(target);
   fxcf_cube *c = fxcf_find(cube, GL_FALSE);
   struct gl_texture_object *fo;
   struct gl_texture_image *img;
   int eager = fxst_eager;

   if (!c || f >= FXCF_NFACES || level < 0 || level >= MAX_TEXTURE_LEVELS)
      return;
   fo = c->face[f];
   img = fo ? fo->Image[0][level] : NULL;
   if (!img || !img->Data || !img->DriverData)
      return;
   if (img->IsCompressed) {
      /* the 2D path stores a sub-image into compressed texels only on block
       * boundaries Mesa checked against the cube's own (uncompressed) copy */
      fxcf_mark_stale(c, f, level, "updated in part while stored compressed");
      return;
   }
   fxst_eager = 0;
   fxDDTexSubImage2D(ctx, GL_TEXTURE_2D, level, xoffset, yoffset, width, height,
                     format, type, pixels, packing, fo, img);
   fxst_eager = eager;
}

/* glCompressedTexSubImage2D into a cube face (fxDDCompressedTexSubImage2D) */
void
fxcfCompressedTexSubImage(GLcontext *ctx, struct gl_texture_object *cube,
                          GLenum target, GLint level)
{
   GLuint f = fxcf_face_of_target(target);
   fxcf_cube *c = fxcf_find(cube, GL_FALSE);
   (void) ctx;
   if (c && f < FXCF_NFACES && level >= 0 && level < MAX_TEXTURE_LEVELS && c->face[f])
      fxcf_mark_stale(c, f, level, "updated by glCompressedTexSubImage2D");
}

/* the cube's sampling parameters onto a hidden face, through the ordinary
 * hook (fxDDTexParam), only where they differ */
static void
fxcf_param(GLcontext *ctx, struct gl_texture_object *fo, GLenum pname, GLenum value)
{
   GLfloat p = (GLfloat) value;
   fxDDTexParam(ctx, GL_TEXTURE_2D, fo, pname, &p);
   fo->Complete = GL_FALSE;
}

static void
fxcf_sync(GLcontext *ctx, const struct gl_texture_object *cube,
          struct gl_texture_object *fo)
{
   int eager = fxst_eager;

   fxst_eager = 0;
   if (fo->MinFilter != cube->MinFilter) {
      fo->MinFilter = cube->MinFilter;
      fxcf_param(ctx, fo, GL_TEXTURE_MIN_FILTER, cube->MinFilter);
   }
   if (fo->MagFilter != cube->MagFilter) {
      fo->MagFilter = cube->MagFilter;
      fxcf_param(ctx, fo, GL_TEXTURE_MAG_FILTER, cube->MagFilter);
   }
   if (fo->WrapS != cube->WrapS) {
      fo->WrapS = cube->WrapS;
      fxcf_param(ctx, fo, GL_TEXTURE_WRAP_S, cube->WrapS);
   }
   if (fo->WrapT != cube->WrapT) {
      fo->WrapT = cube->WrapT;
      fxcf_param(ctx, fo, GL_TEXTURE_WRAP_T, cube->WrapT);
   }
   if (fo->BaseLevel != cube->BaseLevel) {
      fo->BaseLevel = cube->BaseLevel;
      fxcf_param(ctx, fo, GL_TEXTURE_BASE_LEVEL, (GLenum) cube->BaseLevel);
   }
   if (fo->MaxLevel != cube->MaxLevel) {
      fo->MaxLevel = cube->MaxLevel;
      fxcf_param(ctx, fo, GL_TEXTURE_MAX_LEVEL, (GLenum) cube->MaxLevel);
   }
   fxst_eager = eager;
   fo->Priority = cube->Priority;
   fo->MinLod = cube->MinLod;
   fo->MaxLod = cube->MaxLod;
   fo->LodBias = cube->LodBias;
}

/* fx_check_IsInHardware (fxdd.c fxd3_classify): whether unit `unit`'s cube
 * can be drawn face by face - every face stored, complete with the cube's
 * parameters, none stale */
GLboolean
fxcfReady(GLcontext *ctx, GLuint unit)
{
   struct gl_texture_object *cube = ctx->Texture.Unit[unit]._Current;
   fxcf_cube *c;
   int f;

   if (!cube || cube->Target != GL_TEXTURE_CUBE_MAP_ARB || !cube->Image[0][0])
      return GL_FALSE;
   c = fxcf_find(cube, GL_FALSE);
   if (!c)
      return GL_FALSE;
   for (f = 0; f < FXCF_NFACES; f++) {
      struct gl_texture_object *fo = c->face[f];
      int l;
      if (!fo || !fo->DriverData || !fo->Image[0][0] || c->stale[f])
         return GL_FALSE;
      fxcf_sync(ctx, cube, fo);
      if (!fo->Complete) {
         _mesa_test_texobj_completeness(ctx, fo);
         if (!fo->Complete)
            return GL_FALSE;
         /* a level whose storage could not be allocated would be
          * downloaded from nothing */
         for (l = 0; l < MAX_TEXTURE_LEVELS; l++)
            if (fo->Image[0][l] && (!fo->Image[0][l]->Data || !fo->Image[0][l]->DriverData)) {
               fo->Complete = GL_FALSE;
               return GL_FALSE;
            }
      }
   }
   return GL_TRUE;
}

/* ------------------------------------------------------------------ */
/* the binner                                                           */
/* ------------------------------------------------------------------ */

/* one draw's state, set at its render start */
static struct {
   fxcf_cube *cube;          /* the cube's entry, NULL outside a face draw */
   GLuint unit;              /* the GL unit sampling it */
   GLuint slot;              /* the GrVertex tmuvtx slot that unit's coordinates use */
   GLboolean single;         /* the only enabled unit: both slots carry it */
   GLboolean ptex;           /* the vertex format is projective: the emit wrote each slot's W */
   GLboolean ordered;        /* submission order (fxcf_order_free said no) */
   GLboolean relax;          /* split pieces LEQUAL + bias, depth writes off (fxcf_relax) */
   GLboolean prime;          /* ... each split triangle drawn whole first, depth only (fxcf_prime) */
   int chip;                 /* the chip's depth/colour writes: FXCF_OWN, _RELAXED, _PRIMING */
   GLint curFace;            /* the face set up on the chip, -1 none */
   GLint runKey;             /* ordered: the bin holding the current run, -1 none */
   float k;                  /* the draw's direction scale */
   tnl_interp_func next;     /* the interpolation the binner wraps */
} fxcf;

#define FXCF_HINT (GR_STWHINT_W_DIFF_TMU0 | GR_STWHINT_ST_DIFF_TMU1 | GR_STWHINT_W_DIFF_TMU1)

static GLboolean
fxcf_arrays(GLuint size)
{
   int k;

   if (size > fxcf_size) {
      float (*d)[3] = (float (*)[3]) MALLOC(size * 3 * sizeof(float));
      GLubyte *v = (GLubyte *) MALLOC(size);
      if (!d || !v) {
         if (d) FREE(d);
         if (v) FREE(v);
         return GL_FALSE;
      }
      if (fxcf_dir) FREE(fxcf_dir);
      if (fxcf_vface) FREE(fxcf_vface);
      fxcf_dir = d;
      fxcf_vface = v;
      fxcf_size = size;
   }
   if (!fxcf_binmem) {
      fxcf_binmem = (GrVertex *) ALIGN_MALLOC(FXCF_KEYS * FXCF_BIN * sizeof(GrVertex), 32);
      if (!fxcf_binmem)
         return GL_FALSE;
      for (k = 0; k < FXCF_KEYS; k++)
         fxcf_bin[k] = fxcf_binmem + k * FXCF_BIN;
   }
   return GL_TRUE;
}

/* the clip interpolation, wrapped: a vertex the frustum clip makes gets its
 * direction the way Mesa's INTERP_4F makes its clip coordinates */
static void
fxcf_interp(GLcontext *ctx, GLfloat t, GLuint dst, GLuint out, GLuint in,
            GLboolean force_boundary)
{
   fxcf.next(ctx, t, dst, out, in, force_boundary);
   if (dst < fxcf_size && out < fxcf_size && in < fxcf_size) {
      int c;
      for (c = 0; c < 3; c++)
         fxcf_dir[dst][c] = fxcf_dir[out][c] + t * (fxcf_dir[in][c] - fxcf_dir[out][c]);
      fxcf_vface[dst] = (GLubyte) fxcf_face(fxcf_dir[dst]);
   }
}

/* the cube's projective coordinates into a vertex: (s_h, t_h, q) x 1/w in the
 * cube's slot - in both when it is the only unit, whichever TMU its face
 * lands on - and, beside a non-projective texture, that texture's slot's W
 * made explicit (the hint enables a W per TMU). s and t are scaled to the
 * face texture at the flush. */
static __inline void
fxcf_slots(GrVertex *v, const float c[3], GLfloat oow)
{
   GrTmuVertex *t = &v->tmuvtx[fxcf.slot];

   t->sow = c[0] * oow;
   t->tow = c[1] * oow;
   t->oow = c[2] * oow;
   if (fxcf.single)
      v->tmuvtx[1 - fxcf.slot] = *t;
   else if (!fxcf.ptex)
      v->tmuvtx[1 - fxcf.slot].oow = oow;
}

static __inline void
fxcf_put(GrVertex *dst, const GrVertex *src, const float r[3], int f)
{
   float c[3];

   *dst = *src;
   fxcf_coords(f, r, fxcf.k, c);
   fxcf_slots(dst, c, src->oow);
}

/* a split triangle's vertex for its depth-only pass (FXCF_PRIME): as the emit
 * made it - position, depth and W bit for bit the triangle's own - with the
 * cube's slot at a constant texel: no face is sampled and only depth is
 * written */
static __inline void
fxcf_whole(GrVertex *dst, const GrVertex *src)
{
   static const float c[3] = { 0.0f, 0.0f, 1.0f };

   *dst = *src;
   fxcf_slots(dst, c, src->oow);
}

static __inline GLubyte
fxcf_ub(float x)
{
   x += 0.5f;
   if (!(x >= 0.0f))
      return 0;
   if (x >= 255.0f)
      return 255;
   return (GLubyte) (GLint) x;
}

/* A piece vertex as a GrVertex: an original vertex is copied as it is (its
 * position bit for bit the depth pass's own); any other is made from the
 * parent's vertices with its clip-space barycentrics - clip coordinates,
 * colours, fog and each slot's coordinates x w are linear in them, as Mesa's
 * clip interpolation treats them - then projected like the emit does. Only
 * the non-zero weights are summed, so a point two triangles cut from their
 * shared edge (fxcube.h fxcf_edge_point: the same two weights) comes out the
 * same bits in both. */
static void
fxcf_make(GLcontext *ctx, const GLuint e[3], const fxcf_pv *p, int f, GrVertex *dst)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   struct vertex_buffer *VB = &TNL_CONTEXT(ctx)->vb;
   const GLfloat *const s = ctx->Viewport._WindowMap.m;
   float clip[4], col[4], spec[3], fog = 0.0f, tex[2][3], c[3], oow;
   int i, j;

   for (i = 0; i < 3; i++)
      if (p->l[i] == 1.0f && p->l[(i + 1) % 3] == 0.0f && p->l[(i + 2) % 3] == 0.0f) {
         fxcf_put(dst, fxMesa->verts + e[i], p->r, f);
         return;
      }
   for (j = 0; j < 4; j++)
      clip[j] = col[j] = 0.0f;
   for (j = 0; j < 3; j++)
      spec[j] = tex[0][j] = tex[1][j] = 0.0f;
   for (i = 0; i < 3; i++) {
      const float w = p->l[i];
      const GrVertex *v = fxMesa->verts + e[i];
      const GLfloat *cp;
      float iw;
      if (w == 0.0f)
         continue;
      cp = (const GLfloat *) ((const GLubyte *) VB->ClipPtr->data + e[i] * VB->ClipPtr->stride);
      for (j = 0; j < 4; j++)
         clip[j] += w * cp[j];
      for (j = 0; j < 4; j++)
         col[j] += w * (float) v->pargb[j];
      for (j = 0; j < 3; j++)
         spec[j] += w * (float) v->pspec[j];
      fog += w * v->fog;
      iw = v->oow != 0.0f ? 1.0f / v->oow : 1.0f;
      for (j = 0; j < 2; j++) {
         tex[j][0] += w * (v->tmuvtx[j].sow * iw);
         tex[j][1] += w * (v->tmuvtx[j].tow * iw);
         tex[j][2] += w * (v->tmuvtx[j].oow * iw);
      }
   }
   *dst = fxMesa->verts[e[0]];          /* psize, padding */
   oow = clip[3] != 0.0f ? 1.0f / clip[3] : 1.0f;
   dst->x = s[0] * (clip[0] * oow) + s[12];
   dst->y = s[5] * (clip[1] * oow) + s[13];
   dst->ooz = s[10] * (clip[2] * oow) + s[14];
   dst->oow = oow;
   if (fxMesa->snapVertices) {
      dst->x = ((int) (dst->x * 16.0f)) * (1.0f / 16.0f);
      dst->y = ((int) (dst->y * 16.0f)) * (1.0f / 16.0f);
   }
   for (j = 0; j < 4; j++)
      dst->pargb[j] = fxcf_ub(col[j]);
   for (j = 0; j < 3; j++)
      dst->pspec[j] = fxcf_ub(spec[j]);
   dst->fog = fog;
   for (j = 0; j < 2; j++) {
      dst->tmuvtx[j].sow = tex[j][0] * oow;
      dst->tmuvtx[j].tow = tex[j][1] * oow;
      dst->tmuvtx[j].oow = tex[j][2] * oow;
   }
   fxcf_coords(f, p->r, fxcf.k, c);
   fxcf_slots(dst, c, oow);
}

/* The chip's depth and colour writes for what a bin holds: the draw's own
 * (FXCF_OWN, as fxsetup.c programmed them for the draw); a split piece's relax
 * (FXCF_RELAXED: LEQUAL FXCF_SPLIT_BIAS steps nearer, depth writes off - the
 * bias would be written); a split triangle drawn whole first (FXCF_PRIMING:
 * the draw's own depth test, writes and bias, colour writes off). Each change
 * takes back only what the state it leaves had changed, through the driver's
 * own setup functions. */
#define FXCF_OWN      0
#define FXCF_RELAXED  1
#define FXCF_PRIMING  2

static void
fxcf_chip_state(GLcontext *ctx, int want)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);

   if (fxcf.chip == want)
      return;
   if (want == FXCF_RELAXED) {
      grDepthBufferFunction(GR_CMP_LEQUAL);
      grDepthBiasLevel(fxMesa->zbiasLevel - FXCF_SPLIT_BIAS);
      grDepthMask(FXFALSE);
   }
   else if (fxcf.chip == FXCF_RELAXED) {
      fxSetupDepthTest(ctx);
      grDepthBiasLevel(fxMesa->zbiasLevel);
   }
   if (want == FXCF_PRIMING) {
      if (fxMesa->colDepth == 32)
         fxMesa->Glide.grColorMaskExt(FXFALSE, FXFALSE, FXFALSE, FXFALSE);
      else
         grColorMask(FXFALSE, FXFALSE);
   }
   else if (fxcf.chip == FXCF_PRIMING)
      fxSetupColorMask(ctx);
   fxcf.chip = want;
}

/* draw bin `key` (face key / 2; key & 1 = split pieces) with its face */
static void
fxcf_flush(GLcontext *ctx, int key)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   GLuint n = fxcf_bin_n[key], i;
   int face = key >> 1;
   GrVertex *v = fxcf_bin[key];
   struct gl_texture_object *fo;
   tfxTexInfo *ti;

   fxcf_bin_n[key] = 0;
   if (n < 3 || !fxcf.cube)
      return;
   if (key == FXCF_PRIME) {
      /* split triangles whole, depth only: no face is sampled */
      fxcf_chip_state(ctx, FXCF_PRIMING);
      fxcf_primed += n / 3;
      grDrawVertexArrayContiguous(GR_TRIANGLES, n, v, sizeof(GrVertex));
      return;
   }
   /* split pieces come after their triangles' depth: in submission order
    * that run was drawn as the run changed; face by face, every split
    * triangle's goes before the first pieces drawn */
   if ((key & 1) && fxcf.prime && fxcf_bin_n[FXCF_PRIME])
      fxcf_flush(ctx, FXCF_PRIME);
   fo = fxcf.cube->face[face];
   ti = fo ? fxTMGetTexInfo(fo) : NULL;
   if (!ti) {
      fxcf_lost += n / 3;
      return;
   }
   if (fxcf.curFace != face) {
      fxSetupTextureFace(ctx, fxcf.unit, fo);
      FX_grHints(GR_HINT_STWHINT, FXCF_HINT);
      fxMesa->stw_hint_state = FXCF_HINT;
      fxcf.curFace = face;
      fxcf_switches++;
   }
   for (i = 0; i < n; i++) {
      v[i].tmuvtx[fxcf.slot].sow *= ti->sScale;
      v[i].tmuvtx[fxcf.slot].tow *= ti->tScale;
      if (fxcf.single) {
         v[i].tmuvtx[1 - fxcf.slot].sow *= ti->sScale;
         v[i].tmuvtx[1 - fxcf.slot].tow *= ti->tScale;
      }
   }
   if ((key & 1) && fxcf.relax) {
      fxcf_chip_state(ctx, FXCF_RELAXED);
      fxcf_relaxed++;
   }
   else
      fxcf_chip_state(ctx, FXCF_OWN);
   grDrawVertexArrayContiguous(GR_TRIANGLES, n, v, sizeof(GrVertex));
}

/* room for n vertices in bin `key` (n <= FXCF_BIN); ordered, a run of
 * another key is drawn first */
static GrVertex *
fxcf_room(GLcontext *ctx, int key, GLuint n)
{
   GrVertex *v;

   if (fxcf.ordered) {
      if (fxcf.runKey >= 0 && fxcf.runKey != key && fxcf_bin_n[fxcf.runKey])
         fxcf_flush(ctx, fxcf.runKey);
      fxcf.runKey = key;
   }
   if (fxcf_bin_n[key] + n > FXCF_BIN)
      fxcf_flush(ctx, key);
   v = fxcf_bin[key] + fxcf_bin_n[key];
   fxcf_bin_n[key] += n;
   return v;
}

/* one triangle, as tnl gives it (the order of its vertices is the depth
 * pass's, so an unsplit one rasterises with that pass's own depth) */
static void
fxcf_tri(GLcontext *ctx, GLuint e0, GLuint e1, GLuint e2)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   int f;

   if (!fxcf.cube || e0 >= fxcf_size || e1 >= fxcf_size || e2 >= fxcf_size) {
      fxcf_lost++;      /* the render start found no cube (cannot happen after fxcfReady) */
      return;
   }
   f = fxcf_vface[e0];
   fxcf_tris++;
   if (f == fxcf_vface[e1] && f == fxcf_vface[e2]) {
      GrVertex *v = fxcf_room(ctx, f * 2, 3);
      fxcf_put(v, fxMesa->verts + e0, fxcf_dir[e0], f);
      fxcf_put(v + 1, fxMesa->verts + e1, fxcf_dir[e1], f);
      fxcf_put(v + 2, fxMesa->verts + e2, fxcf_dir[e2], f);
      return;
   }
   fxcf_split++;
   if (fxcf.prime) {
      /* the whole triangle first, depth only (fxcube.h fxcf_prime) */
      GrVertex *v = fxcf_room(ctx, FXCF_PRIME, 3);
      fxcf_whole(v, fxMesa->verts + e0);
      fxcf_whole(v + 1, fxMesa->verts + e1);
      fxcf_whole(v + 2, fxMesa->verts + e2);
   }
   {
      fxcf_pv poly[FXCF_MAXPOLY];
      GrVertex gv[FXCF_MAXPOLY];
      GLuint e[3];
      unsigned rank[3];
      int face, n, i;

      e[0] = e0; e[1] = e1; e[2] = e2;
      /* a tie-break only: an edge is cut from the end its VALUES order first
       * (fxcube.h fxcf_first) - the same edge may reach the binner through
       * separate vertex copies at other indices */
      rank[0] = e0; rank[1] = e1; rank[2] = e2;
      for (face = 0; face < FXCF_NFACES; face++) {
         if (fxcf_reject(face, fxcf_dir[e0], fxcf_dir[e1], fxcf_dir[e2]))
            continue;
         n = fxcf_clip(face, fxcf_dir[e0], fxcf_dir[e1], fxcf_dir[e2], rank, poly);
         if (n < 3)
            continue;
         fxcf_pieces++;
         for (i = 0; i < n; i++)
            fxcf_make(ctx, e, &poly[i], face, &gv[i]);
         for (i = 1; i + 1 < n; i++) {
            GrVertex *v = fxcf_room(ctx, face * 2 + 1, 3);
            v[0] = gv[0];
            v[1] = gv[i];
            v[2] = gv[i + 1];
         }
      }
   }
}

static void
fxcf_triangle(GLcontext *ctx, GLuint e0, GLuint e1, GLuint e2)
{
   fxcf_tri(ctx, e0, e1, e2);
}

/* a quad as the fx path draws it: the fan (v3, v0, v1, v2) */
static void
fxcf_quad(GLcontext *ctx, GLuint e0, GLuint e1, GLuint e2, GLuint e3)
{
   fxcf_tri(ctx, e3, e0, e1);
   fxcf_tri(ctx, e3, e1, e2);
}

/* a frustum-clipped polygon as fxFastRenderClippedPoly draws it: a fan */
static void
fxcf_clipped_poly(GLcontext *ctx, const GLuint *elts, GLuint n)
{
   GLuint i;
   for (i = 2; i < n; i++)
      fxcf_tri(ctx, elts[0], elts[i - 1], elts[i]);
}

/* points and lines of a face draw are not drawn (no face to pick for a
 * line that crosses one, and no game here draws them cube-mapped) */
static void
fxcf_points(GLcontext *ctx, GLuint first, GLuint last)
{
   (void) ctx;
   if (last > first)
      fxcf_prims += last - first;
}

static void
fxcf_line(GLcontext *ctx, GLuint v0, GLuint v1)
{
   (void) ctx; (void) v0; (void) v1;
   fxcf_prims++;
}

/* fxtris.c fxDDChooseRenderState: every primitive of a face draw through
 * tnl's generic tables to the binner */
void
fxcfInstallRender(GLcontext *ctx)
{
   TNLcontext *tnl = TNL_CONTEXT(ctx);

   tnl->Driver.Render.Points = fxcf_points;
   tnl->Driver.Render.Line = fxcf_line;
   tnl->Driver.Render.ClippedLine = fxcf_line;
   tnl->Driver.Render.Triangle = fxcf_triangle;
   tnl->Driver.Render.Quad = fxcf_quad;
   tnl->Driver.Render.PrimTabVerts = _tnl_render_tab_verts;
   tnl->Driver.Render.PrimTabElts = _tnl_render_tab_elts;
   tnl->Driver.Render.ClippedPolygon = fxcf_clipped_poly;
}

/* the cube unit's texture coordinate i as a direction: (s, t, r), the
 * missing components 0 */
static __inline void
fxcf_read(const GLvector4f *tc, GLuint i, float r[3])
{
   const GLfloat *p = (const GLfloat *) ((const GLubyte *) tc->data + i * tc->stride);
   r[0] = p[0];
   r[1] = tc->size > 1 ? p[1] : 0.0f;
   r[2] = tc->size > 2 ? p[2] : 0.0f;
}

/* fxvb.c fxCheckTexSizes, the render start of a face draw (after the
 * projective switch there - the binner wraps the interpolation it left) */
void
fxcfRenderStart(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   struct vertex_buffer *VB = &tnl->vb;
   GLuint unit = (GLuint) fxMesa->cfUnit;
   const GLvector4f *tc = VB->TexCoordPtr[unit];
   GLuint i, count = VB->Count;
   float m = 0.0f;
   int k;

   fxcf.cube = NULL;           /* until all is in place: its triangles count as lost */
   if (!tc || !tc->data || !fxcf_arrays(VB->Size))
      return;
   /* The slot the cube's (s_h, t_h, q) go in, from the units the vertex emit
    * carries - fxdoom3.h fxd3_emit_units, the function fxvb.c
    * fxChooseVertexState takes them from (a face draw is neither DOT3 state:
    * every enabled unit) - and cross-checked against the sources that choice
    * left in tmu_source: a disagreement would put the face's coordinates in
    * a slot its TMU does not read, so such a draw is lost and counted, never
    * drawn from the wrong coordinates. */
   {
      const GLuint units = fxd3_emit_units(ctx->Texture._EnabledUnits,
                                           fxMesa->d3state == FXD3S_DOT3,
                                           fxMesa->d3state == FXD3S_DOT3V);
      const int slot = fxcf_slot(units, (int) unit);

      if (slot < 0 || fxMesa->tmu_source[slot] != unit) {
         fxcf_layout++;
         if (fxcf_layout <= 4)
            rgl_log_x("cubeface: unit %u's coordinates are not in the slot its TMU reads "
                      "(units 0x%x, tmu_source %u/%u) - the draw is dropped",
                      unit, units, fxMesa->tmu_source[0], fxMesa->tmu_source[1]);
         return;
      }
      fxcf.slot = (GLuint) slot;
      fxcf.single = fxcf_single(units, (int) unit) ? GL_TRUE : GL_FALSE;
   }
   fxcf.cube = fxcf_find(ctx->Texture.Unit[unit]._Current, GL_FALSE);
   if (!fxcf.cube)
      return;
   for (i = 0; i < count; i++) {
      int c;
      fxcf_read(tc, i, fxcf_dir[i]);
      fxcf_vface[i] = (GLubyte) fxcf_face(fxcf_dir[i]);
      for (c = 0; c < 3; c++) {
         float a = fxcf_dir[i][c] < 0 ? -fxcf_dir[i][c] : fxcf_dir[i][c];
         if (a > m)
            m = a;
      }
   }
   fxcf.k = m > 0.0f ? 1.0f / m : 1.0f;
   fxcf.unit = unit;
   fxcf.ptex = (fxMesa->SetupIndex & SETUP_PTEX) != 0;
   {
      const GLboolean wrgb = ctx->Color.ColorMask[RCOMP] || ctx->Color.ColorMask[GCOMP]
                          || ctx->Color.ColorMask[BCOMP];
      const GLboolean wa = ctx->Color.ColorMask[ACOMP] && fxMesa->haveHwAlpha;
      const GLboolean ztest = ctx->Depth.Test && fxMesa->haveZBuffer;
      const int swrite = ctx->Stencil.Enabled && ctx->Stencil.WriteMask[0]
                      && (ctx->Stencil.FailFunc[0] != GL_KEEP || ctx->Stencil.ZFailFunc[0] != GL_KEEP
                          || ctx->Stencil.ZPassFunc[0] != GL_KEEP);
      fxcf.ordered = !fxcf_order_free(ctx->Color.BlendEnabled,
                                      ctx->Color.BlendEquationRGB, ctx->Color.BlendEquationA,
                                      ctx->Color.BlendSrcRGB, ctx->Color.BlendDstRGB,
                                      ctx->Color.BlendSrcA, ctx->Color.BlendDstA,
                                      wrgb, wa, ztest, ctx->Depth.Mask, ctx->Depth.Func,
                                      swrite);
      fxcf.relax = fxcf_relax(ztest, ctx->Depth.Mask, ctx->Depth.Func,
                              ctx->Color.AlphaEnabled, swrite) ? GL_TRUE : GL_FALSE;
      fxcf.prime = fxcf_prime(ztest, ctx->Depth.Mask, ctx->Depth.Func,
                              ctx->Color.AlphaEnabled, swrite) ? GL_TRUE : GL_FALSE;
   }
   fxcf.chip = FXCF_OWN;
   fxcf.curFace = -1;
   fxcf.runKey = -1;
   for (k = 0; k < FXCF_KEYS; k++)
      fxcf_bin_n[k] = 0;
   fxcf.next = tnl->Driver.Render.Interp;
   tnl->Driver.Render.Interp = fxcf_interp;
   fxcf_draws++;
   if (fxcf.ordered)
      fxcf_ordered++;
}

/* Draw every bin now - the current run in submission order, else face by
 * face - and give the chip back the draw's own depth and colour writes
 * (fxcf_chip_state). Returns
 * how many bins held triangles. The bins hold TRIANGLES only, so they must be
 * drawn while the triangles' raster state is on the chip: fxSetupCull culls
 * only GL_TRIANGLES and fxSetupZBias gives points and lines no bias (0.1.94
 * auditfix), both reprogrammed by fxtris.c fxRasterPrimitive at every raster
 * primitive change. */
static GLuint
fxcf_flush_bins(GLcontext *ctx)
{
   GLuint drawn = 0;
   int k;

   if (!fxcf.cube)
      return 0;
   if (fxcf.ordered) {
      if (fxcf.runKey >= 0 && fxcf_bin_n[fxcf.runKey]) {
         fxcf_flush(ctx, fxcf.runKey);
         drawn++;
      }
      fxcf.runKey = -1;
   }
   else
      for (k = 0; k < FXCF_KEYS; k++)
         if (fxcf_bin_n[k]) {
            fxcf_flush(ctx, k);
            drawn++;
         }
   if (fxcf.chip != FXCF_OWN)
      fxcf_chip_state(ctx, FXCF_OWN);
   return drawn;
}

/* [retro3dfx 0.1.94 review] fxtris.c fxRasterPrimitive: a face draw's raster
 * primitive leaves GL_TRIANGLES - a vertex buffer holding [GL_TRIANGLES,
 * GL_LINES], immediate-mode glBegin/glEnd pairs batched into one buffer, a
 * display list. The bins are drawn HERE, while the triangles' cull mode and
 * depth bias are still on the chip, and a split piece's relax (LEQUAL, the
 * bias FXCF_SPLIT_BIAS nearer) is taken back before anything changes the bias
 * under it. 0.1.94 as integrated drew them at the render finish under the
 * buffer's LAST primitive's state - points/lines: no culling and no bias, so
 * back faces drawn and a constant polygon offset lost; and the GL_EQUAL split
 * pieces after a line were drawn LEQUAL without the -16. (The points and lines
 * themselves are dropped: fxcf_points / fxcf_line.) */
void
fxcfLeaveTriangles(GLcontext *ctx)
{
   if (fxcf_flush_bins(ctx))
      fxcf_early++;
}

/* fxtris.c fxRenderFinish: the bins, face by face, then the chip's state as
 * the next draw expects it */
void
fxcfRenderFinish(GLcontext *ctx)
{
   fxMesaContext fxMesa = FX_CONTEXT(ctx);
   TNLcontext *tnl = TNL_CONTEXT(ctx);
   int k;

   fxcf_flush_bins(ctx);
   for (k = 0; k < FXCF_KEYS; k++)
      fxcf_bin_n[k] = 0;
   if (tnl->Driver.Render.Interp == fxcf_interp)
      tnl->Driver.Render.Interp = fxcf.next;
   fxcf.cube = NULL;
   fxcf.curFace = -1;
   /* the chip holds the last face: the next draw sets its own textures up */
   fxMesa->new_state |= FX_NEW_TEXTURING;
}

#else

/*
 * Need this to provide at least one external definition.
 */
extern int gl_fx_dummy_function_cube(void);
int
gl_fx_dummy_function_cube(void)
{
   return 0;
}

#endif /* FX */
