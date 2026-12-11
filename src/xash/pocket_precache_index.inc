/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by sv_init.c. Case-insensitive hash index over sv.sound_precache.
 *
 * SV_SoundIndex scanned the precache list with Q_stricmp (strcasecmp) for
 * every sound the game starts. The list only grows through SV_SoundIndex and is
 * cleared with the whole `sv` structure (HLP_PrecacheIndexReset is called after
 * both memsets), so an index of the names already registered returns the same
 * slot, and an absent name is assigned the same next slot, as the linear scan.
 */
#define HLP_PRECACHE_HASH 4096	/* power of two, > 2 * MAX_SOUNDS */
static unsigned short hlp_sound_hash[HLP_PRECACHE_HASH];	/* slot index, 0 = empty */
static int hlp_sound_count;					/* registered slots 1..count */

void HLP_PrecacheIndexReset( void )
{
	memset( hlp_sound_hash, 0, sizeof( hlp_sound_hash ));
	hlp_sound_count = 0;
}

static unsigned HLP_PrecacheHash( const char *s )
{
	unsigned h = 2166136261u;
	for( ; *s; s++ )
	{
		unsigned char c = (unsigned char)*s;
		if( c >= 'A' && c <= 'Z' ) c += 'a' - 'A';	/* strcasecmp's ASCII folding */
		h = ( h ^ c ) * 16777619u;
	}
	return h ^ ( h >> 15 );
}

/* Returns the slot of `name` if registered, else 0. */
static int HLP_SoundIndexFind( const char *name )
{
	for( unsigned h = HLP_PrecacheHash( name ); ; h++ )
	{
		int slot = hlp_sound_hash[h & ( HLP_PRECACHE_HASH - 1 )];
		if( !slot ) return 0;
		if( !Q_stricmp( sv.sound_precache[slot], name )) return slot;
	}
}

static void HLP_SoundIndexAdd( int slot )
{
	unsigned h = HLP_PrecacheHash( sv.sound_precache[slot] );
	while( hlp_sound_hash[h & ( HLP_PRECACHE_HASH - 1 )] ) h++;
	hlp_sound_hash[h & ( HLP_PRECACHE_HASH - 1 )] = (unsigned short)slot;
	hlp_sound_count = slot;
}

/* The slot the linear scan would stop at: the match, or the first empty slot. */
static int HLP_SoundIndexScan( const char *name )
{
	/* The index covers exactly slots 1..count; anything else (never expected)
	 * falls back to the original scan from the first unindexed slot. */
	int slot = HLP_SoundIndexFind( name );
	if( slot ) return slot;
	int i = hlp_sound_count + 1;
	for( ; i < MAX_SOUNDS && sv.sound_precache[i][0]; i++ )
	{
		HLP_SoundIndexAdd( i );
		if( !Q_stricmp( sv.sound_precache[i], name ))
			return i;
	}
	return i;
}
