/* SPDX-License-Identifier: GPL-3.0-or-later
 * Pocket detail trade-offs (not exact). Each is a console variable registered
 * with the renderer; r_pocket_occlude, r_pocket_modelmin and r_pocket_beamseg
 * at 0 restore the stock path exactly.
 *
 * r_pocket_occlude: the PVS is coarse, so the engine skins, lights and
 * submits many studio models, beams and brush entities that end up entirely
 * behind world walls (c1a0c: 12 of 18 models). Before drawing one, test
 * line of sight from the eye to sample points of its bounds against the
 * world BSP (brush entities such as doors never occlude). Anything seen in
 * the last r_pocket_occlude_hold frames is drawn, so an object can only go
 * missing while none of its sample points has been visible for that long.
 *   bit 0 (1): studio models   bit 1 (2): beams   bit 2 (4): brush entities
 * The default is 3: brush entities (bit 2) are always drawn, because their
 * few sample points can all be blocked while part of the entity is still on
 * screen, which drops a visible door or lift for a frame.
 * r_pocket_modelmin: skip studio models whose bounds (model and sequence box,
 * larger than the mesh) are smaller than this many pixels on screen; the
 * cascade throws about 80 such gibs per frame.
 * r_pocket_beamseg: draw TE_BEAMPOINTS segments no shorter than this many
 * screen pixels (the noise curve is sampled at the coarser step).
 */
#include "gl_local.h"
#include "pocket_detail.h"

CVAR_DEFINE_AUTO( r_pocket_occlude, "3", FCVAR_ARCHIVE, "skip objects hidden behind world walls (1 models, 2 beams, 4 brush entities; 0: exact)" );
CVAR_DEFINE_AUTO( r_pocket_occlude_hold, "3", FCVAR_ARCHIVE, "frames an object stays drawn after it was last seen" );
CVAR_DEFINE_AUTO( r_pocket_occlude_near, "96", FCVAR_ARCHIVE, "objects closer than this are never tested" );
CVAR_DEFINE_AUTO( r_pocket_modelmin, "8", FCVAR_ARCHIVE, "skip studio models smaller than this many screen pixels (0: exact)" );
CVAR_DEFINE_AUTO( r_pocket_beamseg, "6", FCVAR_ARCHIVE, "shortest beam segment in screen pixels (0: exact)" );

void HLP_DetailInit( void )
{
	gEngfuncs.Cvar_RegisterVariable( &r_pocket_occlude );
	gEngfuncs.Cvar_RegisterVariable( &r_pocket_occlude_hold );
	gEngfuncs.Cvar_RegisterVariable( &r_pocket_occlude_near );
	gEngfuncs.Cvar_RegisterVariable( &r_pocket_modelmin );
	gEngfuncs.Cvar_RegisterVariable( &r_pocket_beamseg );
}

/* Boolean line of sight through the world's render BSP: false when the
 * segment enters a solid leaf. No epsilons are needed for a yes/no answer;
 * a ray that slips along a crack reports "visible", which is the safe side. */
static qboolean HLP_Sight_r( const model_t *world, const mnode_t *node, const float *p1, const float *p2 )
{
	vec3_t mid;
	for( ;; )
	{
		if( node->contents < 0 )
			return node->contents != CONTENTS_SOLID;
		const mplane_t *plane = node->plane;
		float d1, d2;
		if( plane->type < 3 )
		{
			d1 = p1[plane->type] - plane->dist;
			d2 = p2[plane->type] - plane->dist;
		}
		else
		{
			d1 = DotProduct( plane->normal, p1 ) - plane->dist;
			d2 = DotProduct( plane->normal, p2 ) - plane->dist;
		}
		if( d1 >= 0.0f && d2 >= 0.0f ) { node = node_child( node, 0, world ); continue; }
		if( d1 < 0.0f && d2 < 0.0f ) { node = node_child( node, 1, world ); continue; }
		float f = d1 / ( d1 - d2 );
		vec3_t m;
		for( int k = 0; k < 3; k++ ) m[k] = p1[k] + f * ( p2[k] - p1[k] );
		int side = d1 < 0.0f;
		if( !HLP_Sight_r( world, node_child( node, side, world ), p1, m ))
			return false;
		VectorCopy( m, mid );
		p1 = mid;
		node = node_child( node, !side, world );
	}
}

/* A camera inside solid (noclip, a scripted camera in a wall) sees nothing
 * by this test: draw everything then. Checked once per frame. */
