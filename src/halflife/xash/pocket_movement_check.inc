/* SPDX-License-Identifier: GPL-3.0-or-later
 * HLP_CHECK_STATES only: upstream's CL_AddLinksToPmove runs into a second set
 * of lists and every difference to the kept lists is reported. */
static void HLP_CheckLists( frame_t *frame )
{
	static playermove_t *upstream;
	static unsigned int differences, packets;
	playermove_t *const kept = clgame.pmove;

	if( !upstream )
		upstream = Mem_Calloc( clgame.mempool, sizeof( *upstream ));
	upstream->visents[0] = kept->visents[0];
	upstream->physents[0] = kept->physents[0];
	upstream->numvisent = upstream->numphysent = 1;
	upstream->nummoveent = 0;
	clgame.pmove = upstream;
	CL_AddLinksToPmove( frame );
	clgame.pmove = kept;

	int differ = kept->numvisent != upstream->numvisent || kept->numphysent != upstream->numphysent ||
		kept->nummoveent != upstream->nummoveent;
	const struct { const physent_t *a, *b; int count; } lists[3] = {
		{ kept->visents, upstream->visents, upstream->numvisent },
		{ kept->physents, upstream->physents, upstream->numphysent },
		{ kept->moveents, upstream->moveents, upstream->nummoveent }};
	for( int l = 0; l < 3; l++ )
		for( int i = 0; i < lists[l].count; i++ )
		{
			const physent_t *a = &lists[l].a[i], *b = &lists[l].b[i];
			/* the rest of a name behind its end is left over from older entries */
			if( Q_strcmp( a->name, b->name ) || memcmp( &a->player, &b->player, sizeof( *a ) - offsetof( physent_t, player )))
			{
				differ = 1;
				if( differences < 20 )
					Con_Printf( "HLP_LISTS list %d entry %d (entity %d, %s) differs\n", l, i, b->info, b->name );
			}
		}
	differences += differ;
	if( ++packets % 64 == 0 )
		Con_Printf( "HLP_LISTS packets %u visents %d physents %d moveents %d differences %u\n",
			packets, kept->numvisent, kept->numphysent, kept->nummoveent, differences );
}
