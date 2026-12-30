/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by gl_rsurf.c. The world texture-chain pass and the static
 * lightmap pass visit ~600 faces per busy frame through R_RenderBrushPoly ->
 * DrawGLPoly -> HLP_GL_DrawWorldPoly and R_BlendLightmaps -> DrawGLPolyChain
 * -> HLP_GL_DrawWorldLightPoly, re-deriving state that is constant for an
 * ordinary cached face. These loops do the same work in the same order for
 * such faces (cull, stats, animation, bind, fullbright/detail chains, batch
 * append, decal list, lightmap chain) and leave every other face, and every
 * uncached face, to the original functions.
 */
extern int HLP_GL_WorldCull(const glpoly2_t *);
extern int HLP_GL_WorldCullSurface(msurface_t *);
extern void HLP_GL_WorldAppend(void);
extern int HLP_GL_WorldLightSurface(msurface_t *);
extern int HLP_GL_LitCacheActive(void);
/* Single pass with the GPU's lightmap unit (pocket_gl_lmunit.inc). A face
 * whose lightmap is static this frame, has no decals and belongs to an opaque
 * kRenderNormal entity lit by the overbright pass is drawn once: the GPU
 * multiplies the texture with the luxel in the first pass, and the face never
 * joins a lightmap chain. Everything else keeps the two passes:
 *  - decals are drawn before the lightmap pass and are lit by it;
 *  - a face under a moving light whose luxels cannot be rebuilt in place
 *    (HLP_LightInPlace) takes them from the per-frame dynamic block, which
 *    R_BlendLightmaps builds after the texture pass;
 *  - masked/tiled/conveyor/turbulent faces and non-16-unit lightmaps;
 *  - a face that a decal of ANOTHER face can reach, and a face seen edge-on
 *    (both explained below);
 *  - whatever HLP_GL_WorldLit refuses (state, texture, atlas);
 *  - everything when HLP_GL_LightmapMode() is 0 (no unit, or switched off):
 *    then this file does exactly what it did before the unit existed.
 * R_CheckLightMap runs BEFORE the face is appended: a light-style change
 * rewrites the face's luxels in its page (glTexSubImage2D), and that upload has
 * to be in the command stream in front of the face that now reads them. */
extern unsigned int hlp_gc_stat[32];
/* Diagnostic builds only (a private hlp_lm_debug.h next to this file): every
 * second-pass face is announced to the frame model with the reason it stayed
 * two-pass, so the model can count second-pass pixels by reason. The reason
 * rides in info->dlight_s, which only dynamic-chain faces use. */
#if defined(__has_include)
#if __has_include("hlp_lm_debug.h")
#define HLP_LM_TAGS 1
extern void HLP_GL_LmTag(int);
extern int hlp_lm_refused;
#endif
#endif
#if defined(__has_include)
#if __has_include("hlp_lm_cells.h")
#define HLP_LM_RECTS 1
extern void HLP_GL_LmRect(int, int, int, int);
#endif
#endif
#ifdef HLP_LM_TAGS
#define HLP_LM_REASON(fa,r) ((fa)->info->dlight_s=(r))
#else
#define HLP_LM_REASON(fa,r) ((void)0)
#endif
static qboolean R_CheckLightMap( msurface_t *fa );
/* Decals next door. A decal is drawn with a polygon offset and depth LEQUAL, so
 * its pixels also land on OTHER faces that lie in (or just in front of) the
 * decal face's plane: the face across a shared edge, a plate resting a unit
 * above a scorched floor. Such pixels belong to the other face; its lightmap
 * pass lights the decal texels on them. A single-pass face is lit before the
 * decal arrives and would leave them unlit. So a face keeps two passes while a
 * decal of another face can reach it: its bounds within HLP_DECAL_SLAB units
 * of the decal face's plane and touching the decal's own area, which is the
 * decal's square clipped to the bounds of the face it was put on.
 * World: the faces a decal can reach are found once per decal with a walk of
 * the world BSP around the decal's sphere and remembered (hlp_reach, keyed by
 * the decal and what it looks like); each frame, before the first texture
 * chain is drawn, one walk over the chains stamps the reach of every visible
 * decal face. Brush models (few faces) test their own decal faces directly.
 * A decal of the world next to a brush-model face, or the reverse, is not
 * covered. */
