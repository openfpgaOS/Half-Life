"""Work that repeats with every packet although nothing changed; keep upstream immutable.

Packet entities share their states, on the client (pocket_client_states.h) and
on the server (pocket_server_states.h, both in src/halflife/xash). Brush
entities that have settled take a short way through CL_ProcessPacket and
CL_LinkPacketEntities, and movement lists keep entries whose source did not
change. Light styles that never flicker are evaluated once, weapon data moves
only as far as the game uses it, and buffers are cleared only where they were
written. HLP_CHECK_STATES=1 builds upstream's steps next to the short ones and
reports every difference on the console.
"""


def apply(overlay):
    client_states(overlay)
    light_styles(overlay)
    server_states(overlay)
    weapon_data(overlay)
    commands(overlay)
    temporary_entities(overlay)


def edit(overlay, name, replacements):
    """Patch a file whether or not an earlier step has patched it."""
    (overlay.amend if name in overlay.files else overlay.patch)(name, replacements)


def client_states(overlay):
    header = '#include "pocket_client_states.h"\n'
    ring = "cls.packet_entities[cls.next_client_entities % cls.num_client_entities]"
    edit(overlay, "engine/client/dll_int/cl_game.c", [
        ('#include "client.h"\n', '#include "client.h"\n' + header),
        ("\tclgame.entities = Mem_Calloc( clgame.mempool, sizeof( cl_entity_t ) * clgame.maxEntities );\n",
         "\tif( cls.num_client_entities != HLP_RING_ENTITIES )\n"
         "\t\tHost_Error( \"%s: %d packet entities\\n\", __func__, cls.num_client_entities );\n"
         "\tclgame.entities = Mem_Calloc( clgame.mempool, sizeof( cl_entity_t ) * clgame.maxEntities );\n"
         "\tif( hlp_entity_notes ) Mem_Free( hlp_entity_notes );\n"
         "\thlp_entity_notes = Mem_Calloc( clgame.mempool, sizeof( *hlp_entity_notes ) * clgame.maxEntities );\n"
         "\tHLP_ClearStates();\n"),
        ("\tcls.packet_entities = NULL;\n\tcls.num_client_entities = 0;\n",
         "\tif( hlp_entity_notes )\n\t\tMem_Free( hlp_entity_notes );\n\thlp_entity_notes = NULL;\n\tHLP_ClearStates();\n\n"
         "\tcls.packet_entities = NULL;\n\tcls.num_client_entities = 0;\n")])

    edit(overlay, "engine/client/cl_frame.c", [
        ("/*\n=================\nCL_ProcessPacket\n\nprocess player states after the new packet has received\n",
         '#include "pocket_client_states.inc"\n'
         "/*\n=================\nCL_ProcessPacket\n\nprocess player states after the new packet has received\n"),
        ("void CL_ProcessPacket( frame_t *frame )\n{\n",
         "void CL_ProcessPacket( frame_t *frame )\n{\n"
         "#ifdef HLP_CHECK_STATES\n\tHLP_CheckRing();\n#endif\n"),
        ("\t\t// request the entity state from circular buffer\n"
         "\t\tentity_state_t *state = &cls.packet_entities[(frame->first_entity+pnum) % cls.num_client_entities];\n",
         "\t\tconst hlp_ring_entity_t *r = HLP_RingEntity( frame->first_entity + pnum );\n"
         "\t\tif( HLP_ProcessSettled( r ))\n\t\t\tcontinue;\n\n"
         "\t\t// request the entity state from circular buffer\n"
         "\t\tentity_state_t *state = &cls.packet_entities[r->place];\n"),
        ("\t\tCL_ResetLatchedState( pnum, frame, ent );\n",
         "\t\tCL_ResetLatchedState( pnum, frame, ent );\n\t\tHLP_NoteEntity( r, state, ent );\n"),
        ("\t*oldent = &cls.packet_entities[(oldframe->first_entity + oldindex) % cls.num_client_entities];\n"
         "\treturn (*oldent)->number;\n",
         "\tconst hlp_ring_entity_t *r = HLP_RingEntity( oldframe->first_entity + oldindex );\n"
         "\t*oldent = &cls.packet_entities[r->place];\n\treturn r->number;\n"),
        ("static void CL_DeltaEntity( sizebuf_t *msg, frame_t *frame, int newnum, entity_state_t *old, qboolean has_update )",
         "static void CL_DeltaEntity( sizebuf_t *msg, frame_t *frame, int newnum, entity_state_t *old )"),
        ("\tstate = &" + ring + ";\n", "\tstate = HLP_NewState( cls.next_client_entities, newnum );\n"),
        ("\t\tif( has_update )\n\t\t\tMSG_ReadDeltaEntity( msg, old, state, newnum, delta_type, cl.mtime[0] );\n",
         "\t\tMSG_ReadDeltaEntity( msg, old, state, newnum, delta_type, cl.mtime[0] );\n"),
        ("\tif( has_update )\n\t\talive = MSG_ReadDeltaEntity( msg, old, state, newnum, delta_type, cl.mtime[0] );\n"
         "\telse *state = *old;\n",
         "\talive = MSG_ReadDeltaEntity( msg, old, state, newnum, delta_type, cl.mtime[0] );\n"
         "#ifdef HLP_CHECK_STATES\n"
         "\thlp_check_ring[(unsigned int)cls.next_client_entities % HLP_RING_ENTITIES] = *state;\n#endif\n"),
        # one or more entities from the old packet are unchanged (two places)
        ("CL_DeltaEntity( msg, newframe, oldnum, oldent, false );",
         "HLP_KeepEntity( newframe, oldnum, oldframe->first_entity + oldindex );"),
        ("CL_DeltaEntity( msg, newframe, newnum, oldent, true );", "CL_DeltaEntity( msg, newframe, newnum, oldent );"),
        ("CL_DeltaEntity( msg, newframe, newnum, NULL, true );", "CL_DeltaEntity( msg, newframe, newnum, NULL );"),
        ("\t\tentity_state_t *state = &cls.packet_entities[(frame->first_entity + i) % cls.num_client_entities];\n",
         "\t\tconst hlp_ring_entity_t *r = HLP_RingEntity( frame->first_entity + i );\n"
         "\t\tconst hlp_entity_note_t *note = &hlp_entity_notes[r->number];\n\n"
         "\t\tif( note->serial == r->serial && note->settled )\n\t\t{\n"
         "\t\t\t// the steps below change nothing else of an entity HLP_IsSettled accepts\n"
         "\t\t\tif( note->hidden )\n\t\t\t\tcontinue;\n"
         "#ifdef HLP_CHECK_STATES\n"
         "\t\t\thlp_check_linked = clgame.entities[r->number];\n"
         "\t\t\tHLP_LinkSettled( &hlp_check_linked, note );\n\t\t\thlp_checking = true;\n#else\n"
         "\t\t\tHLP_LinkSettled( &clgame.entities[r->number], note );\n"
         "\t\t\tCL_AddVisibleEntity( &clgame.entities[r->number], ET_NORMAL );\n\t\t\tcontinue;\n#endif\n\t\t}\n"
         "\t\tentity_state_t *state = &cls.packet_entities[r->place];\n"),
        ("static void CL_LinkPacketEntities( frame_t *frame )\n{\n",
         "static void CL_LinkPacketEntities( frame_t *frame )\n{\n"
         "#ifdef HLP_CHECK_STATES\n\tstatic cl_entity_t hlp_check_linked;\n\tqboolean hlp_checking = false;\n#endif\n"),
        ("\t\tCL_AddVisibleEntity( ent, ET_NORMAL );\n\t}\n}\n",
         "#ifdef HLP_CHECK_STATES\n\t\tif( hlp_checking )\n\t\t{\n"
         "\t\t\tHLP_CheckWords( \"link\", r->number, &hlp_check_linked, ent, sizeof( *ent ), ~0u, ~0u );\n"
         "\t\t\thlp_check_counts[2]++;\n\t\t\thlp_checking = false;\n\t\t}\n#endif\n"
         "\t\tCL_AddVisibleEntity( ent, ET_NORMAL );\n\t}\n}\n")])

    edit(overlay, "engine/client/dll_int/cl_pmove.c", [
        ('#include "client.h"\n', '#include "client.h"\n' + header),
        ("/*\n====================\nCL_AddLinksToPmove\n\ncollect solid entities\n====================\n*/\n"
         "static void CL_AddLinksToPmove( frame_t *frame )\n",
         '#include "pocket_movement_lists.inc"\n'
         "/*\n====================\nCL_AddLinksToPmove\n\ncollect solid entities\n====================\n*/\n"
         "#ifdef HLP_CHECK_STATES\nstatic void CL_AddLinksToPmove( frame_t *frame )\n"),
        ("\t\tentity_state_t *state = &cls.packet_entities[(frame->first_entity + i) % cls.num_client_entities];\n",
         "\t\tentity_state_t *state = HLP_RingState( frame->first_entity + i );\n"),
        ("\t\t\tCL_CopyEntityToPhysEnt( pe, state, false );\n\t\t\tclgame.pmove->numphysent++;\n\t\t}\n\t}\n}\n",
         "\t\t\tCL_CopyEntityToPhysEnt( pe, state, false );\n\t\t\tclgame.pmove->numphysent++;\n\t\t}\n\t}\n}\n"
         "#include \"pocket_movement_check.inc\"\n#endif\n"),
        ("\tphysent_t\t*pe = clgame.pmove->physents;\n\n\t// setup physents\n",
         "\tphysent_t\t*pe = clgame.pmove->physents;\n"
         "\tstatic const model_t *hlp_world;\n\tstatic int hlp_visents;\n"
         "\tint hlp_changed = 0;\n\n"
         "\tif( hlp_movement_lists_stale || hlp_world != cl.worldmodel )\n\t{\n"
         "\t// setup physents\n"),
        ("\tclgame.pmove->numvisent = 1;\n\tclgame.pmove->numphysent = 1;\n\tclgame.pmove->nummoveent = 0;\n\n", ""),
        ("\tclgame.pmove->visents[0] = clgame.pmove->physents[0];\n\n"
         "\t// add all other entities exlucde players\n\tCL_AddLinksToPmove( &cl.frames[cl.parsecountmod] );\n",
         "\tclgame.pmove->visents[0] = clgame.pmove->physents[0];\n\n"
         "\t\tmemset( hlp_visent_serials, 0, sizeof( hlp_visent_serials ));\n"
         "\t\tmemset( hlp_physent_serials, 0, sizeof( hlp_physent_serials ));\n"
         "\t\tmemset( hlp_moveent_serials, 0, sizeof( hlp_moveent_serials ));\n"
         "\t\thlp_world = cl.worldmodel;\n\t\thlp_movement_lists_stale = 0;\n\t\thlp_changed = 1;\n\t}\n"
         "\tclgame.pmove->numvisent = 1;\n\tclgame.pmove->numphysent = 1;\n\tclgame.pmove->nummoveent = 0;\n\n"
         "\t// add all other entities exlucde players\n"
         "\thlp_changed |= HLP_AddLinksToPmove( &cl.frames[cl.parsecountmod] );\n"
         "\tif( hlp_changed || clgame.pmove->numvisent != hlp_visents )\n"
         "\t\thlp_vis_gen++; /* visents contents change only here */\n"
         "\thlp_visents = clgame.pmove->numvisent;\n"
         "#ifdef HLP_CHECK_STATES\n\tHLP_CheckLists( &cl.frames[cl.parsecountmod] );\n#endif\n"),
        ("    hlp_vis_gen++; /* visents contents change only here */\n", ""),
        ("\t\tpe = &clgame.pmove->physents[clgame.pmove->numphysent];\n\t\tCL_CopyEntityToPhysEnt( pe, state, false );\n",
         "\t\tpe = &clgame.pmove->physents[clgame.pmove->numphysent];\n"
         "\t\thlp_physent_serials[clgame.pmove->numphysent] = 0;\n\t\tCL_CopyEntityToPhysEnt( pe, state, false );\n")])

    edit(overlay, "engine/client/cl_events.c", [
        ('#include "client.h"\n', '#include "client.h"\n' + header),
        ("&cls.packet_entities[(frame->first_entity+packet_index)%cls.num_client_entities]",
         "HLP_RingState( frame->first_entity + packet_index )")])
    edit(overlay, "engine/common/net_encode.c", [
        ('#include "client.h"\n', '#include "client.h"\n#if !XASH_DEDICATED\n' + header + "#endif\n"),
        ("&cls.packet_entities[backup % cls.num_client_entities]", "HLP_RingState( backup )")])
    # The two other protocols fill new states only.
    edit(overlay, "engine/client/parse/cl_parse_gs.c", [
        ('#include "client.h"\n', '#include "client.h"\n' + header),
        ("to = &" + ring + ";", "to = HLP_NewState( cls.next_client_entities, newnum );"),
        ("&cls.packet_entities[(cls.next_client_entities - hdr->offset ) % cls.num_client_entities]",
         "HLP_RingState( cls.next_client_entities - hdr->offset )")])
    edit(overlay, "engine/client/parse/cl_qparse.c", [
        ('#include "client.h"\n', '#include "client.h"\n' + header),
        ("\tstate = &" + ring + ";\n", ""),
        ("\tmemset( state, 0, sizeof( *state ));\n\tSetBits( state->entityType, ENTITY_NORMAL );\n",
         "\tstate = HLP_NewState( cls.next_client_entities, newnum );\n"
         "\tmemset( state, 0, sizeof( *state ));\n\tSetBits( state->entityType, ENTITY_NORMAL );\n")])


