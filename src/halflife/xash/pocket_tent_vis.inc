/* SPDX-License-Identifier: GPL-3.0-or-later
 * Visibility of flying temporary entities (blood drips, casings, debris): one
 * Mod_BoxVisible each per picture, about 150 in a firefight, and every one
 * walked down from the root of the world's tree.
 *
 * As for their traces (pocket_tent_trace.inc) the cells of a 32-unit grid, each
 * grown by 16 units on every side, remember the deepest node whose subtree
 * holds the grown cell. Every plane above it has that box, and so the entity's
 * smaller one, on one side with a margin: the walk from the root would step
 * down to this node without looking at a leaf. From there it visits the same
 * leaves in the same order. An entity that sticks out of its cell's box starts
 * at the root. */
#define HLP_VIS_CELLS 128u
#define HLP_VIS_CELL 32
#define HLP_VIS_GROW 16
#define HLP_VIS_GAP 0.05f /* units from a plane; rounding is below 0.01 */
static struct { short x, y, z, spare; mnode_t *node; } hlp_vis_cells[HLP_VIS_CELLS];
static void HLP_VisCellsReset( void )
{
	for( uint i = 0; i < HLP_VIS_CELLS; i++ ) hlp_vis_cells[i].node = NULL;
}
static mnode_t *hlp_vis_descend( const float *lo, const float *hi )
{
	mnode_t *node = worldmodel->nodes;

	while( node->contents >= 0 )
	{
		const mplane_t *p = node->plane;
		float a, b;

		if( p->type < 3 )
		{
			a = lo[p->type];
			b = hi[p->type];
		}
		else
		{
			a = b = 0.0f;
			for( int k = 0; k < 3; k++ )
			{
				const float n = p->normal[k], x = n * lo[k], y = n * hi[k];

				if( n < 0.0f ) { a += y; b += x; }
				else { a += x; b += y; }
			}
		}

		if( a - p->dist > HLP_VIS_GAP ) node = node_child( node, 0, worldmodel );
		else if( b - p->dist < -HLP_VIS_GAP ) node = node_child( node, 1, worldmodel );
		else break;
	}
	return node;
}
/* Mod_BoxVisible for the box of an entity at `origin`. */
int HLP_TentInPVS( const float *origin, const float *mins, const float *maxs, const byte *visbits )
{
	if( !visbits ) return true;
	if( !worldmodel ) return false;

	mnode_t *node = worldmodel->nodes;

	/* false for NaN and infinities too */
	if( fabsf( origin[0] ) < 16384.0f && fabsf( origin[1] ) < 16384.0f && fabsf( origin[2] ) < 16384.0f )
	{
		/* floor; a cell off by one at an edge would only fail the box test */
		const int x = (int)( origin[0] * ( 1.0f / HLP_VIS_CELL ) + 1024.0f ) - 1024;
		const int y = (int)( origin[1] * ( 1.0f / HLP_VIS_CELL ) + 1024.0f ) - 1024;
		const int z = (int)( origin[2] * ( 1.0f / HLP_VIS_CELL ) + 1024.0f ) - 1024;
		const float lo[3] = { (float)( x * HLP_VIS_CELL - HLP_VIS_GROW ), (float)( y * HLP_VIS_CELL - HLP_VIS_GROW ), (float)( z * HLP_VIS_CELL - HLP_VIS_GROW ) };
		const float hi[3] = { lo[0] + ( HLP_VIS_CELL + 2 * HLP_VIS_GROW ), lo[1] + ( HLP_VIS_CELL + 2 * HLP_VIS_GROW ), lo[2] + ( HLP_VIS_CELL + 2 * HLP_VIS_GROW ) };

		if(( mins[0] >= lo[0] ) & ( mins[1] >= lo[1] ) & ( mins[2] >= lo[2] ) & ( maxs[0] <= hi[0] ) & ( maxs[1] <= hi[1] ) & ( maxs[2] <= hi[2] ))
		{
			const uint h = ( (uint)x * 73856093u ^ (uint)y * 19349663u ^ (uint)z * 83492791u ) % HLP_VIS_CELLS;

			if( !hlp_vis_cells[h].node || hlp_vis_cells[h].x != x || hlp_vis_cells[h].y != y || hlp_vis_cells[h].z != z )
			{
				hlp_vis_cells[h].x = (short)x;
				hlp_vis_cells[h].y = (short)y;
				hlp_vis_cells[h].z = (short)z;
				hlp_vis_cells[h].node = hlp_vis_descend( lo, hi );
			}
			node = hlp_vis_cells[h].node;
		}
	}

	hlp_boxvis_t bv;
	VectorCopy( mins, bv.mins );
	VectorCopy( maxs, bv.maxs );
	bv.count = 0;
	bv.visbits = visbits;
	const int visible = HLP_BoxVisible_r( &bv, node );
#ifdef HLP_CHECK_WORK
	static uint asked, wrong;
	if( visible != Mod_BoxVisible( mins, maxs, visbits ) && wrong++ < 20 )
		Con_Printf( "HLP_CHECK_WORK visibility of a box at %g %g %g differs\n", origin[0], origin[1], origin[2] );
	if( !( ++asked & 4095 )) Con_Printf( "HLP_CHECK_WORK boxes in the PVS %u; wrong %u\n", asked, wrong );
#endif
	return visible;
}
/* The clusters of the leaves a box touches, for pocket_tent_rest.inc. */
int HLP_BoxLeafs( const float *mins, const float *maxs, int *list, int size )
{
	return Mod_BoxLeafnums( mins, maxs, list, size, NULL );
}
