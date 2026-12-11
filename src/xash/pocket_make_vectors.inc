/* SPDX-License-Identifier: GPL-3.0-or-later */
/* AngleVectors with all three outputs, as pfnMakeVectors calls it, keyed by
 * the angle bits and the trig kernel mode HLP_DegSinCos runs under. The
 * angles are read before any output is written, as in AngleVectors.
 * Without memo storage (memo_storage.h) it is AngleVectors itself. */
#include "memo_storage.h"
extern unsigned hlp_trig_visual_math;
static void HLP_MakeVectors( const float *angles, float *forward, float *right, float *up )
{
	if( !hlp_memo )
	{
		AngleVectors( angles, forward, right, up );
		return;
	}
	uint32_t key[3];
	memcpy( key, angles, sizeof( key ));
	uint32_t h = key[0] * 2654435761u ^ key[1] * 2246822519u ^ key[2] * 3266489917u;
	h ^= h >> 15;
	h *= 0x7feb352du;
	__typeof__( hlp_memo->make_vectors[0] ) *e = &hlp_memo->make_vectors[( h >> 16 ) & ( HLP_MAKE_VECTORS_SLOTS - 1 )];
	const uint32_t mode = 1u + hlp_trig_visual_math;
	if( e->mode != mode || e->key[0] != key[0] || e->key[1] != key[1] || e->key[2] != key[2] )
	{
		e->mode = 0; // invalid until complete
		AngleVectors( angles, e->v[0], e->v[1], e->v[2] );
		memcpy( e->key, key, sizeof( key ));
		e->mode = mode;
	}
	VectorCopy( e->v[0], forward );
	VectorCopy( e->v[1], right );
	VectorCopy( e->v[2], up );
}
