/* SPDX-License-Identifier: GPL-3.0-or-later
 * Temporary entities at rest: blood drips on the floor, casings, debris.
 *
 * A firefight leaves hundreds of them for seconds. Every picture
 * HUD_TempEntUpdate moved each one by nothing, copied its position three times,
 * asked for its visibility and handed it to R_AddEntity; then the renderer
 * worked out its distance and found it outside the view: 1,400 cycles and
 * eight cache lines of a structure of 3 KB.
 *
 * One that a collision has stopped for good (HLP_TENT_STOPPED, set by the
 * update) and that then has gone through all this once more without a change is
 * noted in the first cache line of its TEMPENTITY, in fields that only moving or
 * animated ones need. From then on the update hands whole runs of them to
 * HLP_RestRun. It reads this line only and does what the long way did: they
 * join the same list in the same order. One that has to fade or die, or is out
 * of the visible set, takes the long way.
 *
 * What the sort of the translucent entities asks about a temporary sprite,
 * flying or at rest, is noted when it joins the list and is in the cache. */
#define HLP_TENT_STOPPED ( 1 << 29 )	/* both also in the client's update (tools/build_hlsdk.py) */
#define HLP_TENT_REST ( 1 << 30 )
#define HLP_REST_SOLID 256
typedef struct
{
	int flags;
	float die;
	float scale;		/* frameMax */
	float origin[3];	/* x, y, z */
	float fade, bounce;
	int kind;		/* hitSound: the draw mode, HLP_REST_SOLID: for the list of solid entities */
	const model_t *model;	/* hitcallback */
	void *callback, *next;
	int priority;
	short client, spare;
	word leaf[4];		/* tentOffset[0] and [1]: clusters of the leaves its box touches, some of them twice */
} __attribute__(( may_alias )) hlp_rest_tent;
_Static_assert( sizeof( hlp_rest_tent ) == 64 && offsetof( TEMPENTITY, entity ) >= 64, "one cache line in front of the entity" );
_Static_assert( offsetof( hlp_rest_tent, die ) == offsetof( TEMPENTITY, die ) && offsetof( hlp_rest_tent, origin ) == offsetof( TEMPENTITY, x ) &&
	offsetof( hlp_rest_tent, fade ) == offsetof( TEMPENTITY, fadeSpeed ) && offsetof( hlp_rest_tent, next ) == offsetof( TEMPENTITY, next ) &&
	offsetof( hlp_rest_tent, priority ) == offsetof( TEMPENTITY, priority ) && offsetof( hlp_rest_tent, leaf ) == offsetof( TEMPENTITY, tentOffset ),
	"fields a tent at rest still needs" );

int HLP_BoxLeafs( const float *mins, const float *maxs, int *list, int size ); /* engine, mod_bmodel.c */

/* The translucent temporary sprites of this scene in the order of the list. */
typedef struct
{
	uint at;		/* place in the list */
	int rendermode;
	const model_t *model;
	float scale, origin[3];
} hlp_noted_sprite;
static hlp_noted_sprite hlp_noted[MAX_VISIBLE_PACKET];
static uint hlp_noted_count;
static const draw_list_t *hlp_noted_list;
static const byte *hlp_rest_vis;

static inline void hlp_note_sprite( uint at, int rendermode, const model_t *model, float scale, const float *origin )
{
	hlp_noted_sprite *const q = &hlp_noted[hlp_noted_count++];

	q->at = at;
	q->rendermode = rendermode;
	q->model = model;
	q->scale = scale;
	VectorCopy( origin, q->origin );
}
static void HLP_NoteClear( void )
{
	hlp_noted_list = tr.draw_list;
	hlp_noted_count = 0;
}
/* From R_AddEntity, for a temporary entity that joins the translucent ones at
 * place `at`. Those that HLP_TransSkip and HLP_GlowOffscreen look at in another
 * way are not noted. */
