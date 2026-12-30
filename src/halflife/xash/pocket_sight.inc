/* SPDX-License-Identifier: GPL-3.0-or-later
 * Two questions the game library asks all the time (tools/unused_work_overlay.py).
 * Included by sv_world.c behind HLP_ClipToLinks. */

/* Is there anything between two points? The same answer as
 *   UTIL_TraceLine( start, end, ignore_monsters, ignore_glass, skip, &tr ); tr.flFraction != 1.0f
 * SV_Move traces the world, then the entities up to where the world stopped
 * the line, and multiplies both fractions. Neither exceeds 1, so a line that
 * the world stops is stopped, whatever the entities say. (An entity in which
 * the line starts can undo what another one stopped, so they are all asked.)
 * What upstream leaves in the global trace fields differs then: they hold
 * the world's trace. The game reads them right after a trace or a move of
 * its own; only a monster in the air that tries to walk finds those of
 * somebody else's last trace, whoever that was. */
static unsigned hlp_sight_tests, hlp_sight_world;
int HLP_SightBlocked( const float *start, const float *end, edict_t *skip )
{
    moveclip_t clip;

    HLP_WorldTrace( SV_EdictNum( 0 ), start, vec3_origin, vec3_origin, end, &clip.trace );
#ifdef HLP_CHECK_WORK
    {
        const trace_t full = SV_Move( start, vec3_origin, vec3_origin, end, MOVE_NOMONSTERS | 0x100, skip, false );
        hlp_sight_tests++;
        if( clip.trace.fraction < 1.0f ) hlp_sight_world++;
        if( !hlp_portal_links && clip.trace.fraction < 1.0f && full.fraction == 1.0f )
            Con_Printf( "HLP_WORK the world stops a line that is open\n" );
    }
#endif
    if( clip.trace.fraction < 1.0f && !hlp_portal_links )
    {
        SV_CopyTraceToGlobal( &clip.trace );
        return 1;
    }
    if( clip.trace.fraction != 1.0f )
        return SV_Move( start, vec3_origin, vec3_origin, end, MOVE_NOMONSTERS | 0x100, skip, false ).fraction != 1.0f;

    /* The second half of SV_Move for a point, with the world out of the way. */
    vec3_t endpos = Vec3( clip.trace.endpos );
    clip.start = start;
    clip.end = endpos;
    clip.type = MOVE_NOMONSTERS;
    clip.ignoretrans = 1;
    clip.monsterclip = false;
    clip.passedict = skip ? skip : SV_EdictNum( 0 );
    clip.mins = clip.maxs = vec3_origin;
    VectorClear( clip.mins2 );
    VectorClear( clip.maxs2 );
    World_MoveBounds( start, clip.mins2, clip.maxs2, endpos, clip.boxmins, clip.boxmaxs );
    HLP_ClipToLinks( &clip );
    if( hlp_portal_links )
        SV_ClipToPortals( sv_areanodes, &clip );
    SV_CopyTraceToGlobal( &clip.trace );
#ifdef HLP_CHECK_WORK
    if(( clip.trace.fraction != 1.0f ) != ( SV_Move( start, vec3_origin, vec3_origin, end, MOVE_NOMONSTERS | 0x100, skip, false ).fraction != 1.0f ))
        Con_Printf( "HLP_WORK a sight test differs\n" );
#endif
    return clip.trace.fraction != 1.0f;
}

/* The leaf an entity looks from. Most monsters stand still between two
 * thoughts; the world does not change, so the same point has the same leaf. */
typedef struct { uint32_t point[3]; mleaf_t *leaf; } hlp_eye_leaf_t;
static hlp_eye_leaf_t hlp_eye_leaf[64];
static unsigned hlp_eye_same, hlp_eye_walks;
static void HLP_EyeLeafReset( void ) { memset( hlp_eye_leaf, 0, sizeof( hlp_eye_leaf )); }
mleaf_t *HLP_EyeLeaf( const edict_t *e, const vec3_t p )
{
    typedef uint32_t __attribute__((may_alias)) word;
    const word *w = (const word *)p;
    hlp_eye_leaf_t *m = &hlp_eye_leaf[NUM_FOR_EDICT( e ) & 63];
    if( m->leaf && !(( m->point[0] ^ w[0] ) | ( m->point[1] ^ w[1] ) | ( m->point[2] ^ w[2] )))
    {
#ifdef HLP_CHECK_WORK
        hlp_eye_same++;
        if( m->leaf != Mod_PointInLeaf( p, sv.worldmodel->nodes, sv.worldmodel ))
            Con_Printf( "HLP_WORK the leaf of edict %i differs\n", NUM_FOR_EDICT( e ));
#endif
        return m->leaf;
    }
    hlp_eye_walks++;
    m->leaf = Mod_PointInLeaf( p, sv.worldmodel->nodes, sv.worldmodel );
    m->point[0] = w[0]; m->point[1] = w[1]; m->point[2] = w[2];
    return m->leaf;
}
#ifdef HLP_CHECK_WORK
void HLP_WorkReport( unsigned looks, unsigned friends )
{
    if( !( looks & 63 ))
        Con_Printf( "HLP_WORK looks %u friends %u; sight %u, stopped by the world %u; leaves kept %u, walked %u\n",
            looks, friends, hlp_sight_tests, hlp_sight_world, hlp_eye_same, hlp_eye_walks );
}
#endif
