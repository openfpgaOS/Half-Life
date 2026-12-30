/* SPDX-License-Identifier: GPL-3.0-or-later
 * One client and one server of the engine, connected by a loopback, in a world
 * that changes at random. test_packet_states.py links it twice: with the units
 * as client_work_overlay.py leaves them, and without that step. What it prints
 * has to be the same: every entity, movement list, drawn entity, weapon slot
 * and executed command of every packet.
 *
 * Usage: packet_states_test SEED LEVELS PACKETS [detail]
 */
#include <malloc.h>
#include "common.h"
#include "client.h"
#include "server.h"
#include "net_encode.h"
#include "entity_types.h"
#include "pm_local.h"
#include "cl_tent.h"
#include "pocket_local_snapshot.h"

#define EDICTS		400
#define MODELS		60
#define FIRST_STUDIO	24
#define FIRST_SPRITE	40
#define FIRST_LATE	50	/* not loaded until some packets into a level */

void test_write_packet( void );
void test_client_move( sv_client_t *cl, sizebuf_t *msg );
void test_write_frame( sv_client_t *cl, sizebuf_t *msg );
extern void HLP_ClearSentStates( void ) __attribute__(( weak ));
extern unsigned hlp_vis_gen;

/* ---- random numbers and the trace ---- */
static uint32_t	seed = 1;
static int	detail;
static uint32_t rnd( void ) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static int chance( int percent ) { return (int)( rnd() % 100 ) < percent; }
static float coord( void ) { return (float)( rnd() % 32768 ) * 0.125f - 2048.0f; }

static uint64_t hash_start = 1469598103934665603ull;
static uint64_t hash( uint64_t h, const void *data, size_t size )
{
	const byte *p = data;
	while( size-- ) h = ( h ^ *p++ ) * 1099511628211ull;
	return h;
}

/* ---- what the units need from the rest of the engine ---- */
host_parm_t		host;
client_t		cl;
client_static_t	cls;
clgame_static_t	clgame;
server_t		sv;
server_static_t	svs;
svgame_static_t	svgame;
struct ref_state_s	ref;
netadr_t		net_from;
int			net_drop;
globalvars_t		globals;
static gameinfo_t	game_info;
fs_globals_t		*FI;
static fs_globals_t	fs_globals;

int			SV_UPDATE_BACKUP = SINGLEPLAYER_BACKUP;
convar_t		sv_instancedbaseline, sv_pocket_movesplit, voice_loopback, cl_background, host_limitlocal,
			net_send_debug, net_recv_debug, sv_maxupdaterate, sv_minupdaterate, host_developer, sv_background_freeze;
int			hlp_client_styles_full __attribute__(( weak ));
static convar_t	snapshot, off;	/* cl_pocket_snapshot; sv_pocket_entskip and others */

convar_t *Cvar_FindVar( const char *name ) { return strcmp( name, "cl_pocket_snapshot" ) ? &off : &snapshot; }
convar_t *Cvar_Get( const char *name, const char *value, uint32_t flags, const char *text ) { return Cvar_FindVar( name ); }
void Cvar_DirectSet( convar_t *var, const char *value ) { var->value = atof( value ); }
void *hlp_zone_algorithm_malloc( size_t size ) { return malloc( size ); }
void hlp_zone_free( void *data ) { free( data ); }
qboolean SV_Active( void ) { return true; }
qboolean SV_Initialized( void ) { return true; }
int SV_GetMaxClients( void ) { return 1; }
void HLP_EntityFlagsChanged( void ) { }

void *_Mem_Alloc( poolhandle_t pool, size_t size, qboolean clear, const char *file, int line ) { return calloc( 1, size ); }
void *_Mem_Realloc( poolhandle_t pool, void *old, size_t size, qboolean clear, const char *file, int line )
{
	size_t had = old ? malloc_usable_size( old ) : 0;
	void *data = calloc( 1, size );

	if( had ) memcpy( data, old, had < size ? had : size );
	free( old );
	return data;
}
void _Mem_Free( void *data, const char *file, int line ) { free( data ); }
void Host_Error( const char *error, ... ) { va_list a; va_start( a, error ); vprintf( error, a ); va_end( a ); fflush( stdout ); abort(); }
void Sys_Error( const char *error, ... ) { va_list a; va_start( a, error ); vprintf( error, a ); va_end( a ); fflush( stdout ); abort(); }
void Con_Printf( const char *text, ... ) { va_list a; va_start( a, text ); vfprintf( stderr, text, a ); va_end( a ); }
void Con_DPrintf( const char *text, ... ) { }
void Con_Reportf( const char *text, ... ) { }
void Con_NPrintf( int line, const char *text, ... ) { }

