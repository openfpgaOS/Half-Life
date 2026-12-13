"""Exact server/collision fast paths, applied to the pinned Xash sources."""


def replace_once(text, before, after):
    if text.count(before) != 1:
        raise ValueError(f'Review physics fast path: {before!r}')
    return text.replace(before, after)


def step_water(text):
    # An idle, grounded stepper has already tested the identical dry point.
    # Movement, water, force_retouch, or an actual game callback still need
    # the live transition query (including changes to other water brushes).
    start = text.index('static qboolean SV_RunThink(')
    end = text.index('\n}', start) + 2
    run = replace_once(text[start:end], 'SV_RunThink( edict_t *ent )',
                       'HLP_ContinueAfterThink( edict_t *ent, qboolean continue_idle )')
    run = replace_once(run, 'return true;', 'return continue_idle;')
    text = text[:start] + run + """
static qboolean SV_RunThink( edict_t *ent )
{
\treturn HLP_ContinueAfterThink( ent, true );
}""" + text[end:]

    start = text.index('static void SV_Physics_Step(')
    end = text.index('\n}', start) + 2
    step = replace_once(text[start:end], '\tqboolean\tinwater;',
                        '\tqboolean\tinwater, recheck_idle = true;')
    step = replace_once(step, """\t\t}
\t}

\tif( !SV_RunThink( ent )) return;
\tSV_CheckWaterTransition( ent );""", """\t\t}
\t\telse if( wasonground && ent->v.waterlevel == 0 )
\t\t\trecheck_idle = false;
\t}

\tif( !HLP_ContinueAfterThink( ent, recheck_idle )) return;
\tSV_CheckWaterTransition( ent );""")
    return text[:start] + step + text[end:]


def physics_loop(text):
    text = step_water(text)
    # SV_EdictNum already establishes the array bounds. Rechecking an address
    # derived from that index makes the RV32 compiler divide by sizeof(edict).
    # Reload the live pool/count after callbacks, exactly as the original loop.
    return replace_once(text,
        '''\t\tedict_t *ent = SV_EdictNum( i );

\t\tif( !SV_IsValidEdict( ent ))''',
        '''\t\tedict_t *ent = SV_EdictNum( i );

\t\tif( !ent || ent->free )''')


def clip_entity(text):
    start = text.index('static qboolean SV_ClipToEntity(')
    end = text.index('\n/*', start)
    body = text[start:end]
    bounds = '''\tif( !BoundsIntersect( clip->boxmins, clip->boxmaxs, touch->v.absmin, touch->v.absmax ))
\t\treturn true;
'''
    body = replace_once(body, bounds, '')
    # Keep the custom callback and trigger error in their original order.
    # Model/filter work after the callback is pure and can follow the bounds.
    body = replace_once(body, '\t// monsterclip filter',
                        bounds + '\n\t// monsterclip filter')
    return text[:start] + body + text[end:]



