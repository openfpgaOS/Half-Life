/* Persistent world surfaces for the openfpga mini-GL renderer. */
#ifndef OPENFPGA_OF_WORLD_H
#define OPENFPGA_OF_WORLD_H

#include <stddef.h>
#include <stdint.h>

typedef struct ofgl_world_poly_s ofgl_world_poly_t;

/* Storage belongs to the model hunk and is released with the BSP. Oversized
 * polygons return zero and continue through the ordinary GL array path. */
size_t OFGL_WorldPolyBytes(int numverts);
ofgl_world_poly_t *OFGL_BuildWorldPoly(void *storage, const float *verts, int numverts);
/* The storage a polygon was built in, to free it (the polygon lies inside). */
void *OFGL_WorldPolyStorage(ofgl_world_poly_t *poly);
int OFGL_WorldPolysEnabled(void);
void OFGL_DrawWorldPolys(ofgl_world_poly_t *const *polys, int count);

/* Lightmap copy IDs share one CPU page. Strides are in RGBA pixels. */
void OFGL_UpdateLightmapRect(int texnum, int x, int y, int w, int h,
    const uint32_t *src, int source_stride);
void OFGL_UpdateLightmapSamples(int texnum, const uint32_t *rgba_page,
    const uint16_t *indices, int count);

/* A lit BSP face offered to the single-pass lightmap path (HLP_GL_WorldLit,
 * pocket_gl_lmunit.inc), for the face accepted by the last HLP_GL_WorldCull.
 * texnum/page/pages: GL texture of the face's lightmap page, its number and
 * the number of pages of the map. light_s/light_t: the face's block origin in
 * the page. mins/extents: surf->texturemins and surf->extents (texture units,
 * multiples of 16). tex_w/tex_h: the texture size the face's texture
 * coordinates were built with. key: a pointer that names the face for the
 * level. light_sig: a value that changes whenever the face's luxels are
 * rebuilt (its cached light-style values). moving: a moving light is in them,
 * they are new every frame and gone soon. eye, plane: the eye in the face's
 * model space and the face's plane (an mplane_t). */
typedef struct
{
    int texnum, page, pages, light_s, light_t;
    int mins_s, mins_t, ext_s, ext_t, tex_w, tex_h;
    const void *key;
    unsigned light_sig, moving;
    const float *eye;
    const void *plane;
    const float *vecs; /* the face's two texture axes (4 floats each: direction, offset), or NULL: texels per world unit */
} hlp_lm_face;
int HLP_GL_WorldLit(const hlp_lm_face *face);
/* About the luxels uploaded until the call with (0, 0). unread: they belong to a
 * face whose texture is stored at another size; it reads them through a block
 * of its own (pocket_gl_lmunit.inc), so the atlas copy of its page can stay as
 * it is. aside: a moving light is in them and the face is meant for the
 * lightmap unit, so the page's ordinary copy can stay as it is too;
 * HLP_GL_LightmapTouch brings the rectangle over if two passes draw the face. */
void HLP_GL_LightmapUnread(int unread, int aside);
void HLP_GL_LightmapTouch(int texnum, int x, int y, int w, int h);
/* 0: no single pass at all (no lightmap unit, no 0x67, fragment extension off
 * or gl_pocket_lightmaps 2): the caller keeps the two-pass code path untouched.
 * Otherwise the value of gl_pocket_lightmaps:
 *   1 single pass wherever it applies (default)
 *   3 only faces whose texture is stored at its own size (no blocks)
 *   4 blocks, but no coarse blocks for flickering faces
 *   5 as 1, without the rule that keeps a face two-pass while a decal of
 *     another face can reach it (decal texels on such a face stay unlit)
 * The values 6 and 7 are answered as 1 here: they only widen (6) or remove (7)
 * the GL layer's grazing limit for block faces (pocket_gl_lmunit.inc). */
int HLP_GL_LightmapMode(void);
/* Per entity and frame, before HLP_GL_LightmapMode: can faces lit with this
 * gl_overbright setting be drawn in one pass? 1 with overbright (the unit
 * doubles), with it off only on a material-shader core (LIGHTMAP x1). */
int HLP_GL_LightmapScale(int overbright, const float *fog);
/* fog: RI.fogColor, the colour a fogged face drawn in one pass takes (the
 * material shader fogs it once; upstream fogs each pass with a colour worked
 * out for the pass count). */

/* Mark one actual generic submission as BSP world geometry so raw GPU surfaces
 * and their CPU neighbours use identical original-vertex screen/depth values.
 * Begin3d consumes the hint even if drawing fails. Clear after submission too. */
void OFGL_SetWorldDraw(int enabled);

/* Conservative model-space bounds for the next explicit submission. Copies
 * the values; NULL,NULL disables the hint. Call only after buffer construction
 * (which can flush earlier draws), then disable immediately after drawing. */
void OFGL_SetDrawBounds(const float mins[3], const float maxs[3]);

/* Source indices identify tightly packed XYZW interpolation entries; UV and
 * color arrays keep their seam indices. Only standalone immediate alias draws
 * may borrow this storage. Raw world offload leaves this CPU alias path active. */
int OFGL_AliasPositionsEnabled(void);
void OFGL_DrawAliasElements(const int *source_indices, int index_stride,
    const float *positions, const unsigned short *indices, int count);

/* Strided particle fields are consumed synchronously. Uses the same ordered
 * clipping and emission as the generic arrays, with constant UV/color per
 * billboard. Returns zero when the caller should use its ordinary GL path. */
int OFGL_DrawParticleBillboards(const float *origins, const int *colours,
    const float *alphas, size_t stride, int count, const float up[3],
    const float right[3], const float view_origin[3], const float forward[3],
    const uint32_t palette[256], const uint8_t gamma[256]);


#endif
