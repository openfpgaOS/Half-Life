#!/usr/bin/env python3
"""Build a static Pocket Xash3D engine without modifying the upstream checkout."""
import argparse
import ast
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sdk_modules
import float_math_overlay
import physics_overlay
import algorithms_overlay
import client_work_overlay
import unused_work_overlay
import simulation_overlay

HLP_STUDIO_LIGHT_CACHE = r"""    /* Every input of the fast per-normal light loop: colour, ambient, shade,
     * gamma mode, each mesh's fullbright/flat flags and each bone's light
     * vector. On a repeat the light of the previous draw with these inputs is
     * lent for this draw; otherwise this draw lights that buffer, unless the
     * cache declines. Local lights and the other loops are never reused. */
    int hlp_light_hit=0,hlp_chrome_hit=0;
    if(hlp_light_lend.scratch){g_studio.lightvalues=hlp_light_lend.scratch;hlp_light_lend.scratch=NULL;HLP_GL_StudioLightReturn();}
    /* Far models may reuse the previous frame's light, local lights included
     * (gl_pocket_lightlod, pocket_studio_stream.inc). */
    const int hlp_light_lod=HLP_GL_StudioLightLOD(RI.currententity->index,tr.framecount,
        g_studio.numlocallights>0||hlp_local_lights>0);
    if(RI.currententity->curstate.rendermode!=kRenderTransAdd&&!(m_pStudioHeader->flags&STUDIO_HAS_BONEWEIGHTS)&&
       ((!g_studio.numlocallights&&hlp_local_lights<=0)||hlp_light_lod)&&m_pSubModel->nummesh<=256){
        uint32_t key[8+256/16];
        unsigned n=0,bits=0,chromes=0;int normals=0;
        uint16_t chrome[32][2];
        memcpy(key,g_studio.lightcolor,12);n=3;
        memcpy(key+n++,&g_studio.ambientlight,4);memcpy(key+n++,&g_studio.shadelight,4);
        key[n++]=!!(gp_host->features&ENGINE_LINEAR_GAMMA_SPACE);key[n++]=m_pSubModel->nummesh;
        for(int j=0;j<m_pSubModel->nummesh;j++){
            const int flags=ptexture[pskinref[pmesh[j].skinref]].flags|g_nForceFaceFlags;
            bits|=(unsigned)(!!(flags&STUDIO_NF_FULLBRIGHT)|(!!(flags&STUDIO_NF_FLATSHADE)<<1))<<(2*(j&15));
            if((j&15)==15||j+1==m_pSubModel->nummesh){key[n++]=bits;bits=0;}
            if((flags&STUDIO_NF_CHROME)&&chromes<=32){
                if(chromes<32){chrome[chromes][0]=normals;chrome[chromes][1]=pmesh[j].numnorms;}
                chromes++;
            }
            normals+=pmesh[j].numnorms;
        }
        /* The loop must light every normal once. */
        if(normals==numnorms&&chromes<=32&&m_pStudioHeader->numbones>0&&m_pStudioHeader->numbones<=MAXSTUDIOBONES){
            float *light=HLP_GL_StudioLightCache(RI.currententity,m_pStudioHeader,m_pSubModel,pnormbone,key,n,
                g_studio.blightvec[0],m_pStudioHeader->numbones,
                (gp_host->features&ENGINE_LINEAR_GAMMA_SPACE)?NULL:tr.lightgammatable,
                (const uint16_t (*)[2])chrome,chromes,numnorms,&hlp_light_hit);
            if(light){
                hlp_light_lend.scratch=g_studio.lightvalues;g_studio.lightvalues=(vec3_t *)light;
                if(chromes)hlp_chrome_hit=HLP_GL_StudioChromeCache(pnormbone,g_studio.chrome_origin,RI.vright,
                    g_studio.lighttransform[0][0],g_studio.chrome[0],g_studio.chromeage,g_studio.framecount,
                    g_studio.chromeup[0],g_studio.chromeright[0]);
            }
        }
    }
"""
HLP_TRANS_SORT = r"""typedef struct { cl_entity_t *ent; float dist; int rank; } hlp_trans_key_t;
/* A sprite that R_DrawSpriteModel would cull (R_SpriteOccluded) with no
 * effect on anything: not a glow sprite (occlusion test), not following a
 * parent attachment (computed while drawing the parent), and a render
 * effect for which CL_FxBlend changes no state. The sort has just brought
 * its fields into the cache; the draw loop then need not touch it again. */
qboolean HLP_CullSpriteModel( cl_entity_t *e, vec3_t origin );
extern cl_entity_t *hlp_sprite_unculled;
/* 0: draw as usual; 1: culled; 2: not culled (R_DrawSpriteModel need not
 * test it again). */
static byte HLP_TransSkip( cl_entity_t *e )
{
	const model_t *model = e->model;
	if( !model || model->type != mod_sprite || FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ) ||
		e->curstate.rendermode == kRenderGlow )
		return 0;
	switch( e->curstate.renderfx )
	{
	case kRenderFxFadeSlow: case kRenderFxFadeFast: case kRenderFxSolidSlow: case kRenderFxSolidFast:
	case kRenderFxDistort: case kRenderFxHologram:
		return 0;
	}
	if( e->curstate.movetype == MOVETYPE_FOLLOW && e->curstate.aiment > 0 )
		return 0;
	return HLP_CullSpriteModel( e, e->origin ) ? 1 : 2;
}
/* Valid for the sorted list of the scene that counted tr.framecount. */
static byte hlp_trans_skip[MAX_VISIBLE_PACKET];
static uint hlp_trans_skip_count;
static int hlp_trans_skip_frame;
static cl_entity_t **hlp_trans_skip_list;
/* A culled sprite is passed over unless it is the last entity: the next
 * one sets RI.currententity, RI.currentmodel and tr.blend again first. */
static inline int HLP_TransCull( int i )
{
	return (uint)i < hlp_trans_skip_count && hlp_trans_skip_frame == tr.framecount &&
		hlp_trans_skip_list == tr.draw_list->trans_entities ? hlp_trans_skip[i] : 0;
}
static inline qboolean HLP_TransSkipped( int i )
{
	return i + 1 < tr.draw_list->num_trans_entities && HLP_TransCull( i ) == 1;
}
static float HLP_TransEntityDistance( cl_entity_t *ent, int rendermode )
{
	/* The rounding of R_TransEntityCompare as compiled (fused multiply-adds
	 * for the average+origin and the dot product, x first), written out so
	 * the precomputed key is bit-identical to the value compared before. */
	if( ent->model->type != mod_brush || rendermode != kRenderTransAlpha )
	{
		float v[3];
		for( int k = 0; k < 3; k++ )
		{
			float org = __builtin_fmaf( ent->model->mins[k] + ent->model->maxs[k], 0.5f, ent->origin[k] );
			v[k] = RI.rvp.vieworigin[k] - org;
		}
		return __builtin_fmaf( v[2], v[2], __builtin_fmaf( v[1], v[1], v[0] * v[0] ));
	}
	return 1000000000;
}
static int R_RankForRenderMode( int rendermode );
/* A glow sprite is drawn only if its centre projects into the viewport
 * (R_SpriteOccluded). Those outside the side planes are dropped before the
 * sort: the tau cannon alone leaves a hundred behind the player. */
static inline qboolean HLP_GlowOffscreen( const cl_entity_t *e )
{
	return e->model && e->model->type == mod_sprite && e->curstate.rendermode == kRenderGlow && e->curstate.aiment <= 0 &&
		( e->curstate.renderfx == kRenderFxNone || e->curstate.renderfx == kRenderFxNoDissipation ) &&
		FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) &&
		GL_FrustumCullSphere( &RI.frustum, e->origin, 1.0f, BIT( FRUSTUM_LEFT )|BIT( FRUSTUM_RIGHT )|BIT( FRUSTUM_BOTTOM )|BIT( FRUSTUM_TOP ));
}
/* Farthest first, then by rank; list order decides between equal ones. */
static inline qboolean HLP_TransBefore( const hlp_trans_key_t *a, const hlp_trans_key_t *b )
{
	return a->dist > b->dist || ( a->dist == b->dist && a->rank < b->rank );
}
#include "pocket_tent_rest.inc"
static uint HLP_SortTransEntities( cl_entity_t **list, uint total )
{
	static hlp_trans_key_t keys[MAX_VISIBLE_PACKET];
	static word order[2][MAX_VISIBLE_PACKET];
	static byte skip[MAX_VISIBLE_PACKET];
	uint count = 0;
	/* A culled sprite only matters if it is the last of all: it then leaves
	 * RI.currententity, RI.currentmodel and tr.blend behind. Of these the
	 * last one in the order below is kept, and compared with the last of the
	 * others after the sort. A fight leaves hundreds of blood drops behind
	 * the player. */
	hlp_trans_key_t last = { NULL };
	uint last_at = 0;
	const uint notes = hlp_noted_list == tr.draw_list && !FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ) ? hlp_noted_count : 0;
	uint note = 0;
	hlp_noted_count = 0; /* their places are lost with the sort */
	hlp_trans_skip_count = 0;
	if( total > MAX_VISIBLE_PACKET ) return total;
	for( uint i = 0; i < total; i++ )
	{
		hlp_trans_key_t *const key = &keys[count];
		byte culled;
		if( note < notes && hlp_noted[note].at == i )
		{
			/* the same answers without the entity */
			const hlp_noted_sprite *const q = &hlp_noted[note++];
			culled = HLP_NotedCulled( q ) ? 1 : 2;
			key->dist = HLP_NotedDistance( q );
			key->rank = R_RankForRenderMode( q->rendermode );
#ifdef HLP_CHECK_WORK
			if( HLP_GlowOffscreen( list[i] ) || culled != HLP_TransSkip( list[i] ) || q->rendermode != R_GetEntityRenderMode( list[i] ) ||
				key->dist != HLP_TransEntityDistance( list[i], q->rendermode ))
				gEngfuncs.Con_Printf( "HLP_CHECK_WORK noted sprite %u differs\n", i );
#endif
		}
		else
		{
			if( HLP_GlowOffscreen( list[i] )) continue;
			culled = HLP_TransSkip( list[i] );
			int rendermode = R_GetEntityRenderMode( list[i] );
			key->dist = HLP_TransEntityDistance( list[i], rendermode );
			key->rank = R_RankForRenderMode( rendermode );
		}
		key->ent = list[i];
		if( culled == 1 )
		{
			if( !last.ent || !HLP_TransBefore( key, &last ))
			{
				last = *key;
				last_at = count;
			}
			continue;
		}
		skip[count] = culled;
		order[0][count] = count;
		count++;
	}
	/* Merge sort of indices: farthest first, then by rank, else list order. */
	word *from = order[0], *to = order[1];
	for( uint run = 1; run < count; run *= 2 )
	{
		for( uint start = 0; start < count; start += 2 * run )
		{
			uint a = start, m = Q_min( start + run, count ), b = m, e = Q_min( start + 2 * run, count );
			for( uint o = start; o < e; o++ )
			{
				const hlp_trans_key_t *ka = &keys[from[a]], *kb = &keys[from[b]];
				if( b >= e || ( a < m && !HLP_TransBefore( kb, ka )))
					to[o] = from[a++];
				else to[o] = from[b++];
			}
		}
		word *swap = from; from = to; to = swap;
	}
	for( uint i = 0; i < count; i++ )
	{
		list[i] = keys[from[i]].ent;
		hlp_trans_skip[i] = skip[from[i]];
	}
	/* 'last' stood in the list behind the first 'last_at' of the others. */
	if( last.ent && ( !count || HLP_TransBefore( &keys[from[count - 1]], &last ) ||
		( from[count - 1] < last_at && !HLP_TransBefore( &last, &keys[from[count - 1]] ))))
	{
		list[count] = last.ent;
		hlp_trans_skip[count++] = 1;
	}
	hlp_trans_skip_count = count;
	hlp_trans_skip_frame = tr.framecount;
	hlp_trans_skip_list = list;
	return count;
}
"""
from entity_index import instrument as instrument_entity_stores

from build_hlsdk import ROOT, cxx_header_flags, size_flags, namespace_module, repository_info, run, write_changed
from build_hlsdk import pgo_arguments, pgo_options, prefix_flags, module_pgo_flags


HLP_FAR_LIGHT = r"""/* Pocket trade-off (not exact): reuse the floor light sample of a distant
 * studio model. Beyond r_pocket_farlight units from the view origin, the
 * light walk result (colour, direction, lightspot, lightvec) of the last
 * fresh evaluation is reused for up to r_pocket_farlight_frames rendered
 * frames, while the model stays within r_pocket_farlight_move units of
 * where it was sampled.
 * Dynamic lights, the light multiplier and everything after the walk still
 * run every frame. Animated lightstyles on distant models lag by at most
 * that many frames. r_pocket_farlight 0 restores the exact path. */
typedef struct
{
	const cl_entity_t *ent;
	const model_t *model;
	vec3_t origin, lightspot, lightvec, lightdir;
	colorVec light;
	unsigned frame;
	int flags;
} hlp_farlight_t;
static hlp_farlight_t hlp_farlight[256];
static const cl_entity_t *hlp_farlight_key[256]; /* the entities again, close together for the search */
CVAR_DEFINE_AUTO( r_pocket_nearlight, "24", FCVAR_ARCHIVE, "nearby debris, gibs and pickups reuse their floor light until they moved this far (0: exact)" );
CVAR_DEFINE_AUTO( r_pocket_farlight, "512", FCVAR_ARCHIVE, "reuse the floor light of studio models farther than this (0: exact)" );
CVAR_DEFINE_AUTO( r_pocket_farlight_frames, "4", FCVAR_ARCHIVE, "frames a distant model's floor light is reused" );
CVAR_DEFINE_AUTO( r_pocket_farlight_move, "128", FCVAR_ARCHIVE, "a distant model moved farther than this samples its floor light again" );
static const void *hlp_farlight_world;
static double hlp_farlight_time = -1.0;
static unsigned hlp_farlight_frame;
static unsigned hlp_farlight_hits, hlp_farlight_misses;
static int HLP_FarLight( const cl_entity_t *ent, vec3_t lightspot, vec3_t lightvec, vec3_t lightdir, colorVec *light, int *slot )
{
	*slot = -1;
	if( r_pocket_farlight.value <= 0.0f || !ent->model || ent->model->type != mod_studio )
		return 0;
	if( gp_cl->models[1] != hlp_farlight_world )
	{
		memset( hlp_farlight, 0, sizeof( hlp_farlight ));
		memset( hlp_farlight_key, 0, sizeof( hlp_farlight_key ));
		hlp_farlight_world = gp_cl->models[1];
	}
	if( gp_cl->time != hlp_farlight_time )
	{
		hlp_farlight_time = gp_cl->time;
		hlp_farlight_frame++;
	}
	vec3_t d;
	VectorSubtract( ent->origin, gpGlobals->vieworg, d );
	float range = r_pocket_farlight.value;
	const int near_view = DotProduct( d, d ) <= range * range;
	/* Nearby, only small loose things: debris, casings, gibs, pickups. */
	if( near_view && ( r_pocket_nearlight.value <= 0.0f || ent == (const cl_entity_t *)gEngfuncs.EngineGetParm( PARM_GET_VIEWENT_PTR, 0 ) || ent->player ||
		( ent->index > 0 && ent->curstate.movetype != MOVETYPE_BOUNCE && ent->curstate.movetype != MOVETYPE_TOSS )))
		return 0;
	/* Placement must not depend on addresses, or any change in heap layout
	 * changes which models reuse their light. Networked entities use 32
	 * sets of 4 ways chosen by entity index; temporary entities (index 0:
	 * gibs, debris) share one 128-way set. Within a set: the slot of this
	 * entity, else the stalest way (lowest slot on ties). */
	unsigned set = ent->index > 0 ? ((unsigned)ent->index & 31u ) * 4u : 128u;
	unsigned ways = ent->index > 0 ? 4u : 128u;
	hlp_farlight_t *c = NULL;
	unsigned victim = set;
	for( unsigned w = set; w < set + ways; w++ )
		if( hlp_farlight_key[w] == ent ) { c = &hlp_farlight[w]; victim = w; break; }
	for( unsigned w = set; !c && w < set + ways; w++ )
	{
		if( hlp_farlight_frame - hlp_farlight[w].frame > hlp_farlight_frame - hlp_farlight[victim].frame || !hlp_farlight[w].ent )
			victim = w;
	}
	int flags = FBitSet( ent->curstate.effects, EF_INVLIGHT ) ? 1 : 0;
	*slot = (int)victim;
	if( !c )
	{
		hlp_farlight_misses++;
		return 0;
	}
	unsigned age = hlp_farlight_frame - c->frame;
	vec3_t m;
	VectorSubtract( ent->origin, c->origin, m );
	const float moved = DotProduct( m, m );
	/* A piece at rest only misses lamps that change: twice the frames. */
	const unsigned frames = (unsigned)r_pocket_farlight_frames.value << ( near_view && moved == 0.0f );
	if( c->model != ent->model || c->flags != flags || age >= frames )
	{
		hlp_farlight_misses++;
		return 0;
	}
	const float move = near_view ? r_pocket_nearlight.value : r_pocket_farlight_move.value;
	if( moved > move * move )
	{
		hlp_farlight_misses++;
		return 0;
	}
	if( lightspot ) VectorCopy( c->lightspot, lightspot );
	if( lightvec ) VectorCopy( c->lightvec, lightvec );
	VectorCopy( c->lightdir, lightdir );
	*light = c->light;
	hlp_farlight_hits++;
	return 1;
}
static void HLP_FarLightStore( int slot, const cl_entity_t *ent, const vec3_t lightspot, const vec3_t lightvec, const vec3_t lightdir, const colorVec *light )
{
	hlp_farlight_t *c = &hlp_farlight[slot];
	/* Pieces of one explosion start together: spread when they sample again. */
	const unsigned early = c->ent != ent && ent->index <= 0 ? (unsigned)slot & 3u : 0u;
	hlp_farlight_key[slot] = c->ent = ent;
	c->model = ent->model;
	c->flags = FBitSet( ent->curstate.effects, EF_INVLIGHT ) ? 1 : 0;
	c->frame = hlp_farlight_frame - early;
	VectorCopy( ent->origin, c->origin );
	if( lightspot ) VectorCopy( lightspot, c->lightspot ); else VectorClear( c->lightspot );
	if( lightvec ) VectorCopy( lightvec, c->lightvec ); else VectorClear( c->lightvec );
	VectorCopy( lightdir, c->lightdir );
	c->light = *light;
}
"""
HLP_LIGHT_BOUNDS = r"""/* Brush-model rejection for R_RecursiveLightPoint. The walk can report a
 * hit only at a point mid (on the crossed node's plane, between start and
 * end up to rounding) whose lightmap coordinates fall in a surface's
 * [lightmapmins, lightmapmins + lightextents] rectangle. For every surface
 * reachable from the model's root node that region of the node plane is a
 * parallelogram; its corners are solved (well-conditioned bases only) with
 * one texel and one unit of slack, and the union is grown by two more units. A segment
 * whose bounding box misses that box cannot hit, so the walk would return
 * false with a zero colour: return that directly. The world model and any
 * model with a degenerate surface basis are always walked. */
#define HLP_LBOX_SIZE 512
typedef struct { const model_t *model; float lo[3], hi[3]; int state; } hlp_lbox_t; /* 1 bounded, 2 always walk */
static hlp_lbox_t hlp_lbox[HLP_LBOX_SIZE];
static const void *hlp_lbox_epoch[3];
static cvar_t *hlp_lbox_cvar;
static int hlp_lbox_on;
/* Per physent slot: the model last seen there and its box entry. */
static const model_t *hlp_lpe_model[MAX_PHYSENTS];
static const hlp_lbox_t *hlp_lpe_box[MAX_PHYSENTS];
void HLP_LightCacheReset( void )
{
	memset( hlp_lbox, 0, sizeof( hlp_lbox ));
	memset( hlp_lpe_model, 0, sizeof( hlp_lpe_model ));
	hlp_lbox_epoch[0] = hlp_lbox_epoch[1] = hlp_lbox_epoch[2] = NULL;
}
static void hlp_lbox_check_epoch( void )
{
	const model_t *world = gp_cl->models[1];
	const void *e0 = world, *e1 = world ? (const void *)world->lightdata : NULL, *e2 = world ? (const void *)world->surfaces : NULL;
	if( !hlp_lbox_cvar ) hlp_lbox_cvar = gEngfuncs.Cvar_Get( "gl_pocket_lightbounds", "1", 0, "skip light walks that cannot reach a brush model" );
	hlp_lbox_on = hlp_lbox_cvar->value != 0.0f;
	if( e0 != hlp_lbox_epoch[0] || e1 != hlp_lbox_epoch[1] || e2 != hlp_lbox_epoch[2] )
	{
		memset( hlp_lbox, 0, sizeof( hlp_lbox ));
		memset( hlp_lpe_model, 0, sizeof( hlp_lpe_model ));
		hlp_lbox_epoch[0] = e0; hlp_lbox_epoch[1] = e1; hlp_lbox_epoch[2] = e2;
	}
}
static int hlp_lbox_surface( const mplane_t *plane, const msurface_t *surf, float lo[3], float hi[3] )
{
	/* Single precision (hardware) with a well-conditioned basis only:
	 * |det| >= 0.05 |a||b| (n is unit) keeps the corner error near
	 * 1e-6 * |coordinate|, far inside the slack added by the caller. */
	const mextrasurf_t *info = surf->info;
	const float m[3][3] = {
		{ info->lmvecs[0][0], info->lmvecs[0][1], info->lmvecs[0][2] },
		{ info->lmvecs[1][0], info->lmvecs[1][1], info->lmvecs[1][2] },
		{ plane->normal[0], plane->normal[1], plane->normal[2] } };
	const float c00 = m[1][1]*m[2][2]-m[1][2]*m[2][1], c01 = m[1][2]*m[2][0]-m[1][0]*m[2][2], c02 = m[1][0]*m[2][1]-m[1][1]*m[2][0];
	const float det = m[0][0]*c00 + m[0][1]*c01 + m[0][2]*c02;
	const float la2 = m[0][0]*m[0][0]+m[0][1]*m[0][1]+m[0][2]*m[0][2];
	const float lb2 = m[1][0]*m[1][0]+m[1][1]*m[1][1]+m[1][2]*m[1][2];
	if( !( la2 > 0.0f ) || !( lb2 > 0.0f ) || !( det * det > 0.0025f * la2 * lb2 ) || !isfinite( det ))
		return 0;
	const float r = 1.0f / det;
	const float inv[3][3] = {
		{ c00 * r, ( m[0][2]*m[2][1]-m[0][1]*m[2][2] ) * r, ( m[0][1]*m[1][2]-m[0][2]*m[1][1] ) * r },
		{ c01 * r, ( m[0][0]*m[2][2]-m[0][2]*m[2][0] ) * r, ( m[0][2]*m[1][0]-m[0][0]*m[1][2] ) * r },
		{ c02 * r, ( m[0][1]*m[2][0]-m[0][0]*m[2][1] ) * r, ( m[0][0]*m[1][1]-m[0][1]*m[1][0] ) * r } };
	const float s0 = info->lightmapmins[0] - 1.0f - info->lmvecs[0][3], s1 = info->lightmapmins[0] + info->lightextents[0] + 1.0f - info->lmvecs[0][3];
	const float t0 = info->lightmapmins[1] - 1.0f - info->lmvecs[1][3], t1 = info->lightmapmins[1] + info->lightextents[1] + 1.0f - info->lmvecs[1][3];
	const float w0 = plane->dist - 1.0f, w1 = plane->dist + 1.0f;
	for( int c = 0; c < 8; c++ )
	{
		const float rr[3] = { c & 1 ? s1 : s0, c & 2 ? t1 : t0, c & 4 ? w1 : w0 };
		for( int j = 0; j < 3; j++ )
		{
			const float v = inv[j][0]*rr[0] + inv[j][1]*rr[1] + inv[j][2]*rr[2];
			if( !isfinite( v )) return 0;
			if( v < lo[j] ) lo[j] = v;
			if( v > hi[j] ) hi[j] = v;
		}
	}
	return 1;
}
static int hlp_lbox_node( const model_t *model, const mnode_t *node, float lo[3], float hi[3], int depth )
{
	while( node && node->contents >= 0 )
	{
		if( depth > 4096 ) return 0;
		const int first = node_firstsurface( node, model ), num = node_numsurfaces( node, model );
		for( int i = 0; i < num; i++ )
		{
			const msurface_t *surf = &model->surfaces[first + i];
			if( FBitSet( surf->flags, SURF_DRAWTILED ))
				continue;
			if( !hlp_lbox_surface( node->plane, surf, lo, hi ))
				return 0;
		}
		if( !hlp_lbox_node( model, node_child( node, 0, model ), lo, hi, depth + 1 ))
			return 0;
		node = node_child( node, 1, model );
		depth++;
	}
	return 1;
}
static const hlp_lbox_t *hlp_lbox_get( const model_t *model, const mnode_t *root )
{
	uint32_t h = ((uint32_t)(uintptr_t)model * 0x9E3779B1u ) >> 7;
	for( int probe = 0; probe < HLP_LBOX_SIZE; probe++ )
	{
		hlp_lbox_t *e = &hlp_lbox[( h + probe ) & ( HLP_LBOX_SIZE - 1 )];
		if( e->state && e->model == model )
			return e;
		if( !e->state )
		{
			float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
			e->model = model;
			e->state = 2;
			if( hlp_lbox_node( model, root, lo, hi, 0 ))
			{
				int ok = 1;
				for( int j = 0; j < 3; j++ )
				{
					if( !( lo[j] <= hi[j] )) { lo[j] = hi[j] = 0.0f; } /* no testable surface: empty box */
					/* two units plus a relative term for the float solve */
					const float l = lo[j] - 2.0f - 1e-4f * fabsf( lo[j] ), u = hi[j] + 2.0f + 1e-4f * fabsf( hi[j] );
					if( !( fabsf( l ) < 1e7f && fabsf( u ) < 1e7f )) ok = 0;
					e->lo[j] = l; e->hi[j] = u;
				}
				if( ok ) e->state = 1;
			}
			return e;
		}
	}
	return NULL;
}
static qboolean HLP_LightWalk( int slot, model_t *model, mnode_t *pnodes, colorVec *cv, const vec3_t start, const vec3_t end )
{
	if( hlp_lbox_on && model != gp_cl->models[1] && (unsigned)slot < MAX_PHYSENTS )
	{
		const hlp_lbox_t *b;
		if( hlp_lpe_model[slot] == model )
			b = hlp_lpe_box[slot];
		else
		{
			b = hlp_lbox_get( model, pnodes );
			hlp_lpe_model[slot] = model;
			hlp_lpe_box[slot] = b;
		}
		if( b && b->state == 1 && isfinite( start[0] ) && isfinite( start[1] ) && isfinite( start[2] ) &&
			isfinite( end[0] ) && isfinite( end[1] ) && isfinite( end[2] ))
		{
			int miss = 0;
			for( int j = 0; j < 3; j++ )
			{
				const float smin = start[j] < end[j] ? start[j] : end[j];
				const float smax = start[j] < end[j] ? end[j] : start[j];
				miss |= ( smin > b->hi[j] ) | ( smax < b->lo[j] );
			}
			if( miss )
			{
				cv->r = cv->g = cv->b = cv->a = 0;
				return false;
			}
		}
	}
	return R_RecursiveLightPoint( model, pnodes, 0.0f, 1.0f, cv, start, end );
}
"""

class Overlay:
    def __init__(self, source, output):
        self.source, self.output, self.files, self.diffs = source, output, {}, []

    def amend(self, name, replacements):
        """Patch a file once more, on top of what earlier patches made of it."""
        self.patch(name, [((self.source / name).read_text(), self.files[name].read_text())] * (name in self.files) + replacements)

    def patch(self, name, replacements):
        original = (self.source / name).read_text()
        if name in self.files and replacements[0][0] != original:
            raise ValueError(f"{name} is patched already; a second patch() would undo the first, use amend()")
        changed = original
        for before, after in replacements:
            if before not in changed:
                raise ValueError(f"Upstream changed; review patch for {name}: {before!r}")
            changed = changed.replace(before, after)
        dest = self.output / "overlay" / name
        write_changed(dest, changed)
        self.files[name] = dest
        self.diffs += difflib.unified_diff(original.splitlines(True), changed.splitlines(True),
                                         fromfile="a/" + name, tofile="b/" + name)
        return dest

    def path(self, path):
        # Quoted client.h includes first search beside their C file. Compile
        # those sibling units in the overlay too, so every unit sees the same
        # client-state layout (adding -I alone would mix incompatible layouts).
        if (path.parent == self.source / "engine/client" or
            ("public/xash3d_mathlib.h" in self.files and path.parent == self.source / "public") or
            ("ref/gl/gl_local.h" in self.files and path.parent == self.source / "ref/gl")) and path.suffix in (".c", ".cpp"):
            name = str(path.relative_to(self.source))
            if name not in self.files:
                dest = self.output / "overlay" / name
                write_changed(dest, path.read_text())
                self.files[name] = dest
        return self.files.get(str(path.relative_to(self.source)), path)


