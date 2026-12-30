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
extern int HLP_GL_QuickBegin(const float *, int, const int *);
extern int HLP_GL_QuickFace(const msurface_t *);
extern void HLP_GL_QuickMake(const msurface_t *);
extern void HLP_GL_QuickDrop(const msurface_t *);
extern void HLP_GL_QuickCut(void);
extern unsigned hlp_world_runs;
/* Single pass with the GPU's lightmap unit (pocket_gl_lmunit.inc). A face
 * whose lightmap is static this frame, has no decals and belongs to an opaque
 * kRenderNormal or a masked (kRenderTransAlpha) entity lit by the overbright pass is drawn once: the GPU
 * multiplies the texture with the luxel in the first pass, and the face never
 * joins a lightmap chain. Everything else keeps the two passes:
 *  - a decal drawn before the lightmap pass and lit by it (most are drawn
 *    after the lighting instead, see "Late decals" below);
 *  - a face under a moving light whose luxels cannot be rebuilt in place
 *    (HLP_LightInPlace) takes them from the per-frame dynamic block, which
 *    R_BlendLightmaps builds after the texture pass;
 *  - tiled/conveyor/turbulent faces, faces with a masked texture outside a
 *    masked entity, and non-16-unit lightmaps;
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
/* Late decals. A decal drawn after the lighting needs no lightmap pass over its
 * face, and none over the faces next door. That is right for a black decal as
 * it is, and for any other decal of one colour through a copy of its texture
 * with the face's light in it (pocket_gl_decal.inc). All decals of a face are
 * late or none is, so their order stays. The face itself may still be drawn in
 * two passes for another reason: late decals come after both.
 * Not late: a coloured decal under a moving light that HLP_LightInPlace cannot
 * put into the page or without room for a copy (yet), and everything outside
 * HLP_SinglePassEntity or on a masked entity.
 * Whether a face's decals are late is settled before the first texture chain is
 * drawn. The copies get their light when all faces of the world, or of one
 * brush model, are drawn: the luxels of this frame are in the pages then.
 * decal_t.reserved, free in the engine: [0] of a face's first decal: the frame
 * and the answer; [1] texture and class; [2] GL texture of the copy, 0: its
 * own; [3] handle of the copy. */
