/* SPDX-License-Identifier: GPL-3.0-or-later
 * Movement lists of the client (visents, physents, moveents); included by
 * cl_pmove.c in place of upstream's CL_AddLinksToPmove.
 *
 * Upstream fills the lists anew with every packet, 224 bytes for each entity
 * and list. Which lists an entity belongs to is part of its note (see
 * pocket_client_states.h), and an entry that was made from the same content
 * already is right as it stands.
 */
static unsigned int hlp_visent_serials[MAX_PHYSENTS], hlp_physent_serials[MAX_PHYSENTS], hlp_moveent_serials[MAX_MOVEENTS];

/* The conditions of upstream's CL_AddLinksToPmove, without its limits. */
int HLP_MovementLinks( const entity_state_t *state )
{
	const model_t *model;
	int links = 0;

	if( CL_IsPlayerIndex( state->number ) || !state->modelindex )
		return 0;

	model = CL_ModelHandle( state->modelindex );
	if( !model )
		return HLP_LINK_AGAIN;

	if(( state->owner != 0 ) && ( state->owner == cl.playernum + 1 ))
		return 0;

	/* a model that is not loaded yet can have other links later */
	if( model->type == mod_bad )
		links = HLP_LINK_AGAIN;
	if( model->hulls[1].lastclipnode || model->type == mod_studio )
		links |= HLP_LINK_VIS;

	if( state->solid == SOLID_TRIGGER || ( state->solid == SOLID_NOT && state->skin >= CONTENTS_EMPTY ))
		return links;

	/* dead body */
	if( state->mins[2] == 0.0f && state->maxs[2] == 1.0f )
		return links;

	/* can't collide with zeroed hull */
	if( VectorIsNull( state->mins ) && VectorIsNull( state->maxs ))
		return links;

	if( state->solid == SOLID_NOT && state->skin == CONTENTS_LADDER )
		return links | HLP_LINK_MOVE;
	return ( links & HLP_LINK_VIS ) ? links | HLP_LINK_SOLID : links;
}

static int HLP_LinkEntity( physent_t *pe, unsigned int *serial, const hlp_ring_entity_t *r, qboolean visent )
{
	if( *serial == r->serial )
		return 0;
	CL_CopyEntityToPhysEnt( pe, &cls.packet_entities[r->place], visent );
	*serial = r->serial;
	return 1;
}

/* Returns whether an entry of the visents changed. */
static int HLP_AddLinksToPmove( const frame_t *frame )
{
	playermove_t *const pmove = clgame.pmove;
	int changed = 0;

	if( !frame->valid )
		return 0;

	for( int i = 0; i < frame->num_entities; i++ )
	{
		const hlp_ring_entity_t *r = HLP_RingEntity( frame->first_entity + i );
		const hlp_entity_note_t *note = &hlp_entity_notes[r->number];
		int links = note->links;

		if( note->serial != r->serial || ( links & HLP_LINK_AGAIN ))
			links = HLP_MovementLinks( &cls.packet_entities[r->place] );

		if(( links & HLP_LINK_VIS ) && pmove->numvisent < MAX_PHYSENTS )
		{
			changed |= HLP_LinkEntity( &pmove->visents[pmove->numvisent], &hlp_visent_serials[pmove->numvisent], r, true );
			pmove->numvisent++;
		}

		if( links & HLP_LINK_MOVE )
		{
			if( pmove->nummoveent >= MAX_MOVEENTS )
				continue;
			HLP_LinkEntity( &pmove->moveents[pmove->nummoveent], &hlp_moveent_serials[pmove->nummoveent], r, false );
			pmove->nummoveent++;
		}
		else if( links & HLP_LINK_SOLID )
		{
			/* reserve slots for all the clients */
			if( pmove->numphysent >= ( MAX_PHYSENTS - cl.maxclients ))
				continue;
			HLP_LinkEntity( &pmove->physents[pmove->numphysent], &hlp_physent_serials[pmove->numphysent], r, false );
			pmove->numphysent++;
		}
	}
	return changed;
}
