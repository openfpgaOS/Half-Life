/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by the GPU-only gl_studio.c overlay: cheaper small loose models.
 * Debris: a temporary entity (index 0: casings, splinters) or a bouncing
 * one (server gibs). */
CVAR_DEFINE_AUTO( r_pocket_debris, "1", FCVAR_ARCHIVE, "cheaper loose debris: early rejection, flash light per normal (0: exact)" );
CVAR_DEFINE_AUTO( r_pocket_flash_unlit, "0", FCVAR_ARCHIVE, "1: muzzle flashes and other entity lights do not light studio models (cheaper firefights; 0: exact)" );
static inline qboolean HLP_IsDebris( const cl_entity_t *e )
{
	return r_pocket_debris.value && !e->player && e != tr.viewent && ( e->index <= 0 || e->curstate.movetype == MOVETYPE_BOUNCE );
}
/* A sphere around every orientation of the box that R_StudioComputeBBox
 * would transform. */
static float HLP_DebrisRadius( const cl_entity_t *e, const studiohdr_t *h )
{
	const model_t *mod = e->model;
	int sequence = e->curstate.sequence;
	if( sequence < 0 || sequence >= h->numseq )
		sequence = 0;
	const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)((const byte *)h + h->seqindex ) + sequence;
	float r2 = 0.0f;
	for( int k = 0; k < 3; k++ )
	{
		float m = Q_max( Q_max( fabsf( mod->mins[k] ), fabsf( mod->maxs[k] )), Q_max( fabsf( seq->bbmin[k] ), fabsf( seq->bbmax[k] )));
		r2 += m * m;
	}
	return sqrtf( r2 ) + 1.0f;
}
/* Off screen, the model's matrix is not needed at all. */
static qboolean HLP_DebrisOffscreen( const cl_entity_t *e )
{
	if( !HLP_IsDebris( e ) || !FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) || e->curstate.movetype == MOVETYPE_STEP ||
		e->curstate.renderfx == kRenderFxDeadPlayer || e->curstate.scale > 1.0f )
		return false;
	const studiohdr_t *h = gEngfuncs.Mod_Extradata( mod_studio, e->model );
	if( !h || h->numseq < 1 )
		return false;
	return GL_FrustumCullSphere( &RI.frustum, e->origin, HLP_DebrisRadius( e, h ), 0 );
}
/* Nearby entity lights (muzzle flashes) are added per drawn corner, which
 * needs expanded vertex arrays and kept every lit mesh, the firing weapon
 * first of all, off the GPU path. Add them per normal instead, at the first
 * vertex that uses the normal (most belong to one). Debris that no light
 * reaches with more than 15 % of its colour goes without. */