def light_styles(overlay):
    """64 styles of 1.3 KB each, of which a map animates a few (the server does the same in SV_RunLightStyles)."""
    edit(overlay, "engine/client/cl_tent.c", [
        ("static void CL_ClearLightStyles( void )\n{\n", "int hlp_client_styles_full = 1; /* read by the renderer's CL_RunLightStyles */\n"
         "static void CL_ClearLightStyles( void )\n{\n\thlp_client_styles_full = 1;\n"),
        ("\tlightstyle_t *ls = &cl.lightstyles[style];\n",
         "\tlightstyle_t *ls = &cl.lightstyles[style];\n\thlp_client_styles_full = 1;\n")])
    edit(overlay, "engine/client/cl_main.c", [
        ("\tmemset( &cl, 0, sizeof( cl ));\n",
         "\tmemset( &cl, 0, sizeof( cl ));\n\t{ extern int hlp_client_styles_full; hlp_client_styles_full = 1; }\n")])
    edit(overlay, "ref/common/ref_light.c", [
        ("void CL_RunLightStyles( lightstyle_t *ls )\n{\n",
         "/* The local time of a style counts only while it animates; CL_SetLightstyle sets it. */\n"
         "extern int hlp_client_styles_full;\n"
         "static unsigned char hlp_animated_styles[MAX_LIGHTSTYLES];\nstatic int hlp_animated_count;\n"
         "void CL_RunLightStyles( lightstyle_t *ls )\n{\n"),
        ("\t\t\tg_lightstylevalue[i] = 256 * 256;\n\t\treturn;\n",
         "\t\t\tg_lightstylevalue[i] = 256 * 256;\n\t\thlp_client_styles_full = 1;\n\t\treturn;\n"),
        ("\tfor( int i = 0; i < MAX_LIGHTSTYLES; i++ )\n\t{\n\t\tif( !gp_cl->paused",
         "\tconst int hlp_full = hlp_client_styles_full;\n"
         "\tif( hlp_full ) { hlp_animated_count = 0; hlp_client_styles_full = 0; }\n"
         "\tfor( int n = 0; hlp_full ? n < MAX_LIGHTSTYLES : n < hlp_animated_count; n++ )\n\t{\n"
         "\t\tconst int i = hlp_full ? n : hlp_animated_styles[n];\n"
         "\t\tif( hlp_full && ls[i].length > 1 ) hlp_animated_styles[hlp_animated_count++] = (unsigned char)i;\n\n"
         "\t\tif( !gp_cl->paused")])