#define HLP_DECAL_SLAB 4.0f
#define HLP_REACH_DECALS 256
#define HLP_REACH_FACES 60
typedef struct
{
    const decal_t *decal;
    const msurface_t *surface;
    vec3_t position;
    float radius;
    unsigned short count, overflow;
    unsigned short faces[HLP_REACH_FACES];
} hlp_reach_t;
static hlp_reach_t hlp_reach[HLP_REACH_DECALS];
/* Faces with a static record (class, decal stamp). The largest map of the game
 * has 8,775 faces; a map with more keeps two passes for the faces beyond
 * (decal reach: for all of them). The tables are static: every kilobyte here
 * is taken from the engine's heap. */
#define HLP_ADJ_FACES 16384
static unsigned short hlp_reach_stamp[HLP_ADJ_FACES]; /* per world face: tag of the frame a decal reached it */
static struct { const model_t *world; const msurface_t *surfaces; int walked, blocked; const model_t *bmodel; int bmodel_frame, bmodel_decals; } hlp_adj;
static unsigned char hlp_face_class[HLP_ADJ_FACES];
static void HLP_AdjReset( void )
{
    memset( &hlp_adj, 0, sizeof( hlp_adj )); hlp_adj.walked = hlp_adj.blocked = -1;
    memset( hlp_face_class, 0, sizeof( hlp_face_class ));
    memset( hlp_reach, 0, sizeof( hlp_reach ));
    memset( hlp_reach_stamp, 0, sizeof( hlp_reach_stamp ));
}
static inline unsigned short HLP_AdjFrame( void ) { return (unsigned short)(( tr.framecount & 0x7fff ) + 1 ); }
static inline float HLP_DecalRadius( const decal_t *d )
{
    const gl_texture_t *t = R_GetTexture( d->texture );
    float size = 128.0f;
    if( t ) { size = (float)Q_max( t->width, t->height ); if( (float)Q_max( t->srcWidth, t->srcHeight ) > size ) size = (float)Q_max( t->srcWidth, t->srcHeight ); }
    return size * 0.7072f * d->scale + 2.0f; /* half the diagonal of the decal square, and a margin */
}
/* Can a decal (centre, radius) of the face `on` put pixels on a face with these bounds? */
static inline int HLP_DecalReaches( const float *pos, float r, const msurface_t *on, const float *mins, const float *maxs )
{
    const mplane_t *plane = on->plane;
    float centre = -plane->dist, half = 0.0f;
    for( int a = 0; a < 3; a++ )
    {
        /* the decal's area along this axis: its square, inside its own face, plus two units */
        float lo = pos[a] - r, hi = pos[a] + r;
        if( lo < on->info->mins[a] ) lo = on->info->mins[a];
        if( hi > on->info->maxs[a] ) hi = on->info->maxs[a];
        if( mins[a] > hi + 2.0f || maxs[a] < lo - 2.0f ) return 0;
        centre += plane->normal[a] * ( mins[a] + maxs[a] ) * 0.5f;
        half += fabsf( plane->normal[a] ) * ( maxs[a] - mins[a] ) * 0.5f;
    }
    return fabsf( centre ) <= half + HLP_DECAL_SLAB;
}
static void HLP_ReachNode( const model_t *w, const mnode_t *node, hlp_reach_t *e )
{
    while( node->contents >= 0 )
    {
        const float d = PlaneDiff( e->position, node->plane );
        if( d > e->radius ) { node = node_child( node, 0, w ); continue; }
        if( d < -e->radius ) { node = node_child( node, 1, w ); continue; }
        const msurface_t *s = w->surfaces + node_firstsurface( node, w );
        for( int n = node_numsurfaces( node, w ); n > 0; n--, s++ )
        {
            if( s == e->surface || !s->info || !HLP_DecalReaches( e->position, e->radius, e->surface, s->info->mins, s->info->maxs )) continue;
            if( e->count == HLP_REACH_FACES ) { e->overflow = 1; return; }
            e->faces[e->count++] = (unsigned short)( s - w->surfaces );
        }
        HLP_ReachNode( w, node_child( node, 0, w ), e );
        if( e->overflow ) return;
        node = node_child( node, 1, w );
    }
}
/* A visible world face with decals: stamp every face its decals can reach. */
static void HLP_AdjDecalFace( const msurface_t *fa )
{
    model_t *w = WORLDMODEL;
    const unsigned short frame = HLP_AdjFrame();
    for( const decal_t *d = fa->pdecals; d; d = d->pnext )
    {
        hlp_reach_t *e = &hlp_reach[(((uintptr_t)d >> 4 ) * 2654435761u ) >> 24];
        const float r = HLP_DecalRadius( d );
        if( e->decal != d || e->surface != fa || e->radius != r || !VectorCompare( e->position, d->position ))
        {
            e->decal = d; e->surface = fa; e->radius = r; VectorCopy( d->position, e->position );
            e->count = e->overflow = 0;
            HLP_ReachNode( w, w->nodes, e );
        }
        /* More faces than a record holds: no face is safe this frame. */
        if( e->overflow ) hlp_adj.blocked = tr.framecount;
        for( unsigned n = 0; n < e->count; n++ ) hlp_reach_stamp[e->faces[n]] = frame;
    }
}
/* The faces with decals among those the world walk of this frame put into
 * texture chains, noted while they were chained (pocket_world_list.inc,
 * pocket_world_clusters.inc, or the recursive non-VBO fallback). Until the last texture chain is drawn, the chains hold exactly
 * the faces chained then, less whole chains already drawn: a noted face is in
 * a chain iff its texture's chain is not empty. state: 0 no list, 1 noting,
 * 2 complete. */