static const char delta_text[] =
	"clientdata_t none {\n"
	"DEFINE_DELTA( viewmodel, DT_INTEGER, 10, 1.0 ), DEFINE_DELTA( health, DT_SIGNED | DT_FLOAT, 10, 1.0 ),\n"
	"DEFINE_DELTA( m_iId, DT_SIGNED | DT_INTEGER, 6, 1.0 ), DEFINE_DELTA( flags, DT_INTEGER, 32, 1.0 ),\n"
	"DEFINE_DELTA( origin[0], DT_SIGNED | DT_FLOAT, 21, 128.0 ), DEFINE_DELTA( velocity[0], DT_SIGNED | DT_FLOAT, 16, 8.0 ) }\n"
	"entity_state_t none {\n"
	"DEFINE_DELTA( animtime, DT_TIMEWINDOW_8, 8, 1.0 ), DEFINE_DELTA( frame, DT_FLOAT, 10, 4.0 ),\n"
	"DEFINE_DELTA( origin[0], DT_SIGNED | DT_FLOAT, 16, 8.0 ), DEFINE_DELTA( origin[1], DT_SIGNED | DT_FLOAT, 16, 8.0 ),\n"
	"DEFINE_DELTA( origin[2], DT_SIGNED | DT_FLOAT, 16, 8.0 ), DEFINE_DELTA( angles[1], DT_ANGLE, 16, 1.0 ),\n"
	"DEFINE_DELTA( modelindex, DT_INTEGER, 10, 1.0 ), DEFINE_DELTA( sequence, DT_INTEGER, 8, 1.0 ),\n"
	"DEFINE_DELTA( skin, DT_SHORT | DT_SIGNED, 9, 1.0 ), DEFINE_DELTA( solid, DT_SHORT, 3, 1.0 ),\n"
	"DEFINE_DELTA( effects, DT_INTEGER, 8, 1.0 ), DEFINE_DELTA( eflags, DT_BYTE, 3, 1.0 ),\n"
	"DEFINE_DELTA( rendermode, DT_INTEGER, 8, 1.0 ), DEFINE_DELTA( renderamt, DT_INTEGER, 8, 1.0 ),\n"
	"DEFINE_DELTA( renderfx, DT_INTEGER, 8, 1.0 ), DEFINE_DELTA( movetype, DT_INTEGER, 4, 1.0 ),\n"
	"DEFINE_DELTA( mins[0], DT_SIGNED | DT_FLOAT, 16, 8.0 ), DEFINE_DELTA( mins[2], DT_SIGNED | DT_FLOAT, 16, 8.0 ),\n"
	"DEFINE_DELTA( maxs[0], DT_SIGNED | DT_FLOAT, 16, 8.0 ), DEFINE_DELTA( maxs[2], DT_SIGNED | DT_FLOAT, 16, 8.0 ),\n"
	"DEFINE_DELTA( aiment, DT_INTEGER, 11, 1.0 ), DEFINE_DELTA( owner, DT_INTEGER, 5, 1.0 ),\n"
	"DEFINE_DELTA( startpos[0], DT_SIGNED | DT_FLOAT, 16, 8.0 ), DEFINE_DELTA( endpos[0], DT_SIGNED | DT_FLOAT, 16, 8.0 ),\n"
	"DEFINE_DELTA( impacttime, DT_TIMEWINDOW_BIG, 13, 100.0 ), DEFINE_DELTA( starttime, DT_TIMEWINDOW_BIG, 13, 100.0 ) }\n"
	"entity_state_player_t none {\n"
	"DEFINE_DELTA( animtime, DT_TIMEWINDOW_8, 8, 1.0 ), DEFINE_DELTA( frame, DT_FLOAT, 8, 1.0 ),\n"
	"DEFINE_DELTA( origin[0], DT_SIGNED | DT_FLOAT, 18, 32.0 ), DEFINE_DELTA( modelindex, DT_INTEGER, 10, 1.0 ),\n"
	"DEFINE_DELTA( solid, DT_SHORT, 3, 1.0 ), DEFINE_DELTA( effects, DT_INTEGER, 8, 1.0 ) }\n"
	"custom_entity_state_t none {\n"
	"DEFINE_DELTA( rendermode, DT_INTEGER, 8, 1.0 ), DEFINE_DELTA( modelindex, DT_INTEGER, 10, 1.0 ),\n"
	"DEFINE_DELTA( sequence, DT_INTEGER, 16, 1.0 ), DEFINE_DELTA( skin, DT_INTEGER, 16, 1.0 ),\n"
	"DEFINE_DELTA( origin[0], DT_SIGNED | DT_FLOAT, 17, 8.0 ), DEFINE_DELTA( angles[0], DT_SIGNED | DT_FLOAT, 17, 8.0 ),\n"
	"DEFINE_DELTA( renderamt, DT_INTEGER, 8, 1.0 ), DEFINE_DELTA( animtime, DT_FLOAT, 8, 1.0 ) }\n"
	"usercmd_t none {\n"
	"DEFINE_DELTA( lerp_msec, DT_SHORT, 9, 1.0 ), DEFINE_DELTA( msec, DT_BYTE, 8, 1.0 ),\n"
	"DEFINE_DELTA( viewangles[1], DT_ANGLE, 16, 1.0 ), DEFINE_DELTA( viewangles[0], DT_ANGLE, 16, 1.0 ),\n"
	"DEFINE_DELTA( buttons, DT_SHORT, 16, 1.0 ), DEFINE_DELTA( forwardmove, DT_SIGNED | DT_FLOAT, 12, 1.0 ),\n"
	"DEFINE_DELTA( lightlevel, DT_BYTE, 8, 1.0 ), DEFINE_DELTA( impulse, DT_BYTE, 8, 1.0 ),\n"
	"DEFINE_DELTA( weaponselect, DT_BYTE, 6, 1.0 ) }\n"
	"weapon_data_t none {\n"
	"DEFINE_DELTA( m_iId, DT_INTEGER, 5, 1.0 ), DEFINE_DELTA( m_iClip, DT_SIGNED | DT_INTEGER, 10, 1.0 ),\n"
	"DEFINE_DELTA( m_flNextPrimaryAttack, DT_FLOAT | DT_SIGNED, 22, 1000.0 ), DEFINE_DELTA( m_fInReload, DT_INTEGER, 1, 1.0 ) }\n"
	"event_t none { DEFINE_DELTA( entindex, DT_INTEGER, 10, 1.0 ) }\n";

