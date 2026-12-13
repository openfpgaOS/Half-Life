/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by model.c. Mod_LoadModel CRC32s every model whose consistency is
 * tracked, at every level that loads it. A model served from an archive is
 * immutable for the session, so its CRC32 is computed once per (name, length)
 * and reused; loose (disk) files are always checksummed again.
 */
#define HLP_MODEL_CRC_SLOTS 1024	/* power of two */
static struct { char name[MAX_QPATH]; fs_offset_t length; uint32_t crc; int used; } hlp_model_crc[HLP_MODEL_CRC_SLOTS];

static unsigned HLP_ModelCRCHash( const char *name, fs_offset_t length )
{
	unsigned h = 2166136261u ^ (unsigned)length;
	for( ; *name; name++ ) h = ( h ^ (unsigned char)*name ) * 16777619u;
	return h ^ ( h >> 13 );
}

static qboolean HLP_ModelArchived( const char *name )
{
	return g_fsapi.GetDiskPath( name, false ) == NULL;
}

static qboolean HLP_ModelCRCLookup( const char *name, fs_offset_t length, uint32_t *crc )
{
	for( unsigned i = 0, h = HLP_ModelCRCHash( name, length ); i < HLP_MODEL_CRC_SLOTS; i++, h++ )
	{
		const typeof( hlp_model_crc[0] ) *e = &hlp_model_crc[h & ( HLP_MODEL_CRC_SLOTS - 1 )];
		if( !e->used ) return false;
		if( e->length == length && !Q_strcmp( e->name, name ))
		{
			if( !HLP_ModelArchived( name )) return false;
			*crc = e->crc;
			return true;
		}
	}
	return false;
}

static void HLP_ModelCRCStore( const char *name, fs_offset_t length, uint32_t crc )
{
	if( Q_strlen( name ) >= MAX_QPATH || !HLP_ModelArchived( name ))
		return;
	for( unsigned i = 0, h = HLP_ModelCRCHash( name, length ); i < HLP_MODEL_CRC_SLOTS / 2; i++, h++ )
	{
		typeof( hlp_model_crc[0] ) *e = &hlp_model_crc[h & ( HLP_MODEL_CRC_SLOTS - 1 )];
		if( e->used ) continue;
		Q_strncpy( e->name, name, sizeof( e->name ));
		e->length = length; e->crc = crc; e->used = 1;
		return;
	}
}