def configure(source, output, renderer="soft"):
    overlay = Overlay(source, output)
    overlay.patch("public/xash3d_mathlib.h", [
        ("static inline void SinCos( float radians, float *sine, float *cosine )", "void HLP_DegSinCos(float,float *,float *);\nstatic inline void SinCos( float radians, float *sine, float *cosine )"),
        *[(f"SinCos( DEG2RAD( angles[{axis}] ), &s{letter}, &c{letter} );",
           f"HLP_DegSinCos( angles[{axis}], &s{letter}, &c{letter} );")
          for axis,letter in (("YAW","y"),("PITCH","p"),("ROLL","r"))]])
    matrix=(source/"public/matrixlib.c").read_text()
    matrix_fast,count=re.subn(r"angle = (angles\[\w+\]) \* \(M_PI2 / 360\.0f\);\s*SinCos\( angle, (&s\w), (&c\w) \);",
        r"HLP_DegSinCos( \1, \2, \3 );",matrix)
    if count!=12:raise ValueError("Review matrix degree conversion cache")
    matrix_fast=matrix_fast.replace("float angle, ","float ")
    overlay.patch("public/matrixlib.c",[(matrix,matrix_fast)])
    overlay.patch("public/xash3d_mathlib.c",[
        ('void R_StudioCalcBones(', '#include "pocket_bone_quaternion.h"\nvoid R_StudioCalcBones('),
        ('AngleQuaternion( &v1[3], q1, true );','HLP_BoneQuaternion( &v1[3], q1 );'),
        ('AngleQuaternion( &v2[3], q2, true );','HLP_BoneQuaternion( &v2[3], q2 );'),
        ('AngleQuaternion( &v1[3], q, true );','HLP_BoneQuaternion( &v1[3], q );'),
        # Same values through trig_cache.c: the angle pair is memoized by
        # cosom, the two fractional sines skip the table (nearly always new).
        ('static void QuaternionSlerpNoAlign(',
         'void HLP_SlerpAngle(float,float *,float *);\nfloat HLP_SinOnce(float);\nstatic void QuaternionSlerpNoAlign('),
        ('''\t\t\tfloat omega = acos( cosom );
\t\t\tfloat sinom = sin( omega );
\t\t\tsclp = sin( (1.0f - t) * omega) / sinom;
\t\t\tsclq = sin( t * omega ) / sinom;''','''\t\t\tfloat omega, sinom;
\t\t\tHLP_SlerpAngle( cosom, &omega, &sinom );
\t\t\tsclp = HLP_SinOnce( (1.0f - t) * omega) / sinom;
\t\t\tsclq = HLP_SinOnce( t * omega ) / sinom;''')])
    # RNMX rounds up to float. Returning that same float when temp equals it
    # is identical to leaving temp untouched, so the comparison can be float.
    overlay.patch("engine/common/common.c",[("if( temp > RNMX )","if( temp > (float)RNMX )")])
    # An extensionless image (e.g. a decal's first use) searched every entry
    # of the merged retail PACK and WAD directories with wildcard matching:
    # about 14 million modeled cycles inside one frame. The per-format probe
    # tries the same formats in the same order through FS_LoadFile, whose
    # PACK lookup is a binary search, and loads the same first match.
    overlay.patch("engine/common/imagelib/img_main.c",[
        ("#define USE_FS_SEARCH_FOR_LOOKUPS 1","#define USE_FS_SEARCH_FOR_LOOKUPS 0")])
    # Network rates are diagnostics, not command timing. Consecutive time
    # differences telescope; one precise subtraction replaces 31 per flow.
    overlay.patch("engine/common/net_chan.c",[
        ("\t\t// compute data flow rate", """        faccumulatedtime += (float)(
            pflow->stats[start & MASK_LATENT].time -
            pflow->stats[(start - MASK_LATENT) & MASK_LATENT].time);
\t\t// compute data flow rate"""),
        ("\t\t\tflowstats_t *pprev = &pflow->stats[(start - i) & MASK_LATENT];\n",""),
        ("\t\t\tfaccumulatedtime += ( pprev->time - pstat->time );\n",""),
        # Every datagram cleared the whole 32 KiB stack buffer (two packets
        # per loopback frame). The packet is written sequentially from bit 0;
        # only bits below the final cursor are munged and sent, and the bit
        # writer touches only dwords containing written bits. Clearing a
        # bound on every byte any writer below can reach (cookie, sequence
        # words, qport, fragment table, reliable and unreliable payload,
        # small-packet padding, dword slack) leaves the packet bytes identical.
        ("\tmemset( send_buf, 0, sizeof( send_buf ));\n", """\t{
\t\tsize_t hlp_clear = 8 + 8 + 2 + MAX_STREAMS * 13 + 16 + 8;
\t\tif( send_reliable ) hlp_clear += ((size_t)chan->reliable_length + 7 ) >> 3;
\t\tif( length > 0 ) hlp_clear += ((size_t)length + 7 ) >> 3;
\t\thlp_clear = ( hlp_clear + 3 ) & ~(size_t)3;
\t\tmemset( send_buf, 0, Q_min( hlp_clear, sizeof( send_buf )));
\t}
""")])
    # The datagram buffer is copied into the netchan packet by exact bit count
    # (Netchan_TransmitBits copies MSG_GetNumBitsWritten bits) and every
    # MSG writer defines all bits it covers, so the 16 KiB per-frame clear
    # never reaches the wire. Nothing else reads the buffer.
    overlay.patch("engine/server/sv_frame.c",[
        ("\tmemset( msg_buf, 0, sizeof( msg_buf ));\n\tMSG_Init( &msg, \"Datagram\", msg_buf, sizeof( msg_buf ));",
         "\tMSG_Init( &msg, \"Datagram\", msg_buf, sizeof( msg_buf ));")])
    overlay.patch("engine/common/net_buffer.c",[
        ("void MSG_WriteBitAngle( sizebuf_t *sb, float fAngle, int numbits )",
         '#include "network_math.h"\nvoid MSG_WriteBitAngle( sizebuf_t *sb, float fAngle, int numbits )'),
        ("""\tconst uint shift = ( 1 << numbits );
\tconst uint mask = shift - 1;

\t// GoldSrc truncates in double, then does integer division, so we do too
\tint64_t d = (int64_t)( shift * fmod( (double)fAngle, 360.0 )) / 360;
\td &= mask;

\tMSG_WriteUBitLong( sb, (uint)d, numbits );""",
         "\tMSG_WriteUBitLong( sb, HLP_EncodeBitAngle(fAngle,numbits), numbits );")])
    water_source=(source/"engine/server/sv_move.c").read_text()
    begin=water_source.index("void SV_WaterMove(");end=water_source.index("\n/*",begin)
    water=water_source[begin:end]
    water_fast=water.replace("void SV_WaterMove( edict_t *ent )\n{",
        'void SV_WaterMove( edict_t *ent )\n{\n    const hlp_clock_bounds *clock=HLP_ClockBounds(sv.time);')
    water_fast=water_fast.replace("sv.time + 12.0f","clock->plus_twelve")
    water_fast=water_fast.replace("sv.time + 1.0f","clock->plus_one").replace("sv.time + 1.0","clock->plus_one")
    water_fast=water_fast.replace("sv.time + 0.2f","clock->plus_fifth")
    water_fast=water_fast.replace("> sv.time","> clock->before").replace("< sv.time","< clock->after")
    overlay.patch("engine/server/sv_move.c",[(water,'#include "clock_math.h"\n'+water_fast)])
    if renderer == "gpu":
        # This statically linked renderer never uses the desktop extension
        # tail. Keep every real field/offset intact while avoiding 128 unused
        # bytes per BSP face (about 0.9 MiB on c2a2a). No external renderer or
        # mod binary is loaded by this build.
        overlay.patch("common/com_model.h", [
            ("\tint\t\tflags;          \t\t// for SURF_UNDERWATER",
             "\tint\t\tflags;          \t\t// for SURF_UNDERWATER\n"
             "\tunsigned short pocket_cache[2]; // validated, bounded renderer cache handles"),
            ("\tintptr_t\treserved[32];\t// just for future expansions or mod-makers\n} mextrasurf_t;",
             "\t// Pocket: unused desktop extension tail omitted.\n} mextrasurf_t;"),
            ("STATIC_CHECK_SIZEOF( mextrasurf_t, 324, 496 );",
             "STATIC_CHECK_SIZEOF( mextrasurf_t, 196, 240 );"),
            # pdecals sits with the fields that chaining a face reads, so the
            # world pass learns which visible faces carry decals for free
            # (pocket_world_list.inc).
            ("\tstruct msurface_s\t*texturechain;\n\n",
             "\tstruct msurface_s\t*texturechain;\n"
             "\tdecal_t\t\t*pdecals;\n\n"),
            # The world texture pass (pocket_world_chain.inc) finds a face's
            # cached polygons here instead of in the polygon and the cache
            # table: two cache misses fewer per visible face and pass.
            ("\tcolor24\t\t*samples;\t\t// note: this is the actual lightmap data for this surface\n\tdecal_t\t\t*pdecals;\n",
             "\tcolor24\t\t*samples;\t\t// note: this is the actual lightmap data for this surface\n"
             "\tconst void\t*pocket_key;\t// renderer: polys when the records below were made\n"
             "\tunsigned\tpocket_epoch;\t// renderer: world-cache epoch they were made in\n"
             "\tvoid\t\t*pocket_poly, *pocket_lpoly;\t// world-cache polygons of polys (base, lightmap pass),\n"
             "\tunsigned short\tpocket_slot, pocket_lslot;\t// their slots + 1 (0: none),\n"
             "\tbyte\t\tpocket_gen, pocket_lgen;\t// valid while the slots' generations are these\n"
             "\tunsigned short\tpocket_spare;\n")])
        # Smaller atlas pages preserve lightmap samples and use more pages,
        # instead of reserving sixteen MiB of 1024x1024 desktop scratch space.
        overlay.patch("ref/gl/gl_local.h", [
            ("#define BLOCK_SIZE_MAX\t1024", "#define BLOCK_SIZE_MAX\t128"),
            ("#define MAX_TEXTURES            8192", "#define MAX_TEXTURES            2048"),
            # Model names plus texture names reach 65 characters in the game's data;
            # longer ones are refused with a message (GL_CheckTexName).
            ("\tchar\t\tname[256];\t// game path, including extension", "\tchar\t\tname[128];\t// game path, including extension")])
        overlay.patch("ref/gl/gl_image.c", [
            ("// find a free texture_t slot\n\t\tfor( uint i = 0; i < MAX_TEXTURES; i++ )",
             "// Index zero means load failure to the engine; sky handles\n        // exceed the compact metadata table and must use a nonzero slot.\n\t\tfor( uint i = 1; i < MAX_TEXTURES; i++ )"),
            # The Pocket GL backend stores level 0 only (glTexImage2D/SubImage
            # with level > 0 return at once). GL_LoadTexture frees its image
            # right after the upload, so the in-place mip chain built from
            # level 0 is never observed there: skip computing it. Every level
            # is still submitted and counted exactly as before.
            ("""				if( mipCount > 1 )
					GL_BuildMipMap( data, width, height, tex->depth, tex->flags );""",
             """				if( mipCount > 1 && !hlp_mip_chain_unobserved )
					GL_BuildMipMap( data, width, height, tex->depth, tex->flags );"""),
            ("static qboolean GL_UploadTexture( gl_texture_t *tex, rgbdata_t *pic )\n{",
             "static qboolean hlp_mip_chain_unobserved;\nstatic qboolean GL_UploadTexture( gl_texture_t *tex, rgbdata_t *pic )\n{"),
            ("""	rgbdata_t *pic = gEngfuncs.FS_LoadImage( name, buf, size );
	if( !pic ) return 0; // couldn't loading image

	// allocate the new one
	tex = GL_AllocTexture( name, flags );
	GL_ProcessImage( tex, pic );

	if( !GL_UploadTexture( tex, pic ))""",
             """	rgbdata_t *pic = gEngfuncs.FS_LoadImage( name, buf, size );
	if( !pic ) return 0; // couldn't loading image

	// allocate the new one
	tex = GL_AllocTexture( name, flags );
	GL_ProcessImage( tex, pic );

	// Decal, HUD and menu pictures outlive every map.
	extern int hlp_texture_persistent;
	hlp_mip_chain_unobserved = true;
	hlp_texture_persistent = name[0] == '{' || !Q_strncmp( name, "#hud/", 5 ) || !Q_strncmp( name, "gfx/", 4 );
	qboolean hlp_uploaded = GL_UploadTexture( tex, pic );
	hlp_texture_persistent = 0;
	hlp_mip_chain_unobserved = false;
	if( !hlp_uploaded )"""),
            # The same test on whole texels (the pictures are word aligned).
            ("""		if( in[0] == 0 && in[1] == 0 && in[2] == 0 && in[3] == 0 )""",
             """		if( *(const uint *)in == 0 )"""),
            # Resampled images are per-call scratch. If the pool cannot supply
            # one, upload at half the size (repeatedly) rather than fail.
            ("""			byte *data;
			if(( tex->depth == 1 ) && (( pic->width != tex->width ) || ( pic->height != tex->height )))
				data = GL_ResampleTexture( buf, pic->width, pic->height, tex->width, tex->height, normalMap );
			else data = buf;""",
             """			byte *data, *resampled = NULL;
			if( buf && ( tex->depth == 1 ) && (( pic->width != tex->width ) || ( pic->height != tex->height )))
			{
				extern void HLP_TextureDegraded( const char *, int, int );
				while( !( resampled = GL_ResampleTexture( buf, pic->width, pic->height, tex->width, tex->height, normalMap ))
					&& ( tex->width > 1 || tex->height > 1 ))
				{
					tex->width = Q_max( 1, tex->width >> 1 );
					tex->height = Q_max( 1, tex->height >> 1 );
					mipCount = GL_CalcMipmapCount( tex, true );
					HLP_TextureDegraded( tex->name, tex->width, tex->height );
				}
				data = resampled;
			}
			else data = buf;"""),
            ("""			// move to next side
			if( numSides > 1 && ( buf != NULL ))""",
             """			if( resampled ) { extern void HLP_ResampleRelease( void * ); HLP_ResampleRelease( resampled ); }

			// move to next side
			if( numSides > 1 && ( buf != NULL ))""")])
        # Software-like water ripples (r_ripple, off by default) kept 128 KiB
        # of simulation and texture buffers as statics. Allocate them the
        # first time ripples run; without memory they stay off.
        overlay.patch("ref/gl/gl_warp.c", [
            ("""	short *curbuf, *oldbuf;
	short buf[2][RIPPLES_TEXSIZE];
	qboolean update;

	uint32_t texture[RIPPLES_TEXSIZE];
} g_ripple;""",
             """	short *curbuf, *oldbuf;
	short *buf[2]; // RIPPLES_TEXSIZE each, allocated on first use
	qboolean update;

	uint32_t *texture; // RIPPLES_TEXSIZE
} g_ripple;

static qboolean R_RipplesReady( void )
{
	extern void *HLP_ResampleScratch( size_t );
	if( g_ripple.texture ) return true;
	short *buffers = HLP_ResampleScratch( sizeof( short ) * RIPPLES_TEXSIZE * 2 );
	uint32_t *texture = buffers ? HLP_ResampleScratch( sizeof( uint32_t ) * RIPPLES_TEXSIZE ) : NULL;
	if( !texture )
	{
		extern void HLP_ResampleRelease( void * );
		if( buffers ) HLP_ResampleRelease( buffers );
		return false;
	}
	memset( buffers, 0, sizeof( short ) * RIPPLES_TEXSIZE * 2 );
	g_ripple.buf[0] = buffers;
	g_ripple.buf[1] = buffers + RIPPLES_TEXSIZE;
	g_ripple.curbuf = g_ripple.buf[0];
	g_ripple.oldbuf = g_ripple.buf[1];
	g_ripple.texture = texture;
	return true;
}"""),
            ("""	g_ripple.time = g_ripple.oldtime = gp_cl->time - 0.1;
	memset( g_ripple.buf, 0, sizeof( g_ripple.buf ));""",
             """	g_ripple.time = g_ripple.oldtime = gp_cl->time - 0.1;
	if( g_ripple.buf[0] ) memset( g_ripple.buf[0], 0, sizeof( short ) * RIPPLES_TEXSIZE * 2 );"""),
            ("""	g_ripple.update = r_ripple.value && frametime >= r_ripple_updatetime.value;""",
             """	g_ripple.update = r_ripple.value && frametime >= r_ripple_updatetime.value && R_RipplesReady();"""),
            ("""	if( !r_ripple.value )
	{
		GL_Bind( XASH_TEXTURE0, image->gl_texturenum );
		return false;
	}""",
             """	if( !r_ripple.value || !R_RipplesReady())
	{
		GL_Bind( XASH_TEXTURE0, image->gl_texturenum );
		return false;
	}""")])
        # Decal polygons are a cache (R_DecalSetupVerts clips again when one
        # is missing) and screenshots are optional (save thumbnails): under
        # memory pressure skip them instead of a fatal allocation error.
        overlay.patch("ref/gl/gl_decals.c", [
            # Decals drawn after the lighting (pocket_world_chain.inc) use a
            # copy of their texture with the face's light in it.
            ("// Build the initial list of vertices from the surface verts into the global array, 'verts'.",
             '#include "pocket_decal_light.inc"\n\n'
             "// Build the initial list of vertices from the surface verts into the global array, 'verts'."),
            ("\tint numVerts;\n\tfloat *v = R_DecalSetupVerts( pDecal, fa, pDecal->texture, &numVerts );\n",
             "\textern int hlp_late_batch, HLP_GL_DecalShort( unsigned, const void *, int );\n"
             "\tif( hlp_late_batch && HLP_GL_DecalShort( pDecal - gDecalPool, pDecal->polys,\n"
             "\t\tpDecal->reserved[2] ? pDecal->reserved[2] : (int)R_GetTexture( pDecal->texture )->texnum ))\n"
             "\t\treturn;\n"
             "\tint numVerts;\n\tfloat *v = R_DecalSetupVerts( pDecal, fa, pDecal->texture, &numVerts );\n"),
            ("\tpoly->next = pdecal->polys;\n",
             "\textern void HLP_GL_DecalForget( unsigned );\n\tHLP_GL_DecalForget( pdecal - gDecalPool );\n\tpoly->next = pdecal->polys;\n"),
            ("\tGL_Bind( XASH_TEXTURE0, pDecal->texture );\n",
             "\tGL_Bind( XASH_TEXTURE0, pDecal->texture );\n"
             "\tif( hlp_late_batch && pDecal->reserved[2] && glState.currentTextures[XASH_TEXTURE0] != (GLuint)pDecal->reserved[2] )\n"
             "\t{\n"
             "\t\tpglBindTexture( GL_TEXTURE_2D, pDecal->reserved[2] );\n"
             "\t\tglState.currentTextures[XASH_TEXTURE0] = pDecal->reserved[2];\n"
             "\t}\n"),
            ("""	glpoly2_t *poly = Mem_Calloc( r_temppool, sizeof( glpoly2_t ) + lnumverts * VERTEXSIZE * sizeof( float ));""",
             """	extern void *HLP_MemTryAlloc( poolhandle_t, size_t, qboolean );
	glpoly2_t *poly = HLP_MemTryAlloc( r_temppool, sizeof( glpoly2_t ) + lnumverts * VERTEXSIZE * sizeof( float ), true );
	if( !poly ) return NULL;"""),
            # Upstream zeroes the table at every map change and leaks each
            # decal's polygon. The old surfaces are already gone: only free.
            ("\tmemset( gDecalPool, 0, sizeof( gDecalPool ));", """\tfor( int i = 0; i < MAX_RENDER_DECALS; i++ )
	{
		if( gDecalPool[i].polys )
			Mem_Free( gDecalPool[i].polys );
	}
	memset( gDecalPool, 0, sizeof( gDecalPool ));""")])
        # The decal table outlives a renderer restart; its polygons must not.
        overlay.patch("ref/gl/gl_opengl.c", [
            # Read only, so a value saved by an older build is refused too:
            # the Pocket GL has no buffer objects and the VBO path crashes at
            # the next map; the game data has no detail textures.
            ('CVAR_DEFINE( r_vbo, "gl_vbo", "0", FCVAR_GLCONFIG,', 'CVAR_DEFINE( r_vbo, "gl_vbo", "0", FCVAR_READ_ONLY,'),
            ('CVAR_DEFINE_AUTO( r_detailtextures, "1", FCVAR_GLCONFIG,', 'CVAR_DEFINE_AUTO( r_detailtextures, "0", FCVAR_READ_ONLY,'),
            ("\tGL2_ShimShutdown();\n#endif\n\n\tMem_FreePool( &r_temppool );",
             "\tGL2_ShimShutdown();\n#endif\n\n\tR_ClearDecals();\n\tMem_FreePool( &r_temppool );")])
        overlay.patch("ref/gl/gl_backend.c", [
            ("""	rgbdata_t *r_shot = Mem_Calloc( r_temppool, sizeof( rgbdata_t ));
	r_shot->width = (gpGlobals->width + 3) & ~3;""",
             """	extern void *HLP_MemTryAlloc( poolhandle_t, size_t, qboolean );
	rgbdata_t *r_shot = HLP_MemTryAlloc( r_temppool, sizeof( rgbdata_t ), true );
	if( !r_shot ) return false;
	r_shot->width = (gpGlobals->width + 3) & ~3;"""),
            ("""	r_shot->buffer = Mem_Malloc( r_temppool, r_shot->size );

	// get screen frame""",
             """	r_shot->buffer = HLP_MemTryAlloc( r_temppool, r_shot->size, false );
	if( !r_shot->buffer ) { Mem_Free( r_shot ); return false; }

	// get screen frame""")])
        overlay.patch("ref/gl/gl_draw.c", [
            ("""		raw = GL_ResampleTexture( buffer, cols, rows, width, height, false );
		cols = width;
		rows = height;""",
             """		raw = GL_ResampleTexture( buffer, cols, rows, width, height, false );
		if( !raw ) return; // no scratch memory: keep the previous frame
		cols = width;
		rows = height;"""),
            ("""	GL_ApplyTextureParams( tex );
}

/*
===============
R_Set2DMode""",
             """	GL_ApplyTextureParams( tex );
	if( raw != buffer ) { extern void HLP_ResampleRelease( void * ); HLP_ResampleRelease( raw ); }
}

/*
===============
R_Set2DMode""")])
        overlay.patch("ref/gl/gl_studio.c", [
            ('#include "gl_local.h"', '''#include "gl_local.h"
extern void HLP_GL_StudioRigEnd(void);
extern void HLP_GL_StudioRigFallback(void);
extern int HLP_GL_StudioRigBegin(const void *,const void *,unsigned,const float *,const unsigned char *,unsigned,const float *,unsigned,float *);
extern int HLP_GL_StudioShaderAdd(int); /* kRenderTransAdd under the material shader (pocket_gl_geometry.inc) */'''),
            ("\t\tfor( int i = 0; i < numverts; i++ )\n\t\t\tMatrix3x4_VectorTransform( g_studio.bonestransform[pvertbone[i]], pstudioverts[i], g_studio.verts[i] );", """        int gpu_skin=!g_studio.numlocallights && !r_shadows.value &&
            RI.currententity->curstate.renderfx==kRenderFxNone && !g_nForceFaceFlags &&
            (RI.currententity->curstate.rendermode==kRenderNormal ||
             HLP_GL_StudioShaderAdd(RI.currententity->curstate.rendermode)) &&
            HLP_GL_StudioRigBegin(RI.currententity,rig_owner,tr.framecount,pstudioverts[0],pvertbone,numverts,
                g_studio.bonestransform[0][0],m_pStudioHeader->numbones,g_studio.verts[0]);
        if(!gpu_skin)
            HLP_StudioTransform(g_studio.verts[0],pstudioverts[0],pvertbone,g_studio.bonestransform[0][0],numverts);"""),
            ('\t\tuint startArrayElems = g_studio.numelems;', '\t\tuint startArrayElems = g_studio.numelems;\n        HLP_GL_StudioRigFallback();'),
            ('\telse\n\t{\n\t\tif( FBitSet( g_nFaceFlags, STUDIO_NF_CHROME ))\n\t\t\tR_StudioDrawChromeMesh',
             '\telse\n\t{\n        HLP_GL_StudioRigFallback();\n\t\tif( FBitSet( g_nFaceFlags, STUDIO_NF_CHROME ))\n\t\t\tR_StudioDrawChromeMesh'),
            # Loose debris (pocket_studio_debris.inc).
            ("\tif( FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ))\n\t\treturn;\n\n\tR_StudioSetupTimings();\n\n\tif( e->player )",
             "\tif( FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ))\n\t\treturn;\n\tif( HLP_DebrisOffscreen( e ))\n\t\treturn;\n\n\tR_StudioSetupTimings();\n\n\tif( e->player )"),
            ('static void R_StudioDrawPoints( void )\n{',
             '''#include "pocket_studio_lod.inc"
#include "pocket_studio_debris.inc"
static inline __attribute__((always_inline)) void R_StudioDrawPointsImpl(const void *rig_owner);
static void R_StudioDrawPoints(void)
{
    HLP_GL_StudioRigEnd();
    studiohdr_t *original_header=m_pStudioHeader;
    mstudiomodel_t *original_part=m_pSubModel;
    hlp_studio_lod_data *lod=HLP_StudioLODSelect();
    if(lod){m_pStudioHeader=&lod->header;m_pSubModel=&lod->model;}
    else hlp_lod_draws[0]++;
    hlp_lod_busy++;
    if(m_pStudioHeader)HLP_LocalLightBegin(original_header);
    R_StudioDrawPointsImpl(original_header);
    if(hlp_light_lend.scratch){g_studio.lightvalues=hlp_light_lend.scratch;hlp_light_lend.scratch=NULL;HLP_GL_StudioLightReturn();}
    HLP_LocalLightEnd();
    hlp_lod_busy--;
    HLP_GL_StudioRigEnd();
    m_pStudioHeader=original_header;m_pSubModel=original_part;
}
static inline __attribute__((always_inline)) void R_StudioDrawPointsImpl(const void *rig_owner)
{'''),
            ('static void R_StudioDrawModelInternal( cl_entity_t *e, int flags )\n{',
             '''static void R_StudioDrawModelInternalImpl( cl_entity_t *e, int flags );
static void R_StudioDrawModelInternal( cl_entity_t *e, int flags )
{
    extern void HLP_ProfileRender(unsigned,int);
    extern void HLP_GL_ModelStage(int);
    HLP_ProfileRender(1,1);HLP_GL_ModelStage(1);
    R_StudioDrawModelInternalImpl(e,flags);
    HLP_GL_ModelStage(0);HLP_ProfileRender(1,0);
}
static void R_StudioDrawModelInternalImpl( cl_entity_t *e, int flags )
{'''),
            ("static void R_StudioLighting( float *lv, int bone, int flags, vec3_t normal )",
             "static inline __attribute__((always_inline)) void R_StudioLighting( float *lv, int bone, int flags, vec3_t normal )"),
            ("\t\tfor( int i = 0; i < numverts; i++ )\n\t\t\tR_LightStrength( pvertbone[i], pstudioverts[i], g_studio.lightpos[i] );",
             "\t\tif( g_studio.numlocallights )\n\t\tfor( int i = 0; i < numverts; i++ )\n\t\t\tR_LightStrength( pvertbone[i], pstudioverts[i], g_studio.lightpos[i] );"),
            ("\tif( r_studio_sort_textures.value && need_sort )",
             "    if(!hlp_light_hit&&hlp_light_lend.scratch)HLP_GL_StudioLightSave();\n"
             "    if(!hlp_chrome_hit&&hlp_light_lend.scratch)HLP_GL_StudioChromeSave(g_studio.chrome[0],g_studio.chromeup[0],g_studio.chromeright[0]);\n"
             "    HLP_GL_StudioLighting(g_studio.lightvalues[0],numnorms);\n\tif( r_studio_sort_textures.value && need_sort )"),
            # The previous draw's light, when every input is the same
            # (pocket_studio_stream.inc): the fast loop below computes nothing else.
            ("\tint k = 0;\n\tfor( int j = 0; j < m_pSubModel->nummesh; j++ )", HLP_STUDIO_LIGHT_CACHE +
             "\tint k = 0;\n\tfor( int j = 0; j < m_pSubModel->nummesh; j++ )"),
            ('#include "gl_local.h"', '#include "gl_local.h"\n#include "pocket_studio_lighting.h"\n#include "pocket_studio_kernels.h"\nextern unsigned hlp_gamma_serial[4];'),
            ('\t\tif( RI.currententity->curstate.rendermode == kRenderTransAdd )\n\t\t{',
             '''        if(RI.currententity->curstate.rendermode!=kRenderTransAdd &&
           !(m_pStudioHeader->flags&STUDIO_HAS_BONEWEIGHTS)){
            if(!hlp_light_hit){
            HLP_StudioLightNormals(g_studio.lightvalues[k],pstudionorms[0],pnormbone,pmesh[j].numnorms,
                g_studio.blightvec[0],g_studio.lightcolor,g_studio.ambientlight,g_studio.shadelight,
                !!(g_nFaceFlags&STUDIO_NF_FULLBRIGHT),!!(g_nFaceFlags&STUDIO_NF_FLATSHADE),
                HLP_StudioLightTable((gp_host->features&ENGINE_LINEAR_GAMMA_SPACE)?NULL:tr.lightgammatable,hlp_gamma_serial[0]));
            HLP_LocalLightNormals(k,pstudionorms,pmesh+j);
            }
            if((g_nFaceFlags&STUDIO_NF_CHROME)&&!hlp_chrome_hit)for(int i=0;i<pmesh[j].numnorms;i++)
                R_StudioSetupChrome(g_studio.chrome[k+i],pnormbone[i],(float *)(pstudionorms+i));
            k+=pmesh[j].numnorms;pstudionorms+=pmesh[j].numnorms;pnormbone+=pmesh[j].numnorms;
            continue;
        }
\t\tif( RI.currententity->curstate.rendermode == kRenderTransAdd )\n\t\t{'''),
            ("*lv = LightToTexGamma( illum * 4 ) / 1023.0f;", "*lv = HLP_StudioLightScale(LightToTexGamma( illum * 4 ));"),
            ("\tif( !m_pStudioHeader ) return;\n\n\n\tg_studio.numverts", "\tif( !m_pStudioHeader ) return;\n    HLP_StudioLightInit();\n\n\n\tg_studio.numverts"),
            # Empty light slots need no software double-precision time compare.
            ("el->die < g_studio.time || el->radius <= 0.0f",
             "el->radius <= 0.0f || el->die < g_studio.time"),
            ('#include "gl_local.h"', '#include "gl_local.h"\nextern float *HLP_GL_StudioLightCache(const void *,const void *,const void *,const unsigned char *,const uint32_t *,unsigned,const float *,unsigned,const uint16_t *,const uint16_t (*)[2],unsigned,unsigned,int *);\nextern void HLP_GL_StudioLightSave(void);\nextern int HLP_GL_StudioLightLOD(int,int,int);\nextern int HLP_GL_StudioChromeCache(const unsigned char *,const float *,const float *,const float *,float *,int *,int,float *,float *);\nextern void HLP_GL_StudioChromeSave(const float *,const float *,const float *);\nextern void HLP_GL_StudioLightReturn(void);\nstatic struct { vec3_t *scratch; int unused[2]; } hlp_light_lend; /* g_studio.lightvalues while a cached light buffer is lent (not small data) */'),
            ('#include "gl_local.h"', '#include "gl_local.h"\nextern void HLP_GL_ArrayTopology(const void *);\nextern void HLP_GL_StudioSource(const float *,unsigned);\nextern void HLP_GL_StudioLighting(const float *,unsigned);'),
            ("\t// generate shared normals for properly scaling glowing shell",
             "    HLP_GL_StudioSource(g_studio.verts[0],numverts);\n\t// generate shared normals for properly scaling glowing shell"),
            ("\t\tR_StudioDrawArrays( startArrayVerts, startArrayElems );",
             "\t\tHLP_GL_ArrayTopology(ptricmds);\n\t\tR_StudioDrawArrays( startArrayVerts, startArrayElems );\n\t\tHLP_GL_ArrayTopology(NULL);"),
            *[(f"\t{name}[MAXSTUDIOVERTS]", f"\t*{name}")
              for name in ("verts", "norms", "lightvalues", "chrome", "normaltable",
                           "arrayverts", "arraycoord")],
            ("lightpos[MAXSTUDIOVERTS][MAX_LOCALLIGHTS]", "(*lightpos)[MAX_LOCALLIGHTS]"),
            ("arrayelems[MAXSTUDIOVERTS*6]", "*arrayelems"),
            ("arraycolor[MAXSTUDIOVERTS][4]", "(*arraycolor)[4]"),
            ("static int g_nFaceFlags, g_nForceFaceFlags;",
             'static int g_nFaceFlags, g_nForceFaceFlags;\n#include "pocket_studio_scratch.inc"'),
            ("    HLP_StudioLightInit();\n\n\n\tg_studio.numverts",
             "    HLP_StudioLightInit();\n    if( !HLP_StudioSourceScratch() ) return;\n\n\tg_studio.numverts"),
            ("\t\tuint startArrayVerts = g_studio.numverts;", """        // The mini-GL copies vertices into GPU commands during this draw.
        // Reuse one mesh's arrays instead of retaining every mesh's expansion.
        if( !HLP_StudioArrayScratch(ptricmds) ) return;
        g_studio.numverts = g_studio.numelems = 0;
        if(!g_studio.numlocallights && !(g_nFaceFlags & (STUDIO_NF_CHROME|STUDIO_NF_UV_COORDS)) &&
           HLP_GL_DrawStudio(ptricmds,hlp_studio_command_vertices,hlp_studio_command_elements,
               g_studio.arrayelems,g_studio.verts[0],m_pSubModel->numverts,
               g_studio.lightvalues[0],m_pSubModel->numnorms,s,t,tr.blend)) return;
        // Chrome: the same mesh path with this view's per-normal chrome UVs.
        if(!g_studio.numlocallights && FBitSet(g_nFaceFlags, STUDIO_NF_CHROME) &&
           !FBitSet(g_nFaceFlags, STUDIO_NF_UV_COORDS) && !g_nForceFaceFlags && shellscale <= 0.0f &&
           HLP_GL_DrawStudioChrome(ptricmds,hlp_studio_command_vertices,hlp_studio_command_elements,
               g_studio.arrayelems,g_studio.verts[0],m_pSubModel->numverts,
               g_studio.lightvalues[0],m_pSubModel->numnorms,g_studio.chrome[0],s,t,tr.blend)) return;
\t\tuint startArrayVerts = g_studio.numverts;"""),
            # Pocket trade-off (r_pocket_occlude): models behind world walls.
            ("\tif( !bbox && R_CullModel( e, studio_mins, studio_maxs ))\n\t\treturn false; // model culled",
             "\tif( !bbox && R_CullModel( e, studio_mins, studio_maxs ))\n\t\treturn false; // model culled\n"
             "\t{ extern int HLP_OccludedBox( const void *, const float *, const float *, int );\n"
             "\t  if( !bbox && e != tr.viewent && HLP_OccludedBox( e, studio_mins, studio_maxs, 0 )) return false; }")])
        # Entity lights: every slot at or past the engine's hlp_elight_limit
        # is zero (cl_tent.c), so the scan for a model's lights stops there:
        # the skipped slots took the radius <= 0 `continue` before any effect.
        overlay.amend("ref/gl/gl_studio.c", [
            ("\tfor( int lnum = 0; lnum < MAX_ELIGHTS; lnum++ )\n\t{\n\t\tdlight_t *el = &tr.elights[lnum];",
             "\textern int hlp_elight_limit;\n\tconst int hlp_elights = Q_min( hlp_elight_limit, MAX_ELIGHTS );\n"
             "\tfor( int lnum = 0; lnum < hlp_elights; lnum++ )\n\t{\n\t\tdlight_t *el = &tr.elights[lnum];")])
        # Same per-channel (a+b+c+d)>>2 box filter, two 8-bit lanes per 32-bit
        # add (each lane sum <= 1020 fits its 16-bit lane): bit-identical.
        overlay.patch("ref/common/ref_image.c", [
            ("""				byte *pix1 = (byte *)inRow1 + p1[x];
				byte *pix2 = (byte *)inRow1 + p2[x];
				byte *pix3 = (byte *)inRow2 + p1[x];
				byte *pix4 = (byte *)inRow2 + p2[x];

				((byte *)(out+x))[0] = (pix1[0] + pix2[0] + pix3[0] + pix4[0]) >> 2;
				((byte *)(out+x))[1] = (pix1[1] + pix2[1] + pix3[1] + pix4[1]) >> 2;
				((byte *)(out+x))[2] = (pix1[2] + pix2[2] + pix3[2] + pix4[2]) >> 2;
				((byte *)(out+x))[3] = (pix1[3] + pix2[3] + pix3[3] + pix4[3]) >> 2;""",
             """				const uint w1 = *(const uint *)((const byte *)inRow1 + p1[x]);
				const uint w2 = *(const uint *)((const byte *)inRow1 + p2[x]);
				const uint w3 = *(const uint *)((const byte *)inRow2 + p1[x]);
				const uint w4 = *(const uint *)((const byte *)inRow2 + p2[x]);
				const uint lo = (w1 & 0x00ff00ffu) + (w2 & 0x00ff00ffu) + (w3 & 0x00ff00ffu) + (w4 & 0x00ff00ffu);
				const uint hi = ((w1 >> 8) & 0x00ff00ffu) + ((w2 >> 8) & 0x00ff00ffu) + ((w3 >> 8) & 0x00ff00ffu) + ((w4 >> 8) & 0x00ff00ffu);
				out[x] = ((lo >> 2) & 0x00ff00ffu) | (((hi >> 2) & 0x00ff00ffu) << 8);"""),
            # Both sample rows are often the same source row (always, if the
            # height stays): then (a+b+a+b)>>2 is (a+b)>>1. And an enlarged
            # picture repeats whole rows.
            ("""	else
	{
		for( int y = 0; y < outHeight; y++, out += outWidth )
		{
			uint *inRow1 = in + inWidth * (int)(((float)y + 0.25f) * inHeight / outHeight);
			uint *inRow2 = in + inWidth * (int)(((float)y + 0.75f) * inHeight / outHeight);

			for( int x = 0; x < outWidth; x++ )""",
             """	else
	{
		const uint *hlp_same = NULL;	// source row of the output row before, if it had only one
		for( int y = 0; y < outHeight; y++, out += outWidth )
		{
			uint *inRow1 = in + inWidth * (int)(((float)y + 0.25f) * inHeight / outHeight);
			uint *inRow2 = in + inWidth * (int)(((float)y + 0.75f) * inHeight / outHeight);

			if( inRow1 == inRow2 )
			{
				if( inRow1 == hlp_same )
				{
					memcpy( out, out - outWidth, (size_t)outWidth * 4 );
					continue;
				}
				hlp_same = inRow1;
				for( int x = 0; x < outWidth; x++ )
				{
					const uint a = *(const uint *)((const byte *)inRow1 + p1[x]);
					const uint b = *(const uint *)((const byte *)inRow1 + p2[x]);
					out[x] = ( a & b ) + ((( a ^ b ) >> 1 ) & 0x7f7f7f7fu );
				}
				continue;
			}
			hlp_same = NULL;

			for( int x = 0; x < outWidth; x++ )"""),
            # The static scaled image was Mem_Realloc'd up to the largest
            # resample seen (256 KiB for 256x256) and never freed, and a failed
            # realloc was fatal. Allocate per call (the caller releases it) and
            # return NULL when the pool cannot supply it. Same pixels.
            ("""	static byte	*scaledImage = NULL;	// pointer to a scaled image""",
             """	byte	*scaledImage;	// per call: the caller releases it with HLP_ResampleRelease"""),
            ("""	scaledImage = Mem_Realloc( r_temppool, scaledImage, outWidth * outHeight * 4 );""",
             """	{ extern void *HLP_ResampleScratch( size_t ); scaledImage = HLP_ResampleScratch( (size_t)outWidth * outHeight * 4 ); }
	if( !scaledImage ) return NULL;""")])
        overlay.patch("ref/common/ref_light.c", [
            ("\tfloat last_fraction = 1.0f;", "\thlp_lbox_check_epoch();\n\tfloat last_fraction = 1.0f;"),
            # With PM_WORLD_ONLY the trace examines physent 0 alone, so
            # trace.ent is 0 or -1 and only EV_TraceSurface( 0 ) is used. The
            # trace itself is pure for a non-custom world physent: skip it.
            ("""\t\tpmtrace_t trace = gEngfuncs.CL_TraceLine( vecSrc, vecEnd, PM_WORLD_ONLY );
\t\tmsurface_t *psurf;
\t\tif( trace.ent > 0 )
\t\t\tpsurf = gEngfuncs.EV_TraceSurface( trace.ent, vecSrc, vecEnd );
\t\telse
\t\t\tpsurf = gEngfuncs.EV_TraceSurface( 0, vecSrc, vecEnd );
""", """\t\tmsurface_t *psurf;
\t\tconst physent_t *hlp_pe0 = gEngfuncs.EV_GetPhysent( 0 );
\t\tif( hlp_lbox_cvar && hlp_lbox_cvar->value && ( !hlp_pe0 || hlp_pe0->solid != SOLID_CUSTOM ))
\t\t\tpsurf = gEngfuncs.EV_TraceSurface( 0, vecSrc, vecEnd );
\t\telse
\t\t{
\t\t\tpmtrace_t trace = gEngfuncs.CL_TraceLine( vecSrc, vecEnd, PM_WORLD_ONLY );
\t\t\tif( trace.ent > 0 )
\t\t\t\tpsurf = gEngfuncs.EV_TraceSurface( trace.ent, vecSrc, vecEnd );
\t\t\telse
\t\t\t\tpsurf = gEngfuncs.EV_TraceSurface( 0, vecSrc, vecEnd );
\t\t}
"""),
            ("\t\tif( !R_RecursiveLightPoint( pe->model, pnodes, 0.0f, 1.0f, &cv, start_l, end_l ))",
             "\t\tif( !HLP_LightWalk( i, pe->model, pnodes, &cv, start_l, end_l ))"),
            ("l->die < gp_cl->time || !l->radius",
             "!l->radius || l->die < gp_cl->time"),
            # A light with nonpositive radius cannot contribute: the upstream
            # add = radius - VectorLength(dist) must be positive to be used.
            ("dl->die < time || !r_dynamic->value",
             "!r_dynamic->value || dl->radius <= 0.0f || dl->die < time"),
            # Brush-model bounds for light walks (defined before R_LightVecInternal).
            ("/*\n=================\nR_LightVecInternal", HLP_LIGHT_BOUNDS + "/*\n=================\nR_LightVecInternal"),
            # Pocket trade-off: distant studio models reuse their floor light walk.
            ("/*\n===============\nR_EntityDynamicLight", HLP_FAR_LIGHT + "/*\n===============\nR_EntityDynamicLight"),
            ("\tmovevars_t *mv = gp_movevars;\n\tvec3_t lightDir;",
             "\tmovevars_t *mv = gp_movevars;\n\tvec3_t lightDir;\n\tcolorVec light;\n\tint hlp_fl_slot;\n"
             "\tif( HLP_FarLight( ent, lightspot, lightvec, lightDir, &light, &hlp_fl_slot ))\n\t\tgoto hlp_farlight_done;"),
            ("\tcolorVec light;\n\tlight.r = light.g = light.b = light.a = 0;",
             "\tlight.r = light.g = light.b = light.a = 0;"),
            ("\tif( ent->curstate.renderfx == kRenderFxLightMultiplier && ent->curstate.iuser4 != 10 )",
             "\tif( hlp_fl_slot >= 0 )\n\t\tHLP_FarLightStore( hlp_fl_slot, ent, lightspot, lightvec, lightDir, &light );\n"
             "hlp_farlight_done:\n\tif( ent->curstate.renderfx == kRenderFxLightMultiplier && ent->curstate.iuser4 != 10 )")])
        overlay.patch("ref/common/ref_context.c", [
            ("\tgEngfuncs.Cvar_RegisterVariable( &r_lighting_extended );",
             "\tgEngfuncs.Cvar_RegisterVariable( &r_lighting_extended );\n"
             "\t{ extern convar_t r_pocket_farlight, r_pocket_farlight_frames, r_pocket_farlight_move;\n"
             "\t  gEngfuncs.Cvar_RegisterVariable( &r_pocket_farlight );\n"
             "\t  gEngfuncs.Cvar_RegisterVariable( &r_pocket_farlight_frames );\n"
             "\t  gEngfuncs.Cvar_RegisterVariable( &r_pocket_farlight_move );\n"
             "\t  extern convar_t r_pocket_nearlight, r_pocket_debris;\n"
             "\t  gEngfuncs.Cvar_RegisterVariable( &r_pocket_nearlight );\n"
             "\t  gEngfuncs.Cvar_RegisterVariable( &r_pocket_debris ); }"),
            # Pocket detail trade-offs (src/halflife/renderer/gpu/pocket_detail.c).
            ("\tgEngfuncs.Cvar_RegisterVariable( &r_dlight_virtual_radius );",
             "\tgEngfuncs.Cvar_RegisterVariable( &r_dlight_virtual_radius );\n"
             "\t{ extern void HLP_DetailInit( void ); HLP_DetailInit(); }")])
        # Pocket trade-off (pocket_studio_debris.inc): unlit muzzle flashes.
        overlay.amend("ref/common/ref_context.c", [
            ("\tgEngfuncs.Cvar_RegisterVariable( &r_lighting_extended );",
             "\tgEngfuncs.Cvar_RegisterVariable( &r_lighting_extended );\n"
             "\t{ extern convar_t r_pocket_flash_unlit; gEngfuncs.Cvar_RegisterVariable( &r_pocket_flash_unlit ); }")])
        # Static transforms matter only for the final frustum test. Avoid the
        # six origin/angle comparisons on back faces and fully inside nodes.
        overlay.patch("ref/gl/gl_cull.c", [
            ("\t// only static ents can be culled by frustum\n\tif( !R_StaticEntity( e ))\n\t\tfrustum = NULL;\n\n", ""),
            ("if( frustum && clipflags && GL_FrustumCullBox(",
             "if( frustum && clipflags && R_StaticEntity( e ) && GL_FrustumCullBox(")])
        overlay.patch("ref/gl/gl_rsurf.c", [
            # One face's light, not a whole page: a face has at most 33x33 samples
            # (MAX_SURFACE_EXTENTS) unless a map asks for denser ones.
            ("static uint\t\tr_blocklights[BLOCK_SIZE_MAX*BLOCK_SIZE_MAX*3];", "#define HLP_BLOCK_LIGHTS (64*64)\nstatic uint\t\tr_blocklights[HLP_BLOCK_LIGHTS*3];"),
            ("\tconst int size = smax * tmax;\n\n\tif( gl_overbright.value )", "\tconst int size = smax * tmax;\n\tif( size > HLP_BLOCK_LIGHTS )\n\t\tgEngfuncs.Host_Error( \"%s: %i light samples on one face\\n\", __func__, size );\n\n\tif( gl_overbright.value )"),
            # The view model is drawn next and expects modulation, as after any other 3D draw.
            ("\tR_ResetSeparatePass( &draw_wateralpha );\n\n\tpglDisable( GL_BLEND );\n\tpglDepthMask( GL_TRUE );\n\tpglDisable( GL_ALPHA_TEST );\n\tpglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );",
             "\tR_ResetSeparatePass( &draw_wateralpha );\n\n\tpglDisable( GL_BLEND );\n\tpglDepthMask( GL_TRUE );\n\tpglDisable( GL_ALPHA_TEST );\n\tpglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );"),
            # The VBO decal-dlight arrays (128 KiB of statics) are used only
            # when the world draws through VBOs, which needs GL 2.0 or
            # ARB_vertex_buffer_object; the Pocket GL reports GL 1.1 and no
            # extensions, so gl_vbo is forced off. Allocate them with the VBO
            # pool instead, so they exist only if VBOs are ever generated.
            ("\tvbovertex_t decal_dlight[MAX_RENDER_DECALS * DECAL_VERTS_MAX];",
             "\tvbovertex_t *decal_dlight; // MAX_RENDER_DECALS * DECAL_VERTS_MAX, from mempool"),
            ("\tint decal_numverts[MAX_RENDER_DECALS * DECAL_VERTS_MAX];",
             "\tint *decal_numverts; // MAX_RENDER_DECALS * DECAL_VERTS_MAX, from mempool"),
            ("sizeof( vbos.decal_dlight )", "sizeof( vbovertex_t ) * MAX_RENDER_DECALS * DECAL_VERTS_MAX"),
            ('\tvbos.mempool = Mem_AllocPool("Render VBO Zone");',
             '\tvbos.mempool = Mem_AllocPool("Render VBO Zone");\n'
             '\tvbos.decal_dlight = Mem_Calloc( vbos.mempool, sizeof( vbovertex_t ) * MAX_RENDER_DECALS * DECAL_VERTS_MAX );\n'
             '\tvbos.decal_numverts = Mem_Calloc( vbos.mempool, sizeof( int ) * MAX_RENDER_DECALS * DECAL_VERTS_MAX );'),
            ("\tvbos.decaldata = NULL;\n\tMem_FreePool( &vbos.mempool );",
             "\tvbos.decaldata = NULL;\n\tvbos.decal_dlight = NULL;\n\tvbos.decal_numverts = NULL;\n\tMem_FreePool( &vbos.mempool );"),
            ('#include "gl_local.h"', '#include "gl_local.h"\n#include "pocket_surface_lists.h"'),
            ('static separate_pass_t draw_details = { 0, -1 };',
             'static separate_pass_t draw_details = { 0, -1 };\nstatic separate_pass_t draw_lightmaps = { 0, -1 };'),
            ('static inline void R_AddToSeparatePass( separate_pass_t *sp, int num )\n{',
             'static inline void R_AddToSeparatePass( separate_pass_t *sp, int num )\n{\n    if(sp->last<0){sp->first=sp->last=num;return;}'),
            ('\tmemset( gl_lms.lightmap_surfaces, 0, sizeof( gl_lms.lightmap_surfaces ));',
             '\tHLP_ClearSurfaceRange(gl_lms.lightmap_surfaces,sizeof(*gl_lms.lightmap_surfaces),draw_lightmaps.first,draw_lightmaps.last);\n    R_ResetSeparatePass(&draw_lightmaps);'),
            ('\tmemset( fullbright_surfaces, 0, sizeof( fullbright_surfaces ));',
             '\tHLP_ClearSurfaceRange(fullbright_surfaces,sizeof(*fullbright_surfaces),draw_fullbrights.first,draw_fullbrights.last);\n    R_ResetSeparatePass(&draw_fullbrights);'),
            ('\tmemset( detail_surfaces, 0, sizeof( detail_surfaces ));',
             '\tHLP_ClearSurfaceRange(detail_surfaces,sizeof(*detail_surfaces),draw_details.first,draw_details.last);\n    R_ResetSeparatePass(&draw_details);'),
            ('\t\tgl_lms.lightmap_surfaces[fa->lightmaptexturenum] = fa;',
             '\t\tgl_lms.lightmap_surfaces[fa->lightmaptexturenum] = fa;\n        R_AddToSeparatePass(&draw_lightmaps,fa->lightmaptexturenum);'),
            ('\tfor( int i = 0; i < MAX_LIGHTMAPS; i++ )\n\t{\n\t\tif( gl_lms.lightmap_surfaces[i] )',
             '\tfor( int i = draw_lightmaps.first; i <= draw_lightmaps.last; i++ )\n\t{\n\t\tif( gl_lms.lightmap_surfaces[i] )'),
            # The world and every brush entity call R_BlendLightmaps. Without
            # dynamic surfaces the 4 KiB atlas reset has no reader: every
            # later allocation sequence (dynamic pass, VBO dlights, lightmap
            # build/rebuild) resets the atlas itself before allocating.
            ("\tif( r_dynamic->value )\n\t{\n\t\tLM_InitBlock();\n\n\t\tGL_Bind( XASH_TEXTURE0, tr.dlightTexture );\n\t\tnewsurf = gl_lms.dynamic_surfaces;",
             "\tif( r_dynamic->value )\n\t{\n\t\tif( gl_lms.dynamic_surfaces ) LM_InitBlock();\n\n\t\tGL_Bind( XASH_TEXTURE0, tr.dlightTexture );\n\t\tnewsurf = gl_lms.dynamic_surfaces;"),
            ('static void R_RenderBrushPoly( msurface_t *fa, int cull_type )\n{',
             'static void R_RenderBrushPoly( msurface_t *fa, int cull_type )\n{\n    extern int HLP_GL_CullCachedSurface(const glpoly2_t *);\n    if(!(fa->flags&(SURF_DRAWTURB|SURF_DRAWSKY))&&HLP_GL_CullCachedSurface(fa->polys))return;'),
            ('#include "gl_local.h"', '#include "gl_local.h"\nextern int HLP_GL_EffectBegin(const void *,const float *,unsigned,unsigned,float);\nextern int HLP_GL_WaterReady(void);\nextern int HLP_GL_WaterPoly(const float *,unsigned);'),
            ('\tfor( glpoly2_t *p = warp->polys; p; p = p->next )\n\t{\n\t\tfloat *v;',
             '\tfor( glpoly2_t *p = warp->polys; p; p = p->next )\n\t{\n        if(!useQuads && HLP_GL_EffectBegin(p,p->verts[0],p->numverts,VERTEXSIZE,waveHeight)<0)continue;\n'
             # Dedicated packer: the same warped vertex values as the loop
             # below, handed over without immediate-mode GL emulation.
             '        if(!useQuads && p->numverts<=32 && HLP_GL_WaterReady()){\n'
             '            float hlp_wv[32*5],*hv=hlp_wv,*wv=reverse?p->verts[0]+(p->numverts-1)*VERTEXSIZE:p->verts[0];\n'
             '            for(int i=0;i<p->numverts;i++,hv+=5){\n'
             '                float nv;\n'
             '                if( waveHeight ){\n'
             '                    nv = r_turbsin[HLP_WaterWaveA(&phase,wv[0],wv[1])] + 8.0f;\n'
             '                    nv = (r_turbsin[HLP_WaterWaveB(&phase,wv[0],wv[1])] + 8.0f ) * 0.8f + nv;\n'
             '                    nv = nv * waveHeight + wv[2];\n'
             '                }\n'
             '                else nv = wv[2];\n'
             '                float os = wv[3], ot = wv[4], s, t;\n'
             '                if( !ripples ){\n'
             '                    s = os + r_turbsin[HLP_WaterWarp(&phase,ot)];\n'
             '                    t = ot + r_turbsin[HLP_WaterWarp(&phase,os)];\n'
             '                }\n'
             '                else { s = os; t = ot; }\n'
             '                s *= ( 1.0f / SUBDIVIDE_SIZE );\n'
             '                t *= ( 1.0f / SUBDIVIDE_SIZE );\n'
             '                hv[0]=wv[0];hv[1]=wv[1];hv[2]=nv;hv[3]=s;hv[4]=t;\n'
             '                if( reverse ) wv -= VERTEXSIZE; else wv += VERTEXSIZE;\n'
             '            }\n'
             '            if(HLP_GL_WaterPoly(hlp_wv,p->numverts))continue;\n'
             '        }\n'
             '\t\tfloat *v;'),
            ('static void R_RecursiveWorldNode( mnode_t *node, uint clipflags )',
             '#include "pocket_world_list.inc"\nstatic void R_RecursiveWorldNode( mnode_t *node, uint clipflags )'),
            ('\t\tmleaf_t *pleaf = (mleaf_t *)node;\n\t\tmsurface_t **mark',
             '\t\tmleaf_t *pleaf = (mleaf_t *)node;\n        HLP_WorldRecord(pleaf,1);\n\t\tmsurface_t **mark'),
            ('\t\tif( surf->flags & SURF_DRAWSKY )\n',
             '        HLP_WorldRecord(surf,0);\n\t\tif( surf->flags & SURF_DRAWSKY )\n'),
            # Record decal faces even when the compiled PVS overflows. Only
            # complete the list in the non-VBO world recording path.
            ('\t\telse if( !R_AddSurfToVBO( surf, true ) )\n\t\t{\n',
             '\t\telse if( !R_AddSurfToVBO( surf, true ) )\n\t\t{\n            if(surf->pdecals)HLP_DecalFacesAdd(surf);\n'),
            ('\telse R_RecursiveWorldNode( WORLDMODEL->nodes, RI.frustum.clipFlags );',
             '\telse if(!HLP_WorldListBegin()) R_RecursiveWorldNode( WORLDMODEL->nodes, RI.frustum.clipFlags );\n    HLP_WorldListEnd();'),
            # The list of visible decal faces describes the texture chains
            # only until they have all been drawn.
            ('\tR_DrawTextureChains();\n',
             '\tR_DrawTextureChains();\n    HLP_DecalFacesEnd();\n'),
            # Water polygons share their corners (pocket_water_mesh.h).
            ('#include "gl_local.h"', '#include "gl_local.h"\n#include "pocket_water_mesh.h"\nextern void HLP_GL_WaterMesh(const glpoly2_t *,float,float,int,int,double,const float *);'),
            ("static void SubdividePolygon_r( model_t *loadmodel, msurface_t *warpface, int numverts, float *verts )\n{",
             'static hlp_water_build_t hlp_water_build;\n'
             'static int hlp_water_building;\n'
             'static void HLP_WaterFlush( model_t *loadmodel, msurface_t *warpface )\n{\n'
             '    if(!hlp_water_build.np)return;\n'
             '    glpoly2_t *poly=Mem_Malloc(loadmodel->mempool,sizeof(glpoly2_t)+HLP_WaterMeshBytes(&hlp_water_build));\n'
             '    poly->next=warpface->polys;poly->chain=NULL;poly->numverts=hlp_water_build.nv;\n'
             '    poly->flags=warpface->flags|HLP_WATER_MESH_FLAG;warpface->polys=poly;\n'
             '    HLP_WaterMeshWrite(&hlp_water_build,poly->verts);\n'
             '    memset(&hlp_water_build,0,sizeof(hlp_water_build));\n}\n'
             'static void HLP_WaterPolygon( model_t *loadmodel, msurface_t *warpface, int numverts, const float *verts )\n{\n'
             '    float v[HLP_WATER_VERTS][5];\n'
             '    /* A fan of at most 32 corners at a time; after cutting, all but freak shapes are one. */\n'
             '    for(int first=1;first+1<numverts;first+=HLP_WATER_VERTS-2){\n'
             '        int n=Q_min(numverts-first,HLP_WATER_VERTS-1)+1;\n'
             '        for(int i=0;i<n;i++){const float *p=verts+3*(i?first+i-1:0);VectorCopy(p,v[i]);R_TextureCoord(p,warpface,&v[i][3]);}\n'
             '        if(HLP_WaterAdd(&hlp_water_build,(const float (*)[5])v,n))continue;\n'
             '        HLP_WaterFlush(loadmodel,warpface);\n'
             '        if(!HLP_WaterAdd(&hlp_water_build,(const float (*)[5])v,n))gEngfuncs.Host_Error("%s: %i corners\\n",__func__,n);\n'
             '    }\n}\n'
             "static void SubdividePolygon_r( model_t *loadmodel, msurface_t *warpface, int numverts, float *verts )\n{"),
            # The same cuts, longest side first: consecutive pieces are neighbours.
            ("\tfor( int i = 0; i < 3; i++ )\n\t{\n\t\tfloat m = ( mins[i] + maxs[i] ) * 0.5f;",
             "    int hlp_axis[3]={0,1,2};\n"
             "    if(hlp_water_building)for(int a=0;a<2;a++)for(int b=0;b<2-a;b++)\n"
             "        if(maxs[hlp_axis[b]]-mins[hlp_axis[b]]<maxs[hlp_axis[b+1]]-mins[hlp_axis[b+1]]){int c=hlp_axis[b];hlp_axis[b]=hlp_axis[b+1];hlp_axis[b+1]=c;}\n"
             "\tfor( int hlp_cut = 0; hlp_cut < 3; hlp_cut++ )\n\t{\n\t\tconst int i = hlp_axis[hlp_cut];\n\t\tfloat m = ( mins[i] + maxs[i] ) * 0.5f;"),
            ("\tif( numverts != 4 )\n\t\tClearBits( warpface->flags, SURF_DRAWTURB_QUADS );",
             "    if(hlp_water_building){HLP_WaterPolygon(loadmodel,warpface,numverts,verts);return;}\n\tif( numverts != 4 )\n\t\tClearBits( warpface->flags, SURF_DRAWTURB_QUADS );"),
            ("\t// do subdivide\n\tSubdividePolygon_r( loadmodel, fa, fa->numedges, verts[0] );",
             "\t// do subdivide\n"
             "    static cvar_t *mesh;\n"
             "    if(!mesh)mesh=gEngfuncs.pfnGetCvarPointer(\"gl_pocket_watermesh\");\n"
             "    hlp_water_building=mesh&&mesh->value&&FBitSet(fa->flags,SURF_DRAWTURB)&&!Mod_HaveLightmappedWater();\n"
             "\tSubdividePolygon_r( loadmodel, fa, fa->numedges, verts[0] );\n"
             "    if(hlp_water_building){HLP_WaterFlush(loadmodel,fa);hlp_water_building=0;}"),
            ("\tif( !warp->polys ) return;",
             "\tif( !warp->polys ) return;\n"
             "    if(FBitSet(warp->polys->flags,HLP_WATER_MESH_FLAG)){\n"
             "        GL_ResetFogColor();\n"
             "        HLP_GL_WaterMesh(warp->polys,RI.currententity->curstate.scale,RI.rvp.vieworigin[2],reverse,ripples,gp_cl->time,r_turbsin);\n"
             "        GL_SetupFogColorForSurfaces();\n        return;\n    }"),
            ('#include "gl_local.h"', '#include "gl_local.h"\n#include "pocket_water.h"'),
            ("\tif( !warp->polys ) return;", "\tif( !warp->polys ) return;\n    const hlp_water_phase_t phase=HLP_WaterPhase(gp_cl->time);"),
            # Water: GL state is constant across one surface's subdivided
            # polygons. Batch their GPU packets (same words, same order).
            ("\tif( useQuads )\n\t\tpglBegin( GL_QUADS );\n",
             "\tif( useQuads )\n\t\tpglBegin( GL_QUADS );\n    { extern void HLP_GL_WaterBegin(int); HLP_GL_WaterBegin(useQuads); }\n"),
            ("\tif( useQuads )\n\t\tpglEnd();\n\n\tGL_SetupFogColorForSurfaces();",
             "\tif( useQuads )\n\t\tpglEnd();\n    { extern void HLP_GL_WaterEnd(void); HLP_GL_WaterEnd(); }\n\n\tGL_SetupFogColorForSurfaces();"),
            ("\tfloat waveHeight = RI.currententity->curstate.scale;", "\tfloat waveHeight = RI.currententity->curstate.scale;\n    const hlp_water_phase_t phase=HLP_WaterPhase(gp_cl->time);"),
            ("(int)(gp_cl->time * 160.0f + v[1] + v[0]) & 255", "HLP_WaterWaveA(&phase,v[0],v[1])"),
            ("(int)(v[0] * 5.0f + gp_cl->time * 171.0f - v[1]) & 255", "HLP_WaterWaveB(&phase,v[0],v[1])"),
            ("(int)((ot * 0.125f + gp_cl->time) * TURBSCALE) & 255", "HLP_WaterWarp(&phase,ot)"),
            ("(int)((os * 0.125f + gp_cl->time) * TURBSCALE) & 255", "HLP_WaterWarp(&phase,os)"),
            ('#include "gl_local.h"', '#include "gl_local.h"\nextern int HLP_GL_CullBrushBounds(const float *,const float *);'),
            ("\t\tint cull_type = R_CullSurface( psurf, &RI.frustum, RI.frustum.clipFlags );",
             "\t\tint cull_type = R_CullSurface( psurf, &RI.frustum, RI.frustum.clipFlags );\n"
             "        if(cull_type == CULL_VISIBLE && !FBitSet(psurf->flags,SURF_DRAWTURB) &&\n"
             "           HLP_GL_CullBrushBounds(psurf->info->mins,psurf->info->maxs)) continue;"),
            ('#include "gl_local.h"', '#include "gl_local.h"\n#include "of_world.h"\nextern int HLP_GL_DrawWorldPoly(const glpoly2_t *);\nextern int HLP_GL_DrawWorldLightPoly(const glpoly2_t *,float,float);\nextern int HLP_GL_DrawLitSurface(const glpoly2_t *,unsigned,int);\nextern void HLP_GL_MaskedLightmap(int);\nextern void HLP_GL_WorldBatch(int);'),
            ("\t\tfor( ; s != NULL; s = s->texturechain )\n\t\t\tR_RenderBrushPoly( s, CULL_VISIBLE );",
             "    HLP_GL_WorldBatch(1);\n\t\tfor( ; s != NULL; s = s->texturechain )\n\t\t\tR_RenderBrushPoly( s, CULL_VISIBLE );\n    HLP_GL_WorldBatch(0);"),
            ("\t// render static lightmaps first", "    HLP_GL_WorldBatch(1);\n\t// render static lightmaps first"),
            ("\t// draw sorted translucent surfaces\n\tfor( int i = 0; i < num_sorted; i++ )",
             "\t// draw sorted translucent surfaces\n    HLP_GL_WorldBatch(1);\n\tfor( int i = 0; i < num_sorted; i++ )"),
            ("\tR_DrawVBO( drawlightmap, true );", "    HLP_GL_WorldBatch(0);\n\tR_DrawVBO( drawlightmap, true );"),
            ("\t// restore fog here", "    HLP_GL_WorldBatch(0);\n\t// restore fog here"),
            ("static gllightmapstate_t\tgl_lms;", """static gllightmapstate_t\tgl_lms;
void HLP_GL_ReleaseLightmaps(void)
{
    // GL_BuildLightmaps recreates these for every map. Release the previous
    // set before loading new BSP/model data, instead of retaining both sets.
    for(int i=0;i<MAX_LIGHTMAPS;i++)
        if(tr.lightmapTextures[i]) GL_FreeTexture(tr.lightmapTextures[i]);
    memset(tr.lightmapTextures,0,sizeof(tr.lightmapTextures));
}"""),
            ("static void DrawGLPolyChain( glpoly2_t *p, float soffset, float toffset, msurface_t *surf )\n{", """static void DrawGLPolyChainImpl( glpoly2_t *p, float soffset, float toffset, msurface_t *surf );
static void DrawGLPolyChain( glpoly2_t *p, float soffset, float toffset, msurface_t *surf )
{
    HLP_GL_MaskedLightmap(FBitSet(surf->flags, SURF_TRANSPARENT) ||
        RI.currententity->curstate.rendermode == kRenderTransAlpha);
    DrawGLPolyChainImpl(p,soffset,toffset,surf);
    HLP_GL_MaskedLightmap(0);
}
static void DrawGLPolyChainImpl( glpoly2_t *p, float soffset, float toffset, msurface_t *surf )
{"""),
            ("\tDrawGLPoly( fa->polys, 0.0f, 0.0f );\n\tR_RenderDecalsForSurface", """    // A cached static light product needs no second framebuffer pass. All
    // changing/transparent/decaled surfaces keep the stock ordered path.
    qboolean static_light = R_HasLightmap() && !r_lightmap->value && !fa->pdecals &&
        !FBitSet(fa->flags, SURF_DRAWTILED|SURF_CONVEYOR) && fa->dlightframe != tr.framecount &&
        RI.currententity->curstate.rendermode == kRenderNormal;
    for(int m=0;static_light && m<MAXLIGHTMAPS && fa->styles[m]!=255;m++)
        if(r_dynamic->value && g_lightstylevalue[fa->styles[m]] != fa->cached_light[m]) static_light=false;
    if(static_light && HLP_GL_DrawLitSurface(fa->polys,
        R_GetTexture(tr.lightmapTextures[fa->lightmaptexturenum])->texnum,gl_overbright.value!=0)) return;
\tDrawGLPoly( fa->polys, 0.0f, 0.0f );
\tR_RenderDecalsForSurface"""),
            ("\tconst qboolean hasScale = xScale != 0.0f && yScale != 0.0f;\n\n\tpglBegin( GL_POLYGON );", """\tconst qboolean hasScale = xScale != 0.0f && yScale != 0.0f;
    if( !hasScale && !FBitSet(p->flags, SURF_CONVEYOR) && HLP_GL_DrawWorldPoly(p) )
    {
        if( FBitSet(p->flags, SURF_DRAWTILED) ) GL_SetupFogColorForSurfaces();
        return;
    }
    OFGL_SetWorldDraw(1);
\tpglBegin( GL_POLYGON );"""),
            ("\tfor( ; p != NULL; p = p->chain )\n\t{\n\t\tpglBegin( GL_POLYGON );",
             "\tfor( ; p != NULL; p = p->chain )\n\t{\n        if(HLP_GL_DrawWorldLightPoly(p,soffset,toffset)) continue;\n        OFGL_SetWorldDraw(1);\n\t\tpglBegin( GL_POLYGON );"),
            # Ordinary cached faces: texture-chain and static lightmap loops
            # without the per-face call chains (pocket_world_chain.inc).
            ("static void R_BlendLightmaps( void )\n{", '#include "pocket_world_chain.inc"\nstatic void R_BlendLightmaps( void )\n{'),
            ("\t\t\tfor( msurface_t *surf = gl_lms.lightmap_surfaces[i]; surf != NULL; surf = surf->info->lightmapchain )\n\t\t\t{\n\t\t\t\tDrawGLPolyChain( surf->polys, 0.0f, 0.0f, surf );\n\t\t\t}",
             "\t\t\tHLP_BlendLightmapChain( gl_lms.lightmap_surfaces[i] );"),
            ("\t\tfor( ; s != NULL; s = s->texturechain )\n\t\t\tR_RenderBrushPoly( s, CULL_VISIBLE );",
             "\t\tHLP_RenderChain( s, CULL_VISIBLE );"),
            # The world from far to near where the GPU is the limit (pocket_world_order.inc).
            ("\tR_DrawVBO( !r_fullbright->value && !!WORLDMODEL->lightdata, true );\n\n\tfor( int i = 0;",
             "\tR_DrawVBO( !r_fullbright->value && !!WORLDMODEL->lightdata, true );\n    HLP_PaintWorld();\n\n\tfor( int i = 0;"),
            # Decals drawn after the lighting ("Late decals" there).
            ("\t\t// batch decals to draw later\n",
             "\t\tif( fa->pdecals && HLP_DecalsLate( fa ))\n\t\t{\n\t\t\thlp_late.faces[hlp_late.n++] = fa;\n\t\t\treturn;\n\t\t}\n"
             "\t\t// batch decals to draw later\n"),
            ("\t\tDrawDecalsBatch();\n\t\tGL_ResetFogColor();\n\t\tR_BlendLightmaps();\n",
             "\t\tDrawDecalsBatch();\n\t\tGL_ResetFogColor();\n\t\tR_BlendLightmaps();\n\t\tHLP_DrawLateDecals();\n"),
            ("\tDrawDecalsBatch();\n\n\tGL_ResetFogColor();\n\tR_BlendLightmaps();\n",
             "\tDrawDecalsBatch();\n\n\tGL_ResetFogColor();\n\tR_BlendLightmaps();\n\tHLP_DrawLateDecals();\n"),
            # Brush entities' sorted surfaces take the same per-face path.
            ("    HLP_GL_WorldBatch(1);\n\tfor( int i = 0; i < num_sorted; i++ )",
             "    HLP_GL_WorldBatch(1);\n    hlp_model_run hlp_run = { .fast = !HLP_GL_LitCacheActive(), .detail = r_detailtextures.value != 0.0f };\n\tfor( int i = 0; i < num_sorted; i++ )"),
            ("\t\t\tR_RenderBrushPoly( gpGlobals->draw_surfaces[i].surf, gpGlobals->draw_surfaces[i].cull );",
             "\t\t{\n\t\t\tif( allow_vbo ) hlp_run.bound = NULL;\n"
             "\t\t\tHLP_RenderModelSurface( gpGlobals->draw_surfaces[i].surf, gpGlobals->draw_surfaces[i].cull, &hlp_run );\n\t\t}"),
            # New luxels: the face is not as it was (pocket_gl_quick.inc).
            ("\t\tR_UpdateSurfaceCachedLight( fa );\n", "\t\tR_UpdateSurfaceCachedLight( fa );\n\t\tHLP_GL_QuickDrop( fa );\n"),
            ("\tfor( int i = 0; i < num_sorted; i++ )\n\t{\n\t\tif( !allow_vbo",
             "\tif( HLP_MovingLights( ))\n\t\tfor( int i = 0; i < num_sorted; i++ )\n\t\t\tif( gpGlobals->draw_surfaces[i].surf->dlightframe == tr.framecount ) HLP_LightInPlace( gpGlobals->draw_surfaces[i].surf );\n\tfor( int i = 0; i < num_sorted; i++ )\n\t{\n\t\tif( !allow_vbo"),
            # Pocket trade-off (r_pocket_occlude): brush entities behind world walls.
            ("\tif( R_CullBox( mins, maxs ))\n\t\treturn;\n\n\tHLP_ClearSurfaceRange",
             "\tif( R_CullBox( mins, maxs ))\n\t\treturn;\n"
             "\t{ extern int HLP_OccludedBox( const void *, const float *, const float *, int );\n"
             "\t  if( HLP_OccludedBox( e, mins, maxs, 2 )) return; }\n\n\tHLP_ClearSurfaceRange")])
        # Pocket trade-offs (pocket_detail.c): beams behind world walls are
        # skipped after their noise update (the shared random sequence is
        # unchanged), and distant beams use fewer, longer segments.
        overlay.patch("ref/gl/gl_beams.c", [
            ("\tif( pbeam->type == TE_BEAMPOINTS && R_BeamCull( pbeam->source, pbeam->target, 0 ))",
             "\textern int HLP_OccludedSegment( const void *, const float *, const float * );\n"
             "\tif( pbeam->type == TE_BEAMPOINTS && ( R_BeamCull( pbeam->source, pbeam->target, 0 ) ||\n"
             "\t\tHLP_OccludedSegment( pbeam, pbeam->source, pbeam->target )))"),
            ("\tif( segments > NOISE_DIVISIONS )\n\t\tsegments = NOISE_DIVISIONS;\n\n\tdiv = 1.0f / (segments - 1);\n\tlength *= 0.01f;",
             "\tif( segments > NOISE_DIVISIONS )\n\t\tsegments = NOISE_DIVISIONS;\n"
             "\t{ extern int HLP_BeamSegments( const float *, const float *, int );\n"
             "\t  segments = HLP_BeamSegments( source, delta, segments ); }\n\n\tdiv = 1.0f / (segments - 1);\n\tlength *= 0.01f;")])
        # Visual transforms use their established kernel; simulation uses
        # the compensated float kernel. Precise double APIs remain separate.
        # Translucent sort: each entity's render mode and view distance are
        # computed once instead of in every comparison (two render-mode
        # lookups through Mod_Extradata per compare). The comparator returns
        # the same result for every pair, so qsort makes the same moves.
        # A temporary glow sprite (tau sparks) asks for line of sight every other
        # frame; iuser3 is unused in temporary entities and zero at first.
        overlay.patch("ref/gl/gl_sprite.c", [
            ("\t\tblend = R_SpriteGlowBlend( origin, e->curstate.rendermode, e->curstate.renderfx, pscale );",
             """\t\tconst int hlp_frame = ( tr.framecount & 0xffffff ) << 1;
		if( r_pocket_debris.value && e->index <= 0 && e->curstate.renderfx == kRenderFxNoDissipation &&
			e->curstate.iuser3 && ( e->curstate.iuser3 & ~1 ) == hlp_frame - 2 )
		{
			blend = e->curstate.iuser3 & 1;
			e->curstate.iuser3 = 0;
		}
		else
		{
		blend = R_SpriteGlowBlend( origin, e->curstate.rendermode, e->curstate.renderfx, pscale );
		e->curstate.iuser3 = e->index <= 0 ? hlp_frame | ( blend > 0.01f ) : e->curstate.iuser3;
		}"""),
            ("static qboolean R_SpriteOccluded( cl_entity_t *e,", "extern convar_t r_pocket_debris;\nstatic qboolean R_SpriteOccluded( cl_entity_t *e,"),
            # The translucent sort culls sprites with this same code
            # (HLP_TransSkip). One out-of-line copy, with the fused
            # multiply-adds R_DrawSpriteModel was compiled with, written
            # out, so both places get bit-identical boxes.
            ("\t// scale original bbox (no rotation for sprites)\n\tVectorScale( e->model->mins, scale, sprite_mins );\n\tVectorScale( e->model->maxs, scale, sprite_maxs );\n\n\tVectorAdd( sprite_mins, origin, sprite_mins );\n\tVectorAdd( sprite_maxs, origin, sprite_maxs );\n",
             "\t// scale original bbox (no rotation for sprites)\n\tfor( int k = 0; k < 3; k++ )\n\t{\n\t\tsprite_mins[k] = __builtin_fmaf( e->model->mins[k], scale, origin[k] );\n\t\tsprite_maxs[k] = __builtin_fmaf( e->model->maxs[k], scale, origin[k] );\n\t}\n"),
            ("static qboolean R_CullSpriteModel( cl_entity_t *e, vec3_t origin )\n{",
             "__attribute__(( noinline )) qboolean HLP_CullSpriteModel( cl_entity_t *e, vec3_t origin )\n{"),
            ("\t\tif( R_CullSpriteModel( e, origin ))", "\t\tif( e != hlp_sprite_unculled && HLP_CullSpriteModel( e, origin ))"),
            ("extern convar_t r_pocket_debris;\nstatic qboolean R_SpriteOccluded(", "cl_entity_t *hlp_sprite_unculled; // the translucent sort found it in view\nextern convar_t r_pocket_debris;\nstatic qboolean R_SpriteOccluded(")])
        # One time difference in double, the rest in float.
        # Quake's alias models do not exist in Half-Life. Without a loader their
        # 184 KB of conversion tables are dropped; the engine reports the model.
        overlay.patch("ref/gl/gl_alias.c", [
            ("\tif( loaded ) *loaded = false;\n\tconst daliashdr_t *pinmodel", "\tif( loaded ) *loaded = false;\n\tgEngfuncs.Con_Printf( S_ERROR \"%s: Quake models are not supported\\n\", mod->name );\n\treturn;\n\tconst daliashdr_t *pinmodel")])
        overlay.patch("ref/gl/gl_rpart.c", [
            ("int alpha = 255 * (p->die - gp_cl->time) * 16.0f;", "int alpha = (float)( p->die - gp_cl->time ) * ( 255.0f * 16.0f );")])
        overlay.patch("ref/gl/gl_rmain.c", [
            ("static int R_TransEntityCompare( const void *a, const void *b )\n{",
             HLP_TRANS_SORT + "static int R_TransEntityCompare( const void *a, const void *b )\n{"),
            ("\t\tqsort( tr.draw_list->trans_entities, tr.draw_list->num_trans_entities, sizeof( cl_entity_t* ), R_TransEntityCompare );",
             "\t\ttr.draw_list->num_trans_entities = HLP_SortTransEntities( tr.draw_list->trans_entities, tr.draw_list->num_trans_entities );"),
            ("\ttr.draw_list->num_trans_entities = 0;\n", "\ttr.draw_list->num_trans_entities = 0;\n\tHLP_NoteClear();\n"),
            ("\t\ttr.draw_list->trans_entities[tr.draw_list->num_trans_entities] = clent;\n",
             "\t\ttr.draw_list->trans_entities[tr.draw_list->num_trans_entities] = clent;\n"
             "\t\tif( type == ET_TEMPENTITY ) HLP_NoteTent( clent, tr.draw_list->num_trans_entities );\n"),
            # Only the pulse, strobe and flicker effects use the entity index.
            # Reading it first cost a cache miss for every translucent entity.
            ("\tint blend = 0;\n\tfloat offset = ((int)e->index ) * 363.0f; // Use ent index to de-sync these fx\n",
             "\tint blend = 0;\n#define offset ( ((int)e->index ) * 363.0f ) // Use ent index to de-sync these fx\n"),
            ("\tblend = bound( 0, blend, 255 );\n\n\treturn blend;", "\tblend = bound( 0, blend, 255 );\n#undef offset\n\n\treturn blend;"),
            ("\t\tcase mod_studio:\n\t\t\tR_DrawStudioModel( RI.currententity );\n\t\t\tbreak;\n\t\tcase mod_sprite:\n\t\t\tR_DrawSpriteModel( RI.currententity );\n\t\t\tbreak;\n\t\tdefault:",
             "\t\tcase mod_studio:\n\t\t\tR_DrawStudioModel( RI.currententity );\n\t\t\tbreak;\n\t\tcase mod_sprite:\n\t\t\thlp_sprite_unculled = HLP_TransCull( i ) == 2 ? RI.currententity : NULL;\n\t\t\tR_DrawSpriteModel( RI.currententity );\n\t\t\thlp_sprite_unculled = NULL;\n\t\t\tbreak;\n\t\tdefault:"),
            ("\t\tRI.currententity = tr.draw_list->trans_entities[i];\n\t\tRI.currentmodel = RI.currententity->model;\n\n\t\t// handle studiomodels with custom rendermodes on texture",
             "\t\tif( HLP_TransSkipped( i ))\n\t\t\tcontinue;\n\t\tRI.currententity = tr.draw_list->trans_entities[i];\n\t\tRI.currentmodel = RI.currententity->model;\n\n\t\t// handle studiomodels with custom rendermodes on texture"),
            # Translucent water goes in front of the view model, which then is the last
            # thing that uses depth (of_gl1.c, ofgl_DepthRangef). The weapon is drawn
            # in front of everything either way.
            ("\tif( !FBitSet( RI.rvp.flags, RF_ONLY_CLIENTDRAW ))\n\t\tR_DrawViewModel();",
             "\tR_DrawWaterSurfaces();\n\tif( !FBitSet( RI.rvp.flags, RF_ONLY_CLIENTDRAW ))\n\t\tR_DrawViewModel();"),
            ("\tR_DrawEntitiesOnList();\n\n\tR_DrawWaterSurfaces();", "\tR_DrawEntitiesOnList();"),
            # The world hides whatever the colour buffer held, unless the eye is
            # inside a wall or outside the map, where nothing is drawn.
            ("\tR_Clear( ~0 );", """	{
		extern void HLP_GL_WorldFrame( int );
		const mleaf_t *leaf = FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) ? RI.viewleaf : NULL; // R_SetupFrame
		HLP_GL_WorldFrame( leaf && leaf->contents != CONTENTS_SOLID && !FBitSet( RI.rvp.flags, RF_DRAW_OVERVIEW|RF_ONLY_CLIENTDRAW ) &&
			!ENGINE_GET_PARM( PARM_DEV_OVERVIEW ) && !gl_wireframe.value &&
			RI.rvp.viewport[0] == 0 && RI.rvp.viewport[1] == 0 &&
			RI.rvp.viewport[2] == gpGlobals->width && RI.rvp.viewport[3] == gpGlobals->height );
	}
	R_Clear( ~0 );"""),
            ("\tR_DrawWorld();", "    extern void HLP_ProfileRender(unsigned,int);\n    HLP_ProfileRender(0,1);\n\tR_DrawWorld();\n    HLP_ProfileRender(0,0);"),
            ("\tR_RenderScene();", "    extern int HLP_TrigVisual(int);\n    int old_math=HLP_TrigVisual(1);\n\tR_RenderScene();\n    HLP_TrigVisual(old_math);")])
        overlay.patch("ref/gl/gl_context.c", [
            ("static void R_NewMap( void )\n{", "static void R_NewMap( void )\n{\n    extern void HLP_LightCacheReset(void);\n    HLP_LightCacheReset();\n    extern void HLP_GL_ResetWorld(void);\n    extern void HLP_GL_ResetWorldList(void);\n    HLP_GL_ResetWorldList();\n    HLP_GL_ResetWorld();"),
            ("\tR_ResetRipples();", "\tR_ResetRipples();\n    extern void HLP_GL_PrepareStudioLOD(void);\n    HLP_GL_PrepareStudioLOD();")])
        overlay.patch("engine/common/mod_studio.c", [
            ("static sv_blending_interface_t gBlendAPI =", '#include "pocket_studio_preload.inc"\nstatic sv_blending_interface_t gBlendAPI ='),
            ("\tmod->cache.data = Mem_Realloc( mod->mempool, mod->cache.data, phdr->texturedataindex );", """    // Models merged with a separate T.mdl have no inline pixel payload.
    // Their texturedataindex is zero: preserve the merged buffer and length.
    if( phdr->texturedataindex <= 0 || phdr->texturedataindex > phdr->length ) return phdr;
\tmod->cache.data = Mem_Realloc( mod->mempool, mod->cache.data, phdr->texturedataindex );""")])
    if renderer != "gpu":
        overlay.patch("engine/common/mod_studio.c", [
            ("static sv_blending_interface_t gBlendAPI =", '#include "pocket_studio_preload.inc"\nstatic sv_blending_interface_t gBlendAPI =')])
    studio_name="engine/common/mod_studio.c"
    studio=overlay.files[studio_name].read_text()
    # Bone memos outlive the hull cache: generations retire them (pose_memo.h).
    studio=studio.replace('void Mod_ClearStudioCache( void )',
        '#include "pocket_server_bones.inc"\n#include "pocket_server_pose.inc"\nvoid Mod_ClearStudioCache( void )')
    studio=studio.replace('\tMod_StudioCalcBoneAdj( adj, pcontroller );',
        '\tMod_StudioCalcBoneAdj( adj, pcontroller );\n    hlp_bone_pose_t *cached=HLP_ServerBonePose(panim,frame,s,pcontroller);')
    studio=studio.replace('R_StudioCalcBones( frame, s, &pbone[i], &panim[i], adj, pos[i], q[i] );',
        'HLP_ServerBone( cached, i, frame, s, &pbone[i], &panim[i], adj, pos[i], q[i] );')
    first='\tMod_StudioCalcRotations( boneused, numbones, pcontroller, pos, q, pseqdesc, panim, f );\n'
    entity='\tMatrix3x4_CreateFromEntity( studio_transform, angles, origin, 1.0f );\n'
    if studio.count(first)!=1 or studio.count(entity)!=1 or not studio.count(entity+'''
\tfor( j = numbones - 1; j >= 0; j-- )
\t{
\t\ti = boneused[j];

\t\tMatrix3x4_FromOriginQuat( bonematrix, q[i], pos[i] );
\t\tif( pbones[i].parent == -1 )
\t\t\tMatrix3x4_ConcatTransforms( studio_bones[i], studio_transform, bonematrix );
\t\telse Matrix3x4_ConcatTransforms( studio_bones[i], studio_bones[pbones[i].parent], bonematrix );
\t}
}
'''):raise ValueError("Review server pose memo")
    studio=studio.replace(first,'''    uint32_t hlp_key[HLP_POSE_MEMO_WORDS];int hlp_hit;
    hlp_pose_tag_t *hlp_entry=HLP_ServerPoseMemo(hlp_key,pseqdesc,panim,sequence,f,numbones,iBone,pcontroller,pblending,angles,origin,&hlp_hit);
    if(hlp_hit){
        Matrix3x4_CreateFromEntity( studio_transform, angles, origin, 1.0f );
        HLP_ServerPoseCopy(hlp_entry,boneused,numbones,studio_bones,0);
        return;
    }
'''+first,1)
    studio=studio.replace(entity+'''
\tfor( j = numbones - 1; j >= 0; j-- )
\t{
\t\ti = boneused[j];

\t\tMatrix3x4_FromOriginQuat( bonematrix, q[i], pos[i] );
\t\tif( pbones[i].parent == -1 )
\t\t\tMatrix3x4_ConcatTransforms( studio_bones[i], studio_transform, bonematrix );
\t\telse Matrix3x4_ConcatTransforms( studio_bones[i], studio_bones[pbones[i].parent], bonematrix );
\t}
''',entity+'''
\tfor( j = numbones - 1; j >= 0; j-- )
\t{
\t\ti = boneused[j];

\t\tMatrix3x4_FromOriginQuat( bonematrix, q[i], pos[i] );
\t\tif( pbones[i].parent == -1 )
\t\t\tMatrix3x4_ConcatTransforms( studio_bones[i], studio_transform, bonematrix );
\t\telse Matrix3x4_ConcatTransforms( studio_bones[i], studio_bones[pbones[i].parent], bonematrix );
\t}
\tif( hlp_entry )
\t{
\t\tHLP_ServerPoseCopy( hlp_entry, boneused, numbones, studio_bones, 1 );
\t\tHLP_PoseMemoStore( hlp_entry, hlp_key, mod_studiohdr->numbones );
\t}
''',1)
    # Hitbox hulls: built in the memory of the cache, from the bones they need
    # (pocket_studio_hulls.inc).
    for before,after in (
        ('\tuint    current_plane;\n','\tuint    trig_mode;\n'),
        ('static hull_t\t\t\tcache_hull[MAXSTUDIOBONES];\nstatic hull_t\t\t\tstudio_hull[MAXSTUDIOBONES];\n',
         '#define HLP_HULL_BOXES\t\t256\nstatic hull_t\t\t\tcache_hull[HLP_HULL_BOXES];\nstatic hull_t\t\t\t*studio_hull = cache_hull;\n'),
        ('static uint\t\t\tstudio_hull_hitgroup[MAXSTUDIOBONES];\nstatic uint\t\t\tcache_hull_hitgroup[MAXSTUDIOBONES];\n',
         'static uint\t\t\tcache_hull_hitgroup[HLP_HULL_BOXES];\nstatic uint\t\t\t*studio_hull_hitgroup = cache_hull_hitgroup;\n'),
        ('static mplane_t\t\t\tstudio_planes[MAXSTUDIOBONES * 6];\nstatic mplane_t\t\t\tcache_planes[MAXSTUDIOBONES * 6];\n',
         'static mplane_t\t\t\tcache_planes[HLP_HULL_BOXES * 6];\nstatic mplane_t\t\t\t*studio_planes = cache_planes;\n'),
        ('static int\t\t\tcache_current_plane;\n','#include "pocket_studio_hulls.inc"\n'),
        ('\tif( studio_hull[0].planes != NULL )\n','\tif( cache_hull[0].planes != NULL )\n'),
        ('''\tfor( int i = 0; i < MAXSTUDIOBONES; i++ )
\t{
\t\tstudio_hull[i].clipnodes16 = (mclipnode16_t *)box_clipnodes16;
\t\tstudio_hull[i].planes = &studio_planes[i*6];
\t\tstudio_hull[i].firstclipnode = 0;
\t\tstudio_hull[i].lastclipnode = 5;
''','''\tfor( int i = 0; i < HLP_HULL_BOXES; i++ )
\t{
\t\tcache_hull[i].clipnodes16 = (mclipnode16_t *)box_clipnodes16;
\t\tcache_hull[i].planes = &cache_planes[i*6];
\t\tcache_hull[i].firstclipnode = 0;
\t\tcache_hull[i].lastclipnode = 5;
'''),
        ('\tcache_current_hull = cache_current_plane = 0;\n','\tcache_current_hull = 0;\n'),
        ('\tif( numhitboxes + cache_current_hull >= MAXSTUDIOBONES )\n\t\tMod_ClearStudioCache();\n\n',''),
        ('\tpCache->current_plane = cache_current_plane;\n','\tpCache->trig_mode = hlp_trig_visual_math;\n'),
        ('''\tmemcpy( &cache_hull[cache_current_hull], hull, numhitboxes * sizeof( hull_t ));
\tmemcpy( &cache_planes[cache_current_plane], studio_planes, numhitboxes * sizeof( mplane_t ) * 6 );
\tmemcpy( &cache_hull_hitgroup[cache_current_hull], studio_hull_hitgroup, numhitboxes * sizeof( uint ));

''',''),
        ('\tcache_current_plane += numhitboxes * 6;\n',''),
        ('model_t *model, hull_t *hull, int numhitboxes )\n','model_t *model, int numhitboxes )\n'),
        ('\t\tif( pCached->sequence != sequence )\n\t\t\tcontinue;\n',
         '\t\tif( pCached->sequence != sequence || pCached->trig_mode != hlp_trig_visual_math )\n\t\t\tcontinue;\n'),
        ('''\t\t\tmemcpy( studio_planes, &cache_planes[bonecache->current_plane], bonecache->numhitboxes * sizeof( mplane_t ) * 6 );
\t\t\tmemcpy( studio_hull_hitgroup, &cache_hull_hitgroup[bonecache->current_hull], bonecache->numhitboxes * sizeof( uint ));
\t\t\tmemcpy( studio_hull, &cache_hull[bonecache->current_hull], bonecache->numhitboxes * sizeof( hull_t ));

''','\t\t\tHLP_UseStudioHulls( bonecache->current_hull );\n'),
        ('\tmstudiobbox_t *phitbox = (mstudiobbox_t *)((byte *)mod_studiohdr + mod_studiohdr->hitboxindex);\n\n\tif( SV_IsValidEdict( pEdict )',
         '\tmstudiobbox_t *phitbox = (mstudiobbox_t *)((byte *)mod_studiohdr + mod_studiohdr->hitboxindex);\n\tHLP_PlaceStudioHulls( mod_studiohdr->numhitboxes );\n#ifdef HLP_CHECK_WORK\n\tHLP_CheckHitboxBones( model, frame, sequence, angles2, origin, pcontroller, pblending );\n#endif\n\n\tif( SV_IsValidEdict( pEdict )'),
        ('pcontroller, pblending, model, studio_hull, *numhitboxes );\n','pcontroller, pblending, model, *numhitboxes );\n'),
        ('''\t\tnumbones = mod_studiohdr->numbones;
\t\tfor( i = 0; i < mod_studiohdr->numbones; i++ )
\t\t\tboneused[(numbones - i) - 1] = i;
''','\t\tnumbones = HLP_HitboxBones( boneused, pbones ); // only Mod_HullForStudio asks for all bones\n'),
        ('\t\tR_StudioSlerpBones( mod_studiohdr->numbones, q, pos, q2, pos2, s );\n','\t\tHLP_SlerpUsedBones( boneused, numbones, q, pos, q2, pos2, s );\n'),
        ('\t\t\tR_StudioSlerpBones( mod_studiohdr->numbones, q3, pos3, q4, pos4, s );\n','\t\t\tHLP_SlerpUsedBones( boneused, numbones, q3, pos3, q4, pos4, s );\n'),
        ('\t\t\tR_StudioSlerpBones( mod_studiohdr->numbones, q, pos, q3, pos3, s );\n','\t\t\tHLP_SlerpUsedBones( boneused, numbones, q, pos, q3, pos3, s );\n')):
        if studio.count(before)!=1:raise ValueError("Review hitbox hulls: "+before)
        studio=studio.replace(before,after)
    # The two planes of a hitbox axis share their normal, its bone-origin dot
    # product and its |normal|.size term: build them together with the same
    # expressions (same rounding and contraction), in the same order.
    hull_planes="""\t\tMod_SetStudioHullPlane( j + 0, phitbox[i].bone, 0, phitbox[i].bbmax[0], size );
\t\tMod_SetStudioHullPlane( j + 1, phitbox[i].bone, 0, phitbox[i].bbmin[0], size );
\t\tMod_SetStudioHullPlane( j + 2, phitbox[i].bone, 1, phitbox[i].bbmax[1], size );
\t\tMod_SetStudioHullPlane( j + 3, phitbox[i].bone, 1, phitbox[i].bbmin[1], size );
\t\tMod_SetStudioHullPlane( j + 4, phitbox[i].bone, 2, phitbox[i].bbmax[2], size );
\t\tMod_SetStudioHullPlane( j + 5, phitbox[i].bone, 2, phitbox[i].bbmin[2], size );
"""
    hull_plane_fn="static void Mod_SetStudioHullPlane( int planenum, int bone, int axis, float offset, const vec3_t size )\n"
    if studio.count(hull_planes)!=1 or studio.count(hull_plane_fn)!=1:raise ValueError("Review hitbox planes")
    studio=studio.replace(hull_planes,"\t\tHLP_SetStudioHullBox( j, phitbox[i].bone, phitbox[i].bbmin, phitbox[i].bbmax, size );\n")
    studio=studio.replace(hull_plane_fn,"""static inline void HLP_SetStudioHullBox( int planenum, int bone, const vec3_t bbmin, const vec3_t bbmax, const vec3_t size )
{
\tfor( int axis = 0; axis < 3; axis++ )
\t{
\t\tmplane_t *hi = &studio_planes[planenum + axis * 2], *lo = hi + 1;
\t\tvec3_t normal;

\t\tnormal[0] = studio_bones[bone][0][axis];
\t\tnormal[1] = studio_bones[bone][1][axis];
\t\tnormal[2] = studio_bones[bone][2][axis];

\t\tconst float dot = (normal[0] * studio_bones[bone][0][3]) + (normal[1] * studio_bones[bone][1][3]) + (normal[2] * studio_bones[bone][2][3]);
\t\tconst float extent = DotProductFabs( normal, size );

\t\thi->type = 5;
\t\tVectorCopy( normal, hi->normal );
\t\thi->dist = dot + bbmax[axis];
\t\thi->dist += extent;
\t\tlo->type = 5;
\t\tVectorCopy( normal, lo->normal );
\t\tlo->dist = dot + bbmin[axis];
\t\tlo->dist -= extent;
\t}
}

static void __attribute__((unused)) Mod_SetStudioHullPlane( int planenum, int bone, int axis, float offset, const vec3_t size )
""")
    overlay.patch(studio_name,[((source/studio_name).read_text(),studio)])
    overlay.patch("3rdparty/library_suffix/include/build.h", [
        ("\t#if defined __ORBIS__", "\t#if defined __OPENFPGAOS__\n\t\t#define XASH_OPENFPGAOS 1\n\t#elif defined __ORBIS__")])
    overlay.patch("3rdparty/library_suffix/include/buildenums.h", [
        ("#if XASH_WIN32", "#define PLATFORM_OPENFPGAOS 1000\n#if XASH_OPENFPGAOS\n\t#define XASH_PLATFORM PLATFORM_OPENFPGAOS\n#elif XASH_WIN32")])
    overlay.patch("3rdparty/library_suffix/src/library_suffix.c", [
        ("\tcase PLATFORM_WIN32:", '\tcase PLATFORM_OPENFPGAOS:\n\t\treturn "openfpgaos";\n\tcase PLATFORM_WIN32:')])
    overlay.patch("engine/platform/platform.h", [
        ("#if XASH_SDL || XASH_DOS\n", "#if XASH_SDL || XASH_DOS || XASH_OPENFPGAOS\n")])
    overlay.patch("engine/common/system.c", [
        ("#elif XASH_POSIX && !XASH_ANDROID && !XASH_NSWITCH",
         "#elif XASH_POSIX && !XASH_ANDROID && !XASH_NSWITCH && !XASH_OPENFPGAOS"),
        # Keep the fatal text for the final screen and the next start.
        ("\tQ_vsnprintf( text, MAX_PRINT_MSG, error, argptr );\n\tva_end( argptr );\n",
         "\tQ_vsnprintf( text, MAX_PRINT_MSG, error, argptr );\n\tva_end( argptr );\n"
         "\t{ extern void HLP_FatalError( const char * ); HLP_FatalError( text ); }\n")])
    # Point traces are expensive even for entities nowhere near a moving
    # platform. Retain the original bounds test after the trace as well:
    # clients refresh their hull there and must take the original path.
    pusher_trace = """\t\tpusher->v.solid = SOLID_NOT;
\t\tblock = SV_TestEntityPosition( check, pusher );
\t\tpusher->v.solid = oldsolid;
\t\tif( block ) continue;

\t\t// if the entity is standing on the pusher, it will definately be moved
"""
    pusher_replacements = []
    for standing, low, high in (
        ("\t\tif( !( FBitSet( check->v.flags, FL_ONGROUND ) && check->v.groundentity == pusher ))", "mins", "maxs"),
        ("\t\tif( !(( check->v.flags & FL_ONGROUND ) && check->v.groundentity == pusher ))", "pusher->v.absmin", "pusher->v.absmax")):
        reject = f"""        // Non-client bounds cannot change in SV_TestEntityPosition.
        // Standing riders and clients retain every original collision query.
        if( !FBitSet(check->v.flags, FL_CLIENT|FL_FAKECLIENT) &&
            !(FBitSet(check->v.flags, FL_ONGROUND) && check->v.groundentity == pusher) &&
            (check->v.absmin[0] >= {high}[0] || check->v.absmin[1] >= {high}[1] ||
             check->v.absmin[2] >= {high}[2] || check->v.absmax[0] <= {low}[0] ||
             check->v.absmax[1] <= {low}[1] || check->v.absmax[2] <= {low}[2]))
            continue;
"""
        pusher_replacements.append((pusher_trace + standing, reject + pusher_trace + standing))
    pusher_replacements += [
        ('static qboolean SV_TryThink( edict_t *ent, double frametime, double time )',
         '#include "pocket_think_time.h"\n#include "pocket_think_spread.inc"\nstatic qboolean SV_TryThink( edict_t *ent, float frametime, double time )'),
        ('''\tfloat thinktime = ent->v.nextthink;
\tif( thinktime <= 0.0f || thinktime > ( time + frametime ))
\t\treturn false;

\t// don't let things stay in the past.
\t// it is possible to start that way
\t// by a trigger with a local time.
\tif( thinktime < time )
\t\tthinktime = time;''',
         '''\tfloat thinktime;
    if( !HLP_ThinkTime(ent->v.nextthink,frametime,time,&thinktime) ) return false;
    if( FBitSet( ent->v.flags, FL_MONSTER ))
    {
        static convar_t *spread;
        if( !spread ) spread = Cvar_Get( "sv_pocket_spread", "1", 0, "leave monsters to the next frame when this one did its share (0: all at once)" );
        if( HLP_ThinkLater( NUM_FOR_EDICT( ent ), sv.framecount, spread->value != 0.0f )) return false;
    }'''),
        ('static qboolean SV_CanBlock( edict_t *ent )',
         '#include <stddef.h>\n#include "pocket_pusher_candidates.inc"\nstatic qboolean SV_CanBlock( edict_t *ent )'),
        ('for( int e = 1; e < svgame.numEntities; e++ )',
         'for( int e = HLP_PusherNext(0); e < svgame.numEntities; e = HLP_PusherNext(e) )')]
    overlay.patch("engine/server/sv_phys.c", pusher_replacements)
    phys_name="engine/server/sv_phys.c"
    phys=overlay.files[phys_name].read_text()
    phys=physics_overlay.physics_loop(phys)
    phys=phys.replace('void SV_Physics( void )\n{','#include "pocket_schedule.inc"\nvoid SV_Physics( void )\n{')
    phys=phys.replace('// treat each object in turn','HLP_ScheduleBegin();\n\t// treat each object in turn')
    phys=phys.replace('for( int i = 0; i < svgame.numEntities; i++ )',
        'for( int i = HLP_ScheduleNext(-1); i < svgame.numEntities; i = HLP_ScheduleNext(i) )')
    # Every physics tick walked all 256 server lightstyles (1.3 KiB apart, two
    # D-cache misses each). Unused styles (empty pattern, length 0) only get
    # value 1.0 and an unread time: SV_SetLightStyle overwrites time before
    # any pattern makes it visible to saves or clients. Run the stock loop on
    # the first tick after SV_ClearWorld/SV_SetLightStyle, recording styles
    # with a pattern; later ticks update just those, in the same order.
    lightstyles_old="""static void SV_RunLightStyles( void )
{
\t// run lightstyles animation
\tfor( int i = 0; i < MAX_LIGHTSTYLES; i++ )
\t{
\t\tlightstyle_t *ls = &sv.lightstyles[i];"""
    lightstyles_new="""int hlp_lightstyles_full = 1;
static unsigned char hlp_lightstyle_active[MAX_LIGHTSTYLES];
static int hlp_lightstyle_count;
static void SV_RunLightStyles( void )
{
\tconst int hlp_full = hlp_lightstyles_full;
\tif( hlp_full ) { hlp_lightstyle_count = 0; hlp_lightstyles_full = 0; }
\t// run lightstyles animation
\tfor( int n = 0; hlp_full ? n < MAX_LIGHTSTYLES : n < hlp_lightstyle_count; n++ )
\t{
\t\tconst int i = hlp_full ? n : hlp_lightstyle_active[n];
\t\tlightstyle_t *ls = &sv.lightstyles[i];
\t\tif( hlp_full && ls->length ) hlp_lightstyle_active[hlp_lightstyle_count++] = (unsigned char)i;"""
    if phys.count(lightstyles_old)!=1:raise ValueError("Review SV_RunLightStyles")
    phys=phys.replace(lightstyles_old,lightstyles_new)
    overlay.patch(phys_name,[((source/phys_name).read_text(),phys)])
    world_source=(source/"engine/server/sv_world.c").read_text()
    water_start=world_source.index("static void SV_WaterLinks(")
    water_end=world_source.index("\n/*",water_start)
    water=world_source[water_start:water_end]
    water_fast=water.replace("\tlink_t\t*l, *next;", "    link_t *l=node->solid_edicts.next;\n    unsigned count=0,index=0;\n    edict_t **candidates=HLP_WaterCandidates(node,&count);")
    water_fast=water_fast.replace("for( l = node->solid_edicts.next; l != &node->solid_edicts; l = next )",
        "for( ; candidates ? index<count : l!=&node->solid_edicts; )")
    water_fast=water_fast.replace("\t\tnext = l->next;\n\t\ttouch = EDICT_FROM_AREA( l );",
        "        if(candidates)touch=candidates[index++];\n        else {touch=EDICT_FROM_AREA(l);l=l->next;}")
    bounds="\t\tif( !BoundsIntersect( origin, origin, touch->v.absmin, touch->v.absmax ))\n\t\t\tcontinue;\n"
    if water_fast.count(bounds)!=1:raise ValueError("Review water broad phase")
    water_fast=water_fast.replace(bounds,"").replace("\t\tmod = SV_ModelHandle( touch->v.modelindex );",
        bounds+"\n        if(RankForContents(touch->v.skin)<=RankForContents(*pCont))continue;\n\t\tmod = SV_ModelHandle( touch->v.modelindex );")
    overlay.patch("engine/server/sv_world.c",[
        ('#include "pm_local.h"','#include "pm_local.h"\n#include "pocket_trace_init.h"'),
        ('PM_InitTrace(', 'HLP_InitTrace('),
        # Both move paths initialize trace through SV_ClipMoveToEntity and
        # assign every other member before traversing links or portals.
        ('\tmoveclip_t clip = { 0 };','\tmoveclip_t clip;'),
        ('\tmemset( &clip, 0, sizeof( moveclip_t ));\n',''),
        ("static int\tsv_numareanodes;",'static int\tsv_numareanodes;\n#include "pocket_water_links.inc"\n#include "pocket_link_leafs.inc"'),
        ("void SV_ClearWorld( void )\n{","void SV_ClearWorld( void )\n{\n    extern int hlp_lightstyles_full;\n    hlp_lightstyles_full=1;\n    HLP_PhysicsChanged();\n    memset(hlp_point_cache,0,sizeof hlp_point_cache);\n    { extern void HLP_RegionReset(const hull_t *); HLP_RegionReset(sv.worldmodel->hulls); }\n    memset(hlp_link_leafs,0,sizeof hlp_link_leafs);"),
        ("void SV_SetLightStyle( int style, const char* s, float f )\n{","void SV_SetLightStyle( int style, const char* s, float f )\n{\n    extern int hlp_lightstyles_full;\n    hlp_lightstyles_full=1;"),
        ("\tRemoveLink( &ent->area );","    if(ent->v.solid==SOLID_NOT)HLP_PhysicsChanged();\n\tRemoveLink( &ent->area );"),
        ("\t// link it in","    if(ent->v.solid==SOLID_NOT)HLP_PhysicsChanged();\n\t// link it in"),
        (water,water_fast),
        ('\tSV_WaterLinks( p, &cont, sv_areanodes );',
         '\tif(HLP_WaterAny())SV_WaterLinks( p, &cont, sv_areanodes );'),
        ('SV_FindTouchedLeafs( ent, sv.worldmodel, sv.worldmodel->nodes, &headnode );',
         'HLP_LinkLeafs( ent, sv.worldmodel, sv.worldmodel->nodes, &headnode );'),
        ("cont = PM_HullPointContents( &sv.worldmodel->hulls[0], 0, p );","cont = HLP_WorldContents(p);")])
    world_name="engine/server/sv_world.c"
    world=overlay.files[world_name].read_text()
    world=world.replace('#include "pocket_water_links.inc"','#include "pocket_water_links.inc"\n#include "pocket_spatial.inc"')
    world=world.replace('svgame.dllFuncs.pfnSetAbsBox( ent );','svgame.dllFuncs.pfnSetAbsBox( ent );\n    HLP_SpatialFieldChanged(&ent->v.absmin);')
    overlay.patch(world_name,[(world_source,physics_overlay.nomonster_blockers(physics_overlay.world_trace_memo(physics_overlay.portal_skip(physics_overlay.hitbox_skip(physics_overlay.water_walk(physics_overlay.clip_links(physics_overlay.clip_entity(world))))))))])
    # The stock search revalidates an edict's array index and calls the string
    # resolver for every slot. With the ordinary contiguous string pool and
    # valid entity bounds, index the instrumented classname/targetname fields.
    # All other fields, custom resolvers and bulk restores keep the live scan.
    entity_source = (source / "engine/server/sv_game.c").read_text()
    entity_begin = entity_source.index("static edict_t *GAME_EXPORT SV_FindEntityByString(")
    entity_end = entity_source.index("\n/*", entity_begin)
    entity_search = entity_source[entity_begin:entity_end]
    entity_optimized = entity_search.replace(
        "\tfor( int i = 0; i < ARRAYSIZE( gEntvarsDescription ); i++ )",
        """    // Descriptor names/offsets are immutable. Compare the text, not the
    // caller's pointer: the same buffer may contain a different field later.
    static const TYPEDESCRIPTION *last;
    if( last && !Q_strcmp(pszField,last->fieldName) ) desc=last;
\tfor( int i = 0; !desc && i < ARRAYSIZE( gEntvarsDescription ); i++ )""")
    entity_optimized = entity_optimized.replace(
        "\tfor( e++; e < svgame.numEntities; e++ )", """    last=desc;
    if( e>=0 && e<svgame.numEntities && svgame.numEntities<=GI->max_edicts &&
        !svgame.physFuncs.pfnGetString &&
        (desc->fieldType==FIELD_STRING || desc->fieldType==FIELD_MODELNAME || desc->fieldType==FIELD_SOUNDNAME) )
    {
        edict_t *indexed=HLP_EntityIndexedSearch(e,desc,pszValue);
        if(indexed)return indexed;
        const char *base=svgame.globals->pStringBase;
        edict_t *ed=svgame.edicts+e+1;
        for( e++; e<svgame.numEntities; e++,ed++ )
        {
            if( ed->free ) continue;
            if( e<=svs.maxclients && !SV_ClientFromEdict(ed,svs.maxclients!=1) ) continue;
            string_t id=*(string_t *)((byte *)&ed->v+desc->fieldOffset);
            if( !id ) continue;
            const char *t=base+id;
            if( t && *t==*pszValue && !Q_strcmp(t,pszValue) ) return ed;
        }
        return svgame.edicts;
    }
    // Custom string resolvers and unusual bounds retain the original path.
\tfor( e++; e < svgame.numEntities; e++ )""")
    if entity_optimized == entity_search or "last=desc;" not in entity_optimized:
        raise ValueError("Upstream entity search changed; review the Pocket fast path")
    # Both engine and statically linked game stores use the same barrier.
    entity_modified=entity_source.replace(entity_search,
        '#include "pocket_entity_index.inc"\n'+entity_optimized)
    # The view model's name is looked up every frame among all precached
    # models: try the index that this string had last.
    lookup="\tfor( int i = 1; i < MAX_MODELS && sv.model_precache[i][0]; i++ )\n\t{\n\t\tif( !Q_stricmp( sv.model_precache[i], name ))\n\t\t\treturn i;\n\t}\n\n\tCon_Printf( S_ERROR \"Cannot get index for model"
    if entity_modified.count(lookup)!=1:raise ValueError("Review model index lookup")
    entity_modified=entity_modified.replace(lookup,"""\tstatic struct { const char *string; int index; } last[4];
	static uint next;

	for( int k = 0; k < ARRAYSIZE( last ); k++ )
	{
		if( last[k].string == m && last[k].index && sv.model_precache[last[k].index][0] && !Q_stricmp( sv.model_precache[last[k].index], name ))
			return last[k].index;
	}

	for( int i = 1; i < MAX_MODELS && sv.model_precache[i][0]; i++ )
	{
		if( !Q_stricmp( sv.model_precache[i], name ))
		{
			last[next].string = m;
			last[next].index = i;
			next = ( next + 1 ) % ARRAYSIZE( last );
			return i;
		}
	}

	Con_Printf( S_ERROR \"Cannot get index for model""")
    entity_modified=entity_modified.replace("\tmemset( &pEdict->v, 0, sizeof( entvars_t ));",
        "    HLP_EntityIndexInvalidate();\n\tmemset( &pEdict->v, 0, sizeof( entvars_t ));")
    sound_hook='\tspawn = FBitSet( flags, SND_RESTORE_POSITION ) ? false : true;'
    if entity_modified.count(sound_hook)!=1:raise ValueError("Review sound lookahead hook")
    entity_modified=entity_modified.replace(sound_hook,'''    // Selection is final; overlap the first word's SD read with remaining
    // simulation/message processing without changing playback state.
    extern void HLP_PrefetchServerSound(const char *,int,int);
    HLP_PrefetchServerSound(sample,flags,sound_idx);
'''+sound_hook)
    entity_modified='#include <stddef.h>\n#include "entity_index.h"\n'+instrument_entity_stores(entity_modified)
    overlay.patch("engine/server/sv_game.c",[(entity_source,entity_modified)])
    client_source=(source/"engine/server/sv_client.c").read_text()
    overlay.patch("engine/server/sv_client.c",[(client_source,
        '#include "entity_index.h"\n'+instrument_entity_stores(client_source))])
    # Most weapon slots are identical/empty in a local update. Avoid building
    # and rewinding an empty message; the custom encoder only rebuilds the
    # active-field mask for the field loop, which such a slot never reaches.
    # Identical scalar bits also need no quantization/clamp work.
    delta_source = (source / "engine/common/net_encode.c").read_text()
    weapon_begin = delta_source.index("void MSG_WriteWeaponData(")
    weapon_end = delta_source.index("void MSG_ReadWeaponData(", weapon_begin)
    weapon = delta_source[weapon_begin:weapon_end]
    entity_begin=delta_source.index("void MSG_WriteDeltaEntity(")
    entity_end=delta_source.index("qboolean MSG_ReadDeltaEntity(",entity_begin)
    entity_delta=delta_source[entity_begin:entity_end]
    entity_loop="""\tfor( int i = 0; i < dt->numFields; i++, pField++ )
\t{
\t\tif( Delta_WriteField( msg, pField, from, to, timebase ))
\t\t\tnumChanges++;
\t}"""
    if entity_delta.count(entity_loop)!=1:raise ValueError("Review entity delta field loop")
    if weapon.count("\t// activate fields and call custom encode func\n")!=1:raise ValueError("Review weapon delta early-out")
    overlay.patch("engine/common/net_encode.c", [
        ("static double Delta_IntegerToDouble(", '#include "network_math.h"\nstatic double Delta_IntegerToDouble('),
        ("Q_equal( pField->multiplier, 1.0 )","HLP_UnitMultiplier( pField->multiplier )"),
        ("Q_equal( pField->post_multiplier, 1.0 )","HLP_UnitMultiplier( pField->post_multiplier )"),
        ("(int)((double)flValue * pField->multiplier)","HLP_TruncFloatProduct(flValue,pField->multiplier)"),
        (entity_delta,'#include "pocket_delta_batch.inc"\n'+entity_delta.replace(entity_loop,
            "\tnumChanges += HLP_DeltaWriteFields(msg,pField,dt->numFields,from,to,timebase);")),
        (weapon, weapon.replace("\t// activate fields and call custom encode func\n",
         "\tif( !memcmp(from,to,sizeof(*to)) ) return;\n\n\t// activate fields and call custom encode func\n")),
        ("static qboolean Delta_CompareField(", "static qboolean Delta_CompareFieldEncoded("),
        ("int Delta_TestBaseline(", """static inline __attribute__((always_inline)) qboolean
Delta_CompareField( delta_t *field, const void *from, const void *to )
{
    if( field->bInactive ) return true;
    const byte *a = (const byte *)from + field->offset;
    const byte *b = (const byte *)to + field->offset;
    const unsigned flags = field->flags;
    if( field->size == 4 && !(flags & DT_STRING) )
    {
        const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
        if( x == y ) return true;
        // The upstream angle/float comparison uses the raw bits directly.
        if( !(flags & (DT_BYTE | DT_SHORT | DT_INTEGER)) && (flags & (DT_ANGLE | DT_FLOAT)) )
            return false;
    }
    else if( flags & DT_BYTE )
    {
        if( *a == *b ) return true;
    }
    else if( flags & DT_SHORT )
    {
        if( *(const uint16_t *)a == *(const uint16_t *)b ) return true;
    }
    return Delta_CompareFieldEncoded( field, from, to );
}

int Delta_TestBaseline(""")])
    overlay.patch("engine/common/host.c", [
        # Errors go to the console, not behind the loading screen.
        ('\tCon_Printf( "Host_EndGame: %s\\n", string );',
         '\textern qboolean hlp_loading, hlp_console_error;\n\thlp_loading = false;\n\thlp_console_error = true;\n\tCon_Printf( "Host_EndGame: %s\\n", string );'),
        ('\tCon_Printf( S_RED "%s" S_DEFAULT ": %s", __func__, hosterror1 );',
         '\textern qboolean hlp_loading, hlp_console_error;\n\thlp_loading = false;\n\thlp_console_error = true;\n\tCon_Printf( S_RED "%s" S_DEFAULT ": %s", __func__, hosterror1 );'),
        ("void Host_Frame( double time )\n{", "void Host_Frame( double time )\n{\n    extern int HLP_TrigVisual(int);\n    HLP_TrigVisual(0); // Host_Error may have aborted a render through longjmp.\n    extern void HLP_MemoFrame(int);\n    HLP_MemoFrame(cls.state == ca_active); // optional memo storage (memo_storage.c)"),
        ("\tHost_InputFrame ();  // input frame", "    extern void HLP_ProfileMark(unsigned);\n    extern void HLP_ProfileEnd(void);\n    HLP_ProfileMark(0);\n\tHost_InputFrame ();  // input frame"),
        ("\tHost_ServerFrame (); // server frame", "\tHost_ServerFrame (); // server frame\n    HLP_ProfileMark(1);"),
        ("\tXRcon_Frame();", "\tXRcon_Frame();\n    HLP_ProfileEnd();")])
    overlay.patch("engine/client/cl_main.c", [
        ("\tcl.numfiles = bound( 0, cl.numfiles, MAX_CUSTOM );", "\tcl.numfiles = bound( 0, cl.numfiles, MAX_CUSTOM );\n    if(cls.state!=ca_active){\n        extern void HLP_StudioPreloadModel(model_t *);\n        extern unsigned HLP_StudioPreloadBytes(void);\n        for(int i=1;i<cl.nummodels;i++)HLP_StudioPreloadModel(cl.models[i]);\n        extern void HLP_PrefetchLevelReady(void);HLP_PrefetchLevelReady();\n        Con_Printf(\"HLP_STUDIO_PRELOAD bytes=%u budget=1048576\\n\",HLP_StudioPreloadBytes());\n    }"),
        ("\t// update the screen\n\tSCR_UpdateScreen ();", "    extern void HLP_ProfileMark(unsigned);\n    HLP_ProfileMark(2);\n\t// update the screen\n\tSCR_UpdateScreen ();\n    HLP_ProfileMark(3);"),
        ("\tSND_UpdateSound ();", "\tSND_UpdateSound ();\n    extern void HLP_PrefetchFrame(void);\n    HLP_PrefetchFrame();\n    HLP_ProfileMark(4);")])
    # Gamma tables cost 4,352 soft-double pow() calls (~0.6 s at 100 MHz).
    # Config execs and level loads re-set the gamma cvars to the values already
    # in use, so rebuild only when an input really changed; the tables are
    # byte-identical either way and R_GammaChanged still runs as before.
    overlay.patch("engine/client/gamma.c", [
        # Studio light reuse (pocket_studio_stream.inc) keys on this serial.
        ("static void BuildGammaTable( const float gamma, const float brightness, const float texgamma, const float lightgamma )\n{",
         "unsigned hlp_gamma_serial[4]; /* [0]: every table rebuild; an array, not small data */\n"
         "static void BuildGammaTable( const float gamma, const float brightness, const float texgamma, const float lightgamma )\n{\n\thlp_gamma_serial[0]++;"),
        ("static qboolean gamma_rebuilt;\n",
         "static qboolean gamma_rebuilt;\nstatic qboolean gamma_built;\nstatic float gamma_built_in[4];\n"),
        ("\t\tBuildGammaTable( 1.8f, 0.0f, 2.0f, 2.5f );\n",
         "\t\tBuildGammaTable( 1.8f, 0.0f, 2.0f, 2.5f );\n\t\tgamma_built = false;\n"),
        ("\t\tBuildGammaTable( v_gamma.value, v_brightness.value, v_texgamma.value, v_lightgamma.value );\n",
         "\t\tif( !gamma_built || gamma_built_in[0] != v_gamma.value || gamma_built_in[1] != v_brightness.value ||\n"
         "\t\t\tgamma_built_in[2] != v_texgamma.value || gamma_built_in[3] != v_lightgamma.value )\n"
         "\t\t{\n"
         "\t\t\tBuildGammaTable( v_gamma.value, v_brightness.value, v_texgamma.value, v_lightgamma.value );\n"
         "\t\t\tgamma_built = true;\n"
         "\t\t\tgamma_built_in[0] = v_gamma.value;\n"
         "\t\t\tgamma_built_in[1] = v_brightness.value;\n"
         "\t\t\tgamma_built_in[2] = v_texgamma.value;\n"
         "\t\t\tgamma_built_in[3] = v_lightgamma.value;\n"
         "\t\t}\n"),
        ("\t\tBuildGammaTable( data->gamma, data->brightness, data->texgamma, data->lightgamma );\n",
         "\t\tBuildGammaTable( data->gamma, data->brightness, data->texgamma, data->lightgamma );\n\t\tgamma_built = false;\n")])
    # Cull only the simple box hulls that the original move trace selected.
    # Filters still execute; brush/custom and animated hitbox traces are live.
    pm_original=(source/"engine/common/pm_trace.c").read_text()
    pm_start=pm_original.index("pmtrace_t PM_PlayerTraceExt(")
    pm_end=pm_original.index("\nint PM_TestPlayerPosition(",pm_start)
    pm_body=pm_original[pm_start:pm_end]
    from specialize_hull import specialize_hull
    hull_start=pm_original.index('qboolean PM_RecursiveHullCheck(')
    hull_body=pm_original[hull_start:pm_start].rstrip()
    pm_marker="hull = PM_HullForBox( mins, maxs );"
    if pm_body.count(pm_marker)!=2:raise ValueError("Review player box trace sites")
    pm_changed=pm_body.replace(pm_marker, """if((pe->solid!=SOLID_BSP||VectorIsNull(pe->angles))&&
                    HLP_TraceBoxMiss(start,end,pe->origin,mins,maxs))continue;
                """+pm_marker)
    # Hitboxes after the first that the segment provably misses by a unit
    # cannot replace the best trace (pocket_hitbox_miss.h): skip their walk.
    hitbox_marker="""\t\t\tfor( int j = 0; j < hullcount; j++ )
\t\t\t{
\t\t\t\tpmtrace_t trace_hitbox;
\t\t\t\tPM_InitPMTrace( &trace_hitbox, end );
"""
    if pm_changed.count(hitbox_marker)!=1:raise ValueError("Review player hitbox loop")
    pm_changed=pm_changed.replace(hitbox_marker,"""\t\t\thlp_hitbox_segment_t hlp_seg;\n\t\t\tconst int hlp_segment = HLP_HitboxSegment( &hlp_seg, start_l, end_l );
\t\t\tfor( int j = 0; j < hullcount; j++ )
\t\t\t{
\t\t\t\tif( j != 0 && hlp_segment && HLP_HitboxHull( &hull[j] ) && HLP_HitboxMiss( hull[j].planes, &hlp_seg ))
\t\t\t\t\tcontinue;
\t\t\t\tpmtrace_t trace_hitbox;
\t\t\t\tPM_InitPMTrace( &trace_hitbox, end );
""")
    # Unrotated brush entities: a trace that stays outside the model bounds
    # grown by the selected clip hull cannot touch that hull (the server's
    # own area links make the same assumption). The world is never culled.
    # The sweep box is computed once per trace; nonfinite input disables it.
    init_marker="\ttrace_total.ent = -1;\n"
    if pm_changed.count(init_marker)!=1:raise ValueError("Review player trace init")
    pm_changed=pm_changed.replace(init_marker,init_marker+"""    float hlp_smin[3],hlp_smax[3];
    const int hlp_cull=HLP_TraceSweep(start,end,hlp_smin,hlp_smax);
""")
    bsp_marker="\t\t\thull = PM_HullForBsp( pe, pmove, offset );\n"
    if pm_changed.count(bsp_marker)!=1:raise ValueError("Review player brush trace site")
    pm_changed=pm_changed.replace(bsp_marker,"""\t\t\tif(hlp_cull&&i!=0&&HLP_TraceBspMiss(hlp_smin,hlp_smax,pe->origin,pe->angles,
                pe->model,pmove->usehull,host.player_mins[pmove->usehull]))continue;
"""+bsp_marker)
    # Visible-entity traces (CL_VisTraceLine: glow sprites) run the same loop
    # body over an ascending index list of the entities it would not skip
    # unconditionally for these flags (no filter callback, no ignore index),
    # so trace.ent and every comparison keep their original index. Unrotated
    # brush entries carry the HLP_TraceBspMiss bounds precomputed with the
    # same expression; the body's own test stays. The list is rebuilt when the
    # client rebuilds its visents (generation), or flags/count/hull change.
    loop_marker="\tfor( int i = 0; i < numents; i++ )\n\t{\n\t\tphysent_t *pe = &ents[i];\n"
    sig_marker="pmtrace_t PM_PlayerTraceExt( playermove_t *pmove, vec3_t start, vec3_t end, int flags, int numents, physent_t *ents, int ignore_pe, pfnIgnore pmFilter )\n{\n"
    if pm_changed.count(loop_marker)!=1 or pm_changed.count(sig_marker)!=1:raise ValueError("Review player trace loop")
    pm_list=pm_changed.replace(sig_marker,"""static pmtrace_t HLP_PlayerTraceList( playermove_t *pmove, vec3_t start, vec3_t end, int flags, int numents, physent_t *ents, const hlp_trace_list_t *hlp_list )
{
\tconst int ignore_pe = -1;
\tconst pfnIgnore pmFilter = NULL;
\t(void)numents;
""").replace(loop_marker,"""\tfloat hlp_inv[3];
\tfor( int j = 0; j < 3; j++ )
\t{
\t\tconst float d = end[j] - start[j];
\t\thlp_inv[j] = d != 0.0f ? 1.0f / d : 0.0f;
\t}
\tfor( int hlp_k = 0; hlp_k < hlp_list->count; hlp_k++ )
\t{
\t\tconst int i = hlp_list->idx[hlp_k];
\t\tif( hlp_cull && hlp_list->box[hlp_k] &&
\t\t\t(( hlp_smin[0] > hlp_list->hi[hlp_k][0] ) | ( hlp_smax[0] < hlp_list->lo[hlp_k][0] ) |
\t\t\t ( hlp_smin[1] > hlp_list->hi[hlp_k][1] ) | ( hlp_smax[1] < hlp_list->lo[hlp_k][1] ) |
\t\t\t ( hlp_smin[2] > hlp_list->hi[hlp_k][2] ) | ( hlp_smax[2] < hlp_list->lo[hlp_k][2] )))
\t\t\tcontinue;
\t\tif( hlp_cull && hlp_list->box[hlp_k] )
\t\t{
\t\t\t/* Segment against the same box grown one more unit (slack for the
\t\t\t * parameter arithmetic). Axes with no extent already passed the
\t\t\t * sweep test above, so the start lies inside that slab. */
\t\t\tfloat hlp_t0 = 0.0f, hlp_t1 = 1.0f;
\t\t\tfor( int j = 0; j < 3; j++ )
\t\t\t{
\t\t\t\tif( hlp_inv[j] == 0.0f ) continue;
\t\t\t\tfloat a = ( hlp_list->lo[hlp_k][j] - 1.0f - start[j] ) * hlp_inv[j];
\t\t\t\tfloat b = ( hlp_list->hi[hlp_k][j] + 1.0f - start[j] ) * hlp_inv[j];
\t\t\t\tif( a > b ) { float x = a; a = b; b = x; }
\t\t\t\tif( a > hlp_t0 ) hlp_t0 = a;
\t\t\t\tif( b < hlp_t1 ) hlp_t1 = b;
\t\t\t}
\t\t\tif( hlp_t0 > hlp_t1 )
\t\t\t\tcontinue;
\t\t}
\t\tphysent_t *pe = &ents[i];
""")
    # PM_PlayerTraceExt alone (the list variant above keeps its eager sweep):
    # the sweep box is only read for brush entities after the world, so
    # compute it there, once. World-only traces without a filter callback
    # (temporary entities: shells, gibs) run the loop's single world
    # iteration directly in HLP_PlayerTraceWorld, the same statements for
    # an unrotated, non-custom brush world.
    sweep_eager="""    float hlp_smin[3],hlp_smax[3];
    const int hlp_cull=HLP_TraceSweep(start,end,hlp_smin,hlp_smax);
"""
    sweep_use="\t\t\tif(hlp_cull&&i!=0&&HLP_TraceBspMiss("
    if pm_changed.count(sweep_eager)!=1 or pm_changed.count(sweep_use)!=1:raise ValueError("Review player trace sweep")
    pm_changed=pm_changed.replace(sweep_eager,"""    float hlp_smin[3],hlp_smax[3];
    int hlp_cull=-1;
""").replace(sweep_use,"\t\t\tif(i!=0&&(hlp_cull<0?(hlp_cull=HLP_TraceSweep(start,end,hlp_smin,hlp_smax)):hlp_cull)&&HLP_TraceBspMiss(")
    world_marker_raw="\tpmtrace_t trace_total;\n\n\tmemset( &trace_total, 0, sizeof( trace_total ));\n"
    if pm_changed.count(world_marker_raw)!=1 or pm_changed.count(sig_marker)!=1:raise ValueError("Review player trace entry")
    pm_changed=pm_changed.replace(world_marker_raw,"""\tif(( flags & PM_WORLD_ONLY ) && pmFilter == NULL && numents > 0 && ents[0].solid != SOLID_CUSTOM &&
\t\tents[0].model != NULL && ( ents[0].solid != SOLID_BSP || VectorIsNull( ents[0].angles )))
\t\treturn HLP_PlayerTraceWorld( pmove, start, end, flags, &ents[0], ignore_pe );

"""+world_marker_raw).replace(sig_marker,"""static pmtrace_t __attribute__((noinline)) HLP_PlayerTraceWorld( playermove_t *pmove, vec3_t start, vec3_t end, int flags, physent_t *pe, int ignore_pe )
{
\tpmtrace_t trace_total;

\tmemset( &trace_total, 0, sizeof( trace_total ));
\tVectorCopy( end, trace_total.endpos );
\ttrace_total.fraction = 1.0f;
\ttrace_total.ent = -1;

\t// physent 0 of the loop; PM_WORLD_ONLY ends it at physent 1
\tif( ignore_pe == 0 )
\t\treturn trace_total;
\tif( pe->model != NULL && pe->solid == SOLID_NOT && pe->skin != CONTENTS_NONE )
\t\treturn trace_total;
\tif(( flags & PM_GLASS_IGNORE ) && pe->rendermode != kRenderNormal )
\t\treturn trace_total;

\tvec3_t offset, start_l, end_l;
\thull_t *hull = PM_HullForBsp( pe, pmove, offset );

\tVectorSubtract( start, offset, start_l );
\tVectorSubtract( end, offset, end_l );

\tpmtrace_t trace_bbox;
\tPM_InitPMTrace( &trace_bbox, end );
\tPM_RecursiveHullCheck( hull, hull->firstclipnode, 0, 1, start_l, end_l, &trace_bbox );

\tif( trace_bbox.allsolid )
\t\ttrace_bbox.startsolid = true;

\tif( trace_bbox.startsolid )
\t\ttrace_bbox.fraction = 0.0f;

\tif( !trace_bbox.startsolid )
\t{
\t\tVectorLerp( start, trace_bbox.fraction, end, trace_bbox.endpos );
\t\ttrace_bbox.plane.dist = DotProduct( trace_bbox.endpos, trace_bbox.plane.normal );
\t}

\tif( trace_bbox.fraction < trace_total.fraction )
\t{
\t\ttrace_total = trace_bbox;
\t\ttrace_total.ent = 0;
\t}

\treturn trace_total;
}

"""+sig_marker)
    pm_list_support=r"""
typedef struct
{
	int count;
	unsigned short idx[MAX_PHYSENTS];
	unsigned char box[MAX_PHYSENTS];
	float lo[MAX_PHYSENTS][3], hi[MAX_PHYSENTS][3];
} hlp_trace_list_t;
"""
    pm_list_builder=r"""
static hlp_trace_list_t hlp_vis_list;
static struct { unsigned gen; int flags, numents, usehull, set; const physent_t *ents; float pmins[3]; } hlp_vis_key;
static void HLP_TraceListBuild( hlp_trace_list_t *l, playermove_t *pmove, int flags, int numents, physent_t *ents )
{
	const int usehull = pmove->usehull;
	const float *player_mins = host.player_mins[usehull];
	int n = 0;
	for( int i = 0; i < numents; i++ )
	{
		const physent_t *pe = &ents[i];
		if( i != 0 )
		{
			if( flags & PM_WORLD_ONLY )
				break;
			if( pe->model != NULL && pe->solid == SOLID_NOT && pe->skin != CONTENTS_NONE )
				continue;
			if(( flags & PM_GLASS_IGNORE ) && pe->rendermode != kRenderNormal )
				continue;
			if(( flags & PM_CUSTOM_IGNORE ) && pe->solid == SOLID_CUSTOM )
				continue;
			if( pe->solid != SOLID_CUSTOM && !pe->model && pe->studiomodel && FBitSet( flags, PM_STUDIO_IGNORE ))
				continue;
		}
		l->idx[n] = (unsigned short)i;
		l->box[n] = 0;
		if( i != 0 && pe->solid != SOLID_CUSTOM && pe->model &&
			pe->angles[0] == 0.0f && pe->angles[1] == 0.0f && pe->angles[2] == 0.0f )
		{
			const model_t *model = pe->model;
			const hull_t *hull = &model->hulls[usehull==1?3:usehull==2?0:usehull==3?2:1];
			for( unsigned j = 0; j < 3; j++ )
			{
				l->lo[n][j] = pe->origin[j]+model->mins[j]+(hull->clip_mins[j]-hull->clip_maxs[j]-player_mins[j]-1.0f);
				l->hi[n][j] = pe->origin[j]+model->maxs[j]+(1.0f-player_mins[j]);
			}
			l->box[n] = 1;
		}
		n++;
	}
	l->count = n;
}
pmtrace_t HLP_VisTraceCached( playermove_t *pmove, vec3_t start, vec3_t end, int flags, int numents, physent_t *ents, unsigned gen )
{
	const float *pm = host.player_mins[pmove->usehull];
	if( !hlp_vis_key.set || gen != hlp_vis_key.gen || flags != hlp_vis_key.flags || numents != hlp_vis_key.numents ||
		ents != hlp_vis_key.ents || pmove->usehull != hlp_vis_key.usehull || memcmp( pm, hlp_vis_key.pmins, sizeof( vec3_t )))
	{
		HLP_TraceListBuild( &hlp_vis_list, pmove, flags, numents, ents );
		hlp_vis_key.gen = gen;
		hlp_vis_key.flags = flags;
		hlp_vis_key.numents = numents;
		hlp_vis_key.ents = ents;
		hlp_vis_key.usehull = pmove->usehull;
		memcpy( hlp_vis_key.pmins, pm, sizeof( vec3_t ));
		hlp_vis_key.set = 1;
	}
	return HLP_PlayerTraceList( pmove, start, end, flags, numents, ents, &hlp_vis_list );
}
"""
    overlay.patch("engine/common/pm_trace.c",[
        ('#include "world.h"','#include "world.h"\n#define HLP_TRACE_BSP 1\n#include "pocket_trace_bounds.h"\n#include "pocket_hitbox_miss.h"'),
        (hull_body,specialize_hull(hull_body)),
        (pm_body,pm_list_support+pm_changed+"\n"+pm_list+pm_list_builder),
        ('#include "pm_local.h"','#include "pm_local.h"\n#include "pocket_trace_init.h"'),
        ('PM_InitTrace(', 'HLP_InitTrace('),
        ('PM_InitPMTrace(', 'HLP_InitPMTrace('),
        ('memset( &trace_total, 0, sizeof( trace_total ));',
         'HLP_ZeroTrace( &trace_total, sizeof( trace_total ));')])
    # World-only traces of flying temporary entities (pocket_tent_trace.inc),
    # asked for by HUD_TempEntUpdate through HLP_TempEntTrace.
    overlay.amend("engine/common/pm_trace.c", [
        ("void PM_StuckTouch( playermove_t *pmove, int hitent, pmtrace_t *tr )\n",
         "#include \"pocket_tent_trace.inc\"\n\nvoid PM_StuckTouch( playermove_t *pmove, int hitent, pmtrace_t *tr )\n")])
    # Rendering calls S_ExtraUpdate, so a simple DRAW/SND stage split hides
    # part of the mixer cost. Nested scopes attribute that work to SND once.
    overlay.patch("engine/client/cl_tent.c", [
        # Pool slots start on cache lines, an odd number of lines apart. The
        # fields read together for every temporary entity every frame then
        # each sit in one line instead of often straddling two: list link and
        # lifetime (0-47), index, player, velocity and angular velocity
        # (68-115), prevstate origin (432-443), latched copies (2912-2935),
        # origin and angles (2956-2979), model and visibility (3032-3051);
        # the curstate fields split at rendermode|renderamt (772-831 and
        # 832-859). Line phases 16 and 60 measured slightly worse. Consecutive
        # slots still spread over all sets. Nothing else indexes the pool.
        ("static TEMPENTITY *cl_tempents = NULL;\t\t// entities pool\n",
         "static TEMPENTITY *cl_tempents = NULL;\t\t// entities pool\n"
         "static void *hlp_tempent_block; // cl_tempents: its first 64-byte boundary\n"
         "#define HLP_TENT_STRIDE (((( sizeof( TEMPENTITY ) + 63 ) / 64 ) | 1 ) * 64 )\n"
         "#define HLP_TENT( i ) ((TEMPENTITY *)((byte *)cl_tempents + (size_t)( i ) * HLP_TENT_STRIDE ))\n"),
        ("\t\tcl_tempents[i].next = &cl_tempents[i+1];\n\t\tcl_tempents[i].entity.trivial_accept = INVALID_HANDLE;\n",
         "\t\tHLP_TENT( i )->next = HLP_TENT( i + 1 );\n\t\tHLP_TENT( i )->entity.trivial_accept = INVALID_HANDLE;\n"),
        ("\tcl_tempents[GI->max_tents-1].next = NULL;\n", "\tHLP_TENT( GI->max_tents - 1 )->next = NULL;\n"),
        ("\tcl_tempents = Mem_Calloc( cls.mempool, sizeof( TEMPENTITY ) * GI->max_tents );\n",
         "\thlp_tempent_block = Mem_Calloc( cls.mempool, HLP_TENT_STRIDE * GI->max_tents + 63 );\n"
         "\tcl_tempents = (TEMPENTITY *)((( uintptr_t )hlp_tempent_block + 63 ) & ~( uintptr_t )63 );\n"),
        ("\tif( cl_tempents )\n\t\tMem_Free( cl_tempents );\n\tcl_tempents = NULL;\n",
         "\tif( hlp_tempent_block )\n\t\tMem_Free( hlp_tempent_block );\n\thlp_tempent_block = NULL;\n\tcl_tempents = NULL;\n"),
        ("-(pTemp - cl_tempents)", "-(int)(((byte *)pTemp - (byte *)cl_tempents ) / HLP_TENT_STRIDE )"),
        # Flying ones ask the visible set from a node near them
        # (pocket_tent_vis.inc), those at rest are handled in runs by the
        # renderer (renderer/pocket_tent_rest.inc), called by HUD_TempEntUpdate.
        ("static int CL_TempEntAddEntity( cl_entity_t *pEntity )\n{\n\tvec3_t mins, maxs;\n",
         ("""int hlp_renderer_HLP_RestBegin( void );
TEMPENTITY *hlp_renderer_HLP_RestRun( TEMPENTITY *t, float now, TEMPENTITY **prev );
void hlp_renderer_HLP_RestMake( TEMPENTITY *t );
int HLP_TentRestBegin( void ) { return hlp_renderer_HLP_RestBegin(); }
TEMPENTITY *HLP_TentRestRun( TEMPENTITY *t, float now, TEMPENTITY **prev ) { return hlp_renderer_HLP_RestRun( t, now, prev ); }
void HLP_TentRestMake( TEMPENTITY *t ) { hlp_renderer_HLP_RestMake( t ); }
""" if renderer == "gpu" else """int HLP_TentRestBegin( void ) { return 0; }
TEMPENTITY *HLP_TentRestRun( TEMPENTITY *t, float now, TEMPENTITY **prev ) { return t; }
void HLP_TentRestMake( TEMPENTITY *t ) { }
""") + """int HLP_TentInPVS( const float *origin, const float *mins, const float *maxs, const byte *visbits );
static int CL_TempEntAddEntity( cl_entity_t *pEntity )\n{\n\tvec3_t mins, maxs;\n"""),
        ("\tif( TriBoxInPVS( mins, maxs ))", "\tif( HLP_TentInPVS( pEntity->origin, mins, maxs, ref.dllFuncs.Mod_GetCurrentVis( )))"),
        ("void GAME_EXPORT CL_FireCustomDecal( int textureIndex, int entityIndex, int modelIndex, float *pos, int flags, float scale )\n{\n",
         '#include "pocket_deferred_decal.inc"\nvoid GAME_EXPORT CL_FireCustomDecal( int textureIndex, int entityIndex, int modelIndex, float *pos, int flags, float scale )\n{\n'
         "\tif(( textureIndex & HLP_DECAL_PENDING ) && !( textureIndex = hlp_decal_queue( textureIndex, entityIndex, modelIndex, pos, flags, scale )))\n\t\treturn;\n"),
        ("\tif( cl.decal_index[id] == 0 )\n\t{\n\t\tint gl_texturenum = 0;",
         "\tif( cl.decal_index[id] == 0 && hlp_decal_waits( id ))\n\t\treturn HLP_DECAL_PENDING | id;\n\n\tif( cl.decal_index[id] == 0 )\n\t{\n\t\tint gl_texturenum = 0;")])
    # cl_pocket_blood (default 0, exact): fewer blood drips per hit. Each
    # TE_BLOODSPRITE adds 5-19 drips that fly, fall, collide with the world
    # and are lit and drawn as sprites for 1-3 s; in a firefight they are
    # most temporary entities (the qsim grunts scene: about 340 a frame,
    # 18% of its CPU time and a third of the GPU pixels). The impact spray,
    # the hit feedback, stays. A drip left out still draws the random
    # numbers it would have used, so the shared random sequence and the
    # game play out as before (unless the pool of temporary entities is full).
    overlay.amend("engine/client/cl_tent.c", [
        ("void CL_InitTempEnts( void )\n{\n",
         "static CVAR_DEFINE_AUTO( cl_pocket_blood, \"0\", 0, \"fewer blood drips per hit: 1 half, 2 a quarter that live half as long, 3 none (the impact spray stays; 0: all)\" );\n"
         "/* The drip of R_BloodSprite's loop that cl_pocket_blood leaves out, after\n"
         " * drawing the same random numbers it would have drawn. */\n"
         "static qboolean HLP_BloodDripSkipped( int i, const model_t *model )\n{\n"
         "\tconst int level = (int)cl_pocket_blood.value;\n\n"
         "\tif( level <= 0 || ( level == 1 && !( i & 1 )) || ( level == 2 && !( i & 3 )))\n\t\treturn false;\n"
         "\tfor( int k = 0; k < 8; k++ )\n\t\tCOM_RandomFloat( 0.0f, 1.0f );\n"
         "\tCOM_RandomLong( 1, Q_max( 0, model->numframes - 1 ));\n"
         "\tCOM_RandomFloat( 0.0f, 360.0f );\n\treturn true;\n}\n"
         "static float HLP_BloodDripLife( float life )\n{\n"
         "\treturn cl_pocket_blood.value >= 2.0f ? life * 0.5f : life;\n}\n\n"
         "void CL_InitTempEnts( void )\n{\n\tCvar_RegisterVariable( &cl_pocket_blood );\n"),
        ("\t\t\t// create blood drips\n\t\t\tif(( pTemp = CL_TempEntAlloc( org, pModel2 )) != NULL )\n",
         "\t\t\t// create blood drips\n\t\t\tif( HLP_BloodDripSkipped( i, pModel2 ))\n\t\t\t\tcontinue;\n"
         "\t\t\tif(( pTemp = CL_TempEntAlloc( org, pModel2 )) != NULL )\n"),
        ("\t\t\t\tpTemp->die = cl.time + COM_RandomFloat( 1.0f, 3.0f );\n\n\t\t\t\tpTemp->entity.curstate.frame = COM_RandomLong( 1, pTemp->frameMax );\n",
         "\t\t\t\tpTemp->die = cl.time + HLP_BloodDripLife( COM_RandomFloat( 1.0f, 3.0f ));\n\n\t\t\t\tpTemp->entity.curstate.frame = COM_RandomLong( 1, pTemp->frameMax );\n")])
    # Every entity light slot at or past hlp_elight_limit is zero: slots get
    # a radius only through CL_AllocElight, which raises the limit, and the
    # per-frame decay lowers it to just past the last slot with a radius.
    # The studio renderer scans for a model's lights only up to it.
    overlay.amend("engine/client/cl_tent.c", [
        ("static dlight_t cl_elights[MAX_ELIGHTS];\n",
         "static dlight_t cl_elights[MAX_ELIGHTS];\nint hlp_elight_limit; /* every slot from here on is zero */\n"),
        ("\tmemset( cl_elights, 0, sizeof( cl_elights ));\n",
         "\tmemset( cl_elights, 0, sizeof( cl_elights ));\n\thlp_elight_limit = 0;\n"),
        ("dlight_t *CL_AllocElight( int key )\n{\n",
         "static dlight_t *HLP_AllocElight( int key );\ndlight_t *CL_AllocElight( int key )\n{\n"
         "\tdlight_t *dl = HLP_AllocElight( key );\n\tconst int used = (int)( dl - cl_elights ) + 1;\n\n"
         "\tif( hlp_elight_limit < used )\n\t\thlp_elight_limit = used;\n\treturn dl;\n}\n\n"
         "static dlight_t *HLP_AllocElight( int key )\n{\n"),
        ("\tfor( int i = 0; i < MAX_ELIGHTS; i++ )\n\t{\n\t\tdlight_t *dl = &cl_elights[i];\n\n\t\tif( !dl->radius )\n\t\t\tcontinue;\n",
         "\tint limit = 0;\n\n\tfor( int i = 0; i < MAX_ELIGHTS; i++ )\n\t{\n\t\tdlight_t *dl = &cl_elights[i];\n\n\t\tif( !dl->radius )\n\t\t\tcontinue;\n\t\tlimit = i + 1;\n"),
        ("\t\tif( dl->radius <= 0 )\n\t\t\tmemset( dl, 0, sizeof( *dl ));\n\t}\n}\n\ndlight_t *CL_GetDynamicLight",
         "\t\tif( dl->radius <= 0 )\n\t\t\tmemset( dl, 0, sizeof( *dl ));\n\t}\n\thlp_elight_limit = limit;\n}\n\ndlight_t *CL_GetDynamicLight")])
    overlay.patch("engine/client/sound/s_main.c", [
        ('// update spatialization for static and dynamic sounds\n\tfor( int i = NUM_AMBIENTS; i < snd.total_channels; i++ )',
         '// update spatialization for static and dynamic sounds\n\tfor( int i = HLP_HWAudioNext(NUM_AMBIENTS); i < MAX_CHANNELS; i = HLP_HWAudioNext(i + 1) )'),
        # Mark immediately after a start or restore publishes its sound, including
        # static/ambient sounds; loading a wave can service audio recursively.
        ('target_chan->sfx = target_chan->words[target_chan->word_index].sfx;',
         'HLP_HWAudioSetSound(target_chan, target_chan->words[target_chan->word_index].sfx);'),
        ('target_chan->sfx = sfx;', 'HLP_HWAudioSetSound(target_chan, sfx);'),
        ('ch->sfx = sfx;', 'HLP_HWAudioSetSound(ch, sfx);'),
        ('chan->sfx = S_GetSfxByHandle( snd.ambient_sfx[i] );',
         'HLP_HWAudioSetSound(chan, S_GetSfxByHandle( snd.ambient_sfx[i] ));'),
        # Choosing a channel only compares remaining times. It read every word
        # still to come of a playing announcement, up to nine in one frame.
        ("\t\t\tif( !( sc = S_LoadSound( ch->words[i].sfx )))\n\t\t\t\tbreak;\n\n\t\t\tend = ch->words[i].end;\n\n\t\t\tif( end )\n\t\t\t\tremaining += sc->samples * 0.01f * end;\n\t\t\telse remaining += sc->samples;",
         "\t\t\textern int HLP_WordSamples( sfx_t *sfx );\n\t\t\tint samples = HLP_WordSamples( ch->words[i].sfx );\n\t\t\tif( samples < 0 )\n\t\t\t{\n\t\t\t\tif( !( sc = S_LoadSound( ch->words[i].sfx )))\n\t\t\t\t\tbreak;\n\t\t\t\tsamples = sc->samples;\n\t\t\t}\n\n\t\t\tend = ch->words[i].end;\n\n\t\t\tif( end )\n\t\t\t\tremaining += samples * 0.01f * end;\n\t\t\telse remaining += samples;"),
        ('#include "sound.h"', '#include "sound.h"\n#include "hw_audio.h"\nvoid HLP_DeferredSoundReset(void);\nvoid HLP_DeferredWordCancel(const channel_t *);'),
        ('void S_StartSound( const vec3_t pos,', '#include "pocket_deferred_sound.inc"\nvoid S_StartSound( const vec3_t pos,'),
        ('\tif( pitch <= 1 ) pitch = PITCH_NORM; // Invasion issues\n\n\tif( flags & ( SND_STOP|SND_CHANGE_VOL|SND_CHANGE_PITCH ))',
         '\tif(hlp_defer_sound(pos,ent,chan,sfx,fvol,attn,pitch,flags,0))return;\n\tif( pitch <= 1 ) pitch = PITCH_NORM; // Invasion issues\n\n\tif( flags & ( SND_STOP|SND_CHANGE_VOL|SND_CHANGE_PITCH ))'),
        ('\tif( pitch <= 1 ) pitch = PITCH_NORM; // Invasion issues\n\n\tif( flags & (SND_STOP|SND_CHANGE_VOL|SND_CHANGE_PITCH))',
         '\tif(hlp_defer_sound(pos,ent,CHAN_STATIC,sfx,fvol,attn,pitch,flags,1))return;\n\tif( pitch <= 1 ) pitch = PITCH_NORM; // Invasion issues\n\n\tif( flags & (SND_STOP|SND_CHANGE_VOL|SND_CHANGE_PITCH))'),
        ('void S_FreeChannel( channel_t *ch )\n{',
         'void S_FreeChannel( channel_t *ch )\n{\n    HLP_DeferredWordCancel(ch);HLP_HWAudioStop(ch);'),
        ('\tS_AlterChannel( entnum, channel, sfx, 0, 0, SND_STOP );',
         '\tif(sfx)hlp_defer_sound(NULL,entnum,channel,sfx,0,0,0,SND_STOP,0);\n\tS_AlterChannel( entnum, channel, sfx, 0, 0, SND_STOP );'),
        ('\tmemset( target_chan, 0, sizeof( *target_chan ));',
         '\tHLP_HWAudioStop(target_chan);\n\tmemset( target_chan, 0, sizeof( *target_chan ));'),
        ('\tsnd.total_channels = MAX_DYNAMIC_CHANNELS;\t// no statics',
         '\tHLP_DeferredSoundReset();HLP_HWAudioReset();\n\tsnd.total_channels = MAX_DYNAMIC_CHANNELS;\t// no statics'),
        ('\t// updates DMA time\n', '\tHLP_HWAudioUpdate();\n\n\t// updates DMA time\n'),
        # Software paint/queue depth follows the real gap between paints
        # (pocket audio.c); 120 ms ran the stream voice dry at low frame rates.
        ('\tendtime = snd.soundtime + s_mixahead.value * SOUND_DMA_SPEED;',
         '\textern float HLP_AudioMixAhead( float base );\n\tendtime = snd.soundtime + HLP_AudioMixAhead( s_mixahead.value ) * SOUND_DMA_SPEED;'),
        ('CVAR_DEFINE( s_musicvolume, "MP3Volume", "1.0",',
         'CVAR_DEFINE( s_musicvolume, "MP3Volume", "0",'),
        ("static void S_UpdateChannels( void )\n{", """static void S_UpdateChannelsImpl( void );
static void S_UpdateChannels( void )
{
    extern void HLP_ProfileAudio(int);
    HLP_ProfileAudio(1);
    S_UpdateChannelsImpl();
    HLP_ProfileAudio(0);
}
static void S_UpdateChannelsImpl( void )
{""")])
    # Muted music must not open an SD stream or initialize its decoder.
    # The upstream streaming loop already skips decoding at zero MP3Volume.
    overlay.patch("engine/client/sound/s_stream.c", [
        ("\tif( !snd.initialized ) return;\n\n\t// check for special symbols",
         "\tif( !snd.initialized || !s_musicvolume.value ) return;\n\n\t// check for special symbols")])
    # Initial network sequences may be large. Every ring entry needs marking
    # at most once; walking millions of overwritten sequence numbers stalls
    # the first client update on a small CPU without changing the result.
    overlay.patch("engine/client/parse/cl_parse.c", [
        ("for( j = cl.last_incoming_sequence + 1; j < i; j++ )",
         "for( j = Q_max( cl.last_incoming_sequence + 1, i - CL_UPDATE_BACKUP ); j < i; j++ )")])
    # The Pocket runs single-player only (gamemode singleplayer_only, no
    # network), where CL_UPDATE_BACKUP is SINGLEPLAYER_BACKUP (4) and every
    # index is masked with CL_UPDATE_MASK. The 64-entry multiplayer frame and
    # command windows cost ~1 MiB of statics; size them for single player and
    # refuse a multiplayer session instead of overrunning them.
    overlay.patch("engine/client/client.h", [
        ("predicted_frames[MULTIPLAYER_BACKUP]", "predicted_frames[SINGLEPLAYER_BACKUP]"),
        ("frame_t\t\tframes[MULTIPLAYER_BACKUP];", "frame_t\t\tframes[SINGLEPLAYER_BACKUP];"),
        ("runcmd_t\t\tcommands[MULTIPLAYER_BACKUP];", "runcmd_t\t\tcommands[SINGLEPLAYER_BACKUP];")])
    overlay.patch("engine/client/dll_int/cl_game.c", [
        ("\tCL_UPDATE_BACKUP = ( maxclients <= 1 ) ? SINGLEPLAYER_BACKUP : MULTIPLAYER_BACKUP;",
         "\tif( maxclients > 1 )\n\t\tHost_Error( \"%s: multiplayer (%i players) is not supported on this device\\n\", __func__, maxclients );\n"
         "\tCL_UPDATE_BACKUP = SINGLEPLAYER_BACKUP;"),
        # pfnSetTraceHull and pfnPlayerTrace of a temporary entity's world
        # collision in one direct call (pocket_tent_trace.inc).
        ("static void GAME_EXPORT CL_PlayerTraceExt( float *start, float *end, int traceFlags, int (*pfnIgnore)( physent_t *pe ), pmtrace_t *tr )\n",
         "void HLP_PM_WorldTrace( playermove_t *pmove, vec3_t start, vec3_t end, int flags, pmtrace_t *tr );\n"
         "void HLP_TempEntTrace( int hull, float *start, float *end, int traceFlags, pmtrace_t *tr )\n{\n"
         "\tCL_SetTraceHull( hull );\n"
         "\tHLP_PM_WorldTrace( clgame.pmove, start, end, traceFlags, tr );\n}\n\n"
         "static void GAME_EXPORT CL_PlayerTraceExt( float *start, float *end, int traceFlags, int (*pfnIgnore)( physent_t *pe ), pmtrace_t *tr )\n"),
        # Screen fade as the material shader's post tint (pocket_gl_fragment.inc):
        # the frame's draws up to the point where CL_DrawHUD draws the fade
        # quad are tinted instead, and the quad is left out. Cores without the
        # shader, or gl_pocket_shader 0, draw the quad as before.
        *([("static void CL_DrawScreenFade( void )\n{\n\tscreenfade_t\t*sf = &clgame.fade;\n\tint alpha = V_FadeAlpha( sf );\n\n\tif( !alpha )\n\t\treturn;\n",
         "extern int hlp_renderer_HLP_GL_ScreenFadeBegin( int alpha, int r, int g, int b, int flags );\n"
         "extern int hlp_renderer_HLP_GL_ScreenFadeEnd( int alpha, int r, int g, int b, int flags );\n"
         "/* Called once a frame right after R_BeginFrame: the fade this frame's\n"
         " * CL_DrawScreenFade will draw (V_PostRender and CL_DrawHUD's own tests;\n"
         " * V_FadeAlpha on a copy, so its STAYOUT bookkeeping happens once). */\n"
         "void HLP_ScreenFadeBegin( void )\n{\n"
         "\tscreenfade_t sf = clgame.fade;\n"
         "\tint alpha = 0;\n"
         "\tif( cls.state == ca_active && cls.signon == SIGNONS && cls.scrshot_action != scrshot_mapshot && cl.video_prepped &&\n"
         "\t\t!Host_IsQuakeCompatible( ))\n"
         "\t\talpha = V_FadeAlpha( &sf );\n"
         "\thlp_renderer_HLP_GL_ScreenFadeBegin( alpha, sf.fader, sf.fadeg, sf.fadeb, sf.fadeFlags );\n}\n\n"
         "static void CL_DrawScreenFade( void )\n{\n\tscreenfade_t\t*sf = &clgame.fade;\n\tint alpha = V_FadeAlpha( sf );\n\n"
         "\t/* 1: the draws before this point were tinted with exactly this fade */\n"
         "\tif( hlp_renderer_HLP_GL_ScreenFadeEnd( alpha, sf->fader, sf->fadeg, sf->fadeb, sf->fadeFlags ))\n\t\treturn;\n"
         "\tif( !alpha )\n\t\treturn;\n")] if renderer == "gpu" else [])])
    if renderer == "gpu":
        overlay.patch("engine/client/cl_view.c", [
            ("\tref.dllFuncs.R_BeginFrame( !cl.paused && ( cls.state == ca_active ));\n",
             "\tref.dllFuncs.R_BeginFrame( !cl.paused && ( cls.state == ca_active ));\n"
             "\t{ extern void HLP_ScreenFadeBegin( void ); HLP_ScreenFadeBegin(); } /* dll_int/cl_game.c */\n")])
    overlay.patch("engine/client/cl_scrn.c", [
        # Set before the first redraw of a load: the client is still
        # disconnected then, and the console must not cover the screen.
        ("void SCR_BeginLoadingPlaque( qboolean is_background )\n{",
         "void SCR_BeginLoadingPlaque( qboolean is_background )\n{\n\textern qboolean hlp_loading, hlp_console_error;\n\thlp_loading = true;\n\thlp_console_error = false;"),
        ("void SCR_DrawFPS( int height )\n{", """void SCR_DrawFPS( int height )
{
    extern void HLP_PocketDrawPerformance(int);
    if(cls.state==ca_active && !cl.background) HLP_PocketDrawPerformance(height);
""")])
    overlay.patch("engine/server/sv_save.c", [
        ("#define SAVE_HEAPSIZE\t\t0x400000\t\t\t\t// reserve 4Mb for now",
         "#define SAVE_HEAPSIZE\t\t0x200000 // bounded stock Half-Life save workspace"),
        ("\tSV_DeactivateServer ();\n\n\tif( !SV_SpawnServer( level, startspot, background ))", """\tSV_DeactivateServer ();

    // SaveGameState already wrote the transition files. Release its scratch
    // buffer before the next BSP is loaded; restoration reads those files.
    SaveFinish( pSaveData );
    pSaveData = NULL;

\tif( !SV_SpawnServer( level, startspot, background ))"""),
        ("\t\t// finish saving gamestate\n\t\tSaveFinish( pSaveData );\n\n", "")])
    # Four bytes per step with three more tables, made at the first use.
    overlay.patch("public/crclib.c", [
        ("""void GAME_EXPORT CRC32_ProcessBuffer( uint32_t *pulCRC, const void *pBuffer, int nBuffer )
{
	uint32_t ulCrc = *pulCRC;
	byte *pb = (byte *)pBuffer;
""", """void GAME_EXPORT CRC32_ProcessBuffer( uint32_t *pulCRC, const void *pBuffer, int nBuffer )
{
	uint32_t ulCrc = *pulCRC;
	byte *pb = (byte *)pBuffer;

	if( nBuffer >= 256 )
	{
		static uint32_t wide[3][NUM_BYTES];
		if( !wide[0][1] )
		{
			for( int i = 0; i < NUM_BYTES; i++ )
			{
				wide[0][i] = crc32table[(byte)crc32table[i]] ^ ( crc32table[i] >> 8 );
				wide[1][i] = crc32table[(byte)wide[0][i]] ^ ( wide[0][i] >> 8 );
				wide[2][i] = crc32table[(byte)wide[1][i]] ^ ( wide[1][i] >> 8 );
			}
		}
		for( ; (uintptr_t)pb & 3; nBuffer-- )
			ulCrc = crc32table[((byte)ulCrc ^ *pb++)] ^ ( ulCrc >> 8 );
		for( ; nBuffer >= 4; nBuffer -= 4, pb += 4 )
		{
			ulCrc ^= LittleLong( *(const uint32_t *)pb );
			ulCrc = wide[2][ulCrc & 255] ^ wide[1][( ulCrc >> 8 ) & 255] ^ wide[0][( ulCrc >> 16 ) & 255] ^ crc32table[ulCrc >> 24];
		}
	}
""")])
    overlay.patch("engine/common/mod_bmodel.c", [
        # The double precision sums of the surface extents, in software on this
        # CPU: pocket_exact_dot.inc gives the same float from 64-bit integers.
        ("""static float Mod_PointVecsProduct( const float *point, const float *vecs )
{
""", """#include "pocket_exact_dot.inc"
static float Mod_PointVecsProduct( const float *point, const float *vecs )
{
	float exact;
	if( HLP_ExactPlaneDot( point, vecs, &exact )) return exact;

"""),
        ("""		bmins[i] = floor( mins[i] / sample_size );
		bmaxs[i] = ceil( maxs[i] / sample_size );
""", """		bmins[i] = floorf( mins[i] / sample_size );
		bmaxs[i] = ceilf( maxs[i] / sample_size );
"""),
        # Mod_BoxVisible: same leaves in the same order and the same
        # MAX_BOX_LEAFS cap as Mod_BoxLeafnums, but stop at the first listed
        # leaf whose cluster is visible (the original then returns true).
        ("""	int	leafList[MAX_BOX_LEAFS];
	int	count = Mod_BoxLeafnums( mins, maxs, leafList, MAX_BOX_LEAFS, NULL );

	for( int i = 0; i < count; i++ )
	{
		if( CHECKVISBIT( visbits, leafList[i] ))
			return true;
	}
	return false;""", """	if( !worldmodel ) return false;
	hlp_boxvis_t bv;
	VectorCopy( mins, bv.mins );
	VectorCopy( maxs, bv.maxs );
	bv.count = 0;
	bv.visbits = visbits;
	return HLP_BoxVisible_r( &bv, worldmodel->nodes );"""),
        ("""/*
==================
Mod_BoxLeafnums
==================
*/""", """typedef struct { vec3_t mins, maxs; int count; const byte *visbits; } hlp_boxvis_t;
static qboolean HLP_BoxVisible_r( hlp_boxvis_t *bv, mnode_t *node )
{
	while( 1 )
	{
		if( node->contents == CONTENTS_SOLID )
			return false;

		if( node->contents < 0 )
		{
			mleaf_t	*leaf = (mleaf_t *)node;
			if( bv->count >= MAX_BOX_LEAFS )
				return false;
			bv->count++;
			return CHECKVISBIT( bv->visbits, leaf->cluster ) ? true : false;
		}

		int sides = BOX_ON_PLANE_SIDE( bv->mins, bv->maxs, node->plane );

		if( sides == 1 )
			node = node_child( node, 0, worldmodel );
		else if( sides == 2 )
			node = node_child( node, 1, worldmodel );
		else
		{
			if( HLP_BoxVisible_r( bv, node_child( node, 0, worldmodel )))
				return true;
			node = node_child( node, 1, worldmodel );
		}
	}
}

/*
==================
Mod_BoxLeafnums
==================
*/"""),
        ("""/*
=============
Mod_BoxVisible
""", """#include "pocket_tent_vis.inc"

/*
=============
Mod_BoxVisible
"""),
        ("\tif( world.loading ) worldmodel = mod;", "\tif( world.loading )\n\t{\n\t\tworldmodel = mod;\n\t\tHLP_VisCellsReset();\n\t}"),
        # Lightmap-space extents are only read for TEX_WORLD_LUXELS faces; the
        # dot products have no side effects, so skip them (soft-double) otherwise.
        ("""		for( int j = 0; j < 2; j++ )
		{
#if 0 // same as above, therefore disabled
			val = DotProductPrecise( v->position, info->lmvecs[j] ) + info->lmvecs[j][3];""",
         """		if( FBitSet( tex->flags, TEX_WORLD_LUXELS ))
		for( int j = 0; j < 2; j++ )
		{
#if 0 // same as above, therefore disabled
			val = DotProductPrecise( v->position, info->lmvecs[j] ) + info->lmvecs[j][3];"""),
        # One incremental entity-lump walk for all submodel origins.
        ("static void Mod_SetupSubmodels( model_t *mod, dbspmodel_t *bmod )\n{",
         '#include "pocket_model_origin.inc"\nstatic void Mod_SetupSubmodels( model_t *mod, dbspmodel_t *bmod )\n{\n\tHLP_ModelOriginReset();'),
        ("\t\t\tMod_FindModelOrigin( world->entities, temp, bm->origin );",
         "\t\t\tHLP_FindModelOrigin( world->entities, temp, bm->origin );"),
        ("\tif( bmod->clipnodes_out != NULL )\n\t\tMem_Free( bmod->clipnodes_out );\n}",
         "\tHLP_ModelOriginReset();\n\tif( bmod->clipnodes_out != NULL )\n\t\tMem_Free( bmod->clipnodes_out );\n}")])
    overlay.patch("engine/server/sv_init.c", [
        ("int GAME_EXPORT SV_SoundIndex( const char *filename )",
         '#include "pocket_precache_index.inc"\nint GAME_EXPORT SV_SoundIndex( const char *filename )'),
        ("""	for( i = 1; i < MAX_SOUNDS && sv.sound_precache[i][0]; i++ )
	{
		if( !Q_stricmp( sv.sound_precache[i], name ))
			return i;
	}""", """	i = HLP_SoundIndexScan( name );
	if( i < MAX_SOUNDS && sv.sound_precache[i][0] )
		return i;"""),
        ("	Q_strncpy( sv.sound_precache[i], name, sizeof( sv.sound_precache[i] ));",
         "	Q_strncpy( sv.sound_precache[i], name, sizeof( sv.sound_precache[i] ));\n	HLP_SoundIndexAdd( i );"),
        ("	memset( &sv, 0, sizeof( sv ));	// wipe the entire per-level structure",
         "	memset( &sv, 0, sizeof( sv ));	// wipe the entire per-level structure\n	HLP_PrecacheIndexReset();")])
    overlay.patch("engine/server/sv_main.c", [
        ("	// free current level\n	memset( &sv, 0, sizeof( sv ));",
         "	// free current level\n	memset( &sv, 0, sizeof( sv ));\n	{ extern void HLP_PrecacheIndexReset( void ); HLP_PrecacheIndexReset(); }"),
        # Pocket pacing: with sv_fps 25 a slow frame (up to MAX_FRAMETIME 0.25 s)
        # ran up to 7 full physics ticks to catch up, which made the next frame
        # slower still. Run at most sv_pocket_maxticks ticks per host frame and
        # drop the remaining whole ticks (the fractional phase is kept). At the
        # 0.1 s step the game uses 2 or 3 ticks, so the default 3 never binds there.
        ('static CVAR_DEFINE_AUTO( sv_fps, "0.0", 0, "set this cvar to decouple server framerate from client framerate" );',
         'static CVAR_DEFINE_AUTO( sv_fps, "0.0", 0, "set this cvar to decouple server framerate from client framerate" );\n'
         'static CVAR_DEFINE_AUTO( sv_pocket_maxticks, "3", 0, "most server ticks per frame; 0 catches up fully" );'),
        ("\tCvar_RegisterVariable( &sv_fps );", "\tCvar_RegisterVariable( &sv_fps );\n\tCvar_RegisterVariable( &sv_pocket_maxticks );\n"
         "\t{ extern convar_t sv_pocket_deltaskip; Cvar_RegisterVariable( &sv_pocket_deltaskip ); }"),
        ("""		while( sv.time_residual >= fps )
		{
			sv.frametime = fps;
""", """		extern unsigned hlp_server_ticks;
		while( sv.time_residual >= fps )
		{
			if( sv_pocket_maxticks.value >= 1.0f && numFrames >= (int)sv_pocket_maxticks.value )
			{
				sv.time_residual = fmod( sv.time_residual, fps );
				break;
			}
			hlp_server_ticks++;
			sv.frametime = fps;
""")])
    # The counts of older saves in gameinfo.txt (src/halflife/fs/vfs.c) were raised to
    # two each: three automatic saves and a manual one filled the save memory.
    overlay.patch("filesystem/gameinfo.c", [
        ("GameInfo->quicksave_aged_count = bound( 2, Q_atoi( token ), 99 );", "GameInfo->quicksave_aged_count = bound( 0, Q_atoi( token ), 99 );"),
        ("GameInfo->autosave_aged_count = bound( 2, Q_atoi( token ), 99 );", "GameInfo->autosave_aged_count = bound( 0, Q_atoi( token ), 99 );")])
    overlay.patch("filesystem/io.c", [
        ("#define FILE_COPY_SIZE\t\t(1024 * 1024)", "#define FILE_COPY_SIZE\t\t(32 * 1024)")])
    overlay.patch("filesystem/pak.c", [
        ('static int FS_SortPak( const void *_a, const void *_b )',
         '#include "pocket_asset_prefetch.inc"\nstatic int FS_SortPak( const void *_a, const void *_b )')])
    overlay.patch("filesystem/wad.c", [
        ('static byte *W_ReadLump(', '#include "pocket_wad_prefetch.inc"\nstatic byte *W_ReadLump(')])
    overlay.patch("engine/common/model.c", [
        ('#include "server.h"', '#include "server.h"\n#include "pocket_model_crc.inc"'),
        ("""		CRC32_Init( &currentCRC );
		CRC32_ProcessBuffer( &currentCRC, buf, length );
		currentCRC = CRC32_Final( currentCRC );""", """		if( !HLP_ModelCRCLookup( tempname, length, &currentCRC ))
		{
			CRC32_Init( &currentCRC );
			CRC32_ProcessBuffer( &currentCRC, buf, length );
			currentCRC = CRC32_Final( currentCRC );
			HLP_ModelCRCStore( tempname, length, currentCRC );
		}"""),
        ("\tMod_PurgeStudioCache();\n", """
    extern void HLP_StudioPreloadReset(void);
    HLP_StudioPreloadReset();
    Mod_PurgeStudioCache();
    // Release the old level's caches before allocating the next BSP.
    Mod_FreeUnused();
    extern void S_PocketDiscardCache( void );
    S_PocketDiscardCache();
    extern void HLP_PocketReleaseWorldCaches( void );
    HLP_PocketReleaseWorldCaches();
    extern size_t hlp_zone_reset_world( void );
    hlp_zone_reset_world();
"""),
        # Pose memos (pose_memo.h) identify model and sequence-group memory by
        # address; retire every entry whenever such memory can be released.
        ("\t// already freed?\n\tif( !mod || mod->needload == NL_UNREFERENCED )\n\t\treturn;\n",
         "\t// already freed?\n\tif( !mod || mod->needload == NL_UNREFERENCED )\n\t\treturn;\n"
         "\textern unsigned hlp_studio_generation;\n\thlp_studio_generation++;\n"),
        # The memo storage block goes back too: the next level loads with the
        # whole pool (memo_storage.c).
        ("\tMem_EmptyPool( com_studiocache );\n\tMod_ClearStudioCache();\n",
         "\tMem_EmptyPool( com_studiocache );\n\tMod_ClearStudioCache();\n"
         "\textern unsigned hlp_studio_generation;\n\thlp_studio_generation++;\n"
         "\textern void HLP_MemoRelease( void );\n\tHLP_MemoRelease();\n")])
    overlay.patch("engine/client/sound/s_load.c", [
        # Every name S_FindName can see is a .wav file (2542 in the shipped
        # data) or a sentence (1065): 4096 entries hold all of them at once.
        # 8192 cost another 256 KiB of statics. A full table already returns
        # NULL (the sound is skipped); say so once.
        ("#define MAX_SFX      8192", "#define MAX_SFX      4096"),
        # A sound first used in play is read in the background: S_StartSound and
        # S_AmbientSound hold it until its data is there (pocket_deferred_sound.inc).
        # Loading it here made them find it ready, after a blocking read.
        ("\tif( !s_registering ) S_LoadSound( sfx );",
         "\tif( !s_registering )\n\t{\n\t\textern int HLP_RegisterLate( sfx_t *sfx );\n\t\tif( !HLP_RegisterLate( sfx )) S_LoadSound( sfx );\n\t}"),
        ("\t\tif( s_numSfx == MAX_SFX )\n\t\t\treturn NULL;",
         "\t\tif( s_numSfx == MAX_SFX )\n\t\t{\n\t\t\tstatic qboolean warned;\n"
         "\t\t\tif( !warned ) { warned = true; Con_Printf( S_ERROR \"%s: %i sounds known, %s skipped\\n\", __func__, MAX_SFX, name ); }\n"
         "\t\t\treturn NULL;\n\t\t}"),
        ('#include "sound.h"', '#include "sound.h"\nextern wavdata_t *HLP_SoundCacheTake(const char *);\nextern void HLP_SoundCacheClear(void);\nextern void HLP_SoundCacheInit(void);\nextern void HLP_SoundCacheShutdown(void);'),
        ('sfx_t *S_FindName( const char *pname, qboolean *pfInCache )', '''int HLP_SoundResident(const char *pname)
{
    char name[MAX_QPATH];
    if(!snd.initialized||!pname||Q_strlen(pname)>=sizeof name)return 0;
    Q_strncpy(name,pname,sizeof name);COM_FixSlashes(name);
    for(sfx_t *sfx=s_sfxHashList[COM_HashKey(name,MAX_SFX_HASH)];sfx;sfx=sfx->hashNext)
        if(!Q_strcmp(sfx->name,name)&&sfx->cache)return 1;
    extern int HLP_SoundCacheContains(const char *);
    return HLP_SoundCacheContains(name);
}

sfx_t *S_FindName( const char *pname, qboolean *pfInCache )'''),
        ('\t// load it from disk\n\tif( Q_stricmp( sfx->name, "*default" ))',
         '\tif( (sc=HLP_SoundCacheTake(sfx->name)) != NULL ){ sfx->cache=sc;return sc; }\n\t// load it from disk\n\tif( Q_stricmp( sfx->name, "*default" ))'),
        ('\t// stop all sounds\n\tS_StopAllSounds( true );', '\t// stop all sounds\n\tS_StopAllSounds( true );\n    HLP_SoundCacheShutdown();'),
        ('void S_InitSounds( void )\n{', 'void S_InitSounds( void )\n{\n    HLP_SoundCacheInit();'),
        ("void S_BeginRegistration( void )", """// Preserve sound names/indices while dropping cached sample data between maps.
// The following registration reloads needed sounds, including retained names.
void S_PocketDiscardCache( void )
{
    if( !snd.initialized ) return;
    S_StopAllSounds( true );
    HLP_SoundCacheClear();
    for( int i = 0; i < s_numSfx; ++i )
    {
        sfx_t *sfx = &s_knownSfx[i];
        if( sfx->cache && Q_stricmp( sfx->name, "*default" ))
        {
            FS_FreeSound( sfx->cache );
            sfx->cache = NULL;
        }
    }
}

void S_BeginRegistration( void )""")])
    overlay.patch("engine/client/sound/s_vox.c", [
        ('ch->sfx = ch->words[0].sfx;', 'HLP_HWAudioSetSound(ch, ch->words[0].sfx);'),
        ('#include "sound.h"', '#include "sound.h"\n#include "hw_audio.h"\nextern void HLP_SoundCacheRetire(sfx_t *);\nextern void HLP_PrefetchSound(sfx_t *);'),
        ('void VOX_LoadWord( channel_t *ch )', '#include "pocket_vox_range.inc"\nvoid VOX_LoadWord( channel_t *ch )'),
        ('void VOX_LoadSound( channel_t *ch, const char *pszin )', '#include "pocket_vox_prefetch.inc"\nvoid VOX_LoadSound( channel_t *ch, const char *pszin )'),
        ('\tch->data = data;', '''\tch->data = data;
    // The next word is known now, while this word plays. The array includes
    // a null terminator; an unfinished final word therefore needs no hint.
    for(int look=1;look<=3&&ch->word_index+look<CVOXWORDMAX;look++){
        sfx_t *next=ch->words[ch->word_index+look].sfx;
        if(!next)break;HLP_PrefetchSound(next);
    }'''),
        ('\tFS_FreeSound( word->sfx->cache );\n\tword->sfx->cache = NULL;',
         '\tHLP_SoundCacheRetire(word->sfx);')])
    overlay.patch("engine/common/zone.c", [
        ("#define Q_malloc malloc\n#define Q_free free\n#define Q_realloc realloc", """void *hlp_zone_malloc( size_t size );
void *hlp_zone_realloc( void *memory, size_t size );
void *hlp_zone_pool_malloc( size_t size, const char *pool );
void hlp_zone_free( void *memory );
#define Q_malloc hlp_zone_malloc
#define Q_free hlp_zone_free
#define Q_realloc hlp_zone_realloc"""),
        ("Q_malloc( blocksize )", "hlp_zone_pool_malloc( blocksize, pool->name )"),
        ("static mempool_t *poolchain = NULL;", "static void Mem_PrintList( size_t minallocationsize );\nstatic int hlp_mem_try;\nstatic mempool_t *poolchain = NULL;"),
        ('\t\t\tSys_Error( "%s: out of memory (alloc size', '\t\t\tif( hlp_mem_try ) return NULL;\n\t\t\tMem_PrintList( 1 << 30 );\n\t\t\tSys_Error( "%s: out of memory (alloc size'),
        # Optional renderer allocations (decal polygons, screenshots) use a
        # pool allocation that returns NULL instead of a fatal error.
        ("void *_Mem_Alloc( poolhandle_t poolptr, size_t size, qboolean clear, const char *filename, int fileline )\n{",
         """void *_Mem_Alloc( poolhandle_t poolptr, size_t size, qboolean clear, const char *filename, int fileline );
void *HLP_MemTryAlloc( poolhandle_t poolptr, size_t size, qboolean clear )
{
	hlp_mem_try++;
	void *memory = _Mem_Alloc( poolptr, size, clear, __FILE__, __LINE__ );
	hlp_mem_try--;
	return memory;
}
void *_Mem_Alloc( poolhandle_t poolptr, size_t size, qboolean clear, const char *filename, int fileline )
{""")])
    # Retail effects are almost entirely 11.025/22.05 kHz. Mix once at
    # 22.05 kHz and let the SDK voice do the final device-rate conversion.
    # All engine users must see this rate (raw streams, mix-ahead and clocks).
    overlay.patch("engine/client/sound.h", [
        ("#define SOUND_DMA_SPEED SOUND_44k // hardware playback rate",
         "#define SOUND_DMA_SPEED SOUND_22k // Pocket mixer; SDK resamples to 48 kHz")])
    # DSP delay lengths follow the actual mixer clock, including when a
    # desktop config restores a different legacy hisound value.
    overlay.patch("engine/client/sound/s_dsp.c", [
        ("sxhires = 2;", "sxhires = 1; // 22050 / 11025"),
        ("sxhires = hisound.value;", "sxhires = 1; // actual Pocket mixer rate")])
    # Keep long-running channel cursors double, but step each bounded mixing
    # buffer in Q32.32. Rounding the step down cannot read past the source
    # boundary computed by the original double-precision outer mixer.
    macro_lines = lambda lines: " \\\n".join(lines)
    overlay.patch("engine/client/sound/s_mix.c", [
        ('for( int i = 0; i < snd.total_channels; i++ )',
         'for( int i = HLP_HWAudioNext(0); i < MAX_CHANNELS; i = HLP_HWAudioNext(i + 1) )'),
        ('chan->sfx = chan->words[chan->word_index].sfx;', 'HLP_HWAudioSetSound(chan, chan->words[chan->word_index].sfx);'),
        # Rate-1 mixers: the volumes and each source sample are loop-invariant
        # or read once; pbuf never aliases them. Keep them in registers instead
        # of reloading after every paint-buffer store (same integer results).
        ("\t\tconst int##x##_t *data = buf; \\\n\t\tfor( int i = 0; i < num_samples; i++ ) \\\n\t\t{ \\\n\t\t\tpbuf[i].left  += ( data[i] * volume[0] ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( data[i] * volume[1] ) >> ( x - 8 ); \\\n",
         "\t\tconst int##x##_t *restrict data = buf; \\\n\t\tconst int hlp_v0 = volume[0], hlp_v1 = volume[1]; \\\n\t\tfor( int i = 0; i < num_samples; i++ ) \\\n\t\t{ \\\n\t\t\tconst int hlp_s = data[i]; \\\n\t\t\tpbuf[i].left  += ( hlp_s * hlp_v0 ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( hlp_s * hlp_v1 ) >> ( x - 8 ); \\\n"),
        ("\t\tconst int##x##_t *data = buf; \\\n\t\tfor( int i = 0; i < num_samples; i++ ) \\\n\t\t{ \\\n\t\t\tpbuf[i].left  += ( data[i * 2 + 0] * volume[0] ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( data[i * 2 + 1] * volume[1] ) >> ( x - 8 ); \\\n",
         "\t\tconst int##x##_t *restrict data = buf; \\\n\t\tconst int hlp_v0 = volume[0], hlp_v1 = volume[1]; \\\n\t\tfor( int i = 0; i < num_samples; i++ ) \\\n\t\t{ \\\n\t\t\tconst int hlp_l = data[i * 2 + 0], hlp_r = data[i * 2 + 1]; \\\n\t\t\tpbuf[i].left  += ( hlp_l * hlp_v0 ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( hlp_r * hlp_v1 ) >> ( x - 8 ); \\\n"),
        ('#include "sound.h"', '#include "sound.h"\n#include "hw_audio.h"\nextern int HLP_DeferredWordReady(const channel_t *);'),
        ('\t\t\tVOX_FreeWord( chan );',
         '\t\t\tif(!HLP_DeferredWordReady(chan))break;\n\t\t\tVOX_FreeWord( chan );'),
        ('static portable_samplepair_t roombuffer',
         '#include "pocket_sound_transfer.h"\nstatic int hlp_dry_transfer,hlp_direct_written,hlp_transfer_gain;\nstatic portable_samplepair_t roombuffer'),
        ('\t\t\tpbuf = paintbuffer;', '''            if(hlp_dry_transfer&&!hlp_direct_written)
                memset(paintbuffer,0,(end-snd.paintedtime+1)*sizeof(*paintbuffer));
            hlp_direct_written=1;
\t\t\tpbuf = paintbuffer;'''),
        ('\t\tS_WriteLinearBlastStereo16( snd_out, snd_p, snd_linear_count );', '''        if(hlp_dry_transfer)
            HLP_WriteDryStereo(snd_out,snd_p,hlp_direct_written?
                (const int *)paintbuffer+(snd_p-(const int *)roombuffer):NULL,
                snd_linear_count,hlp_transfer_gain);
        else S_WriteLinearBlastStereo16( snd_out, snd_p, snd_linear_count );'''),
        ('\tmemset( paintbuffer, 0, num_bytes );',
         '\tif(!hlp_dry_transfer)memset( paintbuffer, 0, num_bytes );'),
        ('\t\tS_ClearBuffers( num_samples );',
         '\t\thlp_dry_transfer=HLP_HWAudioDry();hlp_direct_written=0;hlp_transfer_gain=gain;\n\t\tS_ClearBuffers( num_samples );'),
        ('\t\tif( room_channels > 0 || cls.key_dest != key_menu )',
         '\t\tif( !hlp_dry_transfer && (room_channels > 0 || cls.key_dest != key_menu) )'),
        ('\t\tS_TransferPaintBuffer( paintbuffer, end );',
         '\t\tS_TransferPaintBuffer( hlp_dry_transfer?roombuffer:paintbuffer, end );\n        hlp_dry_transfer=0;'),
        ('\t\tif( !ch->sfx )\n\t\t\tcontinue;',
         '\t\tif( !ch->sfx || HLP_HWAudioOwns(ch) )\n\t\t\tcontinue;'),
        ('if( cls.key_dest != key_menu )\n\t\t\tSX_RoomFX',
         'if( cls.key_dest != key_menu && !HLP_HWAudioDry() )\n\t\t\tSX_RoomFX'),
        ('void S_PaintChannels( int endtime )\n{', '''void S_PaintChannels( int endtime )
{
    // Hardware effects run independently. With no fallback/raw channel,
    // only feed silence to the stream clock; avoid clearing two int32 paint
    // buffers, scanning channels, applying gain and clamping every sample.
    if(clgame.dllFuncs.pfnGetSoundInterface) HLP_AudioMarkMixed(); // An extension can write the shared paint ring.
    const int hlp_silent = HLP_HWAudioStreamSilent();
    if( hlp_silent == 2 )
    {
        // The software channels are inaudible: the loop below would paint
        // silence. Keep its device interaction (per paint-buffer chunk:
        // painting position, zeros into the ring, submit, then advance)
        // and its channel bookkeeping; skip the mixing. A later chunk
        // repeats the bookkeeping without effect unless a grace period
        // started in this paint (it re-checks that one).
        int hlp_started = 1;
        while( snd.paintedtime < endtime )
        {
            int end = endtime, painted = snd.paintedtime;
            if( end - painted > PAINTBUFFER_SIZE )
                end = painted + PAINTBUFFER_SIZE;
            if( hlp_started )
                hlp_started = HLP_HWAudioSilentChannels();
            SNDDMA_BeginPainting();
            HLP_AudioClearSilence(painted,end);
            SNDDMA_Submit();
            snd.paintedtime = end;
        }
        return;
    }
    if( hlp_silent )
    {
        int end = Q_max(snd.paintedtime,endtime);
        HLP_AudioClearSilence(snd.paintedtime,end);
        snd.paintedtime = end;
        SNDDMA_Submit();
        return;
    }
    HLP_AudioMarkMixed();'''),
        ('static int S_AdjustNumSamples( channel_t *chan,', '#include "pocket_sound_mix.inc"\n\nstatic int S_AdjustNumSamples( channel_t *chan,'),
        ('\tdouble rate = pitch * chan->sfx->cache->rate / (double)out_rate;', '''    int regular=HLP_MixRegularRate(pbuf,chan,num_samples,out_rate,pitch,offset,timecompress,pvol);
    if(regular>=0)return regular;
\tdouble rate = pitch * chan->sfx->cache->rate / (double)out_rate;'''),
        ("\t\tuint sample_idx = 0;", macro_lines([
            "\t\tuint sample_idx = 0;",
            "\t\tuint64_t phase = (uint64_t)(offset_frac * 4294967296.0);",
            "\t\tconst uint64_t step = (uint64_t)(rate_scale * 4294967296.0);"])),
        *[(macro_lines(["\t\t\toffset_frac += rate_scale;",
                        "\t\t\tsample_idx += (uint)offset_frac" + shift + ";",
                        "\t\t\toffset_frac -= (uint)offset_frac;"]),
           macro_lines(["\t\t\tphase += step;", "\t\t\tsample_idx = (uint)(phase >> 32)" + shift + ";"]))
          for shift in ("", " << 1")],
        *[("\t\t\tint " + name + " = (int)(", macro_lines([
            "\t\t\tfloat fraction = (float)(uint32_t)phase * (1.0f / 4294967296.0f);",
            "\t\t\tint " + name + " = (int)("])) for name in ("s", "sl")],
        ("1.0 - offset_frac", "1.0f - fraction"),
        ("* offset_frac", "* fraction"),
        # Pitched and interpolated mixers: as for rate 1, keep the volumes
        # and the source sample in registers instead of reloading them after
        # every paint-buffer store (pbuf never aliases them; same integers).
        ("\t\tconst int##x##_t *data = buf; \\\n\t\tuint sample_idx = 0; \\\n",
         "\t\tconst int##x##_t *restrict data = buf; \\\n\t\tconst int hlp_v0 = volume[0], hlp_v1 = volume[1]; \\\n\t\tuint sample_idx = 0; \\\n"),
        ("\t\t\tpbuf[i].left  += ( data[sample_idx] * volume[0] ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( data[sample_idx] * volume[1] ) >> ( x - 8 ); \\\n",
         "\t\t\tconst int hlp_s = data[sample_idx]; \\\n\t\t\tpbuf[i].left  += ( hlp_s * hlp_v0 ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( hlp_s * hlp_v1 ) >> ( x - 8 ); \\\n"),
        ("\t\t\tpbuf[i].left  += ( data[sample_idx+0] * volume[0] ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( data[sample_idx+1] * volume[1] ) >> ( x - 8 ); \\\n",
         "\t\t\tconst int hlp_l = data[sample_idx+0], hlp_r = data[sample_idx+1]; \\\n\t\t\tpbuf[i].left  += ( hlp_l * hlp_v0 ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( hlp_r * hlp_v1 ) >> ( x - 8 ); \\\n"),
        ("\t\t\tpbuf[i].left  += ( s * volume[0] ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( s * volume[1] ) >> ( x - 8 ); \\\n",
         "\t\t\tpbuf[i].left  += ( s * hlp_v0 ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( s * hlp_v1 ) >> ( x - 8 ); \\\n"),
        ("\t\t\tpbuf[i].left  += ( sl * volume[0] ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( sr * volume[1] ) >> ( x - 8 ); \\\n",
         "\t\t\tpbuf[i].left  += ( sl * hlp_v0 ) >> ( x - 8 ); \\\n\t\t\tpbuf[i].right += ( sr * hlp_v1 ) >> ( x - 8 ); \\\n"),
        # Two output samples per loop iteration: the loop branch is taken
        # half as often (a taken branch costs the core two cycles).
        ("\t\tfor( int i = 0; i < num_samples; i++ ) \\\n",
         "\t\t_Pragma( \"GCC unroll 2\" ) \\\n\t\tfor( int i = 0; i < num_samples; i++ ) \\\n")])
    # 8-bit PCM to signed: (byte)(b - 128) == b ^ 0x80 for every byte, four at
    # a time once aligned. Same samples, same order.
    overlay.patch("engine/client/soundlib/snd_wav.c", [
        ("""		signed char	*pData = (signed char *)sound.wav;

		for( int i = 0; i < sound.samples; i++ )
		{
			for( int j = 0; j < sound.channels; j++ )
			{
				*pData = (byte)((int)((byte)*pData) - 128 );
				pData++;
			}
		}""",
         """		byte	*pData = (byte *)sound.wav;
		size_t	count = (size_t)sound.samples * sound.channels;

		while( count && ((uintptr_t)pData & 3 ))
		{
			*pData++ ^= 0x80;
			count--;
		}
		for( ; count >= 4; count -= 4, pData += 4 )
			*(uint32_t *)pData ^= 0x80808080u;
		while( count-- )
			*pData++ ^= 0x80;""")])
    overlay.patch("engine/client/soundlib/snd_main.c", [
        ('\tif( !pack ) return;\n\tMem_Free( pack );',
         '\tif( !pack ) return;\n    extern void HLP_HWAudioForget(const wavdata_t *);\n    HLP_HWAudioForget(pack);\n\tMem_Free( pack );')])
    # Vertex coordinates already arrive as float; avoid soft-double work.
    overlay.patch("ref/soft/r_triapi.c", [
        ("double u1 = 0, v1 = 0;", "float u1 = 0, v1 = 0;"),
        ("u = fmodf( u, 10 );", "if( !(u > -10.0f && u < 10.0f) ) u = fmodf( u, 10.0f );"),
        ("v = fmodf( v, 10 );", "if( !(v > -10.0f && v < 10.0f) ) v = fmodf( v, 10.0f );"),
        ("bound( 0.01, u1, 0.99 )", "bound( 0.01f, u1, 0.99f )"),
        ("bound( 0.01, v1, 0.99 )", "bound( 0.01f, v1, 0.99f )")])
    # Upstream ref_soft left this destructor disabled. Across several maps
    # leaked studio textures exhaust both RAM and the texture table.
    overlay.patch("ref/soft/r_context.c", [
        ("// Mod_StudioUnloadTextures( mod->cache.data );", "Mod_StudioUnloadTextures( mod->cache.data );")])
    # c2a5e exceeds ref_soft's low-memory 1024-entry texture table. This
    # private table and all its bounds are confined to r_image.c.
    overlay.patch("ref/soft/r_image.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#undef MAX_TEXTURES\n#define MAX_TEXTURES 2048'),
        ("int mipCount = 4;", "int mipCount = FBitSet( tex->flags, TF_NOMIPMAP ) ? 1 : 4;"),
        ("\tbyte *buf = pic->buffer;", """    // Uploads replace the prior image (gamma/remapping can re-upload it).
    for( int i = 0; i < 4; ++i )
    {
        if( tex->pixels[i] ) Mem_Free( tex->pixels[i] );
        tex->pixels[i] = NULL;
    }
    if( tex->alpha_pixels ) Mem_Free( tex->alpha_pixels );
    tex->alpha_pixels = NULL;
    tex->size = tex->numMips = 0;
\tbyte *buf = pic->buffer;""")])
    # GL_Bind uses only pixels[0] for studio meshes. Unused lower mip levels
    # were consuming several MiB in model-heavy maps without being sampled.
    overlay.patch("ref/soft/r_studio.c", [
        ("\tint       flags = 0;", "\tint       flags = TF_NOMIPMAP;"),
        ("sqrt( r2 )", "sqrtf( r2 )")])
    overlay.patch("ref/soft/r_bsp.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#include "render_math.h"'),
        ("s = sin( angle );\n\tc = cos( angle );", "hlp_render_sincos( angle, &s, &c );")])
    overlay.patch("ref/soft/r_polyse.c", [
        ("floor(", "floorf("), ("ceil(", "ceilf(")])
    overlay.patch("ref/soft/r_trialias.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#include "pocket_vertices.h"'),
        ("void R_SetUpWorldTransform( void )\n{", "void R_SetUpWorldTransform( void )\n{\n    hlp_vertex_new_transform();"),
        ("\tvec3_t v = {x, y, z};", """    hlp_vertex_entry *cached = sw_pocket_vertices.value ? hlp_vertex_find(x, y, z) : NULL;
    if( cached && cached->generation == hlp_vertex_generation )
    {
        *fv = cached->projected;
        fv->l = light;
        fv->s = s << 16;
        fv->t = t << 16;
        return;
    }
    // Near-clipped vertices do not have projected coordinates yet.
    fv->u = fv->v = fv->zi = 0;
\tvec3_t v = {x, y, z};"""),
        ("\tfv->t = t << 16;\n}", """\tfv->t = t << 16;
    if( cached ) {
        cached->projected = *fv;
        cached->generation = hlp_vertex_generation;
    }
}""")])
    overlay.patch("ref/soft/r_main.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#include "pocket_gpu.h"'),
        ("qboolean GAME_EXPORT R_Init( void )\n{", "qboolean GAME_EXPORT R_Init( void )\n{\n    extern void HLP_VertexCache_Init(void);\n    HLP_VertexCache_Init();\n    HLP_GPU_Init();"),
        ("\t\tRI.currententity = tr.draw_list->solid_entities[i];", "\t\tif( !(i & 3) ) gEngfuncs.CL_ExtraUpdate();\n\t\tRI.currententity = tr.draw_list->solid_entities[i];"),
        ("\t\tRI.currententity = tr.draw_list->trans_entities[i];", "\t\tif( !(i & 3) ) gEngfuncs.CL_ExtraUpdate();\n\t\tRI.currententity = tr.draw_list->trans_entities[i];")])
    overlay.patch("ref/soft/r_scan.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#include "pocket_gpu.h"'),
        ("void D_DrawSpans16( espan_t *pspan )\n{", "void D_DrawSpans16( espan_t *pspan )\n{\n    if( HLP_GPU_DrawWorld( pspan )) return;\n    HLP_GPU_Sync();")])
    overlay.patch("ref/soft/r_surf.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#include "pocket_gpu.h"'),
        ("void D_FlushCaches( void )\n{", "void D_FlushCaches( void )\n{\n    HLP_GPU_CacheWrite();"),
        ("\t\treturn cache;\n", "\t\treturn cache;\n\n    HLP_GPU_CacheWrite();\n")])
    overlay.patch("ref/soft/r_edge.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#include "pocket_gpu.h"'),
        *[(f"static void {name}( surf_t *s )\n{{", f"static void {name}( surf_t *s )\n{{\n    HLP_GPU_Sync();")
          for name in ("D_BackgroundSurf", "D_TurbulentSurf", "D_AlphaSurf")],
        ("\t// RI.currententity = NULL;\t//&r_worldentity;", "    HLP_GPU_Sync();\n\t// RI.currententity = NULL;\t//&r_worldentity;")])
    overlay.patch("ref/soft/r_glblit.c", [
        ('#include "r_local.h"', '#include "r_local.h"\n#include "pocket_blit.h"'),
        ("vid.buffer = malloc( vid.width * vid.height * sizeof( pixel_t ));",
         "vid.buffer = aligned_alloc( 64, ( vid.width * vid.height * sizeof( pixel_t ) + 63 ) & ~63u );"),
        ("""\t\t\t\tfor( int u = 0; u < vid.width; u++ )
\t\t\t\t{
\t\t\t\t\tunsigned int s = vid.screen[vid.buffer[start + u]];
\t\t\t\t\tpbuf[dstart + u] = s;
\t\t\t\t}""", "                hlp_blit_rgb565( pbuf + dstart, vid.buffer + start, vid.screen, vid.width );")])
    # The Pocket has no mouse or keyboard on the handheld. Keep the existing
    # menu's callbacks, dialogs and save browser, with readable bitmap text.
    overlay.patch("3rdparty/mainui/controls/PicButton.cpp", [
        ("if( szStatusText && FBitSet( iFlags, QMF_NOTIFY )",
         "if( false && szStatusText && FBitSet( iFlags, QMF_NOTIFY )")])
    overlay.patch("3rdparty/mainui/controls/BaseWindow.cpp", [
        ("\tMouseMove( uiStatic.cursorX, uiStatic.cursorY );", """    // Handheld menus start with keyboard focus on the first enabled item.
    FOR_EACH_VEC( m_pItems, i )
    {
        CMenuBaseItem *item = m_pItems[i];
        if( !item->IsVisible() || item->iFlags & (QMF_GRAYED|QMF_INACTIVE|QMF_MOUSEONLY) ) continue;
        SetCursor( i );
        SetBits( item->iFlags, QMF_HASKEYBOARDFOCUS );
        break;
    }""")])
    # con_notifytime 0 (the Pocket default) must also hide lines printed while
    # the client clock is still zero, i.e. during every map load.
    overlay.patch("engine/client/console.c", [
        # A load shows the menu picture instead of the console. The
        # menu keeps it in texture memory; without it the screen is black.
        # A failed load still ends in the console with its error text.
        ("static void Con_DrawSolidConsole( int lines )\n{", '''qboolean hlp_loading;

// hlp_loading: 1 a load was asked for (the old level may still be running),
// 2 it runs. hlp_console_error: the console has something to say.
qboolean hlp_console_error;
static qboolean HLP_DrawLoading( void )
{
	static double idle_since;
	if( cls.state == ca_active || cls.state == ca_cinematic )
	{
		idle_since = 0.0;
		return false;
	}
	if( hlp_loading && cls.state != ca_disconnected )
		idle_since = 0.0;
	else
	{
		// Between two levels or before the menu appears the engine draws an
		// empty console for a frame or two. Only an error, or a wait that is
		// not going to end, brings the console up.
		if( hlp_console_error || con_notifytime.value > 0 )
			return false;
		if( idle_since == 0.0 )
			idle_since = host.realtime;
		if( host.realtime - idle_since > 3.0 )
			return false;
	}

	int picture = ref.dllFuncs.GL_FindTexture( "#pocket_background.tga" );
	ref.dllFuncs.GL_SetRenderMode( kRenderNormal );
	if( picture > 0 )
	{
		ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
		ref.dllFuncs.R_DrawStretchPic( 0, 0, refState.width, refState.height, 0, 0, 320.0f / 512.0f, 240.0f / 256.0f, picture );
	}
	else
	{
		ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
		ref.dllFuncs.R_DrawStretchPic( 0, 0, refState.width, refState.height, 0, 0, 1, 1, R_GetBuiltinTexture( REF_BLACK_TEXTURE ));
	}

	if( con.curFont && hlp_loading )
	{
		const rgba_t color = { 255, 180, 48, 255 };
		int width, height;
		Con_DrawStringLen( "LOADING", &width, &height );
		Con_DrawString(( refState.width - width ) / 2, refState.height - 2 * height - 8, "LOADING", color );
	}
	ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
	return true;
}

static void Con_DrawSolidConsole( int lines )
{'''),
        ("\tif( lines <= 0 ) return;\n\n\t// draw the background",
         "\tif( HLP_DrawLoading( )) return;\n\tif( lines <= 0 ) return;\n\n\t// draw the background"),
        ("if( host.allow_console && !Con_BackgroundMapActive( ))",
         "if( host.allow_console && con_notifytime.value > 0 && !Con_BackgroundMapActive( ))"),
        ("	// never draw console when changelevel in-progress\n", """	if( hlp_loading && cls.state != ca_active && cls.state != ca_cinematic )
		hlp_loading = 2;
	else if( hlp_loading == 2 )
	{
		// The level is ready: close the console at once. It used to slide
		// away over the first frames of play, with all its text.
		hlp_loading = 0;
		con.vislines = con.showlines = 0;
	}

	// never draw console when changelevel in-progress
""")])
    overlay.patch("3rdparty/mainui/controls/BackgroundBitmap.cpp", [
        ("\tEngFuncs::PIC_Draw( p.x + dx + xOffset, p.y + dy + yOffset, dw, dt );",
         """\t// Pocket: the only picture is the unpadded part of a power-of-two texture.
\twrect_t used = { 0, (int)image.size.w, 0, (int)image.size.h };
\tEngFuncs::PIC_Draw( p.x + dx + xOffset, p.y + dy + yOffset, dw, dt, &used );"""),
        ("void CMenuBackgroundBitmap::LoadBackground()\n{",
         '#include "pocket_menu_background.inc"\n\nvoid CMenuBackgroundBitmap::LoadBackground()\n{'),
        ("\tif( uiStatic.lowmemory )\n\t\treturn;", """\tif( uiStatic.lowmemory )
    {
        // One screen-sized picture; the gray fill remains the fallback.
        bimage_t img;
        s_SteamBackground.RemoveAll();
        s_state = DRAW_COLOR;
        // The port's gameinfo.txt carries no hd_background flag: data that has
        // the 2023 layout ships black classic tiles, so prefer it by presence.
        img.hImage = HLP_LoadMenuBackground( "resource/HD_BackgroundLayout.txt" );
        if( !img.hImage )
            img.hImage = HLP_LoadMenuBackground( "resource/BackgroundLayout.txt" );
        if( img.hImage )
        {
            img.coord.x = img.coord.y = 0;
            img.size = s_SteamBackgroundImageSize = Size( HLP_BG_W, HLP_BG_H );
            s_SteamBackground.AddToTail( img );
            s_bGameHasSteamBackground = true;
            s_state = DRAW_STEAM;
        }
        return;
    }""")])
    # One renderer, no windows and no swap interval: of the Video modes page only
    # the resolution matters, so Video opens the options, which get that choice.
    overlay.patch("3rdparty/mainui/menus/Configuration.cpp", [
        ("PC_VIDEO, UI_Video_Menu, QMF_NOTIFY", "PC_VIDEO, UI_VidOptions_Menu, QMF_NOTIFY")])
    # Options that change nothing on this renderer (texture filtering, HUD
    # scale) or are locked above (VBO, detail textures) are not offered.
    hidden = {"detailtex": 50, "vbo": 50, "filtering": 50, "hudscale": 50}
    video_options = "3rdparty/mainui/menus/VideoOptions.cpp"
    overlay.patch(video_options, [
        edit for item, step in hidden.items() for edit in (
            ("\tAddItem( " + item + " );", "\t// Pocket: no effect: " + item),
            ("\t" + item + ".WriteCvar();\n", ""),
            ("\t" + item + ".SetCoord( 72, height );\n\theight += " + str(step) + ";\n", ""))])
    overlay.amend(video_options, [
        ('#include "CheckBox.h"\n', '#include "CheckBox.h"\n#include "SpinControl.h"\n#include "BaseArrayModel.h"\n'),
        ("class CMenuVidOptions : public CMenuFramework\n{", """// The engine's list of video modes (src/halflife/xash/video.c).
class CMenuResolutions : public CMenuBaseArrayModel
{
public:
	void Update() override { }
	int GetRows() const override
	{
		int n = 0;
		while( EngFuncs::GetModeString( n )) n++;
		return n;
	}
	const char *GetText( int i ) override { return EngFuncs::GetModeString( i ); }
};

class CMenuVidOptions : public CMenuFramework
{"""),
        ("\tCMenuCheckBox\tvbo;\n", "\tCMenuResolutions\tresolutions;\n\tCMenuSpinControl\tresolution;\n\tCMenuCheckBox\tvbo;\n"),
        ("\t// gamma and brightness is already written\n\n\tCMenuFramework::SaveAndPopMenu();\n", """	// gamma and brightness is already written

	CMenuFramework::SaveAndPopMenu();

	// Between two frames, when this page is closed.
	int mode = (int)resolution.GetCurrentValue();
	if( mode != (int)EngFuncs::GetCvarFloat( "vid_mode" ))
		EngFuncs::ClientCmdF( false, "vid_setmode %i\\n", mode );
"""),
        ("\tfiltering.szName = L( \"Texture filtering\" );\n", """	resolution.szName = L( "GameUI_Resolution" );
	resolution.Setup( &resolutions );
	resolution.SetRect( 72, height + 56, 280, 44 );

	filtering.szName = L( "Texture filtering" );
"""),
        ("\tAddItem( overbright );\n", "\tAddItem( overbright );\n\tAddItem( resolution );\n"),
        ("void CMenuVidOptions::Reload()\n{\n", "void CMenuVidOptions::Reload()\n{\n\tresolution.SetCurrentValue( EngFuncs::GetCvarFloat( \"vid_mode\" ));\n")])
    main_menu = "3rdparty/mainui/menus/Main.cpp"
    overlay.patch(main_menu, [
        ("\tbool KeyDown( int key ) override;", "\tbool KeyDown( int key ) override;\n\tvoid Draw() override;"),
        *[("\tAddItem( " + item + " );", "\t// Pocket: omit desktop-only item " + item)
          for item in ("console", "disconnect", "multiPlayer", "customGame", "previews", "minimizeBtn", "quitButton")],
        ("\tif ( bCustomGame )\n\t\t// Pocket: omit desktop-only item customGame",
         "\t// Pocket does not switch installed game modules."),
        ("void CMenuMain::_VidInit()\n{\n\tVidInit( CL_IsActive() );\n}", """void CMenuMain::_VidInit()
{
    VidInit( CL_IsActive() );
    CMenuPicButton *items[] = { &resumeGame, &newGame, &hazardCourse, &configuration, &saveRestore, &quit };
    int y = 200;
    for( auto *item : items )
    {
        if( !item->IsVisible() ) continue;
        item->SetCoord( 100, y );
        y += 64;
    }
}

void CMenuMain::Draw()
{
    CMenuFramework::Draw();
    EngFuncs::DrawSetTextColor( 255, 180, 48 );
    EngFuncs::DrawConsoleString( Point( 30, 25 ) * ( ScreenHeight / 240 ), "HALF-LIFE" );
    EngFuncs::DrawSetTextColor( 210, 210, 210 );
    EngFuncs::DrawConsoleString( Point( 30, 216 ) * ( ScreenHeight / 240 ), "A: select   B: back" );
}""")])
    # Stock Half-Life uses WAV effects and MP3 music. Optional Ogg codecs and
    # network voice are excluded from this single-player Pocket configuration.
    sound = (source / "engine/common/soundlib/snd_utils.c").read_text()
    overlay.patch("engine/common/soundlib/snd_utils.c", [
        (line + "\n", "") for line in sound.splitlines()
        if line.startswith(('{ "ogg",', '{ "opus",'))])
    provenance = repository_info(source)
    commit, date = provenance["commit"], provenance["date"]
    config = ["/* Generated Pocket configuration. */", "#pragma once",
              '#include "../overlay/3rdparty/library_suffix/include/build.h"',
              '#include "../overlay/3rdparty/library_suffix/include/buildenums.h"']
    definitions = {
        "_GNU_SOURCE": "1", "XASH_VIDEO": "8", "XASH_SOUND": "8", "XASH_INPUT": "8",
        "XASH_STATIC_LIBS": "1", "XASH_CRASHHANDLER": "0", "XASH_MBEDTLS": "0",
        "XASH_LOW_MEMORY": "1", "HLP_SNAPSHOT_ENTITIES": "96", "HLP_LOCAL_WEAPONS": "32", "XASH_NO_TOUCH": "1", "XASH_TIMER": "2",
        "XASH_MINIZ": "1", "MINIZ_NO_ARCHIVE_APIS": "1", "HAVE_DIRENT_D_TYPE": "1",
        "DEFAULT_MODE_WIDTH": "320", "DEFAULT_MODE_HEIGHT": "240",
        "DEFAULT_ACCELERATED_RENDERER": '"soft"', "DEFAULT_ALLOWCONSOLE": "1",
        "HAVE_STRLCPY": "1", "HAVE_STRLCAT": "1", "HAVE_STRCASECMP": "1",
        "HAVE_STRNCASECMP": "1", "HAVE_STRCASESTR": "1", "HAVE_STRCHRNUL": "1",
        "HAVE_STRNLEN": "1", "HAVE_TGMATH_H": "1", "ALLOCA_H": "<alloca.h>",
        "XASH_BUILD_COMMIT": json.dumps(commit), "XASH_BUILD_BRANCH": '"pocket"',
        "XASH_BUILD_COMMIT_DATE": json.dumps(date), "XASH_REF_SOFT_ENABLED": "1",
    }
    for check in ("HLP_CHECK_STATES", "HLP_CHECK_WORK"):
        if os.environ.get(check):
            definitions[check] = "1"
    if renderer == "gpu":
        definitions.update(DEFAULT_ACCELERATED_RENDERER='"gl"',
                           XASH_REF_SOFT_ENABLED="0", XASH_REF_GL_ENABLED="1", HLP_GPU_RENDERER="1")
    config += [f"#define {name} {value}" for name, value in definitions.items()]
    write_changed(output / "include/pocket_config.h", "\n".join(config) + "\n")
    # Mirror upstream's minimal generic-C MP3 configuration without running
    # target configure probes or importing the toolchain's newlib headers.
    script = ast.parse((source / "3rdparty/mpg123/wscript").read_text())
    options = next(ast.literal_eval(node.value) for node in script.body if isinstance(node, ast.Assign)
                   and any(isinstance(t, ast.Name) and t.id == "CONFIG_H" for t in node.targets))
    template = (source / "3rdparty/mpg123/mpg123/src/config.h.in").read_text()
    def option(match):
        name = match[1]
        if name not in options:
            return f"/* #undef {name} */"
        value = options[name]
        if isinstance(value, tuple):
            return f"#if {value[0]}\n#define {name} {value[1]}\n#endif"
        return f"#define {name} {value}"
    write_changed(output / "include/config.h", '#include "build.h"\n' +
                  re.sub(r"^\s*#\s*undef\s+(\w+)\s*$", option, template, flags=re.MULTILINE))
    template = (source / "3rdparty/bzip2/bzip2/bz_version.h.in").read_text()
    write_changed(output / "include/bz_version.h", template.replace("@BZ_VERSION@", "1.1.0-fwgs"))
    write_changed(output / "pocket.patch", "".join(overlay.diffs))
    for unit in sorted((source/"engine/server").glob("*.c")):
        name=str(unit.relative_to(source))
        original=overlay.files.get(name,unit).read_text()
        changed=instrument_entity_stores(original)
        if changed!=original:
            changed='#include "entity_index.h"\n'+changed
            path=output/"overlay"/name
            write_changed(path,changed);overlay.files[name]=path
            overlay.diffs+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),
                "a/"+name,"b/"+name)
    float_math_overlay.apply(source, overlay, renderer)
    algorithms_overlay.apply(source, overlay)
    # Entity snapshots kept by server and client (four, XASH_LOW_MEMORY 1). An
    # update needs the last one besides itself, so upstream's 4x64 records stop
    # being enough at 128 visible entities: every one of them was then encoded
    # from scratch, 25 ms a frame.
    for name, text in (
            ("engine/client/dll_int/cl_game.c", "cls.num_client_entities = CL_UPDATE_BACKUP * NUM_PACKET_ENTITIES;"),
            ("engine/server/sv_init.c", "svs.num_client_entities = svs.maxclients * SV_UPDATE_BACKUP * NUM_PACKET_ENTITIES;"),
            ("engine/client/cl_frame.c", "( cls.num_client_entities - NUM_PACKET_ENTITIES )")):
        overlay.amend(name, [(text, text.replace("NUM_PACKET_ENTITIES", "HLP_SNAPSHOT_ENTITIES"))])
    # An entity whose state is byte-for-byte that of the previous frame
    # sends nothing (MSG_WriteDeltaEntity with force false finds no changed
    # field and rewinds): skip its field-by-field comparison. Identical
    # bytes mean every field, custom-encoder activation and time-window
    # field compares equal, so the packet is the same. sv_pocket_deltaskip 0
    # compares every entity as upstream.
    if renderer == "gpu":
        # Experiment (gl_pocket_farclip, default 0 = unchanged): clamp the far clip.
        overlay.amend("ref/gl/gl_rmain.c", [
            ("\tif( WORLDMODEL && FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))\n\t\treturn gp_movevars->zmax * 1.73f;",
             "\tif( WORLDMODEL && FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))\n\t{\n\t\textern float HLP_GL_FarClip( float );\n\t\treturn HLP_GL_FarClip( gp_movevars->zmax * 1.73f );\n\t}")])
    overlay.amend("engine/server/sv_frame.c", [
        ("\t\t\tMSG_WriteDeltaEntity( oldent, newent, msg, false, player, sv.time, 0 );\n\t\t\toldindex++;",
         "\t\t\tif( !sv_pocket_deltaskip.value || memcmp( oldent, newent, sizeof( *newent )))\n"
         "\t\t\t\tMSG_WriteDeltaEntity( oldent, newent, msg, false, player, sv.time, 0 );\n\t\t\toldindex++;"),
        ('#include "server.h"', '#include "server.h"\nCVAR_DEFINE_AUTO( sv_pocket_deltaskip, "1", 0, "skip the delta compare of entities whose state is unchanged" );')])
    client_work_overlay.apply(overlay)
    unused_work_overlay.apply(overlay)
    if os.environ.get("HLP_DIAG_ENTS"):
        overlay.amend("engine/server/sv_frame.c", [("\tnewent = NULL;\n\toldent = NULL;\n\tnewindex = 0;",
            '    {static int hlp_max;if(to->num_entities>hlp_max){hlp_max=to->num_entities;Con_Printf("HLP_ENTS %d\\n",hlp_max);}}\n\tnewent = NULL;\n\toldent = NULL;\n\tnewindex = 0;')])
    # Autosaves: compression and the checkpoint follow over the next frames
    # (src/halflife/xash/storage.c), the archive of game data is not searched for saves,
    # and the list of entities near a level change asks for one PVS once.
    overlay.amend("engine/server/sv_save.c", [
        ('#include "server.h"', '#include "server.h"\nextern void HLP_SaveBegin(int);\nextern void HLP_SaveEnd(void);'),
        ("\tpSaveData = SaveGameState( false );\n\tif( !pSaveData )\n\t\treturn false;",
         "    HLP_SaveBegin(!Q_stricmp(pSaveName,\"autosave\"));\n"
         "\tpSaveData = SaveGameState( false );\n\tif( !pSaveData )\n\t{\n        HLP_SaveEnd();\n\t\treturn false;\n\t}"),
        ("\t\tCon_Printf( S_ERROR \"%s: can't open %s for write\\n\", __func__, name );\n\t\tSaveFinish( pSaveData );\n",
         "\t\tCon_Printf( S_ERROR \"%s: can't open %s for write\\n\", __func__, name );\n\t\tSaveFinish( pSaveData );\n        HLP_SaveEnd();\n"),
        ("\tDirectoryCopy( hlPath, pFile );\n\tSaveFinish( pSaveData );\n\tFS_Close( pFile );\n",
         "\tDirectoryCopy( hlPath, pFile );\n\tSaveFinish( pSaveData );\n\tFS_Close( pFile );\n    HLP_SaveEnd();\n")])
    # The console font also writes the menu: twice the size on 480 lines.
    overlay.amend("engine/client/console.c", [
        ("\tfloat scale = con_fontscale.value;\n", "\tfloat scale = con_fontscale.value * ( refState.height >= 480 ? 2 : 1 );\n"),
        ("\tCon_LoadConchars();\n\tCon_CheckResize();\n", "\tstatic int lines;\n\tif( lines && lines != refState.height ) Con_InvalidateFonts();\n"
         "\tlines = refState.height;\n\tCon_LoadConchars();\n\tCon_CheckResize();\n")])
    # The picture of a save is half the screen, averaged, instead of 267x200
    # through the general resampler: 100 ms and two thirds of its size.
    if renderer == "gpu":
        # At 640x480 every second pixel and row is read: the same picture as at 320x240.
        overlay.amend("ref/gl/gl_backend.c", [
            ("\tr_shot->width = (gpGlobals->width + 3) & ~3;\n\tr_shot->height = (gpGlobals->height + 3) & ~3;\n",
             "\textern int hlp_read_half;\n\thlp_read_half = shot_type == VID_MINISHOT && gpGlobals->width == 640;\n"
             "\tr_shot->width = (( gpGlobals->width >> hlp_read_half ) + 3) & ~3;\n\tr_shot->height = (( gpGlobals->height >> hlp_read_half ) + 3) & ~3;\n"),
            ("GL_RGBA, GL_UNSIGNED_BYTE, r_shot->buffer );\n", "GL_RGBA, GL_UNSIGNED_BYTE, r_shot->buffer );\n\thlp_read_half = 0;\n"),
            ("\tswitch( shot_type )\n\t{\n\tcase VID_SCREENSHOT:\n\t\tbreak;",
             "    if( shot_type == VID_MINISHOT && !( r_shot->width & 1 ) && !( r_shot->height & 1 ) && r_shot->width <= 640 )\n    {\n"
             "        const int w=r_shot->width;const byte *in=r_shot->buffer;byte *out=r_shot->buffer;\n"
             "        for(int y=0;y<r_shot->height;y+=2,in+=w*4)\n"
             "            for(int x=0;x<w;x+=2,in+=8,out+=4)\n"
             "                for(int k=0;k<4;k++)out[k]=(in[k]+in[k+4]+in[k+w*4]+in[k+w*4+4]+2)>>2;\n"
             "        r_shot->width/=2;r_shot->height/=2;r_shot->size/=4;\n"
             "        shot_type=VID_SCREENSHOT;\n    }\n"
             "\tswitch( shot_type )\n\t{\n\tcase VID_SCREENSHOT:\n\t\tbreak;")])
    overlay.amend("engine/server/sv_game.c", [
        ("\tpchain = SV_EdictNum( 0 );\n\n\tfor( int i = 1; i < svgame.numEntities; i++ )",
         "\tpchain = SV_EdictNum( 0 );\n    const byte *const hlp_pvs=Mod_GetPVSForPoint(viewpoint);\n\n\tfor( int i = 1; i < svgame.numEntities; i++ )"),
        ("\t\tif( SV_BoxInPVS( viewpoint, ptest->v.absmin, ptest->v.absmax ))\n\t\t{\n\t\t\tpent->v.chain = pchain;",
         "\t\tif( Mod_BoxVisible( ptest->v.absmin, ptest->v.absmax, hlp_pvs ))\n\t\t{\n\t\t\tpent->v.chain = pchain;")])
    # Monsters remake the vectors of angles they hold (AI facing checks);
    # pocket_make_vectors.inc keeps the last results by angle bits and mode.
    overlay.amend("engine/server/sv_game.c", [
        ("static void GAME_EXPORT pfnMakeVectors( const float *rgflVector )\n{\n\tAngleVectors( rgflVector, svgame.globals->v_forward, svgame.globals->v_right, svgame.globals->v_up );\n}",
         "#include \"pocket_make_vectors.inc\"\nstatic void GAME_EXPORT pfnMakeVectors( const float *rgflVector )\n{\n\tHLP_MakeVectors( rgflVector, svgame.globals->v_forward, svgame.globals->v_right, svgame.globals->v_up );\n}")])
    overlay.amend("filesystem/pak.c", [
        ("static void FS_Search_PAK( searchpath_t *search, stringlist_t *list, const char *pattern, int caseinsensitive )\n{\n",
         "static void FS_Search_PAK( searchpath_t *search, stringlist_t *list, const char *pattern, int caseinsensitive )\n{\n"
         "    /* Saves are never in an archive; their list is read five times per save. */\n"
         "    if(!Q_strnicmp(pattern,\"save/\",5))return;\n"),
        ("\t\tQ_strncpy( temp, search->pack->files[i].name, sizeof( temp ));\n\t\twhile( temp[0] )\n\t\t{\n"
         "\t\t\tconst char *slash, *backslash, *colon, *separator;\n\n",
         "\t\tQ_strncpy( temp, search->pack->files[i].name, sizeof( temp ));\n"
         "\t\tchar *hlp_end = temp + Q_strlen( temp );\n\t\twhile( temp[0] )\n\t\t{\n"),
        ("\t\t\tslash = Q_strrchr( temp, '/' );\n\t\t\tbackslash = Q_strrchr( temp, '\\\\' );\n\t\t\tcolon = Q_strrchr( temp, ':' );\n"
         "\t\t\tseparator = temp;\n\t\t\tif( separator < slash )\n\t\t\t\tseparator = slash;\n\t\t\tif( separator < backslash )\n"
         "\t\t\t\tseparator = backslash;\n\t\t\tif( separator < colon )\n\t\t\t\tseparator = colon;\n\t\t\t*((char *)separator) = 0;\n",
         "\t\t\t// The last separator, found from the end of the name.\n"
         "\t\t\tdo hlp_end--; while( hlp_end > temp && *hlp_end != '/' && *hlp_end != '\\\\' && *hlp_end != ':' );\n"
         "\t\t\t*hlp_end = 0;\n")])
    overlay.amend("engine/server/sv_init.c", [
        ("\tsv.worldmodel = sv.models[WORLD_INDEX] = Mod_LoadWorld(",
         "\t{ extern void HLP_SaveSettle(void); HLP_SaveSettle(); }\n\tsv.worldmodel = sv.models[WORLD_INDEX] = Mod_LoadWorld(")])
    # Short traces of one neighbourhood (pocket_hull_region.inc).
    overlay.amend("engine/server/sv_init.c", [
        ("\tsv.worldmodel = sv.models[WORLD_INDEX] = Mod_LoadWorld(",
         "\t{ extern void HLP_RegionReset(const hull_t *); HLP_RegionReset( NULL ); }\n\tsv.worldmodel = sv.models[WORLD_INDEX] = Mod_LoadWorld(")])
    overlay.amend("engine/server/sv_move.c", [
        ("\tVectorCopy( ent->v.origin, oldorg );\n\tVectorAdd( ent->v.origin, move, neworg );\n\tmonsterClip =",
         "\t{ extern unsigned hlp_think_steps; hlp_think_steps++; }\n"
         "\tVectorCopy( ent->v.origin, oldorg );\n\tVectorAdd( ent->v.origin, move, neworg );\n\tmonsterClip ="),
        ("\tVectorAdd( ent->v.origin, ent->v.maxs, maxs );\n\n\t// if all of the points under the corners are solid world",
         "\tVectorAdd( ent->v.origin, ent->v.maxs, maxs );\n"
         "    /* Four to nine questions about the world under this box follow. */\n"
         "    { extern void HLP_RegionPrepare(const hull_t *,const float *,const float *);\n"
         "      vec3_t lo={mins[0],mins[1],mins[2]-sv_stepsize.value-1.0f},hi={maxs[0],maxs[1],mins[2]+sv_stepsize.value};\n"
         "      HLP_RegionPrepare(&sv.worldmodel->hulls[0],lo,hi); }\n\n"
         "\t// if all of the points under the corners are solid world")])
    simulation_overlay.apply(source, overlay)
    write_changed(output / "pocket.patch", "".join(overlay.diffs))
    return overlay, commit