#define HLP_DECAL_FACES 256
static struct { int frame, state; unsigned n; msurface_t *faces[HLP_DECAL_FACES]; } hlp_decal_faces;
static inline void HLP_DecalFacesBegin( void ) { hlp_decal_faces.frame = tr.framecount; hlp_decal_faces.state = 1; hlp_decal_faces.n = 0; }
static inline void HLP_DecalFacesAdd( msurface_t *s )
{
    if( hlp_decal_faces.state != 1 ) return;
    if( hlp_decal_faces.n < HLP_DECAL_FACES ) hlp_decal_faces.faces[hlp_decal_faces.n++] = s;
    else hlp_decal_faces.state = 0; /* too many: walk the chains */
}
static inline void HLP_DecalFacesDone( void ) { if( hlp_decal_faces.state == 1 ) hlp_decal_faces.state = 2; }
static void HLP_DecalFacesEnd( void ) { hlp_decal_faces.state = 0; }
/* 1: a decal of another face may put pixels on this one (or the test is unavailable). */
static int HLP_AdjDecalNeighbour( const msurface_t *fa )
{
    model_t *w = WORLDMODEL;
    if( w->numsurfaces > HLP_ADJ_FACES ) return 1;
    if( RI.currentmodel == w )
    {
        if( hlp_adj.walked != tr.framecount )
        {
            /* before the world's first texture chain is drawn: every visible decal face */
            hlp_adj.walked = tr.framecount;
            if( hlp_decal_faces.state == 2 && hlp_decal_faces.frame == tr.framecount )
            {
                /* the same faces as the walk below, without visiting every chained face */
                for( unsigned n = 0; n < hlp_decal_faces.n; n++ )
                {
                    const msurface_t *s = hlp_decal_faces.faces[n];
                    if( s->pdecals && s->texinfo->texture->texturechain ) HLP_AdjDecalFace( s );
                }
            }
            else for( int i = 0; i < w->numtextures; i++ )
            {
                if( !w->textures[i] ) continue;
                for( const msurface_t *s = w->textures[i]->texturechain; s; s = s->texturechain )
                    if( s->pdecals && s >= w->surfaces && s < w->surfaces + w->numsurfaces ) HLP_AdjDecalFace( s );
            }
        }
        if( hlp_adj.blocked == tr.framecount ) return 1;
        return fa >= w->surfaces && fa < w->surfaces + w->numsurfaces && hlp_reach_stamp[fa - w->surfaces] == HLP_AdjFrame();
    }
    /* brush model: its own decal faces, in model space. Most models have none:
     * that is found out once per model and frame. */
    const model_t *m = RI.currentmodel;
    if( !m || !m->surfaces || !fa->info ) return 1;
    const msurface_t *s = m->surfaces + m->firstmodelsurface;
    if( hlp_adj.bmodel != m || hlp_adj.bmodel_frame != tr.framecount )
    {
        hlp_adj.bmodel = m; hlp_adj.bmodel_frame = tr.framecount; hlp_adj.bmodel_decals = 0;
        for( int n = 0; n < m->nummodelsurfaces; n++ )
            if( s[n].pdecals ) { hlp_adj.bmodel_decals = 1; break; }
    }
    if( !hlp_adj.bmodel_decals ) return 0;
    for( int n = m->nummodelsurfaces; n > 0; n--, s++ )
    {
        if( s == fa || !s->pdecals || !s->info ) continue;
        for( const decal_t *d = s->pdecals; d; d = d->pnext )
            if( HLP_DecalReaches( d->position, HLP_DecalRadius( d ), s, fa->info->mins, fa->info->maxs )) return 1;
    }
    return 0;
}
/* What does not change while an entity is drawn is looked at once per entity
 * and frame: the pass state, and through it the mode (0: two passes). What
 * does not change for the level is looked at once per face (hlp_face_class). */
