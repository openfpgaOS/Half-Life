/* SPDX-License-Identifier: GPL-3.0-or-later
 * Packet entities of the client, shared between packets.
 *
 * Upstream keeps the entities of the last packets in a ring of states, and an
 * entity a packet leaves unchanged is copied into the next ring position. Most
 * entities of a map (doors, walls, glass, buttons) never change, so this is
 * the same data again and again. Here a ring position only names the place of
 * its state, and an unchanged entity refers to the place of the packet it is
 * taken from. Every new content gets a serial number: the later steps
 * (curstate and prevstate, the movement lists, the draw list) recognise by it
 * what they have processed already.
 */
#ifndef HLP_CLIENT_STATES_H
#define HLP_CLIENT_STATES_H
#define HLP_RING_ENTITIES ( 4 * HLP_SNAPSHOT_ENTITIES )

typedef struct
{
	unsigned int	serial;		/* of the content, never 0 */
	unsigned short	place;		/* of the state in cls.packet_entities */
	unsigned short	number;		/* of the entity, as in the state */
} hlp_ring_entity_t;

#define HLP_LINK_VIS	1
#define HLP_LINK_SOLID	2
#define HLP_LINK_MOVE	4
#define HLP_LINK_AGAIN	8	/* model not loaded: find out anew with every packet */

typedef struct
{
	unsigned int	serial;		/* content the entity was processed with last */
	float		animtime;	/* both as in the state */
	int		renderamt;
	unsigned char	settled;	/* see HLP_NoteEntity */
	unsigned char	tries;		/* comparisons left for this content */
	unsigned char	links;		/* HLP_LINK_*, movement lists it belongs to */
	unsigned char	hidden;		/* has no model or EF_NODRAW */
} hlp_entity_note_t;

extern hlp_ring_entity_t	hlp_ring[HLP_RING_ENTITIES];
extern hlp_entity_note_t	*hlp_entity_notes;	/* [clgame.maxEntities] */
extern int			hlp_movement_lists_stale;

static inline hlp_ring_entity_t *HLP_RingEntity( int position )
{
	return &hlp_ring[(unsigned int)position % HLP_RING_ENTITIES];
}

static inline entity_state_t *HLP_RingState( int position )
{
	return &cls.packet_entities[HLP_RingEntity( position )->place];
}

entity_state_t *HLP_NewState( int position, int number );
void HLP_ClearStates( void );
int HLP_MovementLinks( const entity_state_t *state );
#endif