static qboolean HLP_EyeOpen( void )
{
	static int frame = -1;
	static qboolean open;
	if( frame != tr.realframecount )
	{
		const float *eye = RI.rvp.vieworigin;
		const mnode_t *node = WORLDMODEL->nodes;
		while( node->contents >= 0 )
		{
			const mplane_t *plane = node->plane;
			float d = ( plane->type < 3 ? eye[plane->type] : DotProduct( plane->normal, eye )) - plane->dist;
			node = node_child( node, d < 0.0f, WORLDMODEL );
		}
		open = node->contents != CONTENTS_SOLID;
		frame = tr.realframecount;
	}
	return open;
}

/* One record per object, keyed by its address as an identity only. What an
 * object's record holds must never depend on where objects sit in memory:
 * the earlier 4-way sets chosen by address made two objects evict each other
 * in one heap layout and not in another, so one extra start-up allocation
 * changed which hidden models were drawn. Here the table is open-addressed
 * (linear probing; the address only picks where probing starts), a record
 * lives until the world changes, and a full table only drops records idle
 * for HLP_OCC_STALE frames (backward-shift deletion keeps probing exact). If
 * nothing is stale the new object is not tracked and is simply drawn. The
 * set of records is thus a function of which objects were tested and when. */
#define HLP_OCC_SIZE 512u
#define HLP_OCC_STALE 64
typedef struct { const void *key; int seen, used; unsigned char hint, phase, small, corner; } hlp_occ_t;
static hlp_occ_t hlp_occ[HLP_OCC_SIZE], hlp_occ_spare;
static unsigned hlp_occ_count;
static unsigned char hlp_occ_order; /* corner choice: order of first sight */
static const model_t *hlp_occ_world;
unsigned hlp_occ_stats[3][3]; /* kind: tested, culled, sight tests */
unsigned hlp_small_culled;

static unsigned HLP_OccHome( const void *key )
{
	return (unsigned)((( (uintptr_t)key >> 3 ) * 2654435761u ) >> 23 ) & ( HLP_OCC_SIZE - 1u );
}

static void HLP_OccDelete( unsigned i )
{
	for( unsigned j = i;; )
	{
		j = ( j + 1u ) & ( HLP_OCC_SIZE - 1u );
		if( !hlp_occ[j].key ) break;
		unsigned k = HLP_OccHome( hlp_occ[j].key );
		/* hlp_occ[j] may move to the hole unless its home lies in (i, j]. */
		if( i <= j ? ( i < k && k <= j ) : ( i < k || k <= j )) continue;
		hlp_occ[i] = hlp_occ[j];
		i = j;
	}
	hlp_occ[i].key = NULL;
	hlp_occ_count--;
}

static hlp_occ_t *HLP_OccSlot( const void *key )
{
	if( WORLDMODEL != hlp_occ_world )
	{
		memset( hlp_occ, 0, sizeof( hlp_occ ));
		hlp_occ_count = 0;
		hlp_occ_order = 0;
		hlp_occ_world = WORLDMODEL;
	}
	const int now = tr.realframecount;
	unsigned i = HLP_OccHome( key );
	while( hlp_occ[i].key && hlp_occ[i].key != key )
		i = ( i + 1u ) & ( HLP_OCC_SIZE - 1u );
	hlp_occ_t *slot = &hlp_occ[i];
	if( slot->key != key )
	{
		if( hlp_occ_count >= HLP_OCC_SIZE - HLP_OCC_SIZE / 8u )
		{
			/* Keep the table sparse enough to probe: drop stale records. */
			for( unsigned j = 0; j < HLP_OCC_SIZE; j++ )
				while( hlp_occ[j].key && now - hlp_occ[j].used > HLP_OCC_STALE )
					HLP_OccDelete( j );
			if( hlp_occ_count >= HLP_OCC_SIZE - HLP_OCC_SIZE / 8u )
				slot = &hlp_occ_spare; /* untracked: always a new owner */
			else
				for( i = HLP_OccHome( key ), slot = &hlp_occ[i]; slot->key; slot = &hlp_occ[i] )
					i = ( i + 1u ) & ( HLP_OCC_SIZE - 1u );
		}
		/* A new owner starts as "just seen": it is drawn while it earns a
		 * history of its own. */
		if( slot != &hlp_occ_spare ) { slot->key = key; hlp_occ_count++; }
		slot->seen = now;
		slot->hint = slot->phase = slot->small = 0;
		slot->corner = hlp_occ_order++ & 7u;
	}
	slot->used = now;
	return slot;
}

static float HLP_Focal( void )
{
	return fabsf( RI.projectionMatrix[0][0] ) * (float)RI.rvp.viewport[2] * 0.5f;
}