def source_lists(source, renderer="soft"):
    def glob(*patterns):
        return sorted(set(p for pattern in patterns for p in source.glob(pattern)))
    public = glob("public/*.c") + [source / "3rdparty/library_suffix/src/library_suffix.c"]
    engine = glob("engine/common/*.c", "engine/common/imagelib/*.c", "engine/common/soundlib/*.c",
                  "engine/common/http/*.c", "engine/server/*.c", "engine/client/**/*.c")
    exclude = {"engine/client/sound/voice.c", "engine/client/soundlib/snd_ogg_opus.c",
               "engine/client/soundlib/snd_ogg_vorbis.c", "engine/common/launcher.c",
               "engine/common/whereami.c"}
    engine = [p for p in engine if str(p.relative_to(source)) not in exclude]
    engine += public + glob("3rdparty/MultiEmulator/src/*.c")
    engine += [source / "3rdparty/miniz/miniz.c"]
    engine += [source / f"3rdparty/bzip2/bzip2/{n}.c" for n in
               ("blocksort", "huffman", "crctable", "randtable", "compress", "decompress", "bzlib")]
    mpg = (source / "3rdparty/mpg123/wscript").read_text()
    engine += [source / "3rdparty/mpg123" / name for name in re.findall(r"'([^']+\.c)'", mpg)]
    engine += sorted((ROOT / "src/halflife/xash").glob("*.c"))
    return {"engine": engine,
            "filesystem": glob("filesystem/*.c", "filesystem/*.cpp") + public + [source / "3rdparty/miniz/miniz.c"],
            "renderer": ((glob("ref/gl/*.c", "ref/gl/gl2_shim/*.c", "ref/common/*.c") +
                          sorted((ROOT / "src/halflife/renderer/gpu").glob("*.c"))) if renderer == "gpu" else
                         (glob("ref/soft/*.c", "ref/common/*.c") + sorted((ROOT / "src/halflife/renderer").glob("*.c")))) + public,
            "menu": glob("3rdparty/mainui/*.cpp", "3rdparty/mainui/miniutl/*.cpp", "3rdparty/mainui/font/*.cpp",
                         "3rdparty/mainui/controls/*.cpp", "3rdparty/mainui/menus/*.cpp",
                         "3rdparty/mainui/menus/dynamic/*.cpp", "3rdparty/mainui/model/*.cpp")}