byte *FS_LoadFile( const char *path, fs_offset_t *size, qboolean gamedironly )
{
	if( size ) *size = sizeof( delta_text ) - 1;
	return (byte *)strdup( delta_text );
}

/* ---- the connection: each side has at most one message on its way ---- */
typedef struct { byte data[65536]; int bits, waiting; uint sequence, acknowledged; } packet_t;
static packet_t	to_server, to_client;

void Netchan_TransmitBits( netchan_t *chan, int length, const byte *data )
{
	packet_t *p = chan == &cls.netchan ? &to_server : &to_client;

	assert( !p->waiting && length <= (int)sizeof( p->data ) * 8 );
	memset( p->data, 0, sizeof( p->data ));
	memcpy( p->data, data, ( length + 7 ) / 8 );
	p->bits = length;
	p->waiting = 1;
	p->sequence = chan->outgoing_sequence++;
	p->acknowledged = chan->incoming_sequence;
}
void Netchan_UpdateProgress( netchan_t *chan ) { }

static void receive( netchan_t *chan, packet_t *p, sizebuf_t *msg )
{
	assert( p->waiting );
	p->waiting = 0;
	net_drop = p->sequence - ( chan->incoming_sequence + 1 );
	chan->incoming_sequence = p->sequence;
	chan->incoming_acknowledged = p->acknowledged;
	chan->last_received = host.realtime;
	MSG_Init( msg, "test", p->data, ( p->bits + 7 ) / 8 );
}

/* ---- the world ---- */
typedef struct { entity_state_t state; int visible, restless; } object_t;
static object_t	objects[EDICTS];
static model_t	models[MODELS + 1];
static edict_t	edicts[EDICTS];
static entvars_t	unused_vars;
static weapon_data_t	weapons[MAX_LOCAL_WEAPONS];
static int	portal;

