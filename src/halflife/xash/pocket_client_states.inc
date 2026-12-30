/* SPDX-License-Identifier: GPL-3.0-or-later
 * Packet entities of the client, shared between packets; included by
 * cl_frame.c. See pocket_client_states.h.
 *
 * Places: every ring position names one. A place is used by one or more
 * positions, so the places in use never outnumber the positions, and a
 * position that needs a new place always finds one: its own if no other
 * position names it, otherwise an unused one. A position keeps its content as
 * long as upstream's ring slot would.
 */
#include "pocket_client_states.h"
hlp_ring_entity_t	hlp_ring[HLP_RING_ENTITIES];
hlp_entity_note_t	*hlp_entity_notes;
int			hlp_movement_lists_stale = 1;
static unsigned short	hlp_place_uses[HLP_RING_ENTITIES];	/* ring positions that name a place */
static unsigned short	hlp_unused[HLP_RING_ENTITIES];		/* places without any, as a stack */
static int		hlp_unused_count;
static unsigned int	hlp_state_serial;
#define HLP_SETTLE_TRIES	3

#ifdef HLP_CHECK_STATES
/* Build with HLP_CHECK_STATES=1: upstream's ring and upstream's steps run next
 * to the short ones and every difference is reported. */
static entity_state_t	hlp_check_ring[HLP_RING_ENTITIES];
static unsigned int	hlp_check_counts[4];	/* shared, settled, linked, differences */
static void HLP_CheckWords( const char *what, int number, const void *a, const void *b, unsigned int size, unsigned int skip0, unsigned int skip1 )
{
	const unsigned int *x = a, *y = b;

	for( unsigned int i = 0; i < size / 4; i++ )
	{
		if( x[i] == y[i] || i * 4 == skip0 || i * 4 == skip1 )
			continue;
		if( hlp_check_counts[3]++ < 40 )
			Con_Printf( "HLP_STATES %s: entity %d differs at byte %u (%08x, upstream %08x)\n", what, number, i * 4, x[i], y[i] );
	}
}
/* Every position upstream could still read holds what upstream's slot holds. */
static void HLP_CheckRing( void )
{
	static int packets;
	unsigned int uses[HLP_RING_ENTITIES] = { 0 };

	for( int i = 0; i < HLP_RING_ENTITIES; i++ )
		uses[hlp_ring[i].place]++;
	for( int i = 0; i < HLP_RING_ENTITIES; i++ )
		if( uses[i] != hlp_place_uses[i] && hlp_check_counts[3]++ < 40 )
			Con_Printf( "HLP_STATES place %d is used %u times, counted %d\n", i, uses[i], hlp_place_uses[i] );
	/* the oldest position can hold a discarded new state already, as upstream's slot */
	for( int i = 1; i < HLP_RING_ENTITIES && i <= cls.next_client_entities; i++ )
	{
		const unsigned int slot = (unsigned int)( cls.next_client_entities - i ) % HLP_RING_ENTITIES;

		if( CL_IsPlayerIndex( hlp_ring[slot].number ))
			continue;	/* its overrides are written into the state */
		HLP_CheckWords( "ring", hlp_ring[slot].number, &cls.packet_entities[hlp_ring[slot].place], &hlp_check_ring[slot],
			sizeof( entity_state_t ), offsetof( entity_state_t, msg_time ), offsetof( entity_state_t, messagenum ));
		if( hlp_check_ring[slot].number != hlp_ring[slot].number && hlp_check_counts[3]++ < 40 )
			Con_Printf( "HLP_STATES position %u is entity %d, upstream %d\n", slot, hlp_ring[slot].number, hlp_check_ring[slot].number );
	}

	if( ++packets % 64 == 0 )
		Con_Printf( "HLP_STATES packets %d shared %u settled %u linked %u differences %u\n",
			packets, hlp_check_counts[0], hlp_check_counts[1], hlp_check_counts[2], hlp_check_counts[3] );
}
#endif

/* A new connection or level: nothing is shared and nothing processed. */
void HLP_ClearStates( void )
{
	for( int i = 0; i < HLP_RING_ENTITIES; i++ )
	{
		hlp_ring[i].serial = 0;
		hlp_ring[i].place = i;
		hlp_ring[i].number = 0;
		hlp_place_uses[i] = 1;
	}
	hlp_unused_count = 0;
	hlp_movement_lists_stale = 1;
}

/* The place for a new content at a ring position; the caller writes it. */
entity_state_t *HLP_NewState( int position, int number )
{
	hlp_ring_entity_t *r = HLP_RingEntity( position );

	if( hlp_place_uses[r->place] > 1 )
	{
		hlp_place_uses[r->place]--;
		r->place = hlp_unused[--hlp_unused_count];
		hlp_place_uses[r->place] = 1;
	}
	if( !++hlp_state_serial )
		++hlp_state_serial;
	r->serial = hlp_state_serial;
	r->number = number;
	return &cls.packet_entities[r->place];
}

/* An entity the packet leaves unchanged. The state of a player is copied as
 * upstream does, because CL_ProcessPacket writes the overrides of this very
 * packet into it. */
