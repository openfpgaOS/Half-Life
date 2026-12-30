"""Algorithm replacements for the pinned engine; keep upstream immutable."""
from physics_overlay import replace_once


def apply(source, overlay):
    def edit(name, transform):
        original=(source/name).read_text()
        text=overlay.files.get(name,source/name).read_text()
        overlay.patch(name,[(original,transform(text))])

    def server(text):
        text=text.replace('#include "net_encode.h"','#include "net_encode.h"\n#include "pocket_local_snapshot.h"')
        start=text.index('static void SV_EmitPacketEntities(')
        end=text.index('\n/*',start)
        body=text[start:end]
        body=replace_once(body,'\t// this is the frame that we are going to delta update from',
            '''    unsigned old_count=cl->delta_sequence!=-1?cl->frames[cl->delta_sequence&SV_UPDATE_MASK].num_entities:0;
    HLP_LocalSnapshotBegin(svs.maxclients==1 && cl->netchan.remote_address.type==NA_LOOPBACK,
        to->num_entities+old_count);
\t// this is the frame that we are going to delta update from''')
        body=body.replace('MSG_BeginServerCmd( msg, svc_packetentities );','HLP_LocalSnapshotHeader(msg,svc_packetentities);')
        body=body.replace('MSG_BeginServerCmd( msg, svc_deltapacketentities );','HLP_LocalSnapshotHeader(msg,svc_deltapacketentities);')
        body=replace_once(body,'MSG_WriteUBitLong( msg, LAST_EDICT, MAX_ENTITY_BITS );','HLP_LocalSnapshotFinish(msg);')
        text=text[:start]+body+text[end:]
        # Build the visible list in the packet ring slots the frame is about
        # to occupy instead of a scratch array that is then copied there.
        # The ring is used only while the list fits before its end; the last
        # frame's count predicts that, and a list that outgrows the room moves
        # to the scratch array, which then takes the original path.
        text=replace_once(text,'\tentity_state_t\tentities[MAX_VISIBLE_PACKET];',
            '\tentity_state_t\tentities[MAX_VISIBLE_PACKET];\n\tentity_state_t\t*list;\n\tint\t\troom;')
        text=replace_once(text,'\t\tstate = &ents->entities[ents->num_entities];','''\t\tif( ents->list != ents->entities && ents->num_entities >= ents->room )
\t\t{
\t\t\tmemcpy( ents->entities, ents->list, ents->num_entities * sizeof( ents->entities[0] ));
\t\t\tents->list = ents->entities;
\t\t}
\t\tstate = &ents->list[ents->num_entities];''')
        text=replace_once(text,'\t// clear everything in this snapshot\n',
            '''\tstatic int hlp_last_count;
\tframe_ents.list = frame_ents.entities;
\tframe_ents.room = 0;
\tif( svs.num_client_entities > 0 )
\t{
\t\tint hlp_slot = svs.next_client_entities % svs.num_client_entities;
\t\tframe_ents.room = svs.num_client_entities - hlp_slot;
\t\tif( hlp_last_count + 16 <= frame_ents.room )
\t\t\tframe_ents.list = &svs.packet_entities[hlp_slot];
\t}
\t// clear everything in this snapshot\n''')
        text=replace_once(text,'qsort( frame_ents.entities, frame_ents.num_entities, sizeof( frame_ents.entities[0] ), SV_EntityNumbers );',
            '''hlp_last_count = frame_ents.num_entities;
\t{
\t\t// one pass without portals adds edicts in ascending order already
\t\tint hlp_sorted = 1;
\t\tfor( int i = 1; i < frame_ents.num_entities && hlp_sorted; i++ )
\t\t\thlp_sorted = frame_ents.list[i-1].number < frame_ents.list[i].number;
\t\tif( !hlp_sorted )
\t\t\tqsort( frame_ents.list, frame_ents.num_entities, sizeof( frame_ents.list[0] ), SV_EntityNumbers );
\t}''')
        text=replace_once(text,'\t\t*state = frame_ents.entities[i];','\t\tif( state != &frame_ents.list[i] ) memmove( state, &frame_ents.list[i], sizeof( *state ));')
        # Edicts the stock AddToFullPack rejects on v.effects/v.modelindex
        # alone are remembered until one of those fields is stored to.
        text=replace_once(text,'static int\tc_fullsend;','#include "pocket_pack_skip.inc"\nstatic int\tc_fullsend;')
        text=replace_once(text,'\t// g-cont: of course we can send world but not want to do it :-)\n',
            '\tunsigned char *hlp_skip = HLP_PackSkip();\n\t// g-cont: of course we can send world but not want to do it :-)\n')
        text=replace_once(text,'\t\tentity_state_t\t*state;\n','''\t\tentity_state_t\t*state;

\t\tif( HLP_PACK_SKIP( hlp_skip, ent, e, HLP_PACK_HIDDEN ))
\t\t\tcontinue;
''')
        text=replace_once(text,'\t\t\t\tc_notsend++;\n\t\t\t}\n\t\t}\n','''\t\t\t\tc_notsend++;
\t\t\t}
\t\t}
\t\telse if( hlp_skip && !player && HLP_PackHidden( ent ))
\t\t\thlp_skip[e] |= HLP_PACK_HIDDEN;
''')
        return text
    edit('engine/server/sv_frame.c',server)

    def delta(text):
        before='void MSG_WriteDeltaEntity( const entity_state_t *from, const entity_state_t *to, sizebuf_t *msg, qboolean force, int delta_type, double timebase, int baseline )\n{'
        text=replace_once(text,before,'#include "pocket_local_snapshot.inc"\n'+before+'''
    if(hlp_local_writing){hlp_local_write(from,to,force,delta_type,timebase,baseline);return;}''')
        before='qboolean MSG_ReadDeltaEntity( sizebuf_t *msg, const entity_state_t *from, entity_state_t *to, int number, int delta_type, double timebase )\n{'
        return replace_once(text,before,before+'\n    if(hlp_local_reading)return hlp_local_read(from,to,number);')
    edit('engine/common/net_encode.c',delta)

    def frame(text):
        before='static qboolean CL_ParseEntityNumFromPacket( sizebuf_t *msg, int *newnum, connprotocol_t proto )\n{'
        return replace_once(text,before,'#include "pocket_local_snapshot.h"\n'+before+
            '\n    int local=HLP_LocalSnapshotNumber(newnum);\n    if(local>=0)return local;')
    edit('engine/client/cl_frame.c',frame)

    def parse(text):
        text=text.replace('#include "client.h"','#include "client.h"\n#include "pocket_local_snapshot.h"')
        before='\t\tcase svc_packetentities:\n'
        return replace_once(text,before,'''        case HLP_SVC_LOCAL_ENTITIES:
        case HLP_SVC_LOCAL_DELTA:
            HLP_LocalSnapshotRead(msg);
            CL_ParsePacketEntities(msg,cmd==HLP_SVC_LOCAL_DELTA,PROTO_CURRENT);
            HLP_LocalSnapshotEndRead();
            break;
'''+before)
    edit('engine/client/parse/cl_parse.c',parse)
    edit('engine/client/cl_main.c',lambda text: replace_once(text,
        'void CL_ClearState( void )\n{',
        '#include "pocket_local_snapshot.h"\nvoid CL_ClearState( void )\n{\n    HLP_LocalSnapshotReset();'))
    edit('engine/client/cl_demo.c',lambda text: replace_once(text,
        'void CL_Record_f( void )\n{',
        '''#include "pocket_local_snapshot.h"
void CL_Record_f( void )
{
    if(HLP_LocalSnapshotWaitRecord()){
        Cbuf_AddText(va("wait\\nrecord %s\\n",Cmd_Args()));
        return;
    }'''))
    # The client calls CL_SetSolidEntities after parsing a packet, after the
    # read loop and before prediction. The lists are a function of the packet
    # frame alone (states, model handles, player number); code in between only
    # appends players past the counts and restores them. Rebuild only for a
    # different frame; otherwise restore the counts it produced.
    def solid(text):
        before='void CL_SetSolidEntities( void )\n{'
        text=replace_once(text,before,'unsigned hlp_vis_gen;\nstatic void CL_SetSolidEntitiesBuild( void )\n{\n    hlp_vis_gen++; /* visents contents change only here */')
        # Glow and other visible-entity traces use an index list of the
        # visents that PM_PlayerTraceExt would not skip unconditionally,
        # rebuilt whenever the visents are rebuilt (see pm_trace.c).
        text=replace_once(text,'\ttr = PM_PlayerTraceExt( clgame.pmove, start, end, flags, clgame.pmove->numvisent, clgame.pmove->visents, -1, NULL );',
            '''\t{
\t\textern pmtrace_t HLP_VisTraceCached( playermove_t *, vec3_t, vec3_t, int, int, physent_t *, unsigned );
\t\textern unsigned hlp_vis_gen;
\t\tstatic convar_t *hlp_cv;
\t\tif( !hlp_cv ) hlp_cv = Cvar_Get( "cl_pocket_vistrace", "1", 0, "exact prefiltered visible-entity traces" );
\t\tif( hlp_cv->value )
\t\t\ttr = HLP_VisTraceCached( clgame.pmove, start, end, flags, clgame.pmove->numvisent, clgame.pmove->visents, hlp_vis_gen );
\t\telse
\t\t\ttr = PM_PlayerTraceExt( clgame.pmove, start, end, flags, clgame.pmove->numvisent, clgame.pmove->visents, -1, NULL );
\t}''')
        after="""\tCL_AddLinksToPmove( &cl.frames[cl.parsecountmod] );\n}\n"""
        return replace_once(text,after,after+"""
void CL_SetSolidEntities( void )
{
    static const frame_t *key_frame;
    static const model_t *key_world;
    static int key_parse,key_first,key_count,key_valid,key_player,key_clients,key_server,key_set;
    static int phys,vis,move;
    const frame_t *frame=&cl.frames[cl.parsecountmod];
    if(key_set&&frame==key_frame&&cl.parsecount==key_parse&&frame->first_entity==key_first&&
       frame->num_entities==key_count&&frame->valid==key_valid&&cl.playernum==key_player&&
       cl.maxclients==key_clients&&cl.servercount==key_server&&cl.worldmodel==key_world&&
       clgame.pmove->physents[0].model==cl.worldmodel)
    {
        clgame.pmove->numphysent=phys;clgame.pmove->numvisent=vis;clgame.pmove->nummoveent=move;
        return;
    }
    CL_SetSolidEntitiesBuild();
    key_frame=frame;key_world=cl.worldmodel;key_parse=cl.parsecount;key_first=frame->first_entity;
    key_count=frame->num_entities;key_valid=frame->valid;key_player=cl.playernum;
    key_clients=cl.maxclients;key_server=cl.servercount;key_set=1;
    phys=clgame.pmove->numphysent;vis=clgame.pmove->numvisent;move=clgame.pmove->nummoveent;
}
""")
    edit('engine/client/dll_int/cl_pmove.c',solid)
    edit('engine/server/sv_main.c',lambda text: replace_once(text,'''\t\tedict_t *ent = SV_EdictNum( i );
\t\tif( ent->free ) continue;

\t\tHLP_PACK_WRITE(&(ent->v.effects), &=, ~(EF_MUZZLEFLASH|EF_NOINTERP ));
\t}
''','''\t\tedict_t *ent = SV_EdictNum( i );
\t\tif( HLP_PACK_SKIP( hlp_skip, ent, i, HLP_PACK_QUIET ))
\t\t\tcontinue;
\t\tif( !ent->free )
\t\t\tHLP_PACK_WRITE(&(ent->v.effects), &=, ~(EF_MUZZLEFLASH|EF_NOINTERP ));
\t\tif( hlp_skip && !FBitSet( ent->v.effects, EF_MUZZLEFLASH|EF_NOINTERP ))
\t\t\thlp_skip[i] |= HLP_PACK_QUIET;
\t}
''').replace('static void SV_PrepWorldFrame( void )\n{','static void SV_PrepWorldFrame( void )\n{\n\tunsigned char *hlp_skip = HLP_PackSkip();',1))
    edit('engine/server/sv_world.c',lambda text: replace_once(text,
        'void SV_ClearWorld( void )\n{','void SV_ClearWorld( void )\n{\n    HLP_AlgorithmMapReset();'))

    # Small, hot and I-cache-missing ref kernels share the app BRAM region
    # (OF_FASTTEXT) with the renderer's state setup.
    fast='__attribute__((section(".app_fasttext"),noinline,optimize("align-functions=4","align-loops=4"))) '
    if 'ref/gl/gl_rsurf.c' in overlay.files: # not in the software renderer
        edit('ref/gl/gl_rsurf.c',lambda text: replace_once(text,
            'static texture_t *R_TextureAnimation( msurface_t *s )','static '+fast+'texture_t *R_TextureAnimation( msurface_t *s )'))
        edit('ref/gl/gl_frustum.c',lambda text: replace_once(text,
            'qboolean GL_FrustumCullBox( const gl_frustum_t *out,',fast+'qboolean GL_FrustumCullBox( const gl_frustum_t *out,'))
        def clusters(text):
            text=replace_once(text,'#include "pocket_world_list.inc"',
                '#include "pocket_world_list.inc"\n#include "pocket_world_clusters.inc"\n#include "pocket_world_order.inc"')
            return replace_once(text,'else if(!HLP_WorldListBegin()) R_RecursiveWorldNode(',
                'else if(!HLP_WorldListBegin()&&!HLP_WorldClusters()) R_RecursiveWorldNode(')
        edit('ref/gl/gl_rsurf.c',clusters)