/* Sample points of a box: centre, face centres, then corners pulled in by
 * "inset" of the half extent (sequence boxes reach into floors and walls). */
static void HLP_BoxSample( unsigned i, const float *c, const float *h, float inset, float *out )
{
	static const signed char face[6][3] = {{0,0,1},{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,-1}};
	if( i == 0 ) { VectorCopy( c, out ); return; }
	if( i < 7 )
	{
		for( int k = 0; k < 3; k++ ) out[k] = c[k] + face[i-1][k] * h[k];
		return;
	}
	i -= 7;
	for( int k = 0; k < 3; k++ ) out[k] = c[k] + (( i >> k ) & 1 ? h[k] : -h[k] ) * inset;
}

/* Rays are the whole cost (about 10 us each), so they are rationed by state:
 *  - seen last frame: the point that was visible then, and the others only
 *    if it fails (a visible object usually costs one ray);
 *  - hidden: the centre plus a few points that rotate from frame to frame,
 *    so every point is revisited within "points / rotating" frames.
 * An object only a few pixels across is stood for by three points (centre,
 * top, one corner); larger ones by all fifteen. */
static int HLP_OccTest( hlp_occ_t *slot, int kind, unsigned points, unsigned rotating,
	const float *c, const float *h, float inset )
{
	const float *eye = RI.rvp.vieworigin;
	int hidden = tr.realframecount - slot->seen > (int)r_pocket_occlude_hold.value;
	unsigned first = hidden ? 0u : ( slot->hint < points ? slot->hint : 0u );
	unsigned count = hidden ? 1u + rotating : points;
	for( unsigned n = 0; n < count; n++ )
	{
		unsigned i;
		if( hidden )
		{
			i = n == 0 ? 0u : 1u + slot->phase;
			if( n ) slot->phase = (unsigned char)(( slot->phase + 1u ) % ( points - 1u ));
		}
		else i = n == 0 ? first : ( n <= first ? n - 1 : n );
		vec3_t p;
		HLP_BoxSample( i, c, h, inset, p );
		hlp_occ_stats[kind][2]++;
		if( HLP_Sight_r( WORLDMODEL, WORLDMODEL->nodes, eye, p ))
		{
			slot->hint = (unsigned char)i;
			slot->seen = tr.realframecount;
			return 0;
		}
	}
	if( !hidden )
		return 0; /* still inside the hold window */
	hlp_occ_stats[kind][1]++;
	return 1;
}

int HLP_OccludedBox( const void *key, const float *mins, const float *maxs, int kind )
{
	int mask = (int)r_pocket_occlude.value;
	float tiny = kind == 0 ? r_pocket_modelmin.value : 0.0f;
	if(( !( mask & ( 1 << kind )) && tiny <= 0.0f ) || !WORLDMODEL || !WORLDMODEL->nodes ||
		!FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))
		return 0;
	const float *eye = RI.rvp.vieworigin;
	float nearest = 0.0f, largest = 0.0f;
	vec3_t c, h;
	for( int k = 0; k < 3; k++ )
	{
		c[k] = ( mins[k] + maxs[k] ) * 0.5f;
		h[k] = ( maxs[k] - mins[k] ) * 0.5f;
		float d = fabsf( eye[k] - c[k] ) - h[k];
		if( d > nearest ) nearest = d;
		if( h[k] > largest ) largest = h[k];
	}
	/* Close objects are never tested; neither is anything so large that
	 * fifteen points cannot stand for its surface (rooms-wide entities). */
	if( nearest < r_pocket_occlude_near.value || largest > ( kind == 2 ? 192.0f : 256.0f ))
		return 0;
	/* Half of the largest box dimension, in pixels at the nearest point. */
	float pixels = largest * HLP_Focal() / nearest;
	hlp_occ_t *slot = HLP_OccSlot( key );
	if( tiny > 0.0f )
	{
		/* A model that was skipped must grow by a quarter to come back. */
		slot->small = 2.0f * pixels < ( slot->small ? tiny * 1.25f : tiny );
		if( slot->small )
		{
			hlp_small_culled++;
			return 1;
		}
	}
	if( !( mask & ( 1 << kind )) || !HLP_EyeOpen( ))
		return 0;
	hlp_occ_stats[kind][0]++;
	if( kind == 0 && pixels < 8.0f )
	{
		/* Centre, top and one corner chosen by the entity. */
		vec3_t p3[3];
		HLP_BoxSample( 0, c, h, 0.8f, p3[0] );
		HLP_BoxSample( 1, c, h, 0.8f, p3[1] );
		HLP_BoxSample( 7 + slot->corner, c, h, 0.8f, p3[2] );
		int hidden = tr.realframecount - slot->seen > (int)r_pocket_occlude_hold.value;
		unsigned first = slot->hint < 3u ? slot->hint : 0u;
		unsigned count = hidden ? 2u : 3u;
		for( unsigned n = 0; n < count; n++ )
		{
			unsigned i;
			if( hidden ) { i = n == 0 ? 0u : 1u + ( slot->phase & 1u ); if( n ) slot->phase ^= 1u; }
			else i = n == 0 ? first : ( n <= first ? n - 1 : n );
			hlp_occ_stats[0][2]++;
			if( HLP_Sight_r( WORLDMODEL, WORLDMODEL->nodes, eye, p3[i] ))
			{
				slot->hint = (unsigned char)i;
				slot->seen = tr.realframecount;
				return 0;
			}
		}
		if( !hidden ) return 0;
		hlp_occ_stats[0][1]++;
		return 1;
	}
	return HLP_OccTest( slot, kind, 15u, 3u, c, h, kind == 2 ? 0.9f : 0.8f );
}