/* What the entity becomes when it appears for the first time. */
static void make_object( int e )
{
	object_t *o = &objects[e];
	entity_state_t *s = &o->state;
	int kind = rnd() % 100;

	memset( o, 0, sizeof( *o ));
	s->number = e;
	s->entityType = ENTITY_NORMAL;
	s->scale = 1.0f;
	s->origin[0] = coord(); s->origin[1] = coord(); s->origin[2] = coord();
	s->mins[0] = s->mins[2] = -16.0f; s->maxs[0] = s->maxs[2] = 16.0f;
	if( kind < 62 )		/* a wall, door or button; some never collide */
	{
		s->modelindex = 2 + rnd() % ( FIRST_STUDIO - 2 );
		s->solid = chance( 80 ) ? SOLID_BSP : chance( 50 ) ? SOLID_TRIGGER : SOLID_NOT;
		s->skin = s->solid == SOLID_NOT ? ( chance( 40 ) ? CONTENTS_LADDER : chance( 50 ) ? CONTENTS_WATER : 0 ) : 0;
		s->movetype = MOVETYPE_PUSH;
		o->restless = chance( 15 ) ? 30 : chance( 30 ) ? 3 : 0;
		if( chance( 25 )) { s->rendermode = 1 + rnd() % 5; s->renderamt = rnd() % 256; }
		else if( chance( 20 )) s->renderamt = rnd() % 256;	/* normal mode draws it with 255 */
		if( chance( 10 )) s->renderfx = 1 + rnd() % 20;
		if( chance( 30 )) s->animtime = 1.0f;
	}
	else if( kind < 78 )	/* a monster, or a body */
	{
		s->modelindex = FIRST_STUDIO + rnd() % ( FIRST_SPRITE - FIRST_STUDIO );
		s->solid = SOLID_SLIDEBOX;
		s->movetype = MOVETYPE_STEP;
		s->eflags = chance( 50 ) ? EFLAG_SLERP : 0;
		o->restless = chance( 70 ) ? 90 : 0;
		if( chance( 15 )) { s->mins[2] = 0.0f; s->maxs[2] = 1.0f; }
	}
	else if( kind < 86 )
	{
		s->modelindex = FIRST_SPRITE + rnd() % ( FIRST_LATE - FIRST_SPRITE );
		s->rendermode = kRenderTransAdd;
		s->renderamt = 200;
		o->restless = 60;
	}
	else if( kind < 90 )
	{
		s->modelindex = FIRST_LATE + rnd() % ( MODELS - FIRST_LATE );
		s->solid = SOLID_BSP;
	}
	else if( kind < 94 )	/* a beam */
	{
		s->entityType = ENTITY_BEAM;
		s->modelindex = chance( 20 ) ? 2 : FIRST_SPRITE;
		o->restless = chance( 50 ) ? 50 : 0;
	}
	else if( kind < 97 )	/* carried by another entity */
	{
		s->modelindex = 2 + rnd() % ( FIRST_SPRITE - 2 );
		s->movetype = MOVETYPE_FOLLOW;
		s->aiment = 1 + rnd() % ( EDICTS - 1 );
		if( chance( 50 )) VectorClear( s->origin );
	}
	else			/* a parametric rocket, or an invisible helper */
	{
		s->modelindex = chance( 60 ) ? 2 : 0;
		s->starttime = 1.0f + rnd() % 8;
		s->impacttime = 20.0f;
		s->startpos[0] = coord(); s->endpos[0] = coord();
	}
	if( chance( 6 )) s->owner = 1;
	if( chance( 6 )) s->effects = EF_NODRAW;
	if( chance( 5 )) VectorClear( s->mins ), VectorClear( s->maxs );
}

static void change_object( int e )
{
	entity_state_t *s = &objects[e].state;

	switch( rnd() % 12 )
	{
	case 0: case 1: case 2: s->origin[rnd() % 3] += (float)( rnd() % 64 ) * 0.125f; break;
	case 3: case 4: s->angles[1] = (float)( rnd() % 360 ); break;
	case 5: s->frame = (float)( rnd() % 40 ) * 0.25f; break;
	case 6: s->renderamt = rnd() % 256; break;
	case 7: s->rendermode = chance( 50 ) ? 0 : rnd() % 6; break;
	case 8: s->effects ^= chance( 50 ) ? EF_NODRAW : EF_NOINTERP; break;
	case 9: s->sequence = rnd() % 8; s->animtime = (float)sv.time; break;
	case 10: s->solid = rnd() % 5; break;
	case 11: s->renderfx = rnd() % 4; break;
	}
}

static void change_world( void )
{
	for( int e = 2; e < EDICTS; e++ )
	{
		object_t *o = &objects[e];

		if( o->visible ? chance( 2 ) : rnd() % 240 == 0 )
			o->visible = !o->visible;
		if( chance( o->restless ))
			change_object( e );
	}
	if( chance( 3 ))
		portal = !portal;
	for( int i = 0; i < 32; i++ )
	{
		if( chance( 1 ))	/* picked up or dropped; slot 0 is never cleared */
		{
			memset( &weapons[i], 0, sizeof( weapons[i] ));
			if( chance( 40 )) weapons[i].m_iId = i;
		}
		if(( weapons[i].m_iId || !i ) && chance( 10 ))
		{
			weapons[i].m_iClip = rnd() % 100;
			weapons[i].m_flNextPrimaryAttack = (float)( rnd() % 4000 ) * 0.001f;
		}
	}
	/* a player's own state changes with nearly every packet, but not always */
	if( chance( 80 )) objects[1].state.origin[0] = coord();
	if( chance( 10 )) objects[1].state.effects ^= EF_MUZZLEFLASH;
	/* a model arrives, or one that could not be used yet is loaded */
	if( chance( 5 ))
	{
		int i = FIRST_LATE + rnd() % ( MODELS + 1 - FIRST_LATE );

		if( !cl.models[i] )
			cl.models[i] = &models[i];
		else if( models[i].type == mod_bad )
		{
			models[i].type = i % 2 ? mod_brush : mod_studio;
			models[i].hulls[1].lastclipnode = i % 2;
		}
	}
}