def server_states(overlay):
    header = '#include "pocket_server_states.h"\n'
    edit(overlay, "engine/server/sv_init.c", [
        ('#include "server.h"\n', '#include "server.h"\n' + header),
        ("\tsvs.packet_entities = Z_Realloc( svs.packet_entities, sizeof( entity_state_t ) * svs.num_client_entities );\n",
         "\tif( svs.num_client_entities != HLP_SERVER_RING )\n"
         "\t\tHost_Error( \"%s: multiplayer (%i players) is not supported on this device\\n\", __func__, svs.maxclients );\n"
         "\tsvs.packet_entities = Z_Realloc( svs.packet_entities, sizeof( entity_state_t ) * svs.num_client_entities );\n"
         "\tHLP_ClearSentStates();\n")])
    ring = "&svs.packet_entities[(frame->first_entity+%s)%%svs.num_client_entities]"
    edit(overlay, "engine/server/sv_pmove.c", [
        ('#include "server.h"\n', '#include "server.h"\n' + header),
        (ring % "i", "HLP_SentState( frame->first_entity + i )"),
        (ring % "j", "HLP_SentState( frame->first_entity + j )")])
    ring = "&svs.packet_entities[(%s->first_entity+%s) %% svs.num_client_entities]"
    edit(overlay, "engine/server/sv_frame.c", [
        # A scratch state instead of a list of 256: it stays in the data cache.
        ("\tentity_state_t\tentities[MAX_VISIBLE_PACKET];\n\tentity_state_t\t*list;\n\tint\t\troom;\n",
         "\tentity_state_t\tpacked;\t\t// as AddToFullPack fills it\n"),
        ('#include "pocket_pack_skip.inc"\n', '#include "pocket_pack_skip.inc"\n#include "pocket_server_states.inc"\n'),
        ("\tif( !clientpvs ) fullvis = true;\n", "\tif( !clientpvs ) fullvis = true;\n\tHLP_BeginSentStates();\n"),
        ("\t\tif( ents->list != ents->entities && ents->num_entities >= ents->room )\n\t\t{\n"
         "\t\t\tmemcpy( ents->entities, ents->list, ents->num_entities * sizeof( ents->entities[0] ));\n"
         "\t\t\tents->list = ents->entities;\n\t\t}\n\t\tstate = &ents->list[ents->num_entities];\n",
         "\t\tstate = &ents->packed;\n"),
        ("\t\t\t\tents->num_entities++;\t// entity accepted\n",
         "\t\t\t\tHLP_PlaceSentState( svs.next_client_entities + ents->num_entities, state );\n"
         "\t\t\t\tents->num_entities++;\t// entity accepted\n"),
        ("\t\t\tSV_AddEntitiesToPacket( ent, pClient, frame, ents, false );\n",
         "\t\t\tSV_AddEntitiesToPacket( ent, pClient, frame, ents, false );\n\t\t\tHLP_BeginSentStates();\n"),
        (ring % ("frame", "i"), "HLP_SentState( frame->first_entity + i )"),
        (ring % ("frame", "bestfound"), "HLP_SentState( frame->first_entity + bestfound )"),
        ("\t\t\tnewent = " + ring % ("to", "newindex") + ";\n\t\t\tplayer = SV_IsPlayerIndex( newent->number );\n"
         "\t\t\tnewnum = newent->number;\n",
         "\t\t\tnewent = HLP_SentState( to->first_entity + newindex );\n"
         "\t\t\tnewnum = HLP_SentEntity( to->first_entity + newindex )->number;\n"
         "\t\t\tplayer = SV_IsPlayerIndex( newnum );\n"),
        ("\t\t\toldent = " + ring % ("from", "oldindex") + ";\n\t\t\toldnum = oldent->number;\n",
         "\t\t\toldent = HLP_SentState( from->first_entity + oldindex );\n"
         "\t\t\toldnum = HLP_SentEntity( from->first_entity + oldindex )->number;\n"),
        ("|| memcmp( oldent, newent, sizeof( *newent )))\n",
         "|| ( oldent != newent && memcmp( oldent, newent, sizeof( *newent ))))\n"),
        ("\t\t\tentity_state_t\t*state = " + ring % ("to", "j") + ";\n\t\t\tif( state->number == ent_index )\n",
         "\t\t\tif( HLP_SentEntity( to->first_entity + j )->number == ent_index )\n"),
        # The list goes straight into the ring, so its numbers must be settled first.
        ("\tstatic int hlp_last_count;\n\tframe_ents.list = frame_ents.entities;\n\tframe_ents.room = 0;\n"
         "\tif( svs.num_client_entities > 0 )\n\t{\n"
         "\t\tint hlp_slot = svs.next_client_entities % svs.num_client_entities;\n"
         "\t\tframe_ents.room = svs.num_client_entities - hlp_slot;\n"
         "\t\tif( hlp_last_count + 16 <= frame_ents.room )\n"
         "\t\t\tframe_ents.list = &svs.packet_entities[hlp_slot];\n\t}\n",
         "\t// it will break all connected clients, but it takes more than one week to overflow it\n"
         "\tif(( (uint)svs.next_client_entities ) + MAX_VISIBLE_PACKET >= 0x7FFFFFFE )\n\t{\n"
         "\t\tsvs.next_client_entities = 0;\n\n"
         "\t\t// delta is broken for now, cannot keep connected clients\n"
         "\t\tSV_FinalMessage( \"Server will restart due delta is outdated\\n\", true );\n\t}\n\n"),
        ("\thlp_last_count = frame_ents.num_entities;\n\t{\n"
         "\t\t// one pass without portals adds edicts in ascending order already\n"
         "\t\tint hlp_sorted = 1;\n\t\tfor( int i = 1; i < frame_ents.num_entities && hlp_sorted; i++ )\n"
         "\t\t\thlp_sorted = frame_ents.list[i-1].number < frame_ents.list[i].number;\n"
         "\t\tif( !hlp_sorted )\n"
         "\t\t\tqsort( frame_ents.list, frame_ents.num_entities, sizeof( frame_ents.list[0] ), SV_EntityNumbers );\n\t}\n\n"
         "\t// it will break all connected clients, but it takes more than one week to overflow it\n"
         "\tif(( (uint)svs.next_client_entities ) + frame_ents.num_entities >= 0x7FFFFFFE )\n\t{\n"
         "\t\tsvs.next_client_entities = 0;\n\n"
         "\t\t// delta is broken for now, cannot keep connected clients\n"
         "\t\tSV_FinalMessage( \"Server will restart due delta is outdated\\n\", true );\n\t}\n",
         "\tHLP_SortSentStates( svs.next_client_entities, frame_ents.num_entities );\n"),
        ("\t// copy the entity states out\n\tframe->first_entity = svs.next_client_entities;\n"
         "\tframe->num_entities = 0;\n\n"
         "\tfor( int i = 0; i < frame_ents.num_entities; i++ )\n\t{\n"
         "\t\t// add it to the circular packet_entities array\n"
         "\t\tentity_state_t\t*state = &svs.packet_entities[svs.next_client_entities % svs.num_client_entities];\n"
         "\t\tif( state != &frame_ents.list[i] ) memmove( state, &frame_ents.list[i], sizeof( *state ));\n"
         "\t\tsvs.next_client_entities++;\n\t\tframe->num_entities++;\n\t}\n",
         "\t// the entity states are in the circular packet_entities array already\n"
         "\tframe->first_entity = hlp_last_sent_first = svs.next_client_entities;\n"
         "\tframe->num_entities = hlp_last_sent_count = frame_ents.num_entities;\n"
         "\tsvs.next_client_entities += frame_ents.num_entities;\n"
         "#ifdef HLP_CHECK_STATES\n\tHLP_CheckSentStates( svs.next_client_entities );\n#endif\n")])