static struct { const cl_entity_t *entity; int frame, rendermode, mode; } hlp_pass;
/* hlp_face_class[], declared above: per world face 0 not looked at, 1 can be single pass, 2 cannot */
static inline int HLP_SinglePassEntity( void )
{
    const cl_entity_t *e = RI.currententity;
    if( hlp_pass.entity != e || hlp_pass.frame != tr.framecount || hlp_pass.rendermode != e->curstate.rendermode )
    {
        hlp_pass.entity = e; hlp_pass.frame = tr.framecount; hlp_pass.rendermode = e->curstate.rendermode;
        /* Without overbright the lightmap pass multiplies once (GL_ZERO,
         * GL_SRC_COLOR): single pass needs the material shader's LIGHTMAP x1
         * (HLP_GL_LightmapScale). */
        hlp_pass.mode = R_HasLightmap() && !r_lightmap->value &&
            ( !gl_overbright.value || !( R_HasEnabledVBO() && !r_vbo_overbrightmode.value )) &&
            e->curstate.rendermode == kRenderNormal && HLP_GL_LightmapScale( gl_overbright.value != 0.0f, RI.fogColor ) ? HLP_GL_LightmapMode() : 0;
        if( hlp_pass.mode && ( hlp_adj.world != WORLDMODEL || hlp_adj.surfaces != WORLDMODEL->surfaces ))
        {
            HLP_AdjReset(); hlp_adj.world = WORLDMODEL; hlp_adj.surfaces = WORLDMODEL->surfaces;
        }
    }
    return hlp_pass.mode;
}
static inline int HLP_SinglePassFace( const msurface_t *fa )
{
    if( fa->pdecals ) { hlp_gc_stat[10]++; HLP_LM_REASON( fa, 2 ); return 0; }
    const model_t *w = WORLDMODEL;
    const int tracked = fa >= w->surfaces && fa < w->surfaces + w->numsurfaces && fa - w->surfaces < HLP_ADJ_FACES;
    int class = tracked ? hlp_face_class[fa - w->surfaces] : 0;
    if( !class )
    {
        class = FBitSet( fa->flags, SURF_TRANSPARENT|SURF_DRAWTILED|SURF_CONVEYOR|SURF_DRAWTURB|SURF_DRAWSKY ) ||
            FBitSet( fa->texinfo->flags, TEX_WORLD_LUXELS ) || gEngfuncs.Mod_SampleSizeForFace( fa ) != 16 ||
            fa->info->lightmapmins[0] != fa->texturemins[0] || fa->info->lightmapmins[1] != fa->texturemins[1] ||
            fa->lightmaptexturenum < 0 || fa->lightmaptexturenum >= MAX_LIGHTMAPS ? 2 : 1;
        if( tracked ) hlp_face_class[fa - w->surfaces] = (unsigned char)class;
    }
    if( class != 1 || !tr.lightmapTextures[fa->lightmaptexturenum] ) { hlp_gc_stat[12]++; HLP_LM_REASON( fa, 3 ); return 0; }
    if( hlp_pass.mode != 5 )
    {
        int near;
        /* HLP_AdjDecalNeighbour once the frame's decal faces are stamped: a tracked world face */
        if( tracked && RI.currentmodel == w && hlp_adj.walked == tr.framecount && w->numsurfaces <= HLP_ADJ_FACES )
            near = hlp_adj.blocked == tr.framecount || hlp_reach_stamp[fa - w->surfaces] == HLP_AdjFrame();
        else near = HLP_AdjDecalNeighbour( fa );
        if( near ) { hlp_gc_stat[7]++; HLP_LM_REASON( fa, 10 ); return 0; }
    }
    return 1;
}
static void R_RenderBrushPoly( msurface_t *fa, int cull_type );
static void R_RenderFullbrightForSurface( msurface_t *fa, texture_t *t );
static void R_RenderDetailsForSurface( msurface_t *fa, texture_t *t );
static void R_RenderDecalsForSurface( msurface_t *fa, int cull_type );
static void R_RenderLightmapForSurface( msurface_t *fa );
/* Moving lights (flashlight, muzzle flashes, explosions). Stock code gives
 * every face a light might reach a second pass from a per-frame block. Here
 * the light is added to the face's own luxels in its page, as for a light
 * style that changes, and the face is drawn like any other. Its cached style
 * values are made invalid, so the first frame without the light rebuilds it.
 * Such a face carries dlightframe = -tr.framecount for the rest of the frame. */