/* ---- the server's game library ---- */
static void setup_visibility( edict_t *view, edict_t *client, byte **pvs, byte **phs )
{
	static byte all[16];
	*pvs = portal ? all : NULL;	/* without a set there is no pass for portals */
	*phs = NULL;
}
static int add_to_full_pack( entity_state_t *state, int e, edict_t *ent, edict_t *client, int flags, int player, byte *set )
{
	/* with a portal, every third entity is seen only through the camera */
	int through = FBitSet( flags, SVF_MERGE_VISIBILITY ) != 0;

	if( !objects[e].visible || ( portal && e % 3 == 0 && !through && e > 1 ))
		return 0;
	*state = objects[e].state;
	return 1;
}
static void update_client_data( const edict_t *client, int send_weapons, clientdata_t *cd )
{
	cd->health = 100.0f;
	cd->viewmodel = 3;
	cd->flags = FL_ONGROUND;
	cd->origin[0] = objects[1].state.origin[0];
	cd->velocity[0] = 100.0f;
}
static int get_weapon_data( edict_t *client, weapon_data_t *info )
{
	memcpy( info, weapons, sizeof( weapons ));
	return 1;
}
void SV_RunCmd( sv_client_t *client, usercmd_t *cmd, int random_seed )
{
	printf( " cmd %d %d %016llx", random_seed, cmd->msec, (unsigned long long)hash( hash_start, cmd, sizeof( *cmd )));
}
sv_client_t *SV_ClientFromEdict( const edict_t *ent, qboolean spawned ) { return svs.clients; }
qboolean SV_PlayerIsFrozen( edict_t *client ) { return false; }
const char *SV_ClassName( const edict_t *e ) { return "test"; }
void SV_FinalMessage( const char *message, qboolean reconnect ) { }

/* ---- the client's game library ---- */
static uint64_t	drawn, lists;
static int	drawn_count;

/* The addresses in the two programs differ. */
static model_t *model_number( const model_t *m ) { return (model_t *)(uintptr_t)( m ? m - models : 0 ); }

static uint64_t hash_physents( uint64_t h, const physent_t *pe, int count )
{
	for( ; count > 0; count--, pe++ )
	{
		physent_t copy = *pe;

		/* a name counts up to its end, the rest is left over from older entries */
		h = hash( h, pe->name, strlen( pe->name ) + 1 );
		copy.model = model_number( pe->model );
		copy.studiomodel = model_number( pe->studiomodel );
		h = hash( h, &copy.player, sizeof( copy ) - offsetof( physent_t, player ));
	}
	return h;
}
static uint64_t hash_lists( void )
{
	const playermove_t *p = clgame.pmove;
	uint64_t h = hash( hash_start, &p->numphysent, sizeof( p->numphysent ));

	h = hash( h, &p->numvisent, sizeof( p->numvisent ));
	h = hash( h, &p->nummoveent, sizeof( p->nummoveent ));
	h = hash_physents( h, p->physents, p->numphysent );
	h = hash_physents( h, p->visents, p->numvisent );
	return hash_physents( h, p->moveents, p->nummoveent );
}
/* Without the position history of entities that are no players: only games
 * with more than one player read it. */
static uint64_t hash_entity( uint64_t h, const cl_entity_t *e )
{
	static cl_entity_t copy;

	copy = *e;
	copy.model = model_number( e->model );
	h = hash( h, &copy, offsetof( cl_entity_t, current_position ));
	if( e->player )
		h = hash( hash( h, &e->current_position, sizeof( e->current_position )), e->ph, sizeof( e->ph ));
	return hash( h, &copy.mouth, sizeof( copy ) - offsetof( cl_entity_t, mouth ));
}
static int add_entity( int type, cl_entity_t *e, const char *name ) { return 1; }
static qboolean ref_add_entity( cl_entity_t *e, int type )
{
	drawn = hash_entity( hash( drawn, &type, sizeof( type )), e );
	drawn_count++;
	return true;
}
/* Counts in the state itself, so that a state used for two packets shows. */
static void local_overrides( entity_state_t *state, const clientdata_t *client ) { state->iuser1++; state->usehull = 1; }
static void process_player_state( entity_state_t *dst, const entity_state_t *src ) { *dst = *src; }
static void prediction_data( entity_state_t *ps, const entity_state_t *pps, clientdata_t *pcd, const clientdata_t *ppcd, weapon_data_t *wd, const weapon_data_t *pwd )
{
	ps->oldbuttons = pps->oldbuttons;
	pcd->ammo_nails = ppcd->ammo_nails;
	memcpy( wd, pwd, 32 * sizeof( *wd ));
}
static void player_move( playermove_t *p, qboolean server )
{
	lists = hash( hash_lists(), &p->cmd, sizeof( p->cmd ));
	p->origin[0] += p->cmd.forwardmove * p->frametime;
	p->oldbuttons = p->cmd.buttons;
	p->onground = p->numphysent - 1;
}
static void post_run_cmd( local_state_t *from, local_state_t *to, usercmd_t *cmd, int runfuncs, double time, unsigned int random_seed )
{
	for( int i = 0; i < 32; i++ )
		if( from->weapondata[i].m_iId )
		{
			to->weapondata[i] = from->weapondata[i];
			to->weapondata[i].m_flNextPrimaryAttack -= cmd->msec / 1000.0f;
			to->weapondata[i].m_iClip += cmd->buttons & 1;
		}
	to->client.ammo_nails = from->client.ammo_nails + 1;
}
static void nothing( void ) { }
static int third_person( void ) { return 0; }
static void light_styles( lightstyle_t *ls ) { }
static qboolean process_ent_data( qboolean allocate, cl_entity_t *entities, unsigned int count ) { return true; }
static float estimate_frame( cl_entity_t *e, mstudioseqdesc_t *d, double time ) { return 0.0f; }
void CL_ClearAllRemaps( void ) { }
void CL_AddEntityEffects( cl_entity_t *e ) { }
void CL_AddModelEffects( cl_entity_t *e ) { }
void CL_KillDeadBeams( cl_entity_t *e ) { }
void CL_DecayLights( void ) { }
void CL_TempEntUpdate( void ) { }
void CL_FireEvents( void ) { }
void CL_TestLights( void ) { }
void CL_AddVoiceToDatagram( void ) { }
void CL_ComputePacketLoss( void ) { }
lightstyle_t *CL_GetLightStyle( int n ) { return &cl.lightstyles[n]; }
void *Mod_StudioExtradata( model_t *mod ) { return NULL; }
qboolean Mod_GetModelBounds( int handle, float *mins, float *maxs ) { VectorClear( mins ); VectorClear( maxs ); return true; }
void Mod_GetFrames( int handle, int *frames ) { *frames = 4; }