#define HLP_LATE_FACES 256
static struct { int n, frame, promised; msurface_t *faces[HLP_LATE_FACES]; } hlp_late;
int hlp_late_batch; /* DrawSingleDecal takes the copies */
extern int HLP_DecalLightMap( decal_t *d, msurface_t *fa, hlp_decal_map *map ); /* gl_decals.c */
static struct { const cl_entity_t *entity; int frame, rendermode, mode, masked; } hlp_pass; /* filled by HLP_SinglePassEntity; masked: kRenderTransAlpha */
static inline int HLP_SinglePassEntity( void );
static inline int HLP_LitInPlace( const msurface_t *fa );
static int HLP_DlightTouches( const msurface_t *fa, int sample_size );
static __attribute__(( noinline )) int HLP_DecalsLateNow( msurface_t *fa )
{
    if( hlp_late.frame != tr.framecount ) { hlp_late.frame = tr.framecount; hlp_late.promised = hlp_late.n = 0; }
    if( hlp_late.promised >= HLP_LATE_FACES || !HLP_SinglePassEntity() || hlp_pass.masked || !HLP_GL_DecalLate( ))
        return 0;
    int page = 0;
    for( decal_t *d = fa->pdecals; d; d = d->pnext )
    {
        if( !d->texture ) continue;
        if( d->reserved[1] >> 2 != d->texture )
        {
            const gl_texture_t *t = R_GetTexture( d->texture );
            d->reserved[1] = ( d->texture << 2 ) | ( FBitSet( t->flags, TF_PREMULTIPLIED ) ? 0 : HLP_GL_DecalClass( t->texnum ));
        }
        const int class = d->reserved[1] & 3, last = d->reserved[3];
        if( !class ) return 0;
        d->reserved[2] = d->reserved[3] = 0;
        if( class == 1 ) continue;
        if( !page )
        {
            if( fa->lightmaptexturenum < 0 || fa->lightmaptexturenum >= MAX_LIGHTMAPS ||
                !tr.lightmapTextures[fa->lightmaptexturenum] ) return 0;
            /* the conditions of HLP_LightInPlace */
            if( fa->dlightframe == tr.framecount && ( fa->styles[0] == 255 || fa->info->lightextents[0] / 16 + 1 > 32 ||
                fa->info->lightextents[1] / 16 + 1 > 32 ) && HLP_DlightTouches( fa, 16 )) return 0;
            page = R_GetTexture( tr.lightmapTextures[fa->lightmaptexturenum] )->texnum;
        }
        const hlp_decal_key key = { .decal = d, .surface = fa, .dx = d->dx, .dy = d->dy, .scale = d->scale,
            .texnum = R_GetTexture( d->texture )->texnum, .page = page };
        int copy = HLP_GL_DecalFind( &key, last );
        if( !copy )
        {
            hlp_decal_map map;
            copy = HLP_DecalLightMap( d, fa, &map ) ? HLP_GL_DecalMake( &key, &map ) : 0;
            if( !copy ) return 0;
        }
        d->reserved[3] = copy;
    }
    hlp_late.promised++;
    return 1;
}
/* Are the decals of this face drawn after the lighting? One answer per frame. */
static inline int HLP_DecalsLate( msurface_t *fa )
{
    decal_t *first = fa->pdecals;
    const int tag = tr.framecount * 2;
    if(( first->reserved[0] & ~1 ) != tag )
    {
        const int late = HLP_DecalsLateNow( fa );
        first->reserved[0] = tag | late;
    }
    return first->reserved[0] & 1;
}
/* After the lightmap pass, in the state DrawDecalsBatch sets. */
static void HLP_DrawLateDecals( void )
{
    const int n = hlp_late.n;
    if( !n ) return;
    hlp_late.n = 0;
    for( int i = 0; i < n; i++ )
    {
        msurface_t *fa = hlp_late.faces[i];
        tr.draw_decals[i] = fa;
        unsigned sig = 0;
        for( decal_t *d = fa->pdecals; d; d = d->pnext )
        {
            if( !d->texture || !d->reserved[3] ) continue;
            if( !sig )
            {
                if( HLP_LitInPlace( fa )) sig = 0x80000000u | (unsigned)tr.framecount; /* new luxels every frame */
                else for( int m = 0; m < MAXLIGHTMAPS && fa->styles[m] != 255; m++ )
                    sig = sig * 31u + (unsigned)fa->cached_light[m] + 1u;
            }
            d->reserved[2] = HLP_GL_DecalUpdate( d->reserved[3], sig );
        }
    }
    HLP_GL_DecalFlush();
    tr.num_draw_decals = n;
    hlp_late_batch = 1;
    DrawDecalsBatch();
    hlp_late_batch = 0;
    HLP_GL_DecalsDone();
}
/* Decals next door. A decal is drawn with a polygon offset and depth LEQUAL, so
 * its pixels also land on OTHER faces that lie in (or just in front of) the
 * decal face's plane: the face across a shared edge, a plate resting a unit
 * above a scorched floor. Such pixels belong to the other face; its lightmap
 * pass lights the decal texels on them. A single-pass face is lit before the
 * decal arrives and would leave them unlit. So a face keeps two passes while a
 * decal of another face, one that is not late, can reach it: its bounds within HLP_DECAL_SLAB units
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
static struct { const model_t *world; const msurface_t *surfaces; int walked, blocked, stamped; const model_t *bmodel; int bmodel_frame, bmodel_decals; } hlp_adj;
static unsigned char hlp_face_class[HLP_ADJ_FACES];
static void HLP_AdjReset( void )
{
    memset( &hlp_adj, 0, sizeof( hlp_adj )); hlp_adj.walked = hlp_adj.blocked = hlp_adj.stamped = -1;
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
        if( e->count ) hlp_adj.stamped = tr.framecount;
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
/* A byte per face of a brush model, without 8 the face certainly has no decal; NULL: not known. */
static const unsigned char *HLP_ModelFaceKinds( const model_t *m );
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
                    msurface_t *s = hlp_decal_faces.faces[n];
                    if( s->pdecals && s->texinfo->texture->texturechain && !HLP_DecalsLate( s )) HLP_AdjDecalFace( s );
                }
            }
            else for( int i = 0; i < w->numtextures; i++ )
            {
                if( !w->textures[i] ) continue;
                for( msurface_t *s = w->textures[i]->texturechain; s; s = s->texturechain )
                    if( s->pdecals && s >= w->surfaces && s < w->surfaces + w->numsurfaces && !HLP_DecalsLate( s )) HLP_AdjDecalFace( s );
            }
        }
        if( hlp_adj.blocked == tr.framecount ) return 1;
        return fa >= w->surfaces && fa < w->surfaces + w->numsurfaces && hlp_reach_stamp[fa - w->surfaces] == HLP_AdjFrame();
    }
    /* brush model: its own decal faces, in model space. Most models have none:
     * that is found out once per model and frame. */
    const model_t *m = RI.currentmodel;
    if( !m || !m->surfaces || !fa->info ) return 1;
    msurface_t *s = m->surfaces + m->firstmodelsurface;
    if( hlp_adj.bmodel != m || hlp_adj.bmodel_frame != tr.framecount )
    {
        hlp_adj.bmodel = m; hlp_adj.bmodel_frame = tr.framecount; hlp_adj.bmodel_decals = 0;
        const unsigned char *kind = HLP_ModelFaceKinds( m );
        for( int n = 0; n < m->nummodelsurfaces; n++ )
            if(( !kind || ( kind[n] & 8 )) && s[n].pdecals && !HLP_DecalsLate( &s[n] )) { hlp_adj.bmodel_decals = 1; break; }
    }
    if( !hlp_adj.bmodel_decals ) return 0;
    for( int n = m->nummodelsurfaces; n > 0; n--, s++ )
    {
        if( s == fa || !s->pdecals || !s->info || HLP_DecalsLate( s )) continue;
        for( const decal_t *d = s->pdecals; d; d = d->pnext )
            if( HLP_DecalReaches( d->position, HLP_DecalRadius( d ), s, fa->info->mins, fa->info->maxs )) return 1;
    }
    return 0;
}
/* What does not change while an entity is drawn is looked at once per entity
 * and frame: the pass state, and through it the mode (0: two passes). What
 * does not change for the level is looked at once per face (hlp_face_class). */