static inline int HLP_LitInPlace( const msurface_t *fa ) { return fa->dlightframe == -tr.framecount; }
/* Does any light add to any luxel? The engine marks faces by a light's sphere
 * against node planes; many are out of its reach. The distance measure and the
 * limits are those of R_AddDynamicLights, with the luxel nearest to the light
 * taken anywhere inside the face's grid, so "no" is certain. */
static int HLP_DlightTouches( const msurface_t *fa, int sample_size )
{
    const mextrasurf_t *info = fa->info;
    /* Most spheres use a low slot. Stop at the last marked light, keeping
     * the same slot order and a logical shift even for a set top bit. */
    unsigned bits = (unsigned)fa->dlightbits;
    for( int n = 0; bits && n < MAX_DLIGHTS; n++, bits >>= 1 )
    {
        if( !( bits & 1u )) continue;
        const dlight_t *dl = &gp_dlights[n];
        vec3_t origin, impact;
        if( !tr.modelviewIdentity ) Matrix4x4_VectorITransform( RI.objectMatrix, dl->origin, origin );
        else VectorCopy( dl->origin, origin );
        const float dist = PlaneDiff( origin, fa->plane ), rad = dl->radius - fabsf( dist );
        if( rad < dl->minlight ) continue;
        VectorMA( origin, -dist, fa->plane->normal, impact );
        float d[2];
        for( int a = 0; a < 2; a++ )
        {
            const float at = DotProduct( impact, info->lmvecs[a] ) + info->lmvecs[a][3] - info->lightmapmins[a];
            const float end = (float)( info->lightextents[a] / sample_size * sample_size );
            d[a] = at < 0.0f ? -at : at > end ? at - end : 0.0f;
        }
        /* one unit of slack for the integer truncations there */
        if( Q_max( d[0], d[1] ) + Q_min( d[0], d[1] ) * 0.5f - 2.0f < rad - dl->minlight ) return 1;
    }
    return 0;
}
static void R_BuildLightMap( const msurface_t *surf, byte *restrict dest, int stride, qboolean dynamic );
/* Is any light on this frame? Asked once per frame: without one, the faces are
 * not walked an extra time. */