static int hlp_local_lights;
static void HLP_LocalLightBegin( const studiohdr_t *owner )
{
	const cl_entity_t *e = RI.currententity;
	hlp_local_lights = 0;
	if( g_studio.numlocallights && r_pocket_flash_unlit.value )
	{
		/* Trade-off: the model keeps its plain light (and the light cache). */
		hlp_local_lights = -g_studio.numlocallights;
		g_studio.numlocallights = 0;
		return;
	}
	if( !g_studio.numlocallights || !r_pocket_debris.value || g_nForceFaceFlags || e->curstate.renderfx == kRenderFxGlowShell ||
		e->curstate.rendermode == kRenderTransAdd || FBitSet( m_pStudioHeader->flags, STUDIO_HAS_BONEWEIGHTS ))
		return;
	if( HLP_IsDebris( e ) && owner->numseq > 0 )
	{
		vec3_t origin, d;
		float best = 0.0f, radius = HLP_DebrisRadius( e, owner );
		Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, origin );
		for( int i = 0; i < g_studio.numlocallights; i++ )
		{
			VectorSubtract( origin, g_studio.locallight[i]->origin, d );
			float gap = sqrtf( DotProduct( d, d )) - radius;
			best = Q_max( best, gap > 0.0f ? g_studio.locallightR2[i] / ( gap * gap ) : 1.0f );
		}
		if( best < 0.15f )
		{
			hlp_local_lights = -g_studio.numlocallights; /* none is worth adding */
			g_studio.numlocallights = 0;
			return;
		}
	}
	hlp_local_lights = g_studio.numlocallights;
	g_studio.numlocallights = 0;
}
static void HLP_LocalLightEnd( void )
{
	if( hlp_local_lights ) g_studio.numlocallights = abs( hlp_local_lights );
	hlp_local_lights = 0;
}
/* The common case of the per-normal flash light (no view model flip, gamma
 * tables, lights that each have some colour): R_LightStrength, then
 * R_LightLambert and the rescale to [0,1], bit for bit, in one block per
 * normal so the in-order core overlaps the long latencies:
 * - the products and sums keep the original operation order and fused
 *   forms (the fmaf calls are the contractions the compiler emits for
 *   DotProduct and VectorAddScalar in R_LightLambert), and the distance
 *   factor stays the same sqrt, multiply and divide of the same vector;
 * - each normal forms its own light vectors and factors: R_LightStrength's
 *   reuse within a vertex run is a cache of the same bits; bone light
 *   positions keep its per-bone, per-studio-frame cache;
 * - a light that does not face the normal adds fmaf(+0, 0, +0) = +0 and a
 *   facing one a term >= its colour, never -0: the sum in light order is the
 *   original's, the first term needs no add to +0, and with coloured lights
 *   the sum of a lit normal is never null;
 * - the gamma mode and tables cannot change during the loop, so they are
 *   read once; the lookups select instead of branching (a guarded entry
 *   reads table entry 0..1023, then loses), with the range tests opaque to
 *   the compiler so the loads are not turned back into branches;
 * - the plain result and the base's linear values do not depend on the
 *   lights: they are formed while the facing test waits (the empty volatile
 *   asm keeps the compiler from sinking them into the branch that uses them).
 * Checked against R_LightStrength + R_LightLambert for every lit normal of
 * the grunts firefight with -DHLP_LOCAL_LIGHT_VERIFY. */