/* A beam is a line: nine evenly spaced points of the straight segment. */
int HLP_OccludedSegment( const void *key, const float *a, const float *b )
{
	if( !((int)r_pocket_occlude.value & 2 ) || !WORLDMODEL || !WORLDMODEL->nodes ||
		!FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))
		return 0;
	const float *eye = RI.rvp.vieworigin;
	float near = r_pocket_occlude_near.value;
	vec3_t da, db;
	VectorSubtract( a, eye, da ); VectorSubtract( b, eye, db );
	if( DotProduct( da, da ) < near * near || DotProduct( db, db ) < near * near || !HLP_EyeOpen( ))
		return 0;
	hlp_occ_t *slot = HLP_OccSlot( key );
	hlp_occ_stats[1][0]++;
	int hidden = tr.realframecount - slot->seen > (int)r_pocket_occlude_hold.value;
	unsigned first = hidden ? 0u : ( slot->hint < 9u ? slot->hint : 0u );
	unsigned count = hidden ? 3u : 9u;
	for( unsigned n = 0; n < count; n++ )
	{
		unsigned i;
		if( hidden ) { i = slot->phase % 9u; slot->phase = (unsigned char)(( slot->phase + 4u ) % 9u ); }
		else i = n == 0 ? first : ( n <= first ? n - 1 : n );
		float f = (float)i * 0.125f;
		vec3_t p;
		for( int k = 0; k < 3; k++ ) p[k] = a[k] + f * ( b[k] - a[k] );
		hlp_occ_stats[1][2]++;
		if( HLP_Sight_r( WORLDMODEL, WORLDMODEL->nodes, eye, p ))
		{
			slot->hint = (unsigned char)i;
			slot->seen = tr.realframecount;
			return 0;
		}
	}
	if( !hidden )
		return 0;
	hlp_occ_stats[1][1]++;
	return 1;
}

/* Fewest segments that keep each one at least r_pocket_beamseg pixels long
 * on screen, measured at the beam's nearest end. */
int HLP_BeamSegments( const float *source, const float *delta, int segments )
{
	float pixels = r_pocket_beamseg.value;
	if( pixels <= 0.0f || segments <= 2 )
		return segments;
	vec3_t a, b;
	VectorSubtract( source, RI.rvp.vieworigin, a );
	VectorAdd( a, delta, b );
	float za = DotProduct( a, RI.vforward ), zb = DotProduct( b, RI.vforward );
	float z = za < zb ? za : zb;
	if( z < 16.0f ) z = 16.0f;
	float focal = HLP_Focal();
	float length = sqrtf( DotProduct( delta, delta ));
	int limit = (int)( length * focal / ( z * pixels )) + 2;
	if( limit < 3 ) limit = 3;
	return segments < limit ? segments : limit;
}

void HLP_DetailStats( void )
{
	gEngfuncs.Con_Printf( "HLP_OCCLUDE models %u/%u (%u rays) beams %u/%u (%u) brushes %u/%u (%u) small %u\n",
		hlp_occ_stats[0][1], hlp_occ_stats[0][0], hlp_occ_stats[0][2],
		hlp_occ_stats[1][1], hlp_occ_stats[1][0], hlp_occ_stats[1][2],
		hlp_occ_stats[2][1], hlp_occ_stats[2][0], hlp_occ_stats[2][2], hlp_small_culled );
}
