/* SPDX-License-Identifier: GPL-3.0-or-later
 * Hitbox hulls of studio models (Mod_HullForStudio), included by mod_studio.c.
 *
 * A trace that reaches a monster needs the planes of all its hitboxes. Upstream
 * builds them in one set of arrays, copies them to a cache of 128 boxes (five
 * soldiers, then it is emptied) and copies them back on a hit. Here they are
 * built in the memory of the cache and used there: studio_hull, studio_planes
 * and studio_hull_hitgroup point to the boxes of the last model asked for and
 * hold until the next call, as upstream's arrays do. New boxes take the place
 * of the oldest ones. A hull made with the visual trig kernel does not serve
 * the simulation, nor the reverse.
 *
 * The planes need the bones that hitboxes sit on and the parents of those
 * bones, no others: 22 of a zombie's 49, 20 of an alien grunt's 52.
 */
static void HLP_UseStudioHulls( int first )
{
	studio_hull = &cache_hull[first];
	studio_planes = &cache_planes[first * 6];
	studio_hull_hitgroup = &cache_hull_hitgroup[first];
}

/* Room for the boxes of a model, behind those of the last one or at the start
 * again. What the cache had there is forgotten. */
static void HLP_PlaceStudioHulls( int boxes )
{
	if( cache_current_hull + boxes > HLP_HULL_BOXES )
		cache_current_hull = 0;
	for( int i = 0; i < STUDIO_CACHESIZE; i++ )
	{
		mstudiocache_t *old = &cache_studio[i];

		if( (int)old->current_hull < cache_current_hull + boxes &&
			cache_current_hull < (int)( old->current_hull + old->numhitboxes ))
			old->model = NULL;
	}
	HLP_UseStudioHulls( cache_current_hull );
}

#ifdef HLP_CHECK_WORK
static int hlp_all_bones;
#define HLP_ALL_BONES hlp_all_bones
#else
#define HLP_ALL_BONES 0
#endif
/* The bones of the hitboxes, children first like SV_StudioSetupBones' own
 * lists. A parent has a lower number than its child, so one pass finds them
 * all; a model that breaks the rule gets every bone. */
static int HLP_HitboxBones( int *boneused, const mstudiobone_t *bones )
{
	const mstudiobbox_t *box = (const mstudiobbox_t *)((const byte *)mod_studiohdr + mod_studiohdr->hitboxindex );
	const int count = mod_studiohdr->numbones;
	byte needed[MAXSTUDIOBONES] = { 0 };
	int used = 0, odd = count > MAXSTUDIOBONES || HLP_ALL_BONES;

	for( int i = 0; i < mod_studiohdr->numhitboxes && !odd; i++ )
	{
		odd = (uint)box[i].bone >= (uint)count;
		if( !odd ) needed[box[i].bone] = 1;
	}
	for( int i = count - 1; i >= 0 && !odd; i-- )
	{
		const int parent = bones[i].parent;

		if( !needed[i] ) continue;
		boneused[used++] = i;
		odd = parent >= i || parent < -1;
		if( !odd && parent >= 0 ) needed[parent] = 1;
	}
	if( odd ) for( used = 0; used < count; used++ )
		boneused[used] = count - used - 1;
	return used;
}

/* R_StudioSlerpBones for the bones in the list; upstream blends all bones of
 * the model, whatever was asked for. */
static void HLP_SlerpUsedBones( const int *boneused, int numbones, vec4_t *q1, float (*pos1)[3], const vec4_t *q2, const float (*pos2)[3], float s )
{
	for( int j = numbones - 1, n; j >= 0; j -= n )
	{
		const int first = boneused[j];

		for( n = 1; n <= j && boneused[j - n] == first + n; n++ );
		R_StudioSlerpBones( n, q1 + first, pos1 + first, q2 + first, pos2 + first, s );
	}
}

#ifdef HLP_CHECK_WORK
/* The hitboxes' bones once more, from all bones of the model. */
static void HLP_CheckHitboxBones( model_t *model, float frame, int sequence, const vec3_t angles, const vec3_t origin, const byte *pcontroller, const byte *pblending )
{
	static matrix3x4 made[MAXSTUDIOBONES];
	static uint models, boxes, bones, wrong;
	const mstudiobbox_t *box = (const mstudiobbox_t *)((const byte *)mod_studiohdr + mod_studiohdr->hitboxindex );
	int used[MAXSTUDIOBONES];

	bones += HLP_HitboxBones( used, (const mstudiobone_t *)((const byte *)mod_studiohdr + mod_studiohdr->boneindex ));
	memcpy( made, studio_bones, sizeof( made ));
	hlp_all_bones = 1;
	pBlendAPI->SV_StudioSetupBones( model, frame, sequence, angles, origin, pcontroller, pblending, -1, NULL );
	hlp_all_bones = 0;
	for( int i = 0; i < mod_studiohdr->numhitboxes; i++, boxes++ )
	{
		if( memcmp( made[box[i].bone], studio_bones[box[i].bone], sizeof( made[0] )) && wrong++ < 20 )
			Con_Printf( "HLP_WORK a hitbox bone differs: %s, box %d\n", model->name, i );
	}
	if( !( ++models & 127 ))
		Con_Printf( "HLP_CHECK_WORK hulls %u with %u boxes, %u bones; wrong %u\n", models, boxes, bones, wrong );
}
#endif