static void HLP_KeepEntity( frame_t *frame, int number, int position )
{
	const hlp_ring_entity_t *old = HLP_RingEntity( position );

	if( CL_IsPlayerIndex( number ))
	{
		const entity_state_t *from = &cls.packet_entities[old->place];
		entity_state_t *to = HLP_NewState( cls.next_client_entities, number );
		*to = *from;
	}
	else
	{
		hlp_ring_entity_t *r = HLP_RingEntity( cls.next_client_entities );

		hlp_place_uses[old->place]++;
		if( --hlp_place_uses[r->place] == 0 )
			hlp_unused[hlp_unused_count++] = r->place;
		*r = *old;
	}
#ifdef HLP_CHECK_STATES
	hlp_check_ring[(unsigned int)cls.next_client_entities % HLP_RING_ENTITIES] = hlp_check_ring[(unsigned int)position % HLP_RING_ENTITIES];
	hlp_check_counts[0]++;
#endif
	cls.next_client_entities++;
	frame->num_entities++;
}

/* Whether the entity stays as it is while its content stays: a brush model
 * whose last two states agree in all but what every packet sets anew. The
 * conditions leave out everything that CL_ProcessEntityUpdate and
 * CL_LinkPacketEntities would still have to do for such an entity. */
static qboolean HLP_IsSettled( const cl_entity_t *ent, const entity_state_t *state )
{
	const unsigned int *a = (const unsigned int *)&ent->prevstate, *b = (const unsigned int *)&ent->curstate;
	unsigned int differ = 0;

	if( ent->player || !ent->model || ent->model->type != mod_brush || !FBitSet( state->entityType, ENTITY_NORMAL ))
		return false;
	if( state->aiment || state->movetype == MOVETYPE_FOLLOW || state->movetype == MOVETYPE_COMPOUND )
		return false;
	if( state->starttime != 0.0f || state->impacttime != 0.0f )
		return false;
	if( cl.maxclients > 1 || cls.demoplayback == DEMO_QUAKE1 || Host_IsQuakeCompatible( ))
		return false;

	for( unsigned int i = 0; i < sizeof( entity_state_t ) / 4; i++ )
		if( i != offsetof( entity_state_t, messagenum ) / 4 && i != offsetof( entity_state_t, msg_time ) / 4 &&
			i != offsetof( entity_state_t, animtime ) / 4 && i != offsetof( entity_state_t, renderamt ) / 4 )
			differ |= a[i] ^ b[i];
	return differ == 0;
}

/* After upstream's processing of an entity: remember its content. If it had
 * this content in the packet before already, find out whether it has settled. */
static void HLP_NoteEntity( const hlp_ring_entity_t *r, const entity_state_t *state, const cl_entity_t *ent )
{
	hlp_entity_note_t *note = &hlp_entity_notes[r->number];

	if( note->serial != r->serial )
	{
		note->serial = r->serial;
		note->animtime = state->animtime;
		note->renderamt = state->renderamt;
		note->settled = false;
		note->tries = HLP_SETTLE_TRIES;
		note->links = HLP_MovementLinks( state );
		note->hidden = !state->modelindex || FBitSet( state->effects, EF_NODRAW );
	}
	else if( note->tries )
	{
		note->tries--;
		note->settled = HLP_IsSettled( ent, state );
		if( note->settled )
			note->tries = 0;
	}
}

/* CL_ProcessPacket for a settled entity: prevstate takes over the four fields
 * in which it differs from curstate, and these start again from the state. The
 * position history stays: only games with more than one player read it. */
static qboolean HLP_ProcessSettled( const hlp_ring_entity_t *r )
{
	const hlp_entity_note_t *note = &hlp_entity_notes[r->number];

	if( note->serial != r->serial || !note->settled )
		return false;

	cl_entity_t *ent = &clgame.entities[r->number];
	entity_state_t *prev = &ent->prevstate, *cur = &ent->curstate;

#ifdef HLP_CHECK_STATES
	static cl_entity_t stock;
	stock = *ent;
#endif
	prev->msg_time = cur->msg_time;
	prev->messagenum = cur->messagenum;
	prev->renderamt = cur->renderamt;
	prev->animtime = cur->animtime;
	cur->msg_time = cur->animtime = cl.mtime[0];
	cur->messagenum = cl.parsecount;
	cur->renderamt = note->renderamt;
#ifdef HLP_CHECK_STATES
	stock.player = CL_IsPlayerIndex( r->number );
	stock.prevstate = stock.curstate;
	stock.curstate = cls.packet_entities[r->place];
	stock.curstate.messagenum = cl.parsecount;
	stock.curstate.msg_time = cl.mtime[0];
	CL_ProcessEntityUpdate( &stock );
	memcpy( stock.ph, ent->ph, sizeof( stock.ph ));
	stock.current_position = ent->current_position;
	HLP_CheckWords( "process", r->number, ent, &stock, sizeof( stock ), ~0u, ~0u );
	hlp_check_counts[1]++;
#endif
	return true;
}

/* CL_LinkPacketEntities for a settled entity that is not hidden. */
static inline void HLP_LinkSettled( cl_entity_t *ent, const hlp_entity_note_t *note )
{
	ent->curstate.animtime = note->animtime;
	if( ent->curstate.rendermode == kRenderNormal && ent->curstate.renderfx == kRenderFxNone )
		ent->curstate.renderamt = 255;
}