static inline __attribute__((always_inline)) uint HLP_LocalLightScreen( float sum, const uint16_t *screentable )
{
	const uint s = sum;
	uint fits;
	__asm__( "sltiu %0,%1,1024" : "=r"( fits ) : "r"( s ));
	const uint saturated = -(uint)( sum > 1023.0f );
	const uint value = ( screentable[s & 1023] & -fits ) >> 2;
	return (byte)(( value & ~saturated ) | ( 255 & saturated ));
}
static inline __attribute__((always_inline)) float HLP_LocalLightLinear( float base, const uint16_t *lineartable )
{
	const uint index = base * 1023.0f;
	uint ok;
	__asm__( "sltiu %0,%1,1024" : "=r"( ok ) : "r"( index ));
	return (float)( lineartable[index & 1023] & -ok );
}
static inline __attribute__((always_inline)) void HLP_LocalLightFast( const int NL, int first, const vec3_t *norms,
	const short *vertex, int count, const vec3_t *verts, const byte *vertbone )
{
	const uint16_t *lineartable = tr.lineargammatable, *screentable = tr.screengammatable;
	const int framecount = g_studio.framecount;
	float color[MAX_LOCALLIGHTS][3], radius2[MAX_LOCALLIGHTS];
	float (*lightvalues)[3] = g_studio.lightvalues + first;
	for( int j = 0; j < NL; j++ )
	{
		color[j][0] = g_studio.locallightcolor[j][0];
		color[j][1] = g_studio.locallightcolor[j][1];
		color[j][2] = g_studio.locallightcolor[j][2];
		radius2[j] = g_studio.locallightR2[j];
	}
	for( int i = 0; i < count; i++ )
	{
		const int v = vertex[i];
		if( v < 0 ) continue;
		const int bone = vertbone[v];
		if( unlikely( g_studio.lightage[bone] != framecount ))
		{
			for( int j = 0; j < NL; j++ )
				Matrix3x4_VectorITransform( g_studio.lighttransform[bone], g_studio.locallight[j]->origin, g_studio.lightbonepos[bone][j] );
			g_studio.lightage[bone] = framecount;
		}
		const float *p = verts[v], *n = norms[i];
		float *lv = lightvalues[i];
		float r[MAX_LOCALLIGHTS], d2[MAX_LOCALLIGHTS];
		uint lit = 0;
		for( int j = 0; j < NL; j++ )
		{
			const float *b = g_studio.lightbonepos[bone][j];
			const float x = p[0] - b[0], y = p[1] - b[1], z = p[2] - b[2];
			r[j] = -fmaf( n[2], z, fmaf( n[0], x, n[1] * y ));
			d2[j] = fmaf( z, z, fmaf( x, x, y * y ));
			lit |= (uint)( r[j] > 0.0f ) << j;
		}
		const float b0 = lv[0], b1 = lv[1], b2 = lv[2];
		uint o0 = (byte)( b0 * 255.0f ), o1 = (byte)( b1 * 255.0f ), o2 = (byte)( b2 * 255.0f );
		float l0 = HLP_LocalLightLinear( b0, lineartable ), l1 = HLP_LocalLightLinear( b1, lineartable ),
			l2 = HLP_LocalLightLinear( b2, lineartable );
		__asm__ volatile( "" : "+r"( o0 ), "+r"( o1 ), "+r"( o2 ), "+f"( l0 ), "+f"( l1 ), "+f"( l2 ));
		for( int j = 0; j < NL; j++ )
			__asm__ volatile( "" : "+f"( d2[j] ));
		if( lit )
		{
			float f0 = 0.0f, f1 = 0.0f, f2 = 0.0f;
			for( int j = 0; j < NL; j++ )
			{
				float k = 0.0f, c0 = 0.0f, c1 = 0.0f, c2 = 0.0f, rj = 0.0f;
				if( NL == 1 || ( lit & ( 1u << j )))
				{
					k = likely( d2[j] > 0.0f ) ? radius2[j] / ( d2[j] * sqrtf( d2[j] )) : 0.0001f;
					rj = r[j];
					c0 = color[j][0]; c1 = color[j][1]; c2 = color[j][2];
				}
				const float t0 = fmaf( rj, k, c0 ), t1 = fmaf( rj, k, c1 ), t2 = fmaf( rj, k, c2 );
				if( j == 0 ) { f0 = t0; f1 = t1; f2 = t2; }
				else { f0 = f0 + t0; f1 = f1 + t1; f2 = f2 + t2; }
			}
			o0 = HLP_LocalLightScreen( f0 + l0, screentable );
			o1 = HLP_LocalLightScreen( f1 + l1, screentable );
			o2 = HLP_LocalLightScreen( f2 + l2, screentable );
		}
		lv[0] = o0 * ( 1.0f / 255.0f );
		lv[1] = o1 * ( 1.0f / 255.0f );
		lv[2] = o2 * ( 1.0f / 255.0f );
	}
}
/* The original per-normal flash light. */
static void HLP_LocalLightSlow( int first, const vec3_t *norms, const short *vertex, int count,
	const vec3_t *verts, const byte *vertbone )
{
	vec4_t at[MAX_LOCALLIGHTS];
	int last = -1;
	for( int i = 0; i < count; i++ )
	{
		if( vertex[i] < 0 ) continue;
		if( vertex[i] != last )
		{
			last = vertex[i];
			R_LightStrength( vertbone[last], (float *)verts[last], at );
		}
		byte out[4];
		R_LightLambert( at, norms[i], g_studio.lightvalues[first+i], out );
		VectorScale( out, 1.0f / 255.0f, g_studio.lightvalues[first+i] );
	}
}
#ifdef HLP_LOCAL_LIGHT_VERIFY
static unsigned hlp_local_light_checks, hlp_local_light_errors, hlp_local_light_printed;
static float hlp_local_light_base[8192][3];
static void HLP_LocalLightVerify( int first, const vec3_t *norms, const short *vertex, int count,
	const vec3_t *verts, const byte *vertbone )
{
	for( int i = 0; i < count; i++ )
	{
		const int v = vertex[i];
		if( v < 0 ) continue;
		vec4_t at[MAX_LOCALLIGHTS];
		byte ref[4];
		R_LightStrength( vertbone[v], (float *)verts[v], at );
		R_LightLambert( at, norms[i], hlp_local_light_base[i], ref );
		const float *lv = g_studio.lightvalues[first + i];
		hlp_local_light_checks++;
		if( lv[0] != ref[0] * ( 1.0f / 255.0f ) || lv[1] != ref[1] * ( 1.0f / 255.0f ) || lv[2] != ref[2] * ( 1.0f / 255.0f ))
			hlp_local_light_errors++;
	}
	if(( hlp_local_light_checks >> 14 ) != ( hlp_local_light_printed >> 14 ))
	{
		hlp_local_light_printed = hlp_local_light_checks;
		gEngfuncs.Con_Printf( "HLP_LOCAL_LIGHT_VERIFY checks %u errors %u\n", hlp_local_light_checks, hlp_local_light_errors );
	}
}
#endif
static void HLP_LocalLightApply( int first, const vec3_t *norms, const short *vertex, int count,
	const vec3_t *verts, const byte *vertbone )
{
	const int nl = g_studio.numlocallights;
	int coloured = 1;
	for( int j = 0; j < nl; j++ )
		coloured &= ( g_studio.locallightcolor[j][0] | g_studio.locallightcolor[j][1] | g_studio.locallightcolor[j][2] ) > 0;
	if( tr.fFlipViewModel || FBitSet( gp_host->features, ENGINE_LINEAR_GAMMA_SPACE ) || !coloured || nl < 1 || nl > MAX_LOCALLIGHTS )
	{
		HLP_LocalLightSlow( first, norms, vertex, count, verts, vertbone );
		return;
	}
#ifdef HLP_LOCAL_LIGHT_VERIFY
	const int verify = count <= 8192;
	for( int i = 0; verify && i < count; i++ ) VectorCopy( g_studio.lightvalues[first + i], hlp_local_light_base[i] );
#endif
	switch( nl )
	{
	case 1: HLP_LocalLightFast( 1, first, norms, vertex, count, verts, vertbone ); break;
	case 2: HLP_LocalLightFast( 2, first, norms, vertex, count, verts, vertbone ); break;
	case 3: HLP_LocalLightFast( 3, first, norms, vertex, count, verts, vertbone ); break;
	default: HLP_LocalLightFast( MAX_LOCALLIGHTS, first, norms, vertex, count, verts, vertbone ); break;
	}
#ifdef HLP_LOCAL_LIGHT_VERIFY
	if( verify ) HLP_LocalLightVerify( first, norms, vertex, count, verts, vertbone );
#endif
}
/* The first vertex of each normal is model data: keep the scan's result per
 * command stream (as the stream check does, same key and lifetime) instead of
 * walking every corner of a lit mesh at each draw. */
