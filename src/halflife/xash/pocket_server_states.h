/* SPDX-License-Identifier: GPL-3.0-or-later
 * Packet entities of the server, shared between packets.
 *
 * The same scheme as on the client (pocket_client_states.h): a ring position
 * names the place of its state in svs.packet_entities. An entity whose new
 * state equals the last one sent refers to that place again, so a state is
 * written only when it changed, and two equal places need no comparison.
 */
#ifndef HLP_SERVER_STATES_H
#define HLP_SERVER_STATES_H
#define HLP_SERVER_RING ( 4 * HLP_SNAPSHOT_ENTITIES )

typedef struct
{
	unsigned short	place;		/* of the state in svs.packet_entities */
	unsigned short	number;		/* of the entity, as in the state */
} hlp_sent_entity_t;

extern hlp_sent_entity_t	hlp_sent[HLP_SERVER_RING];

static inline hlp_sent_entity_t *HLP_SentEntity( int position )
{
	return &hlp_sent[(unsigned int)position % HLP_SERVER_RING];
}

static inline entity_state_t *HLP_SentState( int position )
{
	return &svs.packet_entities[HLP_SentEntity( position )->place];
}

void HLP_ClearSentStates( void );
#endif
