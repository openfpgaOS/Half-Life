/* SPDX-License-Identifier: GPL-3.0-or-later
 * The world from far to near without a depth test. At 480 lines the GPU is the
 * limit, and a pixel whose old depth has to be read costs it about twice as much
 * as one that is only written. The walk of the BSP tree lists the faces from near
 * to far (hlp_world_events), so in the other direction each covers what lies
 * behind it. All of them write their depth: whatever is drawn later is tested as
 * always. That goes for the faces left out here too, which are put back into
 * their textures' chains: decals that are lit with their face, water,
 * conveyors.
 */
extern void HLP_GL_WorldPaint(int);
extern int HLP_GL_WorldOrder(void); /* of_gl1.c: gl_pocket_order, and who waits for whom */
static void HLP_PaintWorld( void )
{
    model_t *w = WORLDMODEL;
    const unsigned count = hlp_world_event_count;
    if( !HLP_GL_WorldOrder() || !count || hlp_world_overflow || !hlp_world_list_valid || R_HasEnabledVBO() ||
        HLP_GL_LitCacheActive() || r_detailtextures.value != 0.0f || !HLP_SinglePassEntity() ||
        FBitSet( gp_host->features, ENGINE_QUAKE_COMPATIBLE ))
        return;
    if( HLP_MovingLights( ))
    {
        for( unsigned i = 0; i < count; i++ )
        {
            msurface_t *l = (msurface_t *)hlp_world_events[i];
            if( !( hlp_world_events[i] & 1u ) && l->dlightframe == tr.framecount ) HLP_LightInPlace( l );
        }
    }
    HLP_AdjDecalNeighbour( w->surfaces ); /* the reach of the decals is taken from the chains */
    for( int i = 0; i < w->numtextures; i++ )
        if( w->textures[i] ) w->textures[i]->texturechain = NULL;
    hlp_world_heads.valid = 0; /* the chains are linked anew */
    texture_t *bound = NULL, *base = NULL, *t = NULL;
    int open = -1, stamps = 0, known = 0;
    hlp_variations varied;
    HLP_GL_WorldPaint( 1 );
    HLP_GL_WorldBatch( 1 );
    for( unsigned i = count; i--; )
    {
        msurface_t *s = (msurface_t *)hlp_world_events[i];
        if(( hlp_world_events[i] & 1u ) || FBitSet( s->flags, SURF_DRAWSKY )) continue;
        texture_t *own = s->texinfo->texture;
        if( FBitSet( s->flags, SURF_DRAWTURB|SURF_DRAWTILED|SURF_CONVEYOR|SURF_TRANSPARENT ) || own == w->textures[tr.skytexturenum] ||
            ( s->pdecals && !HLP_DecalsLate( s )))
        {
            s->texturechain = own->texturechain; own->texturechain = s;
            continue;
        }
        if( own != base )
        {
            base = own; known = !HLP_Varies( own );
            if( known ) t = HLP_TextureAnimation( s );
            else if( HLP_VariationsKnown( own )) { HLP_VariationsOf( &varied, own ); known = 2; }
        }
        if( known != 1 ) t = known ? HLP_Variation( s, &varied ) : R_TextureAnimation( s );
        if( open <= 0 || bound != t )
        {
            open = HLP_QuickBegin( s, t );
            stamps = hlp_adj.stamped == tr.framecount && hlp_pass.mode != 5;
            if( open > 0 ) bound = t;
        }
        if( open > 0 && HLP_QuickFace( s, stamps )) continue;
        HLP_RenderSurfaceIn( s, CULL_VISIBLE, 1, 0, &bound );
        HLP_GL_QuickCompare( s );
    }
    HLP_GL_WorldBatch( 0 );
    HLP_GL_WorldPaint( 0 );
}