def clip_links(text):
    # SV_ClipToEntity returns true, with no side effect, for every non-trigger
    # whose box misses the move once the checks before its bounds test are
    # pure: no game ShouldCollide callback, and a passedict that SV_IsValidEdict
    # either accepts or rejects without printing (NULL or inside the edict
    # array). Triggers still reach the original "trigger in clipping list" error.
    start = text.index('static void SV_ClipToLinks(')
    end = text.index('\n/*', start)
    body = text[start:end]
    body = replace_once(body, '''\tlink_t\t*l, *next;
''', '''\tlink_t\t*l, *next;
    const int hlp_prefilter = !svgame.dllFuncs2.pfnShouldCollide &&
        ( !clip->passedict || (uintptr_t)clip->passedict - (uintptr_t)svgame.edicts <
          (uintptr_t)GI->max_edicts * sizeof( edict_t ));
''')
    body = replace_once(body, '''\t\ttouch = EDICT_FROM_AREA( l );

\t\tif( !SV_ClipToEntity( touch, clip ))''', '''\t\ttouch = EDICT_FROM_AREA( l );

        if( hlp_prefilter && touch->v.solid != SOLID_TRIGGER &&
            !BoundsIntersect( clip->boxmins, clip->boxmaxs, touch->v.absmin, touch->v.absmax ))
            continue;
\t\tif( !SV_ClipToEntity( touch, clip ))''')
    # SV_Move and SV_MoveNoEnts start at the root: serve short moves from the
    # entities found for the last one (pocket_clip_region.inc).
    text = text[:start] + body + '''
#include "pocket_clip_region.inc"
static void HLP_ClipToLinks( moveclip_t *clip )
{
    if( !svgame.dllFuncs2.pfnShouldCollide &&
        ( !clip->passedict || (uintptr_t)clip->passedict - (uintptr_t)svgame.edicts <
          (uintptr_t)GI->max_edicts * sizeof( edict_t )) && hlp_clip_region( clip ))
        return;
    SV_ClipToLinks( sv_areanodes, clip );
}
''' + text[end:]
    text = replace_once(text, 'SV_ClipToLinks( sv_areanodes, &clip );', 'HLP_ClipToLinks( &clip );')
    for link in ('static void RemoveLink( link_t *l )\n{', 'static void InsertLinkBefore( link_t *l, link_t *before )\n{'):
        text = replace_once(text, link, 'static unsigned hlp_link_serial;\n' * link.startswith('static void Remove') + link + '\n    hlp_link_serial++;')
    return text


def hitbox_skip(text):
    # Hitboxes after the first that the segment provably misses by a unit
    # cannot replace the best trace (pocket_hitbox_miss.h): skip their walk.
    text = replace_once(text, '#include "pocket_trace_init.h"',
                        '#include "pocket_trace_init.h"\n#include "pocket_hitbox_miss.h"')
    return replace_once(text, '''\t\tfor( int i = 0; i < hullcount; i++ )
\t\t{
\t\t\tHLP_InitTrace( &trace_hitbox, end );
''', '''\t\thlp_hitbox_segment_t hlp_seg;\n\t\tconst int hlp_segment = HLP_HitboxSegment( &hlp_seg, start_l, end_l );
\t\tfor( int i = 0; i < hullcount; i++ )
\t\t{
\t\t\tif( i != 0 && hlp_segment && HLP_HitboxHull( &hull[i] ) && HLP_HitboxMiss( hull[i].planes, &hlp_seg ))
\t\t\t\tcontinue;
\t\t\tHLP_InitTrace( &trace_hitbox, end );
''')


def portal_skip(text):
    # Portal lists only grow in SV_LinkEdict and start empty in
    # SV_CreateAreaNode (SV_ClearWorld): until a portal is linked, the
    # portal walk visits empty lists only.
    text = replace_once(text, '\tsv_numareanodes = 0;\n', '\tsv_numareanodes = 0;\n    hlp_portal_links = 0;\n')
    text = replace_once(text, '''\telse if( ent->v.solid == SOLID_PORTAL )
\t\tInsertLinkBefore( &ent->area, &node->portal_edicts );
''', '''\telse if( ent->v.solid == SOLID_PORTAL )
\t{
\t\thlp_portal_links = 1;
\t\tInsertLinkBefore( &ent->area, &node->portal_edicts );
\t}
''')
    text = replace_once(text, 'static int\tsv_numareanodes;', 'static int\tsv_numareanodes;\nstatic int hlp_portal_links; /* a portal was linked since SV_ClearWorld */')
    if text.count('\t\tSV_ClipToPortals( sv_areanodes, &clip );\n') != 2:
        raise ValueError('Review portal clipping')
    return text.replace('\t\tSV_ClipToPortals( sv_areanodes, &clip );\n', '\t\tif( hlp_portal_links )\n\t\t\tSV_ClipToPortals( sv_areanodes, &clip );\n')