/* ---- the loop ---- */
static void start_level( int level )
{
	static client_frame_t *frames;

	/* the client drops its state, as CL_ClearState does */
	if( clgame.entities )
		CL_FreeEdicts();
	memset( &cl, 0, sizeof( cl ));
	cl.maxclients = 1;
	cl.nummodels = MODELS;
	cl.servercount = level;
	cl.validsequence = 0;
	cl.delta_sequence = -1;
	cl.last_command_ack = -1;
	cl.viewentity = 1;
	cl.last_incoming_sequence = cls.netchan.incoming_sequence;
	for( int i = 1; i < FIRST_LATE; i++ )
		cl.models[i] = &models[i];
	for( int i = FIRST_LATE; i <= MODELS; i++ )
	{
		models[i].type = i % 3 == 0 ? mod_bad : mod_brush;
		models[i].hulls[1].lastclipnode = i % 3 && i % 5;
	}
	cl.worldmodel = &models[1];
	clgame.maxEntities = EDICTS;
	CL_InitEdicts( 1 );
	cls.state = ca_active;
	cls.signon = SIGNONS;
	cls.lastoutgoingcommand = -1;
	clgame.pmove->numphysent = clgame.pmove->numvisent = clgame.pmove->nummoveent = 0;

	/* the server starts the level */
	free( svs.baselines );
	svs.baselines = calloc( EDICTS, sizeof( entity_state_t ));
	free( frames );
	frames = calloc( SV_UPDATE_BACKUP, sizeof( *frames ));
	svs.clients->frames = frames;
	svs.clients->delta_sequence = -1;
	svs.clients->state = cs_spawned;
	memset( &svs.clients->lastcmd, 0, sizeof( usercmd_t ));
	sv.state = ss_active;
	portal = 0;
	memset( weapons, 0, sizeof( weapons ));
	memset( objects, 0, sizeof( objects ));
	for( int e = 2; e < EDICTS; e++ )
	{
		make_object( e );
		objects[e].visible = chance( 17 );
		edicts[e].v.effects = 0;
		if( chance( 50 ))
		{
			/* what the level's start found is the baseline on both sides */
			svs.baselines[e] = objects[e].state;
			clgame.entities[e].baseline = objects[e].state;
		}
	}
	SetBits( edicts[5].v.effects, EF_MERGE_VISIBILITY );	/* the camera */
	objects[1].visible = 1;
	objects[1].state.number = 1;
	objects[1].state.entityType = ENTITY_NORMAL;
	objects[1].state.modelindex = FIRST_STUDIO;
	objects[1].state.solid = SOLID_SLIDEBOX;
}

static void make_command( void )
{
	runcmd_t *r = &cl.commands[cls.netchan.outgoing_sequence & CL_UPDATE_MASK];

	memset( r, 0, sizeof( *r ));
	r->senttime = host.realtime;
	r->receivedtime = -1.0f;
	r->cmd.msec = 1 + rnd() % 40;
	r->cmd.buttons = rnd() & 255;
	r->cmd.forwardmove = (float)( rnd() % 400 ) - 200.0f;
	r->cmd.viewangles[1] = (float)( rnd() % 360 );
	r->cmd.impulse = chance( 5 ) ? rnd() % 100 : 0;
	r->cmd.lightlevel = rnd() & 255;
}

