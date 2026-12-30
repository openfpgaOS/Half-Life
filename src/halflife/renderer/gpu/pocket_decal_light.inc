/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by gl_decals.c. Where the luxels of a face lie in the texture of a
 * decal on it (pocket_gl_decal.inc makes the lit copy from that). The decal's
 * axes are the normalised texture axes of the face, which are those of its
 * luxels as well: one luxel coordinate depends on s alone, the other on t.
 * 0: not so for this face, or luxels of another size than 16 units. */
#include "of_world.h"
int HLP_DecalLightMap( decal_t *d, msurface_t *fa, hlp_decal_map *map )
{
    const mextrasurf_t *info = fa->info;
    vec3_t basis[3];
    float scale[2], at[2], step[2];
    if( !info || FBitSet( fa->texinfo->flags, TEX_WORLD_LUXELS ) || gEngfuncs.Mod_SampleSizeForFace( fa ) != 16 ) return 0;
    R_SetupDecalTextureSpaceBasis( d, fa, d->texture, basis, scale );
    for( int a = 0; a < 2; a++ )
    {
        const float *b = basis[a], *l = info->lmvecs[a];
        const float bb = DotProduct( b, b ), ll = DotProduct( l, l );
        if( !( bb > 0.0f ) || !( ll > 0.0f )) return 0;
        const float c = DotProduct( l, b ) / bb; /* l = c b: texture units across the decal */
        if( ll - c * c * bb > 0.0001f * ll ) return 0;
        /* s = dot( P, b ) - dx + 0.5 (R_SetupDecalVertsForMSurface), luxel as in R_LightmapCoord */
        at[a] = ( c * (( a ? d->dy : d->dx ) - 0.5f ) + l[3] - info->lightmapmins[a] ) * ( 1.0f / 16.0f ) + 0.5f;
        step[a] = c * ( 1.0f / 16.0f );
    }
    map->x0 = fa->light_s; map->x1 = fa->light_s + info->lightextents[0] / 16;
    map->y0 = fa->light_t; map->y1 = fa->light_t + info->lightextents[1] / 16;
    map->s0 = at[0] + (float)fa->light_s; map->ds = step[0];
    map->t0 = at[1] + (float)fa->light_t; map->dt = step[1];
    map->smin = map->tmin = 0.0f; map->smax = map->tmax = 1.0f;
    const glpoly2_t *p = d->polys;
    if( p && p->numverts > 0 )
    {
        map->smin = map->tmin = 1.0f; map->smax = map->tmax = 0.0f;
        for( int i = 0; i < p->numverts; i++ )
        {
            map->smin = Q_min( map->smin, p->verts[i][3] ); map->smax = Q_max( map->smax, p->verts[i][3] );
            map->tmin = Q_min( map->tmin, p->verts[i][4] ); map->tmax = Q_max( map->tmax, p->verts[i][4] );
        }
    }
    return 1;
}
