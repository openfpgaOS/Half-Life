/* SPDX-License-Identifier: GPL-3.0-or-later
 * Packet entities of the server, shared between packets; included by
 * sv_frame.c. See pocket_server_states.h.
 */
#include "pocket_server_states.h"
hlp_sent_entity_t	hlp_sent[HLP_SERVER_RING];
static unsigned short	hlp_sent_uses[HLP_SERVER_RING];		/* ring positions that name a place */
static unsigned short	hlp_sent_unused[HLP_SERVER_RING];	/* places without any, as a stack */
static int		hlp_sent_unused_count;
static struct { int next, end; } hlp_last_sent;	/* positions of the last packet still to be passed */
static int		hlp_last_sent_first, hlp_last_sent_count;

#ifdef HLP_CHECK_STATES
static entity_state_t	hlp_sent_check[HLP_SERVER_RING];
static unsigned int	hlp_sent_counts[3];	/* states, shared, differences */
static void HLP_CheckSentStates( int next )
{
	static int packets;

	for( int i = 1; i <= HLP_SERVER_RING && i <= next; i++ )
	{
		const unsigned int slot = (unsigned int)( next - i ) % HLP_SERVER_RING;
		if(( memcmp( &hlp_sent_check[slot], &svs.packet_entities[hlp_sent[slot].place], sizeof( entity_state_t )) ||
			hlp_sent_check[slot].number != hlp_sent[slot].number ) && hlp_sent_counts[2]++ < 20 )
			Con_Printf( "HLP_SENT position %u, entity %d differs from upstream's %d\n", slot, hlp_sent[slot].number, hlp_sent_check[slot].number );
	}
	if( ++packets % 64 == 0 )
		Con_Printf( "HLP_SENT packets %d states %u shared %u differences %u\n", packets, hlp_sent_counts[0], hlp_sent_counts[1], hlp_sent_counts[2] );
}
#endif

void HLP_ClearSentStates( void )
{
	for( int i = 0; i < HLP_SERVER_RING; i++ )
	{
		hlp_sent[i].place = i;
		hlp_sent[i].number = 0;
		hlp_sent_uses[i] = 1;
	}
	hlp_sent_unused_count = 0;
	hlp_last_sent_count = 0;
}

/* Edicts come in ascending order, so the last packet's entities are passed
 * once; a pass for a portal camera starts over. */
static void HLP_BeginSentStates( void )
{
	hlp_last_sent.next = hlp_last_sent_first;
	hlp_last_sent.end = hlp_last_sent_first + hlp_last_sent_count;
}

/* The state of an entity for the ring position after the ones placed so far. */
static void HLP_PlaceSentState( int position, const entity_state_t *state )
{
	hlp_sent_entity_t *r = HLP_SentEntity( position ), *last;

#ifdef HLP_CHECK_STATES
	hlp_sent_check[(unsigned int)position % HLP_SERVER_RING] = *state;
	hlp_sent_counts[0]++;
#endif
	while( hlp_last_sent.next < hlp_last_sent.end && HLP_SentEntity( hlp_last_sent.next )->number < state->number )
		hlp_last_sent.next++;
	last = HLP_SentEntity( hlp_last_sent.next );
	if( hlp_last_sent.next < hlp_last_sent.end && last != r && last->number == state->number &&
		!memcmp( &svs.packet_entities[last->place], state, sizeof( *state )))
	{
		hlp_sent_uses[last->place]++;
		if( --hlp_sent_uses[r->place] == 0 )
			hlp_sent_unused[hlp_sent_unused_count++] = r->place;
		*r = *last;
#ifdef HLP_CHECK_STATES
		hlp_sent_counts[1]++;
#endif
		return;
	}

	if( hlp_sent_uses[r->place] > 1 )
	{
		hlp_sent_uses[r->place]--;
		r->place = hlp_sent_unused[--hlp_sent_unused_count];
		hlp_sent_uses[r->place] = 1;
	}
	r->number = state->number;
	svs.packet_entities[r->place] = *state;
}

static int HLP_SentNumbers( const void *a, const void *b )
{
	return (int)((const hlp_sent_entity_t *)a)->number - (int)((const hlp_sent_entity_t *)b)->number;
}

/* Portals add edicts out of order; upstream sorts the states then. */
static void HLP_SortSentStates( int first, int count )
{
	hlp_sent_entity_t sorted[MAX_VISIBLE_PACKET];
	int i;

	for( i = 1; i < count && HLP_SentEntity( first + i - 1 )->number < HLP_SentEntity( first + i )->number; i++ );
	if( i >= count )
		return;

	for( i = 0; i < count; i++ )
		sorted[i] = *HLP_SentEntity( first + i );
	qsort( sorted, count, sizeof( sorted[0] ), HLP_SentNumbers );
	for( i = 0; i < count; i++ )
	{
		*HLP_SentEntity( first + i ) = sorted[i];
#ifdef HLP_CHECK_STATES
		hlp_sent_check[(unsigned int)( first + i ) % HLP_SERVER_RING] = svs.packet_entities[sorted[i].place];
#endif
	}
}

/* Weapon data: the game library clears its MAX_WEAPONS slots and fills those
 * of the weapons the player carries, each with its own number in m_iId. A
 * slot (but the first) without a number is therefore zero throughout, and
 * only slots in use now or in the packet compared with can differ. */
static unsigned int	hlp_weapon_slots[SINGLEPLAYER_BACKUP];

static unsigned int HLP_WeaponSlots( const weapon_data_t *data )
{
	unsigned int slots = 1;

	for( int i = 1; i < HLP_LOCAL_WEAPONS; i++ )
		slots |= ( data[i].m_iId != 0 ) << i;
#ifdef HLP_CHECK_STATES
	static const weapon_data_t none;
	for( int i = 0; i < MAX_LOCAL_WEAPONS; i++ )
		if(( i >= 32 || !( slots >> i & 1 )) && memcmp( &data[i], &none, sizeof( none )))
			Con_Printf( "HLP_SENT weapon slot %d is not empty\n", i );
#endif
	return slots;
}