static void HLP_NoteTent( const cl_entity_t *e, uint at )
{
	const int fx = e->curstate.renderfx;

	if( e->model->type != mod_sprite || tr.draw_list != hlp_noted_list || hlp_noted_count >= MAX_VISIBLE_PACKET ||
		( fx != kRenderFxNone && fx != kRenderFxClampMinScale ) || e->curstate.rendermode == kRenderGlow ||
		e->curstate.movetype == MOVETYPE_FOLLOW || e->player )
		return;
	hlp_note_sprite( at, e->curstate.rendermode, e->model, e->curstate.scale, e->origin );
}
/* Once per update; 0: all have to go the long way. */
int HLP_RestBegin( void )
{
	hlp_rest_vis = Mod_GetCurrentVis();
	return hlp_rest_vis && r_drawentities->value;
}
/* The entity is stopped and has just been drawn, or could have been. */
void HLP_RestMake( TEMPENTITY *t )
{
	cl_entity_t *const e = &t->entity;
	const model_t *const m = e->model;
	hlp_rest_tent *const r = (hlp_rest_tent *)t;
	vec3_t mins, maxs;
	int leaf[5];

	if( !VectorCompare( e->origin, e->prevstate.origin ))
		return; /* it came to rest in this picture */
	t->flags &= ~HLP_TENT_STOPPED;
	if(( m->type != mod_sprite && m->type != mod_studio ) || e->player || e->curstate.effects ||
		( e->curstate.renderfx != kRenderFxNone && e->curstate.renderfx != kRenderFxClampMinScale ) ||
		e->curstate.rendermode < 0 || e->curstate.rendermode > kRenderTransAdd || e->curstate.rendermode == kRenderGlow ||
		e->curstate.renderamt <= 0 || e->curstate.movetype == MOVETYPE_FOLLOW || !VectorIsNull( e->baseline.origin ))
		return;
	VectorAdd( e->origin, m->mins, mins );
	VectorAdd( e->origin, m->maxs, maxs );
	const int n = HLP_BoxLeafs( mins, maxs, leaf, 5 );
	if( n < 1 || n > 4 )
		return;
	for( int i = 0; i < 4; i++ )
	{
		const int c = leaf[i < n ? i : 0];

		if( c < 0 || c > 65535 )
			return;
		r->leaf[i] = (word)c;
	}
	VectorCopy( e->origin, r->origin );
	r->scale = e->curstate.scale;
	r->kind = e->curstate.rendermode | ( R_OpaqueEntity( e ) ? HLP_REST_SOLID : 0 );
	r->model = m;
	t->flags |= HLP_TENT_REST;
}
#ifdef HLP_CHECK_WORK
/* What the long way would have found for this one. */
static void hlp_rest_check( TEMPENTITY *t, int visible )
{
	static uint asked, wrong;
	const hlp_rest_tent *const r = (const hlp_rest_tent *)t;
	cl_entity_t *const e = &t->entity;
	vec3_t mins, maxs;

	VectorAdd( e->origin, e->model->mins, mins );
	VectorAdd( e->origin, e->model->maxs, maxs );
	const int same = visible == ( gEngfuncs.Mod_BoxVisible( mins, maxs, hlp_rest_vis ) != 0 ) && r->model == e->model &&
		VectorCompare( r->origin, e->origin ) && VectorCompare( e->origin, e->prevstate.origin ) && VectorCompare( e->origin, e->curstate.origin ) &&
		VectorCompare( e->origin, e->latched.prevorigin ) && VectorCompare( e->angles, e->curstate.angles ) && VectorCompare( e->angles, e->latched.prevangles ) &&
		VectorIsNull( e->baseline.origin ) && !( t->flags & ~( FTENT_FADEOUT | FTENT_PERSIST | FTENT_HITSOUND | HLP_TENT_REST )) &&
		!FBitSet( e->curstate.effects, EF_NODRAW ) && ( R_ModelOpaque( e->curstate.rendermode ) || CL_FxBlend( e ) > 0 ) &&
		r->kind == ( R_GetEntityRenderMode( e ) | ( R_OpaqueEntity( e ) ? HLP_REST_SOLID : 0 )) && r->scale == e->curstate.scale;
	if( !same && wrong++ < 20 )
		gEngfuncs.Con_Printf( "HLP_CHECK_WORK tent at rest differs: %s at %g %g %g\n", e->model->name, e->origin[0], e->origin[1], e->origin[2] );
	if( !( ++asked & 4095 ))
		gEngfuncs.Con_Printf( "HLP_CHECK_WORK tents at rest %u; wrong %u\n", asked, wrong );
}
#endif
/* `t` is at rest: adds it and those at rest that follow it to the scene and
 * returns the first that is not, or has to go the long way (perhaps `t` itself).
 * *prev: the one in front of it. */
TEMPENTITY *HLP_RestRun( TEMPENTITY *t, float now, TEMPENTITY **prev )
{
	const byte *const vis = hlp_rest_vis;
	draw_list_t *const list = tr.draw_list;

	do
	{
		const hlp_rest_tent *const r = (const hlp_rest_tent *)t;
		const uint a = r->leaf[0], b = r->leaf[1], c = r->leaf[2], d = r->leaf[3];
		const int visible = ( vis[a >> 3] >> ( a & 7 ) | vis[b >> 3] >> ( b & 7 ) | vis[c >> 3] >> ( c & 7 ) | vis[d >> 3] >> ( d & 7 )) & 1;

		if( r->die - now < 0.0f )
			break;
#ifdef HLP_CHECK_WORK
		hlp_rest_check( t, visible );
#endif
		if( !visible )
			break;
		/* R_AddEntity leaves out what no longer fits; the entity lives on. */
		if( r->kind & HLP_REST_SOLID )
		{
			if( list->num_solid_entities < MAX_VISIBLE_PACKET )
				list->solid_entities[list->num_solid_entities++] = &t->entity;
		}
		else if( list->num_trans_entities < MAX_VISIBLE_PACKET )
		{
			if( r->model->type == mod_sprite && list == hlp_noted_list && hlp_noted_count < MAX_VISIBLE_PACKET )
				hlp_note_sprite( list->num_trans_entities, r->kind, r->model, r->scale, r->origin );
			list->trans_entities[list->num_trans_entities++] = &t->entity;
		}
		r_stats.c_active_tents_count++;
		*prev = t;
		t = t->next;
	}
	while( t && ( t->flags & HLP_TENT_REST ));

	return t;
}
/* HLP_CullSpriteModel and HLP_TransEntityDistance for a noted sprite. */
static inline qboolean HLP_NotedCulled( const hlp_noted_sprite *r )
{
	const model_t *const m = r->model;
	const float scale = r->scale > 0.0f ? r->scale : 1.0f;
	vec3_t mins, maxs;

	if( !m->cache.data )
		return true;
	for( int k = 0; k < 3; k++ )
	{
		mins[k] = __builtin_fmaf( m->mins[k], scale, r->origin[k] );
		maxs[k] = __builtin_fmaf( m->maxs[k], scale, r->origin[k] );
	}
	return R_CullBox( mins, maxs );
}
static inline float HLP_NotedDistance( const hlp_noted_sprite *r )
{
	const model_t *const m = r->model;
	float v[3];

	for( int k = 0; k < 3; k++ )
		v[k] = RI.rvp.vieworigin[k] - __builtin_fmaf( m->mins[k] + m->maxs[k], 0.5f, r->origin[k] );
	return __builtin_fmaf( v[2], v[2], __builtin_fmaf( v[1], v[1], v[0] * v[0] ));
}