static int HLP_MovingLights( void )
{
    static int frame = -1, any;
    if( frame != tr.framecount )
    {
        frame = tr.framecount; any = 0;
        if( r_dynamic->value )
            for( int n = 0; n < MAX_DLIGHTS; n++ )
                if( gp_dlights[n].radius && gp_dlights[n].die >= gp_cl->time ) { any = 1; break; }
    }
    return any;
}
static int HLP_FaceResampled( const msurface_t *fa )
{
    const texture_t *t = fa->texinfo->texture;
    const gl_texture_t *stored = R_GetTexture( t->gl_texturenum );
    return stored && ( stored->width != t->width || stored->height != t->height );
}
static void HLP_LightInPlace( msurface_t *fa )
{
    const int sample_size = gEngfuncs.Mod_SampleSizeForFace( fa );
    if( sample_size != 16 || FBitSet( fa->texinfo->flags, TEX_WORLD_LUXELS )) return;
    if( !HLP_DlightTouches( fa, sample_size )) { fa->dlightframe = 0; return; }
    const int smax = fa->info->lightextents[0] / 16 + 1, tmax = fa->info->lightextents[1] / 16 + 1;
    byte temp[32*32*4];
    /* without a light style nothing would ever restore the face */
    if( fa->styles[0] == 255 || smax > 32 || tmax > 32 || !HLP_SinglePassEntity() || !HLP_SinglePassFace( fa )) return;
    R_BuildLightMap( fa, temp, smax * 4, true );
    for( int m = 0; m < MAXLIGHTMAPS && fa->styles[m] != 255; m++ ) fa->cached_light[m] = -1;
    GL_Bind( XASH_TEXTURE0, tr.lightmapTextures[fa->lightmaptexturenum] );
    HLP_GL_LightmapUnread( HLP_FaceResampled( fa ), 1 );
    pglTexSubImage2D( GL_TEXTURE_2D, 0, fa->light_s, fa->light_t, smax, tmax, GL_RGBA, GL_UNSIGNED_BYTE, temp );
    HLP_GL_LightmapUnread( 0, 0 );
    fa->dlightframe = -tr.framecount;
}
/* GL_Bind( XASH_TEXTURE0, texnum ) where it would change nothing: unit 0 is
 * active and the texture is bound to it with its target. Anything else goes
 * to GL_Bind itself. */
static inline void HLP_Bind0( unsigned int texnum )
{
    if( texnum > 0 && texnum < MAX_TEXTURES && glState.activeTMU == XASH_TEXTURE0 )
    {
        const gl_texture_t *texture = R_GetTexture( texnum );
        GLuint target = texture->target;
        if( target == GL_TEXTURE_2D_ARRAY_EXT ) target = GL_TEXTURE_2D;
        if( glState.currentTextureTargets[XASH_TEXTURE0] == target && glState.currentTextures[XASH_TEXTURE0] == texture->texnum )
            return;
    }
    GL_Bind( XASH_TEXTURE0, texnum );
}
/* R_TextureAnimation without the call for a texture that does not animate. */
static inline texture_t *HLP_TextureAnimation( msurface_t *fa )
{
    texture_t *base = fa->texinfo->texture;
    if( !base->anim_total && !( base->alternate_anims && RI.currententity && RI.currententity->curstate.frame ))
        return base;
    return R_TextureAnimation( fa );
}
/* fast: the cached-polygon path may be taken. detail: r_detailtextures.value.
 * bound: the texture HLP_Bind0 bound last in this chain, while nothing can
 * have bound another since (NULL otherwise). */