def weapon_data(overlay):
    """The game libraries keep MAX_WEAPONS (32) of the 64 slots of a packet; the rest stays zero."""
    edit(overlay, "engine/server/sv_frame.c", [
        ("\t\tmemset( &nullwd, 0, sizeof( nullwd ));\n\n\t\tfor( int i = 0; i < MAX_LOCAL_WEAPONS; i++ )\n\t\t{\n",
         "\t\tmemset( &nullwd, 0, sizeof( nullwd ));\n\n"
         "\t\tunsigned int hlp_slots = HLP_WeaponSlots( frame->weapondata );\n"
         "\t\thlp_weapon_slots[frame - cl->frames] = hlp_slots;\n"
         "\t\tif( cl->delta_sequence != -1 )\n"
         "\t\t\thlp_slots |= hlp_weapon_slots[cl->delta_sequence & SV_UPDATE_MASK];\n\n"
         "\t\tfor( int i = 0; i < HLP_LOCAL_WEAPONS; i++ )\n\t\t{\n"
         "\t\t\tif( !( hlp_slots >> i & 1 ))\n\t\t\t\tcontinue;\n\n")])
    # Both predictions of a picture start from the same packet: copy its data once.
    edit(overlay, "engine/client/dll_int/cl_pmove.c", [
        ("static void CL_RunUsercmd( local_state_t *from, local_state_t *to, usercmd_t *u, qboolean runfuncs, double *time, unsigned int random_seed )\n{\n",
         "const local_state_t *hlp_weapons_in; /* predicted frame that has the packet's weapon data already */\n"
         "static void CL_RunUsercmd( local_state_t *from, local_state_t *to, usercmd_t *u, qboolean runfuncs, double *time, unsigned int random_seed )\n{\n"),
        ("\t*to = *from;\n\n\tif( CL_IsPredicted( ))\n",
         "\tif( to == hlp_weapons_in )\n\t\thlp_weapons_in = NULL;\n"
         "\tto->playerstate = from->playerstate;\n\tto->client = from->client;\n"
         "\tif( to != from )\n\t\tmemcpy( to->weapondata, from->weapondata, HLP_LOCAL_WEAPONS * sizeof( weapon_data_t ));\n\n"
         "\tif( CL_IsPredicted( ))\n"),
        ("\tmemcpy( from->weapondata, frame->weapondata, sizeof( from->weapondata ));\n",
         "\tif( hlp_weapons_in != from )\n\t{\n"
         "\t\tmemcpy( from->weapondata, frame->weapondata, HLP_LOCAL_WEAPONS * sizeof( weapon_data_t ));\n"
         "\t\thlp_weapons_in = from;\n\t}\n"
         "#ifdef HLP_CHECK_STATES\n\tif( memcmp( from->weapondata, frame->weapondata, sizeof( from->weapondata )))\n"
         "\t\tCon_Printf( \"HLP_STATES weapon data of the packet differ\\n\" );\n#endif\n")])
    edit(overlay, "engine/client/parse/cl_parse.c", [
        ("void CL_ParseClientData( sizebuf_t *msg, connprotocol_t proto )\n{\n",
         "extern const local_state_t *hlp_weapons_in;\n"
         "void CL_ParseClientData( sizebuf_t *msg, connprotocol_t proto )\n{\n\thlp_weapons_in = NULL;\n")])