def build(source, output, cross, jobs, renderer="soft", pgo=None):
    source, output = source.resolve(), output.resolve()
    overlay, commit = configure(source, output, renderer)
    modules = source_lists(source, renderer)
    sdk = ROOT / "src/sdk"
    cxx = cxx_header_flags(cross)
    flags = ["-O3", f"-ffile-prefix-map={ROOT}/=", "-fno-strict-aliasing", "-fwrapv",
             "-fno-asynchronous-unwind-tables",
             "-fno-unwind-tables", "-fno-tree-loop-distribute-patterns", "-falign-functions=16",
             "-falign-loops=8", "-MMD", "-MP",
             "-D__OPENFPGAOS__=1", "-include", str(output / "include/pocket_config.h")] + prefix_flags(output, pgo)
    includes = [output / "overlay/public", output / "overlay/3rdparty/library_suffix/include", output / "overlay/engine",
                output / "overlay/engine/client", output / "include",
                ROOT / "src/halflife/game", ROOT / "src/halflife/xash", ROOT / "src/halflife/platform", sdk / "include"]
    includes += [source / p for p in ("public", "common", "engine", "engine/common", "engine/common/imagelib",
                 "engine/common/soundlib", "engine/client", "engine/client/vgui", "engine/server", "engine/platform",
                 "pm_shared", "filesystem", "ref/common", "ref/soft", "3rdparty/library_suffix/include",
                 "3rdparty/miniz", "3rdparty/bzip2/bzip2", "3rdparty/MultiEmulator/include",
                 "3rdparty/MultiEmulator/src", "3rdparty/mpg123/mpg123/src/include",
                 "3rdparty/mpg123/mpg123/src/libmpg123")]
    flags += ["-I" + str(p) for p in includes]
    module_options, objects = {}, []
    for module, units in modules.items():
        group = []
        module_options[module] = []
        # Port sources link ahead of the upstream checkout, as they did when it
        # lived in vendor/ at the repository root; the order is part of the layout.
        for original in sorted(set(units), key=lambda p: (source in p.parents, p)):
            unit = overlay.path(original) if source in original.parents else original
            obj = sdk_modules.object_path(output, module, unit)
            group.append(obj)
            opts = list(flags)
            if module == "engine": opts += ["-DENGINE_DLL=1"]
            if module == "renderer":
                opts = ["-I" + str(ROOT / "src/halflife/platform"), "-I" + str(ROOT / "src/halflife/renderer"), "-I" + str(source / "ref/common"), "-I" + str(source / "ref/soft"), *opts,
                        "-DREF_DLL=1", "-O3", "-fno-math-errno", "-flto"]
                if renderer == "gpu":
                    opts = ["-I" + str(ROOT / "src/halflife/renderer/gpu"), "-I" + str(output / "overlay/ref/gl"), "-I" + str(source / "ref/gl"), *opts]
            if module == "menu":
                menu = source / "3rdparty/mainui"
                opts = [*("-I" + str(menu / d) for d in (".", "miniutl", "font", "controls", "menus", "model",
                         "sdk_includes/common", "sdk_includes/engine", "sdk_includes/public", "sdk_includes/pm_shared")),
                        *opts, "-DNO_STL=1", "-DSTDINT_H=<stdint.h>", "-DMAINUI_FORCE_CONSOLE_BITMAP_FONT=1"]
            if renderer == "gpu":
                # Use the identical model layout in engine, renderer,
                # filesystem, shared math and menu translation units.
                opts = ["-I" + str(output / "overlay/common"), *opts]
            if "bzip2" in original.parts: opts += ["-DBZ_NO_STDIO=1", "-DBZ_UNIX=1"]
            if module != "renderer": opts += size_flags(unit)
            opts += module_pgo_flags(pgo, module)
            if "mpg123" in original.parts: opts += ["-DOPT_GENERIC=1", "-DREAL_IS_FLOAT=1"]
            compiler = cross + ("g++" if unit.suffix == ".cpp" else "gcc")
            opts = ([*cxx, *opts, "-std=gnu++11", "-fno-exceptions", "-fno-rtti"]
                    if unit.suffix == ".cpp" else [*opts, "-std=gnu11"])
            module_options[module].append((unit, opts))
        objects += group
    # Finish module-local LTO before objcopy isolates the static DLL symbols.
    # Keeping LTO bytecode here would hide its internal symbol references
    # from the namespace rewrite and could link engine/renderer globals together.
    sdk_modules.generate(output, module_options, cross,
                         # Function sections survive the LTO link only when it is told
                         # again: they let the final link drop unused renderer code and
                         # place the hot functions (src/halflife/hot_order.txt).
                         {"renderer": ["-O3", "-flto", "-flinker-output=nolto-rel",
                                       "-ffunction-sections", "-fdata-sections",
                                       # A -r link with -fprofile-generate would pull
                                       # libgcov in; the final link supplies it.
                                       *(f for f in module_pgo_flags(pgo, "renderer")
                                         if not f.startswith("-fprofile-generate"))]})
    commands = sdk_modules.compile_commands(output, cross)
    write_changed(output / "compile_commands.json", json.dumps(commands, indent=2) + "\n")
    result = subprocess.run(["make", "-f", str(output / "Makefile"), f"-j{jobs}"], cwd=ROOT,
                            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (output / "compile.log").write_text(result.stdout)
    if result.returncode:
        raise RuntimeError(result.stdout[-14000:])
    counts = {m: namespace_module(cross, output, m, "hlp_" + m + "_") for m in ("filesystem", "renderer", "menu")}
    dependencies = set()
    for obj in objects:
        first = obj.with_suffix(".d").read_text().replace("\\\n", " ").splitlines()[0]
        dependencies.update((ROOT / p).resolve() for p in first.split(":", 1)[1].split())
    if source / "engine/client/client.h" in dependencies:
        raise ValueError("A translation unit bypassed the Pocket client-state header overlay")
    provenance = repository_info(source)
    receipt = {"xash_commit": commit, "submodules": provenance["submodules"],
               "build_system": "src/sdk/sdk.mk", "sdk_make_sha256": hashlib.sha256((sdk / "sdk.mk").read_bytes()).hexdigest(),
               "generator_sha256": {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                                    for p in (ROOT / "tools/build_xash.py", ROOT / "tools/specialize_hull.py")},
               "dirty": provenance["dirty"],
               "translation_units": {m: len(set(v)) for m, v in modules.items()}, "modules": counts,
               "compile_input_sha256": {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(dependencies)},
               "source_sha256": {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in set(p for v in modules.values() for p in v)}}
    (output / "build.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps({"translation_units": receipt["translation_units"], "modules": counts}, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "src/halflife/vendor/xash3d")
    parser.add_argument("--output", type=Path, default=ROOT / "build/xash")
    parser.add_argument("--cross", default="riscv64-elf-")
    parser.add_argument("--renderer", choices=("soft", "gpu"), default="soft")
    parser.add_argument("--jobs", type=int, default=4)
    pgo_arguments(parser)
    args = parser.parse_args()
    try:
        build(args.source, args.output, args.cross, args.jobs, args.renderer, pgo_options(args))
    except (OSError, ValueError, RuntimeError) as error:
        raise SystemExit(str(error))