#define HLP_LL_MAP_SETS 32u
#define HLP_LL_MAP_WAYS 4u
static struct {
	const void *header;
	const short *commands;
	unsigned length, age;
	int first, count, numverts;
	short *map;
} hlp_ll_maps[HLP_LL_MAP_SETS * HLP_LL_MAP_WAYS];
static unsigned hlp_ll_maps_age;
static void HLP_LocalLightMapsReset( void )
{
	for( unsigned i = 0; i < HLP_LL_MAP_SETS * HLP_LL_MAP_WAYS; i++ )
		free( hlp_ll_maps[i].map );
	memset( hlp_ll_maps, 0, sizeof( hlp_ll_maps ));
	hlp_ll_maps_age = 0;
}
static void HLP_LocalLightScan( short *vertex, const short *p, int first, int count )
{
	for( int i = 0; i < count; i++ ) vertex[i] = -1;
	for( int n; ( n = *p++ ) != 0; )
		for( n = abs( n ); n > 0; n--, p += 4 )
		{
			const uint at = (uint)( p[1] - first );
			if( at < (uint)count && vertex[at] < 0 && (uint)p[0] < (uint)m_pSubModel->numverts )
				vertex[at] = p[0];
		}
}
static const short *HLP_LocalLightMap( const short *commands, int first, int count )
{
	const unsigned set = ((( uintptr_t )commands >> 3 ) * 2654435761u ) % HLP_LL_MAP_SETS;
	unsigned best = set * HLP_LL_MAP_WAYS;
	for( unsigned i = best; i < ( set + 1 ) * HLP_LL_MAP_WAYS; i++ )
	{
		if( hlp_ll_maps[i].commands == commands && hlp_ll_maps[i].header == m_pStudioHeader &&
			hlp_ll_maps[i].length == (unsigned)m_pStudioHeader->length && hlp_ll_maps[i].first == first &&
			hlp_ll_maps[i].count == count && hlp_ll_maps[i].numverts == m_pSubModel->numverts && hlp_ll_maps[i].map )
		{
			hlp_ll_maps[i].age = ++hlp_ll_maps_age;
			return hlp_ll_maps[i].map;
		}
		if( !hlp_ll_maps[i].map || hlp_ll_maps[i].age < hlp_ll_maps[best].age )
			best = i;
	}
	hlp_studio_commands_reset = HLP_LocalLightMapsReset;
	short *map = hlp_ll_maps[best].count >= count ? hlp_ll_maps[best].map : NULL;
	if( !map )
	{
		free( hlp_ll_maps[best].map );
		memset( &hlp_ll_maps[best], 0, sizeof( hlp_ll_maps[best] ));
		map = malloc( Q_max( count, 1 ) * sizeof( *map ));
		if( !map ) return NULL;
	}
	HLP_LocalLightScan( map, commands, first, count );
	hlp_ll_maps[best].header = m_pStudioHeader;
	hlp_ll_maps[best].commands = commands;
	hlp_ll_maps[best].length = m_pStudioHeader->length;
	hlp_ll_maps[best].first = first;
	hlp_ll_maps[best].count = count;
	hlp_ll_maps[best].numverts = m_pSubModel->numverts;
	hlp_ll_maps[best].map = map;
	hlp_ll_maps[best].age = ++hlp_ll_maps_age;
	return map;
}
static void HLP_LocalLightNormals( int first, const vec3_t *norms, const mstudiomesh_t *mesh )
{
	if( hlp_local_lights <= 0 ) return;
	const int count = mesh->numnorms;
	const vec3_t *verts = (const vec3_t *)((const byte *)m_pStudioHeader + m_pSubModel->vertindex );
	const byte *vertbone = (const byte *)m_pStudioHeader + m_pSubModel->vertinfoindex;
	const short *p = (const short *)((const byte *)m_pStudioHeader + mesh->triindex );
	if( !HLP_StudioArrayScratch( p )) return; /* checks the stream, once per model */
	const short *vertex = HLP_LocalLightMap( p, first, count );
	if( !vertex )
	{
		/* only the glow shell uses the normal table otherwise */
		short *scratch = (short *)( g_studio.normaltable + first );
		HLP_LocalLightScan( scratch, p, first, count );
		vertex = scratch;
	}
	g_studio.numlocallights = hlp_local_lights;
	HLP_LocalLightApply( first, norms, vertex, count, verts, vertbone );
	g_studio.numlocallights = 0;
}
