/* fxc36.h - [retro3dfx 0.1.110-c36 candidate] RETROGL_C36: a constant colour
 * on the two-unit (lightmapped) draws whose vertices all carry one RGBA.
 *
 * Glide sends a vertex's packed colour (PARGB, 4 of a two-unit vertex's 36
 * bytes) only while some colour or alpha combine reads the iterated colour
 * (h5 gglide.c _grUpdateParamIndex: cc/ac and each TMU's tcc/tac
 * requires_it). This driver always read it: fxsetup.c's `|| 1` on the shade
 * model, and the Napalm path's GR_CMBX_ITRGB / GR_CMBX_ITALPHA on the first
 * TMU in the chain. Quake III's (and RtCW's) lightmapped world is drawn with
 * rgbGen identity: a GL_UNSIGNED_BYTE colour array of 0xff everywhere
 * (tr_shade.c). With the colour in a constant register instead - the
 * classic grConstantColorValue, or on Napalm the iterated TMU's own
 * grConstantColorValueExt read as GR_CMBX_TMU_CCOLOR / TMU_CALPHA - no
 * combine reads the iterated colour and each vertex is 4 bytes shorter on
 * the FIFO. The iterated colour of a triangle whose three vertices are equal
 * has zero gradients, so the combine sees the same 8-bit value either way.
 *
 * A colour-mode switch costs a texture-combine setup and the Glide state and
 * TMU validations behind it (~2.8 us on .124, rtlevers/bytes/README.md s.6),
 * far more than a draw of <= 100 vertices saves. So the constant is only
 * CHOSEN inside a texture setup that happens anyway (FX_NEW_TEXTURING
 * pending: a bind, the one-unit <-> two-unit change). In between:
 *   - iterated in force: the draw stays iterated, whatever its colours
 *     (never a new validation);
 *   - the constant in force and the draw not constant: the setup is redone
 *     (FX_NEW_TEXTURING raised - the only validation C36 adds, counted);
 *   - the constant in force and the draw constant with another value: only
 *     the constant register is rewritten (counted).
 *
 * Eligible (fxc36_eligible): the classic GL pipeline draws through Glide
 * (no fallback, GL_RENDER, no lighting, no colour sum, no vertex program), the plain
 * texture paths (d3state FXD3S_NONE, no NV combiners), BOTH units 1D/2D on
 * two TMUs, each unit's environment MODULATE, REPLACE, DECAL or ADD - not
 * GL_BLEND (its environment colour is the same constant register) nor
 * GL_COMBINE (its per-unit constants and its PRIMARY_COLOR reads) - and the
 * colours a GL_UNSIGNED_BYTE array the driver reads as bytes
 * (VB->ColorUB, RETROGL_UBCOLOR, on by default since 0.1.104). Any other
 * draw - float colours, a one-unit draw - is drawn iterated as before.
 *
 * Win32-free and Glide-free: the host tests include this header as it is.
 */
#ifndef FXC36_H
#define FXC36_H

/* the switch: RETROGL_C36, opt-in (fxdoom3.h fxdm_offon) */

/* what fxRunPipeline knows about a draw before its state is validated */
typedef struct {
   int fallback;        /* fxMesa->fallback != 0: swrast draws it */
   int render;          /* ctx->RenderMode == GL_RENDER */
   int lighting;        /* ctx->Light.Enabled */
   int colorsum;        /* NEED_SECONDARY_COLOR: fxMultipass_ColorSum draws the
                         * secondary colour through the PARGB slot with the
                         * combine left as it is */
   int vprogram;        /* ctx->VertexProgram._Enabled */
   int d3state;         /* fxMesa->d3state (FXD3S_NONE = 0) */
   int nv;              /* ctx->NVCombine.enabled */
   int two_tmus;        /* fxMesa->haveTwoTMUs */
   int unit_tex[2];     /* unit i has a 1D/2D texture (_ReallyEnabled) */
   int unit_other[2];   /* unit i has any other target enabled (3D, cube, rect) */
   unsigned env[2];     /* unit i's EnvMode (GLenum) */
   int ub;              /* VB->ColorUB is the colour the emit packs */
} fxc36_facts;

/* GL enums as numbers (this header includes no GL header) */
#define FXC36_GL_MODULATE 0x2100
#define FXC36_GL_DECAL    0x2101
#define FXC36_GL_REPLACE  0x1E01
#define FXC36_GL_ADD      0x0104

static __inline int
fxc36_env_ok(unsigned env)
{
   return env == FXC36_GL_MODULATE || env == FXC36_GL_REPLACE
       || env == FXC36_GL_DECAL || env == FXC36_GL_ADD;
}

/* the draw takes the two-TMU texture path with no other reader of the
 * constant register and no other reader of the iterated colour */
static __inline int
fxc36_eligible(const fxc36_facts *f)
{
   return !f->fallback && f->render && !f->lighting && !f->colorsum && !f->vprogram
       && f->d3state == 0 && !f->nv && f->two_tmus
       && f->unit_tex[0] && f->unit_tex[1] && !f->unit_other[0] && !f->unit_other[1]
       && fxc36_env_ok(f->env[0]) && fxc36_env_ok(f->env[1]) && f->ub;
}

/* every vertex 0..n-1 of a byte colour array (size 3 or 4 components,
 * `stride` bytes apart) has the same RGBA: 1 and *abgr = that colour as
 * Glide's GR_COLORFORMAT_ABGR GrColor_t (R in the low byte; alpha 255 for a
 * 3-component array, as fxubcol_pack fills it). 0 otherwise, or for n == 0.
 * The constant this hands grConstantColorValue(Ext) is the colour the emit
 * packs into every vertex (fxubcol_pack: pargb = B, G, R, A). */
static __inline int
fxc36_scan_ub(const unsigned char *p, unsigned stride, unsigned size, unsigned n,
              unsigned *abgr)
{
   unsigned i, c0;

   if (!p || n == 0 || (size != 3 && size != 4) || stride < size)
      return 0;
   c0 = (unsigned) p[0] | ((unsigned) p[1] << 8) | ((unsigned) p[2] << 16)
      | ((size == 4 ? (unsigned) p[3] : 255u) << 24);
   for (i = 1; i < n; i++) {
      const unsigned char *q = p + (unsigned long) i * stride;
      if (q[0] != p[0] || q[1] != p[1] || q[2] != p[2] || (size == 4 && q[3] != p[3]))
         return 0;
   }
   *abgr = c0;
   return 1;
}

/* what fxRunPipeline does with the decision */
#define FXC36_KEEP    0   /* nothing: what is in force stays */
#define FXC36_ARM     1   /* a texture setup is pending: it takes `want` */
#define FXC36_FORCE   2   /* the constant is in force, this draw is not constant: redo the setup */
#define FXC36_REVALUE 3   /* the constant is in force, another constant: rewrite the register */

/* want: the draw is eligible and its colours are one value `val`;
 * pending: FX_NEW_TEXTURING is raised for this draw; cur/curval: the
 * constant in force (the last texture setup chose it) and its value;
 * glide: the draw reaches Glide (no fallback) */
static __inline int
fxc36_decide(int want, unsigned val, int pending, int cur, unsigned curval, int glide)
{
   if (pending)
      return FXC36_ARM;
   if (!cur || !glide)
      return FXC36_KEEP;
   if (!want)
      return FXC36_FORCE;
   if (val != curval)
      return FXC36_REVALUE;
   return FXC36_KEEP;
}

#endif /* FXC36_H */
