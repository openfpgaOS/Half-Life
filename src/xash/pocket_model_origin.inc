/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by mod_bmodel.c before Mod_SetupSubmodels.
 *
 * Mod_FindModelOrigin re-parses the whole entity lump for every brush
 * submodel ("*1", "*2", ...), which is quadratic in the map size. This keeps
 * the result of each entity block it has already parsed and continues the
 * same COM_ParseFile walk only as far as the original walk would have gone, so
 * the returned origin (including the "no match: last parsed entity's origin"
 * case) and every Host_Error are the ones the original would produce.
 */
typedef struct
{
	char model[4][MAX_QPATH];	/* every "model" value of the block (stricmp-compared) */
	int nmodels, overflow;		/* overflow: more model keys than kept */
	vec3_t origin;			/* the block's final origin (cleared, then each "origin") */
} hlp_origin_entity_t;

static struct
{
	const char *entities;
	char *pfile;			/* parse position after the last parsed block */
	int done;			/* the walk reached the end of the lump */
	int count, capacity;
	hlp_origin_entity_t *list;
} hlp_origin;

static void HLP_ModelOriginReset( void )
{
	if( hlp_origin.list )
		Mem_Free( hlp_origin.list );
	memset( &hlp_origin, 0, sizeof( hlp_origin ));
}

/* Parse one more entity block exactly like Mod_FindModelOrigin's loop body. */
static qboolean HLP_ModelOriginParseNext( void )
{
	char token[2048];
	string keyname;

	if( hlp_origin.done )
		return false;
	if(( hlp_origin.pfile = COM_ParseFile( hlp_origin.pfile, token, sizeof( token ))) == NULL )
	{
		hlp_origin.done = true;
		return false;
	}
	if( token[0] != '{' )
		Host_Error( "%s: found %s when expecting {\n", "Mod_FindModelOrigin", token );

	if( hlp_origin.count == hlp_origin.capacity )
	{
		int capacity = hlp_origin.capacity ? hlp_origin.capacity * 2 : 64;
		hlp_origin_entity_t *list = Mem_Malloc( host.mempool, capacity * sizeof( *list ));
		if( hlp_origin.list )
		{
			memcpy( list, hlp_origin.list, hlp_origin.count * sizeof( *list ));
			Mem_Free( hlp_origin.list );
		}
		hlp_origin.list = list;
		hlp_origin.capacity = capacity;
	}
	hlp_origin_entity_t *e = &hlp_origin.list[hlp_origin.count];
	memset( e, 0, sizeof( *e ));

	while( 1 )
	{
		if(( hlp_origin.pfile = COM_ParseFile( hlp_origin.pfile, token, sizeof( token ))) == NULL )
			Host_Error( "%s: EOF without closing brace\n", "Mod_FindModelOrigin" );
		if( token[0] == '}' ) break;

		Q_strncpy( keyname, token, sizeof( keyname ));

		if(( hlp_origin.pfile = COM_ParseFile( hlp_origin.pfile, token, sizeof( token ))) == NULL )
			Host_Error( "%s: EOF without closing brace\n", "Mod_FindModelOrigin" );
		if( token[0] == '}' )
			Host_Error( "%s: closing brace without data\n", "Mod_FindModelOrigin" );

		if( !Q_stricmp( keyname, "model" ))
		{
			if( e->nmodels < 4 && Q_strlen( token ) < MAX_QPATH )
				Q_strncpy( e->model[e->nmodels++], token, sizeof( e->model[0] ));
			else e->overflow = true;
		}
		if( !Q_stricmp( keyname, "origin" ))
			Q_atov( e->origin, token, 3 );
	}
	hlp_origin.count++;
	return true;
}

static qboolean HLP_ModelOriginMatch( const hlp_origin_entity_t *e, const char *modelname )
{
	for( int k = 0; k < e->nmodels; k++ )
		if( !Q_stricmp( modelname, e->model[k] ))
			return true;
	return false;
}

static void HLP_FindModelOrigin( const char *entities, const char *modelname, vec3_t origin )
{
	if( !entities || COM_StringEmptyOrNULL( modelname ))
		return;
	if( !origin || !VectorIsNull( origin ))
		return;

	if( hlp_origin.entities != entities )
	{
		HLP_ModelOriginReset();
		hlp_origin.entities = entities;
		hlp_origin.pfile = (char *)entities;
	}

	for( int i = 0; ; i++ )
	{
		if( i == hlp_origin.count && !HLP_ModelOriginParseNext( ))
			break;
		const hlp_origin_entity_t *e = &hlp_origin.list[i];
		if( e->overflow )
		{
			/* A block kept fewer model keys than it had: walk as before. */
			Mod_FindModelOrigin( entities, modelname, origin );
			return;
		}
		if( HLP_ModelOriginMatch( e, modelname ))
		{
			VectorCopy( e->origin, origin );
			return;
		}
	}
	/* No block matched: the original walk leaves the last block's origin. */
	if( hlp_origin.count )
		VectorCopy( hlp_origin.list[hlp_origin.count - 1].origin, origin );
}