def commands(overlay):
    """Player commands on the way from the client to the server of the same program."""
    edit(overlay, "engine/client/cl_main.c", [
        # 8,000 bytes; cleared again as far as a packet filled them.
        ("\tbyte data[MAX_CMD_BUFFER] = { 0 };\n",
         "\tstatic uint32_t hlp_data[MAX_CMD_BUFFER / 4];\n\tbyte *const data = (byte *)hlp_data;\n"
         "#ifdef HLP_CHECK_STATES\n\tfor( unsigned int hlp_i = 0; hlp_i < MAX_CMD_BUFFER / 4; hlp_i++ )\n"
         "\t\tif( hlp_data[hlp_i] ) { Con_Printf( \"HLP_STATES command buffer not clear\\n\" ); break; }\n#endif\n"),
        ('\tMSG_Init( &buf, "ClientData", data, sizeof( data ));\n', '\tMSG_Init( &buf, "ClientData", data, MAX_CMD_BUFFER );\n'),
        # Old commands help against lost packets; the loopback queue loses none. The first packet of a
        # connection counts no command as new, and the server takes the first one from the old ones.
        ("\t\tnumcmds = newcmds + numbackup;\n",
         "\t\tif( newcmds > 0 && cls.netchan.remote_address.type == NA_LOOPBACK )\n\t\t\tnumbackup = 0;\n"
         "\t\tnumcmds = newcmds + numbackup;\n"),
        ("\t\tNetchan_TransmitBits( &cls.netchan, MSG_GetNumBitsWritten( &buf ), MSG_GetData( &buf ));\n",
         "\t\tNetchan_TransmitBits( &cls.netchan, MSG_GetNumBitsWritten( &buf ), MSG_GetData( &buf ));\n"
         "\t\tmemset( data, 0, Q_min( MSG_GetNumBytesWritten( &buf ) + 8, MAX_CMD_BUFFER ));\n")])
    edit(overlay, "engine/server/sv_client.c", [
        ("\tusercmd_t       cmds[CMD_BACKUP] = { 0 }, *to;\n", "\tusercmd_t       cmds[CMD_BACKUP], *to;\n"),
        ("\tnet_drop -= (numcmds - 1);\n",
         "\tnet_drop -= (numcmds - 1);\n\tmemset( cmds, 0, sizeof( cmds[0] )); // the others are read only if they were sent\n"
         "#ifdef HLP_CHECK_STATES\n\tif( net_drop > numbackup )\n"
         "\t\tCon_Printf( \"HLP_STATES %d commands lost\\n\", net_drop );\n#endif\n")])
    edit(overlay, "engine/server/sv_pmove.c", [
        ("\tmemset( svgame.interp, 0, sizeof( svgame.interp ));\n\thas_update = false;\n\n"
         "\tif( !SV_ShouldUnlagForPlayer( cl ))\n\t\treturn;\n\n\thas_update = true;\n",
         "\tstatic qboolean hlp_interp_used; // never with a single player\n"
         "\tif( hlp_interp_used )\n\t\tmemset( svgame.interp, 0, sizeof( svgame.interp ));\n"
         "\thas_update = hlp_interp_used = false;\n\n"
         "\tif( !SV_ShouldUnlagForPlayer( cl ))\n\t\treturn;\n\n\thas_update = hlp_interp_used = true;\n")])


def temporary_entities(overlay):
    """1.8 of 3.1 KB are a position history that nothing reads for temporary entities."""
    edit(overlay, "engine/client/cl_tent.c", [
        ("\tmemset( pTemp, 0, sizeof( *pTemp ));\n",
         "\tmemset( pTemp, 0, offsetof( TEMPENTITY, entity.ph ));\n"
         "\tmemset( &pTemp->entity.mouth, 0, sizeof( *pTemp ) - offsetof( TEMPENTITY, entity.mouth ));\n")])