static void server_reads( void )
{
	sv_client_t *client = svs.clients;
	sizebuf_t msg;

	receive( &client->netchan, &to_server, &msg );
	client->delta_sequence = -1;
	while( MSG_GetNumBitsLeft( &msg ) >= 8 )
	{
		int c = MSG_ReadClientCmd( &msg );

		if( c == clc_move ) test_client_move( client, &msg );
		else if( c == clc_delta ) client->delta_sequence = MSG_ReadByte( &msg );
		else if( c != clc_nop ) Host_Error( "client command %d\n", c );
	}
}

static void server_writes( void )
{
	static byte buffer[65536];
	sizebuf_t msg;

	memset( buffer, 0, sizeof( buffer ));
	MSG_Init( &msg, "frame", buffer, sizeof( buffer ));
	test_write_frame( svs.clients, &msg );
	assert( !MSG_CheckOverflow( &msg ));
	Netchan_TransmitBits( &svs.clients->netchan, MSG_GetNumBitsWritten( &msg ), buffer );
}

static void client_reads( void )
{
	sizebuf_t msg;

	receive( &cls.netchan, &to_client, &msg );
	cl.mtime[1] = cl.mtime[0];
	cl.mtime[0] = sv.time;
	while( MSG_GetNumBitsLeft( &msg ) >= 8 )
	{
		int c = MSG_ReadServerCmd( &msg );

		if( c == svc_clientdata ) CL_ParseClientData( &msg, PROTO_CURRENT );
		else if( c == HLP_SVC_LOCAL_ENTITIES || c == HLP_SVC_LOCAL_DELTA )
		{
			HLP_LocalSnapshotRead( &msg );
			CL_ParsePacketEntities( &msg, c == HLP_SVC_LOCAL_DELTA, PROTO_CURRENT );
			HLP_LocalSnapshotEndRead();
		}
		else if( c == svc_packetentities ) CL_ParsePacketEntities( &msg, false, PROTO_CURRENT );
		else if( c == svc_deltapacketentities ) CL_ParsePacketEntities( &msg, true, PROTO_CURRENT );
		else if( c != svc_nop ) Host_Error( "server command %d\n", c );
	}
}

static void trace_packet( int packet )
{
	const frame_t *frame = &cl.frames[cl.parsecountmod];
	uint64_t h = hash_start;

	for( int e = 0; e < clgame.maxEntities; e++ )
	{
		h = hash_entity( h, &clgame.entities[e] );
		if( detail )
			printf( "\n  entity %d %016llx", e, (unsigned long long)hash_entity( hash_start, &clgame.entities[e] ));
	}
	if( detail )
	{
		const playermove_t *p = clgame.pmove;
		for( int i = 0; i < p->numphysent; i++ )
			printf( "\n  physent %d of %d %s %016llx", i, p->physents[i].info, p->physents[i].name, (unsigned long long)hash_physents( hash_start, &p->physents[i], 1 ));
		for( int i = 0; i < p->numvisent; i++ )
			printf( "\n  visent %d of %d %s %016llx", i, p->visents[i].info, p->visents[i].name, (unsigned long long)hash_physents( hash_start, &p->visents[i], 1 ));
		for( int i = 0; i < p->nummoveent; i++ )
			printf( "\n  moveent %d of %d %s %016llx", i, p->moveents[i].info, p->moveents[i].name, (unsigned long long)hash_physents( hash_start, &p->moveents[i], 1 ));
	}
	printf( "\npacket %d entities %d %016llx lists %016llx weapons %016llx", packet, frame->num_entities, (unsigned long long)h,
		(unsigned long long)hash_lists(), (unsigned long long)hash( hash_start, frame->weapondata, sizeof( frame->weapondata )));
	/* the number of the last change of the visents only has to rise with a change */
	static unsigned last_gen;
	static uint64_t last_visents;
	uint64_t v = hash_physents( hash( hash_start, &clgame.pmove->numvisent, 4 ), clgame.pmove->visents, clgame.pmove->numvisent );
	if( v != last_visents && hlp_vis_gen == last_gen )
		printf( " VISENTS CHANGED UNNOTICED" );
	last_gen = hlp_vis_gen;
	last_visents = v;
}