def water_walk(text):
    # A point lies on at most one side of each area split, so the recursion is
    # one path: walk it in a loop. Nothing on the path calls game code, so the
    # index suspension state is constant for the whole walk.
    start = text.index('static void SV_WaterLinks(')
    end = text.index('\n/*', start)
    body = text[start:end]
    body = replace_once(body, '''{
    link_t *l=node->solid_edicts.next;
    unsigned count=0,index=0;
    edict_t **candidates=HLP_WaterCandidates(node,&count);
''', '''{
    const int hlp_live=HLP_EntityIndexSuspended();
    for(;;){
    link_t *l=node->solid_edicts.next;
    unsigned count=0,index=0;
    edict_t **candidates=hlp_live?NULL:HLP_WaterCandidatesCached(node,&count);
''')
    body = replace_once(body, '''\tif( origin[node->axis] > node->dist )
\t\tSV_WaterLinks( origin, pCont, node->children[0] );
\tif( origin[node->axis] < node->dist )
\t\tSV_WaterLinks( origin, pCont, node->children[1] );
}''', '''\tif( origin[node->axis] > node->dist )
\t\tnode = node->children[0];
\telse if( origin[node->axis] < node->dist )
\t\tnode = node->children[1];
\telse return;
    }
}''')
    return text[:start] + body + text[end:]


def world_trace_memo(text):
    # SV_Move and SV_MoveNoEnts begin with a trace against the world edict
    # alone; serve it from the exact world trace memo (pocket_world_trace.inc).
    old = '\tSV_ClipMoveToEntity( SV_EdictNum( 0 ), start, mins, maxs, end, &clip.trace );\n'
    if text.count(old) != 2:
        raise ValueError('Review world trace memo')
    text = text.replace(old, '\tHLP_WorldTrace( SV_EdictNum( 0 ), start, mins, maxs, end, &clip.trace );\n')
    text = replace_once(text, '#include "pocket_link_leafs.inc"', '#include "pocket_link_leafs.inc"\n#include "pocket_world_trace.inc"')
    return replace_once(text, 'void SV_ClearWorld( void )\n{', 'void SV_ClearWorld( void )\n{\n    HLP_WorldTraceReset();')


BLOCK_MEMBER = ('(ent->v.solid==SOLID_TRIGGER||ent->v.solid==SOLID_BSP||ent->v.solid==SOLID_CUSTOM||'
                'ent->v.movetype==MOVETYPE_PUSH||ent->v.movetype==MOVETYPE_PUSHSTEP)')


def nomonster_blockers(text):
    # MOVE_NOMONSTERS entity passes walk only the edicts that can take part
    # (pocket_blockers.inc). Linking a member into a solid list, unlinking a
    # member and SV_ClearWorld change the member lists.
    text = replace_once(text, '\tRemoveLink( &ent->area );',
                        '    if' + BLOCK_MEMBER + 'HLP_BlockersChanged();\n\tRemoveLink( &ent->area );')
    text = replace_once(text, '\t// link it in',
                        '    if(ent->v.solid!=SOLID_TRIGGER&&ent->v.solid!=SOLID_PORTAL&&' + BLOCK_MEMBER + ')HLP_BlockersChanged();\n\t// link it in')
    text = replace_once(text, 'void SV_ClearWorld( void )\n{', 'void SV_ClearWorld( void )\n{\n    HLP_BlockersChanged();')
    text = replace_once(text, '\tsvgame.dllFuncs.pfnSetAbsBox( ent );\n    HLP_SpatialFieldChanged(&ent->v.absmin);\n',
                        '    { extern edict_t *hlp_block_link_ent; hlp_block_link_ent = ent; }\n\tsvgame.dllFuncs.pfnSetAbsBox( ent );\n    HLP_SpatialFieldChanged(&ent->v.absmin);\n    { extern edict_t *hlp_block_link_ent; hlp_block_link_ent = NULL; }\n')
    text = replace_once(text, '#include "pocket_clip_region.inc"\n', '#include "pocket_clip_region.inc"\n#include "pocket_blockers.inc"\n')
    return replace_once(text, ' && hlp_clip_region( clip ))\n        return;',
                        ' && ( hlp_block_clip( clip ) || hlp_clip_region( clip )))\n        return;')