/* hlp_face_class[], declared above: per world face 0 not looked at, 1 can be
 * single pass, 2 cannot, 3 can as part of a masked entity */
static inline int HLP_SinglePassEntity( void )
{
    const cl_entity_t *e = RI.currententity;
    if( hlp_pass.entity != e || hlp_pass.frame != tr.framecount || hlp_pass.rendermode != e->curstate.rendermode )
    {
        hlp_pass.entity = e; hlp_pass.frame = tr.framecount; hlp_pass.rendermode = e->curstate.rendermode;
        hlp_pass.masked = e->curstate.rendermode == kRenderTransAlpha && !FBitSet( gp_host->features, ENGINE_QUAKE_COMPATIBLE ) &&
            HLP_GL_LightmapMasked();
        /* Without overbright the lightmap pass multiplies once (GL_ZERO,
         * GL_SRC_COLOR): single pass needs the material shader's LIGHTMAP x1
         * (HLP_GL_LightmapScale). */
        hlp_pass.mode = R_HasLightmap() && !r_lightmap->value &&
            ( !gl_overbright.value || !( R_HasEnabledVBO() && !r_vbo_overbrightmode.value )) &&
            ( e->curstate.rendermode == kRenderNormal || hlp_pass.masked ) && HLP_GL_LightmapScale( gl_overbright.value != 0.0f, RI.fogColor ) ? HLP_GL_LightmapMode() : 0;
        if( hlp_pass.mode && ( hlp_adj.world != WORLDMODEL || hlp_adj.surfaces != WORLDMODEL->surfaces ))
        {
            HLP_AdjReset(); hlp_adj.world = WORLDMODEL; hlp_adj.surfaces = WORLDMODEL->surfaces;
        }
    }
    return hlp_pass.mode;
}
static inline int HLP_SinglePassFace( msurface_t *fa )
{
    if( fa->pdecals && !HLP_DecalsLate( fa )) { hlp_gc_stat[10]++; HLP_LM_REASON( fa, 2 ); return 0; }
    const model_t *w = WORLDMODEL;
    const int tracked = fa >= w->surfaces && fa < w->surfaces + w->numsurfaces && fa - w->surfaces < HLP_ADJ_FACES;
    int class = tracked ? hlp_face_class[fa - w->surfaces] : 0;
    if( !class )
    {
        class = FBitSet( fa->flags, SURF_DRAWTILED|SURF_CONVEYOR|SURF_DRAWTURB|SURF_DRAWSKY ) ||
            FBitSet( fa->texinfo->flags, TEX_WORLD_LUXELS ) || gEngfuncs.Mod_SampleSizeForFace( fa ) != 16 ||
            fa->info->lightmapmins[0] != fa->texturemins[0] || fa->info->lightmapmins[1] != fa->texturemins[1] ||
            fa->lightmaptexturenum < 0 || fa->lightmaptexturenum >= MAX_LIGHTMAPS ? 2 : FBitSet( fa->flags, SURF_TRANSPARENT ) ? 3 : 1;
        if( tracked ) hlp_face_class[fa - w->surfaces] = (unsigned char)class;
    }
    if(( class != 1 && !( class == 3 && hlp_pass.masked )) || !tr.lightmapTextures[fa->lightmaptexturenum] ) { hlp_gc_stat[12]++; HLP_LM_REASON( fa, 3 ); return 0; }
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
/* The new luxels of a face whose light styles changed, without R_BuildLightMap
 * and an upload (pocket_gl_stylelight.inc). 0: nothing done. */
static int HLP_StyleLight( msurface_t *fa )
{
    if( !r_dynamic->value || !gl_overbright.value || R_HasEnabledVBO() || !fa->samples || fa->dlightframe == tr.framecount ||
        FBitSet( fa->flags, SURF_DRAWTURB ) || FBitSet( gp_host->features, ENGINE_LINEAR_GAMMA_SPACE ) ||
        gEngfuncs.Mod_SampleSizeForFace( fa ) != 16 )
        return 0;
    hlp_style_face f = { .face = fa, .samples = (const uint8_t *)fa->samples, .gamma = tr.lightgammatable,
        .value = { -1, -1, -1, -1 }, .texnum = R_GetTexture( tr.lightmapTextures[fa->lightmaptexturenum] )->texnum,
        .x = fa->light_s, .y = fa->light_t, .w = fa->info->lightextents[0] / 16 + 1, .h = fa->info->lightextents[1] / 16 + 1 };
    for( int m = 0; m < MAXLIGHTMAPS && fa->styles[m] != 255; m++ ) f.value[m] = g_lightstylevalue[fa->styles[m]];
    if( f.value[0] < 0 || !HLP_GL_StyleLuxels( &f )) return 0;
#ifdef HLP_CHECK_WORK
    {
        extern void HLP_GL_CheckLuxels( const hlp_style_face *, const void * );
        static byte temp[32*32*4];
        R_BuildLightMap( fa, temp, f.w * 4, true );
        HLP_GL_CheckLuxels( &f, temp );
    }
#endif
    R_UpdateSurfaceCachedLight( fa );
    HLP_GL_QuickDrop( fa );
    return 1;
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
    HLP_GL_QuickDrop( fa );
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
/* A "-0floor" texture varies from place to place, and the faces that name it lie
 * in one chain. The number of the variation a face shows stands in the level's
 * table of faces (pocket_world_clusters.inc) from bit HLP_FACE_VARIATION on. */
#define HLP_FACE_VARIATION 4
#define HLP_VARIATIONS 10u /* "-0" to "-9" */
static const unsigned char *hlp_face_kinds; /* NULL: no table */
typedef struct { const texture_t *base; texture_t *shown[16]; } hlp_variations; /* NULL: R_TextureAnimation knows */
static inline int HLP_Varies( const texture_t *t ) { return t->anim_total && t->name[0] == '-'; }
static __attribute__((noinline)) void HLP_VariationsOf( hlp_variations *v, texture_t *base )
{
    memset( v, 0, sizeof( *v ));
    v->base = base;
    for( unsigned n = 0; base && n < HLP_VARIATIONS; n++, base = base->anim_next )
    {
        const unsigned k = (unsigned)base->anim_min / ANIM_CYCLE;
        if( k < HLP_VARIATIONS && !v->shown[k] ) v->shown[k] = base;
    }
}
/* For the table: 15 if the number does not lead back to the texture. */
static unsigned HLP_VariationNumber( msurface_t *fa )
{
    static hlp_variations v;
    texture_t *base = fa->texinfo->texture, *t = R_TextureAnimation( fa );
    const unsigned k = (unsigned)t->anim_min / ANIM_CYCLE;
    HLP_VariationsOf( &v, base );
    return k < HLP_VARIATIONS && v.shown[k] == t ? k : 15u;
}
/* R_TextureAnimation for such a face, v: of its texture */
static inline texture_t *HLP_Variation( msurface_t *fa, const hlp_variations *v )
{
    texture_t *t = v->shown[hlp_face_kinds[fa - WORLDMODEL->surfaces] >> HLP_FACE_VARIATION];
    return t ? t : R_TextureAnimation( fa );
}
/* The table knows the first frames, the entity may show the alternate ones. */
static inline int HLP_VariationsKnown( const texture_t *base )
{
    return hlp_face_kinds && !( base->alternate_anims && RI.currententity && RI.currententity->curstate.frame );
}
/* A record of the short way made with one texture holds with another one that
 * is stored at the same size: the frames of an animation, a variation. */
static int HLP_StoredAlike( const texture_t *a, const texture_t *b )
{
    if( a == b ) return 1;
    const gl_texture_t *x = R_GetTexture( a->gl_texturenum ), *y = R_GetTexture( b->gl_texturenum );
    return x && y && x->width == y->width && x->height == y->height;
}
/* fast: the cached-polygon path may be taken. detail: r_detailtextures.value.
 * bound: the texture HLP_Bind0 bound last in this chain, while nothing can
 * have bound another since (NULL otherwise). */
static inline void HLP_RenderSurfaceIn( msurface_t *fa, int cull_type, int fast, int detail, texture_t **bound )
{
    const glpoly2_t *p = fa->polys;
    int v = -1;
    if( hlp_world_runs ) HLP_GL_QuickCut();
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
        int dynamic = 0, rebind = 0, relit = 0;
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
                relit = 1;
                HLP_GL_LightmapUnread( HLP_FaceResampled( fa ), 0 );
                if( !HLP_StyleLight( fa ))
                {
                    rebind = 1; *bound = NULL;
                    dynamic = R_CheckLightMap( fa );
                }
                HLP_GL_LightmapUnread( 0, 0 );
            }
        }
        if( dynamic )
        {
            hlp_gc_stat[11]++;
            HLP_GL_WorldAppend();
            if( fa->pdecals ) R_RenderDecalsForSurface( fa, cull_type );
            fa->info->lightmapchain = gl_lms.dynamic_surfaces;
            gl_lms.dynamic_surfaces = fa;
            return;
        }
        /* the upload bound the lightmap page; without one the texture is still bound */
        if( rebind ) { GL_Bind( XASH_TEXTURE0, t->gl_texturenum ); *bound = t; }
        if( relit )
        {
            lit.light_sig = 0;
            for( int m = 0; m < MAXLIGHTMAPS && fa->styles[m] != 255; m++ )
                lit.light_sig = lit.light_sig * 31u + (unsigned)fa->cached_light[m] + 1u;
        }
        lit.texnum = R_GetTexture( tr.lightmapTextures[fa->lightmaptexturenum] )->texnum;
        if( fa->pdecals ) R_RenderDecalsForSurface( fa, cull_type ); /* late (checked above): only noted here */
        if( HLP_GL_WorldLit( &lit ))
        {
            /* next time the short way */
            if( !lit.moving && !fa->pdecals && HLP_StoredAlike( t, fa->texinfo->texture )) HLP_GL_QuickMake( fa );
            return; /* no lightmap pass */
        }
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
extern int HLP_GL_QuickTexture(unsigned texture);
/* HLP_Bind0 between two textures of the short way. 1: the batch goes on, and
 * what HLP_GL_QuickBegin found out for it holds. */
static inline int HLP_QuickBind( unsigned int texnum )
{
    if( texnum > 0 && texnum < MAX_TEXTURES && glState.activeTMU == XASH_TEXTURE0 )
    {
        const gl_texture_t *texture = R_GetTexture( texnum );
        if( texture->target == GL_TEXTURE_2D && glState.currentTextureTargets[XASH_TEXTURE0] == GL_TEXTURE_2D &&
            glState.currentTextures[XASH_TEXTURE0] != texture->texnum && HLP_GL_QuickTexture( texture->texnum ))
        {
            glState.currentTextures[XASH_TEXTURE0] = texture->texnum;
            glState.currentTexturesIndex[XASH_TEXTURE0] = texnum;
            return 1;
        }
    }
    HLP_Bind0( texnum );
    return 0;
}
/* The short way for the faces that are as they were (pocket_gl_quick.inc): what
 * HLP_RenderSurfaceIn asks of the entity and the texture is asked here once for
 * a texture chain, or for a texture of a brush model; t: the texture the face
 * shows now. 1: the texture is bound
 * and HLP_QuickFace may be asked; 0: all of them go the ordinary way; -1: this
 * one does, ask again (the decals next door are found by the first face of the
 * world that wants to know, HLP_AdjDecalNeighbour). */
static int HLP_QuickBegin( const msurface_t *fa, const texture_t *t )
{
    const model_t *w = WORLDMODEL, *m = RI.currentmodel;
    if( t->fb_texturenum || !HLP_StoredAlike( t, fa->texinfo->texture ) || !HLP_SinglePassEntity() || w->numsurfaces > HLP_ADJ_FACES || fa < w->surfaces || fa >= w->surfaces + w->numsurfaces )
        return 0;
    if( hlp_pass.mode != 5 )
    {
        if( m == w )
        {
            if( hlp_adj.walked != tr.framecount ) return -1;
            if( hlp_adj.blocked == tr.framecount ) return 0;
        }
        else
        {
            if( hlp_adj.bmodel != m || hlp_adj.bmodel_frame != tr.framecount ) HLP_AdjDecalNeighbour( fa );
            if( hlp_adj.bmodel != m || hlp_adj.bmodel_frame != tr.framecount || hlp_adj.bmodel_decals ) return 0;
        }
    }
    return HLP_QuickBind( t->gl_texturenum ) || HLP_GL_QuickBegin( tr.modelorg, gl_lms.current_lightmap_texture, g_lightstylevalue );
}
#ifdef HLP_CHECK_WORK
extern int HLP_GL_QuickChecks(void);
extern void HLP_GL_QuickProbe(const msurface_t *);
extern void HLP_GL_QuickCompare(const msurface_t *);
#else
#define HLP_GL_QuickCompare(fa) ((void)0)
#endif
/* stamps: a decal of the world reaches faces next door this frame. 0: the
 * ordinary way, nothing done. */
static inline int HLP_QuickFace( const msurface_t *fa, int stamps )
{
    if( fa->pdecals || fa->dlightframe == tr.framecount || fa->dlightframe == -tr.framecount ||
        ( stamps && hlp_reach_stamp[fa - WORLDMODEL->surfaces] == HLP_AdjFrame( )))
        return 0;
#ifdef HLP_CHECK_WORK
    if( HLP_GL_QuickChecks( )) { HLP_GL_QuickProbe( fa ); return 0; }
#endif
    const int done = HLP_GL_QuickFace( fa );
    if( done == 1 ) r_stats.c_world_polys++;
    return done;
}
/* The faces of a brush model, one after the other. VBO drawing can come in
 * between: bound is NULL then. */
typedef struct { texture_t *bound, *shown; const texture_t *texture; int fast, detail, open; hlp_variations varied; } hlp_model_run;
/* 1: the short way did it, or saw that it is not on the screen */
static inline int HLP_ModelQuick( msurface_t *fa, hlp_model_run *run )
{
    if( run->fast && !run->detail )
    {
        texture_t *base = fa->texinfo->texture, *t = base;
        if( base->anim_total || base->alternate_anims )
        {
            if( !HLP_Varies( base )) t = base == run->texture ? run->shown : R_TextureAnimation( fa );
            else if( !HLP_VariationsKnown( base )) t = R_TextureAnimation( fa );
            else
            {
                if( base != run->varied.base ) HLP_VariationsOf( &run->varied, base );
                t = HLP_Variation( fa, &run->varied );
            }
        }
        if( base != run->texture || t != run->shown ) { run->texture = base; run->shown = t; run->open = -1; }
        if( run->open < 0 || ( run->open && run->bound != t ))
        {
            run->open = HLP_QuickBegin( fa, t );
            if( run->open > 0 ) run->bound = t;
        }
        if( run->open > 0 && HLP_QuickFace( fa, 0 )) return 1;
    }
    return 0;
}
static void HLP_RenderModelSurface( msurface_t *fa, int cull_type, hlp_model_run *run )
{
    if( HLP_ModelQuick( fa, run )) return;
    HLP_RenderSurfaceIn( fa, cull_type, run->fast, run->detail, &run->bound );
    HLP_GL_QuickCompare( fa );
}
/* All faces of a brush model at once, where nothing has to be sorted (pocket_world_clusters.inc). */
static int HLP_ModelFacesReady( const cl_entity_t *e, const model_t *m );
static void HLP_DrawModelFaces( cl_entity_t *e, const model_t *m, const float *mins, hlp_model_run *run );
static void HLP_RenderChain( msurface_t *s, int cull_type )
{
    const int fast = !HLP_GL_LitCacheActive();
    /* Light the whole chain first: each upload binds the lightmap page, which
     * would end the batch of faces that share the texture. */
    if( HLP_MovingLights( ))
    {
        HLP_GL_QuickCut();
        for( msurface_t *l = s; l != NULL; l = l->texturechain )
            if( l->dlightframe == tr.framecount ) HLP_LightInPlace( l );
    }
    const int detail = r_detailtextures.value != 0.0f;
    texture_t *bound = NULL;
    if( !s ) return;
    /* What all faces of the chain show, except for a texture that varies. */
    texture_t *t = HLP_TextureAnimation( s );
    const int varies = HLP_Varies( t );
    int quick = fast && !detail && ( !varies || HLP_VariationsKnown( s->texinfo->texture )), open = -1, stamps = 0;
    hlp_variations varied;
    if( varies && quick ) HLP_VariationsOf( &varied, s->texinfo->texture );
    for( ; s != NULL; s = s->texturechain )
    {
        if( quick )
        {
            if( varies ) t = HLP_Variation( s, &varied );
            if( open < 0 || bound != t )
            {
                open = HLP_QuickBegin( s, t );
                stamps = hlp_adj.stamped == tr.framecount && hlp_pass.mode != 5;
                if( open > 0 ) bound = t;
                else quick = open;
            }
            if( open > 0 && HLP_QuickFace( s, stamps )) continue;
        }
        HLP_RenderSurfaceIn( s, cull_type, fast, detail, &bound );
        HLP_GL_QuickCompare( s );
    }
}
static void HLP_PaintWorld( void ); /* pocket_world_order.inc */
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