static inline void HLP_RenderSurfaceIn( msurface_t *fa, int cull_type, int fast, int detail, texture_t **bound )
{
    const glpoly2_t *p = fa->polys;
    int v = -1;
    /* HLP_GL_WorldCull( p ) when p's own flags allow it (tested there) */
    if( fast && p && !FBitSet( fa->flags, SURF_DRAWTURB|SURF_DRAWSKY|SURF_DRAWTILED|SURF_CONVEYOR ))
        v = HLP_GL_WorldCullSurface( fa );
    if( v < 0 )
    {
        hlp_gc_stat[16]++; HLP_LM_REASON( fa, 7 );
        if( HLP_LitInPlace( fa )) fa->dlightframe = tr.framecount; /* the original functions know only that */
        *bound = NULL;
        R_RenderBrushPoly( fa, cull_type );
        return;
    }
    if( !v ) return; /* the cached-box rejection at the top of R_RenderBrushPoly */
    r_stats.c_world_polys++;
    texture_t *t = HLP_TextureAnimation( fa );
    if( t != *bound ) { HLP_Bind0( t->gl_texturenum ); *bound = t; } /* else GL_Bind would change nothing */
    R_RenderFullbrightForSurface( fa, t );
    if( detail ) R_RenderDetailsForSurface( fa, t ); /* which returns at once without */
    if( !HLP_SinglePassEntity( )) { hlp_gc_stat[9]++; HLP_LM_REASON( fa, 1 ); }
    else if( HLP_SinglePassFace( fa ))
    {
        /* R_RenderLightmapForSurface, with the light-style upload in front of the face. */
        hlp_lm_face lit = { .light_s = fa->light_s, .light_t = fa->light_t, .mins_s = fa->texturemins[0],
            .mins_t = fa->texturemins[1], .ext_s = fa->extents[0], .ext_t = fa->extents[1],
            .tex_w = fa->texinfo->texture->width, .tex_h = fa->texinfo->texture->height,
            .page = fa->lightmaptexturenum, .pages = gl_lms.current_lightmap_texture, .key = p,
            .eye = tr.modelorg, .plane = fa->plane, .vecs = &fa->texinfo->vecs[0][0] };
        int dynamic = 0, rebind = 0;
        if( HLP_LitInPlace( fa ))
        {
            lit.moving = 1;
            lit.light_sig = 0x80000000u | (unsigned)tr.framecount; /* new luxels every frame */
        }
        else
        {
            /* Build the signature while testing the same styles for changes.
             * Only an upload can require a second pass over cached_light. */
            int stale = fa->dlightframe == tr.framecount;
            for( int m = 0; m < MAXLIGHTMAPS && fa->styles[m] != 255; m++ )
            {
                const int value = fa->cached_light[m];
                stale |= value != g_lightstylevalue[fa->styles[m]];
                lit.light_sig = lit.light_sig * 31u + (unsigned)value + 1u;
            }
            if( stale )
            {
                rebind = 1; *bound = NULL;
                HLP_GL_LightmapUnread( HLP_FaceResampled( fa ), 0 );
                dynamic = R_CheckLightMap( fa );
                HLP_GL_LightmapUnread( 0, 0 );
            }
        }
        if( dynamic )
        {
            hlp_gc_stat[11]++;
            HLP_GL_WorldAppend();
            fa->info->lightmapchain = gl_lms.dynamic_surfaces;
            gl_lms.dynamic_surfaces = fa;
            return;
        }
        /* the upload bound the lightmap page; without one the texture is still bound */
        if( rebind )
        {
            GL_Bind( XASH_TEXTURE0, t->gl_texturenum ); *bound = t;
            lit.light_sig = 0;
            for( int m = 0; m < MAXLIGHTMAPS && fa->styles[m] != 255; m++ )
                lit.light_sig = lit.light_sig * 31u + (unsigned)fa->cached_light[m] + 1u;
        }
        lit.texnum = R_GetTexture( tr.lightmapTextures[fa->lightmaptexturenum] )->texnum;
        if( HLP_GL_WorldLit( &lit ))
            return; /* no decals (checked above), no lightmap pass */
        if( lit.moving )
            HLP_GL_LightmapTouch( lit.texnum, fa->light_s, fa->light_t, fa->info->lightextents[0] / 16 + 1, fa->info->lightextents[1] / 16 + 1 );
        HLP_LM_REASON( fa, hlp_lm_refused ); /* refused by the GL layer: unit, state, texture size, atlas */
        HLP_GL_WorldAppend();
        fa->info->lightmapchain = gl_lms.lightmap_surfaces[fa->lightmaptexturenum];
        gl_lms.lightmap_surfaces[fa->lightmaptexturenum] = fa;
        R_AddToSeparatePass( &draw_lightmaps, fa->lightmaptexturenum );
        return;
    }
    HLP_GL_WorldAppend();
    *bound = NULL; /* decals drawn now, a light-style upload */
    R_RenderDecalsForSurface( fa, cull_type );
    R_RenderLightmapForSurface( fa );
}
/* One face on its own (brush models, whose faces VBO drawing can interleave). */
static inline void HLP_RenderSurface( msurface_t *fa, int cull_type, int fast )
{
    texture_t *bound = NULL;
    HLP_RenderSurfaceIn( fa, cull_type, fast, r_detailtextures.value != 0.0f, &bound );
}
static void HLP_RenderChain( msurface_t *s, int cull_type )
{
    const int fast = !HLP_GL_LitCacheActive();
    /* Light the whole chain first: each upload binds the lightmap page, which
     * would end the batch of faces that share the texture. */
    if( HLP_MovingLights( ))
        for( msurface_t *l = s; l != NULL; l = l->texturechain )
            if( l->dlightframe == tr.framecount ) HLP_LightInPlace( l );
    const int detail = r_detailtextures.value != 0.0f;
    texture_t *bound = NULL;
    for( ; s != NULL; s = s->texturechain )
        HLP_RenderSurfaceIn( s, cull_type, fast, detail, &bound );
}
static void DrawGLPolyChain( glpoly2_t *p, float soffset, float toffset, msurface_t *surf );
static void HLP_BlendLightmapChain( msurface_t *surf )
{
    const int opaque = RI.currententity->curstate.rendermode != kRenderTransAlpha;
    for( ; surf != NULL; surf = surf->info->lightmapchain )
    {
#ifdef HLP_LM_TAGS
        HLP_GL_LmTag( surf->info->dlight_s );
#endif
#ifdef HLP_LM_RECTS
        HLP_GL_LmRect( surf->light_s, surf->light_t, surf->extents[0] / 16 + 1, surf->extents[1] / 16 + 1 );
#endif
        if( opaque && !FBitSet( surf->flags, SURF_DRAWTURB|SURF_TRANSPARENT ) &&
            HLP_GL_WorldLightSurface( surf ))
            continue;
        DrawGLPolyChain( surf->polys, 0.0f, 0.0f, surf );
    }
#ifdef HLP_LM_RECTS
    HLP_GL_LmRect( 0, 0, 128, 128 ); /* what follows unlabelled (the dynamic chain) is not checked against a face */
#endif
#ifdef HLP_LM_TAGS
    HLP_GL_WorldBatch( 1 ); /* flush the last face under its own tag */
    HLP_GL_LmTag( 8 );      /* what follows untagged is the dynamic chain */
#endif
}