int main( int argc, char **argv )
{
	int levels, packets;

	seed = argc > 1 ? strtoul( argv[1], NULL, 10 ) : 1;
	levels = argc > 2 ? atoi( argv[2] ) : 4;
	packets = argc > 3 ? atoi( argv[3] ) : 400;
	detail = argc > 4;

	FI = &fs_globals;
	fs_globals.GameInfo = &game_info;
	game_info.max_edicts = EDICTS;
	svgame.dllFuncs.pfnSetupVisibility = setup_visibility;
	svgame.dllFuncs.pfnAddToFullPack = add_to_full_pack;
	svgame.dllFuncs.pfnUpdateClientData = (void *)update_client_data;
	svgame.dllFuncs.pfnGetWeaponData = (void *)get_weapon_data;
	svgame.globals = &globals;
	svgame.edicts = edicts;
	svgame.numEntities = EDICTS;
	clgame.dllFuncs.pfnTxferLocalOverrides = (void *)local_overrides;
	clgame.dllFuncs.pfnProcessPlayerState = (void *)process_player_state;
	clgame.dllFuncs.pfnTxferPredictionData = (void *)prediction_data;
	clgame.dllFuncs.pfnPlayerMove = (void *)player_move;
	clgame.dllFuncs.pfnPostRunCmd = (void *)post_run_cmd;
	clgame.dllFuncs.pfnAddEntity = (void *)add_entity;
	clgame.dllFuncs.CL_IsThirdPerson = third_person;
	clgame.dllFuncs.pfnCreateEntities = (void *)nothing;
	ref.dllFuncs.R_AddEntity = (void *)ref_add_entity;
	ref.dllFuncs.R_ClearScene = (void *)nothing;
	ref.dllFuncs.CL_RunLightStyles = (void *)light_styles;
	ref.dllFuncs.R_ProcessEntData = (void *)process_ent_data;
	ref.dllFuncs.R_StudioEstimateFrame = (void *)estimate_frame;
	clgame.mempool = 1;
	cls.initialized = true;
	cls.key_dest = key_game;
	clgame.pmove = calloc( 1, sizeof( *clgame.pmove ));
	snprintf( models[0].name, sizeof( models[0].name ), "none" );
	for( int i = 1; i <= MODELS; i++ )
	{
		models[i].type = i < FIRST_STUDIO ? mod_brush : i < FIRST_SPRITE ? mod_studio : mod_sprite;
		models[i].hulls[1].lastclipnode = models[i].type == mod_brush && i % 5 != 0;
		snprintf( models[i].name, sizeof( models[i].name ), "model%d%.*s", i, i % 12, "_a_long_name" );
	}
	svs.maxclients = 1;
	svs.clients = calloc( 1, sizeof( sv_client_t ));
	svs.clients->edict = edicts + 1;
	svs.clients->netchan.remote_address.type = cls.netchan.remote_address.type = NA_LOOPBACK;
	SetBits( svs.clients->flags, FCL_LOCAL_WEAPONS );
	svs.num_client_entities = SV_UPDATE_BACKUP * HLP_SNAPSHOT_ENTITIES;
	svs.packet_entities = calloc( svs.num_client_entities, sizeof( entity_state_t ));
	if( HLP_ClearSentStates ) HLP_ClearSentStates();
	Delta_Init();

	cls.netchan.outgoing_sequence = svs.clients->netchan.outgoing_sequence = 1;
	host.realtime = 1.0;
	sv.time = 1.0;
	for( int level = 0; level < levels; level++ )
	{
		/* the direct snapshot and the message as a network would carry it */
		snapshot.value = level % 2 == 0;
		start_level( level );
		for( int packet = 0; packet < packets; packet++ )
		{
			int pictures = chance( 70 ) ? 1 : 1 + rnd() % 3;

			change_world();
			if( chance( 1 )) cl.validsequence = 0;	/* asks for a full packet, as cl_nodelta */
			for( int p = 0; p < pictures; p++ )
			{
				host.realtime += 0.02;
				cl.time = sv.time - 0.01 * ( pictures - p );
				make_command();
				test_write_packet();
				server_reads();
			}
			/* Now and then more packets than the client answers, up to a whole ring of frames. In a
			 * message for the network it could not skip an outdated packet that has beams in it. */
			for( int more = chance( 6 ) ? 1 + rnd() % ( snapshot.value ? 5 : 1 ) : 0; more >= 0; more-- )
			{
				sv.time += 0.04;
				server_writes();
				client_reads();
				trace_packet( packet );
				if( more ) change_world();
			}
			for( int p = 0; p < pictures; p++ )
			{
				uint64_t h;

				lists = drawn = hash_start;
				drawn_count = 0;
				CL_PredictMovement( p > 0 );
				h = hash( hash_start, cl.simorg, sizeof( cl.simorg ));
				/* 32 of the 64 slots are in use, the rest stays zero in both */
				for( int i = 0; i < CL_UPDATE_BACKUP; i++ )
					h = hash( h, cl.predicted_frames[i].weapondata, 32 * sizeof( weapon_data_t ));
				CL_EmitEntities();
				printf( " | %016llx %016llx drawn %d %016llx", (unsigned long long)lists, (unsigned long long)h,
					drawn_count, (unsigned long long)drawn );
			}
		}
	}
	printf( "\nend\n" );
	return 0;
}
