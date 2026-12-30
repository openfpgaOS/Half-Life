"""Work whose result nobody uses in a single-player game; keep upstream immutable.

The game library asks questions that only matter with more than one player
(the name of the player under the crosshair), or whose answer cannot change
anything (whether a friend is in sight), and the engine fills lists nobody
reads. A sight test needs to know whether something is in the way, not what
or where. Questions that keep the same answer while nothing moves (the leaf of
an entity's eyes, the floor under a model) remember it. The renderer asks a face
or a batch only for what can be new since the last picture: the light styles it
has seen before, the state it has set up before, a view that did not change.
HLP_CHECK_WORK=1 builds upstream's way next to the short one and reports every
difference on the console.
"""
import difflib


def replace(name, text, replacements):
    for before, after in replacements:
        if text.count(before) != 1:
            raise ValueError(f"Review unused work in {name} ({text.count(before)} matches): {before!r}")
        text = text.replace(before, after)
    return text


def edit(overlay, name, replacements):
    """Patch an engine file whether or not an earlier step has patched it."""
    (overlay.amend if name in overlay.files else overlay.patch)(name, replacements)


def apply(overlay):
    """Engine and renderer."""
    server_sight(overlay)
    server_movement(overlay)
    glow_trace(overlay)
    sound_updates(overlay)
    random_numbers(overlay)
    static_entities(overlay)
    if "ref/gl/gl_sprite.c" in overlay.files: # not in the software renderer
        model_light(overlay)
        world_walk(overlay)
        lightmap_pass(overlay)
        brush_models(overlay)
        sprite_quad(overlay)
        glow_sprite(overlay)
        beams_and_sparks(overlay)


# --- game library -----------------------------------------------------------

STATUS_TRACE = "\tUTIL_TraceLine( vecSrc, vecEnd, dont_ignore_monsters, edict(), &tr );\n\n\tif( tr.flFraction != 1.0f )\n\t{\n\t\tif( !FNullEnt( tr.pHit ) )\n"
LOOK = ("\t\t\t\tif( IRelationship( pSightEnt ) != R_NO && FInViewCone( pSightEnt ) && "
        "!FBitSet( pSightEnt->pev->flags, FL_NOTARGET ) && FVisible( pSightEnt ) )\n")
SIGHT = ("\tUTIL_TraceLine( vecLookerOrigin, %s, ignore_monsters, ignore_glass, ENT( pev )/*pentIgnore*/, &tr );\n\n"
         "\tif( tr.flFraction != 1.0f )\n")

CHECK_LOOK = """
#ifdef HLP_CHECK_WORK
/* Upstream's Look() and BestVisibleEnemy() beside the short ones: same conditions, same choice? */
extern "C" void Con_Printf( const char *format, ... );
extern "C" void HLP_WorkReport( unsigned looks, unsigned friends );
static void HLP_CheckLook( CBaseMonster *monster, int distance, int sighted, int spawnflags )
{
	static unsigned looks, friends;
	CBaseEntity *list[100], *seen[100], *best = NULL;
	int count = 0, conditions = 0, nearest = 8192, relation = R_NO;

	if( !FBitSet( spawnflags, SF_MONSTER_PRISONER ))
	{
		const Vector delta = Vector( distance, distance, distance );
		const int found = UTIL_EntitiesInBox( list, 100, monster->pev->origin - delta, monster->pev->origin + delta, FL_CLIENT | FL_MONSTER );
		for( int i = 0; i < found; i++ )
		{
			CBaseEntity *e = list[i];
			if( e == monster || FBitSet( e->pev->spawnflags, SF_MONSTER_PRISONER ) || e->pev->health <= 0 )
				continue;
			const int r = monster->IRelationship( e );
			if( r == R_AL && !e->IsPlayer() && e != monster->m_hEnemy ) friends++;
			if( r == R_NO || !monster->FInViewCone( e ) || FBitSet( e->pev->flags, FL_NOTARGET ) || !monster->FVisible( e ))
				continue;
			if( e->IsPlayer() )
			{
				if( spawnflags & SF_MONSTER_WAIT_TILL_SEEN )
				{
					CBaseMonster *client = e->MyMonsterPointer();
					if( client && !client->FInViewCone( monster )) continue;
					spawnflags &= ~SF_MONSTER_WAIT_TILL_SEEN;
				}
				conditions |= bits_COND_SEE_CLIENT;
			}
			seen[count++] = e;
			if( e == monster->m_hEnemy ) conditions |= bits_COND_SEE_ENEMY;
			conditions |= r == R_NM ? bits_COND_SEE_NEMESIS : r == R_HT ? bits_COND_SEE_HATE :
				r == R_DL ? bits_COND_SEE_DISLIKE : r == R_FR ? bits_COND_SEE_FEAR : 0;
		}
	}
	while( count-- > 0 ) /* the list starts with the one linked last */
	{
		if( !seen[count]->IsAlive() ) continue;
		const int r = monster->IRelationship( seen[count] );
		const int away = ( seen[count]->pev->origin - monster->pev->origin ).Length();
		if( r > relation || ( r == relation && away <= nearest ))
		{
			relation = r;
			nearest = away;
			best = seen[count];
		}
	}
	if( conditions != sighted )
		Con_Printf( "HLP_WORK Look of %s: conditions %x instead of %x\\n", STRING( monster->pev->classname ), sighted, conditions );
	if( best != monster->BestVisibleEnemy() )
		Con_Printf( "HLP_WORK Look of %s: another enemy\\n", STRING( monster->pev->classname ));
	HLP_WorkReport( ++looks, friends );
}
#endif
"""

GAME = {
    # The status bar shows the name of another player. The line for it runs
    # through every model on 2,048 units, with all their bones.
    "dlls/player.cpp": [
        (STATUS_TRACE, "\ttr.flFraction = 1.0f;\n\tif( gpGlobals->maxClients > 1 )\n\t" + STATUS_TRACE)],
    # Look() collects what a monster sees: conditions, and the list
    # BestVisibleEnemy() chooses from. A friend sets no condition and is never
    # chosen, so nothing depends on whether it is in sight. The player (for
    # SEE_CLIENT) and the present enemy (for SEE_ENEMY) always count.
    "dlls/monsters.cpp": [
        ("void CBaseMonster::Look( int iDistance )\n{\n",
         "#ifdef HLP_CHECK_WORK\nstatic void HLP_CheckLook( CBaseMonster *monster, int distance, int sighted, int spawnflags );\n#endif\n"
         "void CBaseMonster::Look( int iDistance )\n{\n"
         "#ifdef HLP_CHECK_WORK\n\tconst int hlp_spawnflags = pev->spawnflags;\n#endif\n"),
        (LOOK,
         "\t\t\t\tconst int hlp_relation = IRelationship( pSightEnt );\n"
         "\t\t\t\tif( hlp_relation == R_AL && !pSightEnt->IsPlayer() && pSightEnt != m_hEnemy )\n"
         "\t\t\t\t\tcontinue;\n"
         + LOOK.replace("IRelationship( pSightEnt )", "hlp_relation")),
        ("\t\t\t\t\tswitch( IRelationship( pSightEnt ) )\n", "\t\t\t\t\tswitch( hlp_relation )\n"),
        ("\tSetConditions( iSighted );\n}\n",
         "\tSetConditions( iSighted );\n"
         "#ifdef HLP_CHECK_WORK\n\tHLP_CheckLook( this, iDistance, iSighted, hlp_spawnflags );\n#endif\n}\n" + CHECK_LOOK)],
    # A sight test only asks whether the line is open.
    "dlls/combat.cpp": [
        ("BOOL CBaseEntity::FVisible( CBaseEntity *pEntity )\n",
         'extern "C" int HLP_SightBlocked( const float *start, const float *end, edict_t *skip );\n'
         "BOOL CBaseEntity::FVisible( CBaseEntity *pEntity )\n"),
        (SIGHT % "vecTargetOrigin", "\tif( HLP_SightBlocked( vecLookerOrigin, vecTargetOrigin, ENT( pev )))\n"),
        (SIGHT % "vecOrigin", "\tif( HLP_SightBlocked( vecLookerOrigin, vecOrigin, ENT( pev )))\n")],
    # Saved bones serve a model that follows this one, and it poses its
    # parent first, without STUDIO_RENDER. A model that is drawn has nobody
    # to save them for.
    "cl_dll/StudioModelRenderer.cpp": [
        ("\t// Nothing follows the view model either.\n\tif( !rigid && m_pCurrentEntity != gEngfuncs.GetViewModel() )\n\t\tStudioSaveBones();",
         "\tif( !( flags & STUDIO_RENDER ))\n\t\tStudioSaveBones();")],
}


def game(source, output, overlays, patches, write_changed):
    """Game library: on top of the changes made so far."""
    for name, replacements in GAME.items():
        original = overlays.get(source / name, source / name).read_text()
        changed = replace(name, original, replacements)
        path = output / "overlay" / name
        write_changed(path, changed)
        overlays[source / name] = path
        patches += difflib.unified_diff(original.splitlines(True), changed.splitlines(True), "a/" + name, "b/" + name)


def server_sight(overlay):
    edit(overlay, "engine/server/sv_world.c", [
        ("/*\n==================\nSV_MoveNoEnts\n==================\n*/\n",
         '#include "pocket_sight.inc"\n\n/*\n==================\nSV_MoveNoEnts\n==================\n*/\n'),
        ("void SV_ClearWorld( void )\n{\n",
         "static void HLP_EyeLeafReset( void );\nvoid SV_ClearWorld( void )\n{\n    HLP_EyeLeafReset();\n")])
    edit(overlay, "engine/server/sv_game.c", [
        ("static edict_t* GAME_EXPORT pfnFindClientInPVS( edict_t *pEdict )\n{\n",
         "mleaf_t *HLP_EyeLeaf( const edict_t *e, const vec3_t p );\n"
         "static edict_t* GAME_EXPORT pfnFindClientInPVS( edict_t *pEdict )\n{\n"),
        ("\tleaf = Mod_PointInLeaf( view, sv.worldmodel->nodes, sv.worldmodel );\n\n\tif( CHECKVISBIT( clientpvs, leaf->cluster ))\n\t\treturn pClient;",
         "\tleaf = HLP_EyeLeaf( pEdict, view );\n\n\tif( CHECKVISBIT( clientpvs, leaf->cluster ))\n\t\treturn pClient;")])


def server_movement(overlay):
    """pmove->visents is for PM_GetVisEntInfo() of the client; the server filled its own with every solid entity around."""
    edit(overlay, "engine/server/sv_pmove.c", [
        ("\t\tnext = l->next;\n\t\tcheck = EDICT_FROM_AREA( l );\n\n\t\tif( check->v.groupinfo != 0 )\n",
         "\t\tnext = l->next;\n\t\tcheck = EDICT_FROM_AREA( l );\n\n"
         "\t\t// what is too far away needs no further question (a client may be asked for where it was)\n"
         "\t\tif( !FBitSet( check->v.flags, FL_CLIENT ) && !BoundsIntersect( pmove_mins, pmove_maxs, check->v.absmin, check->v.absmax ))\n"
         "\t\t\tcontinue;\n\n"
         "\t\tif( check->v.groupinfo != 0 )\n"),
        ("\t\tif( svgame.pmove->numvisent < MAX_PHYSENTS )\n\t\t{\n"
         "\t\t\tpe = &svgame.pmove->visents[svgame.pmove->numvisent];\n"
         "\t\t\tif( SV_CopyEdictToPhysEnt( pe, check ))\n\t\t\t\tsvgame.pmove->numvisent++;\n\t\t}\n\n", "")])


def sound_updates(overlay):
    """The four extra updates of a picture are there so that sound does not skip when a picture takes long. The voices
    play by themselves and the painted stream reaches at least 120 ms ahead, so one every 15 ms will do; only a sound
    that has just started or changed goes out with the next one, as ever."""
    edit(overlay, "engine/client/sound/s_main.c", [
        ("\tif( FBitSet( flags, SND_CHANGE_PITCH ))\n\t\tch->basePitch = pitch;\n",
         "\thlp_sound_news = 1;\n\tif( FBitSet( flags, SND_CHANGE_PITCH ))\n\t\tch->basePitch = pitch;\n"),
        ("static void S_UpdateChannels( void )\n{\n",
         "int hlp_sound_news;\nstatic uint hlp_sound_time;\nextern uint HLP_AudioMicroseconds( void );\n"
         "static void S_UpdateChannels( void )\n{\n    hlp_sound_news = 0;hlp_sound_time = HLP_AudioMicroseconds();\n"),
        ("void S_ExtraUpdate( void )\n{\n\tif( !snd.initialized ) return;\n",
         "void S_ExtraUpdate( void )\n{\n\tif( !snd.initialized ) return;\n"
         "\tif( !hlp_sound_news && HLP_HWAudioDry() && !clgame.dllFuncs.pfnGetSoundInterface &&\n"
         "\t\tHLP_AudioMicroseconds() - hlp_sound_time < 15000u )\n\t{\n"
         "\t\textern void hlp_vfs_prefetch_tick( void );\n"
         "\t\thlp_vfs_prefetch_tick(); // files are read in the background at the same pace as before\n"
         "\t\treturn;\n\t}\n")])


def random_numbers(overlay):
    """COM_RandomFloat many times over with the generator's state in registers."""
    edit(overlay, "engine/common/common.c", [
        ("static int lran1( void )\n{\n\tstatic int iy = 0;\n\tstatic int iv[NTAB];\n",
         "static int iy = 0; // of lran1\nstatic int iv[NTAB];\nstatic int lran1( void )\n{\n"),
        ("int GAME_EXPORT COM_RandomLong( int lLow, int lHigh )\n{\n",
         """/* count times COM_RandomFloat( low, high ), for the noise of the beams */
void HLP_RandomFloats( float *out, int count, float low, float high )
{
	if( count <= 0 ) return;
	*out++ = COM_RandomFloat( low, high ); // seeds the generator if need be
	int seed = idum, last = iy;
	const float range = high - low;
	if( seed <= 0 || !last ) // does not happen: lran1 leaves both positive
	{
		while( --count ) *out++ = COM_RandomFloat( low, high );
		return;
	}
#ifdef HLP_CHECK_WORK
	const int seed0 = idum, last0 = iy, n = count;
	int table[NTAB], after[NTAB + 2];
	float *const first = out;
	memcpy( table, iv, sizeof( table ));
#endif
	while( --count )
	{
		const int k = seed / IQ;
		seed = IA * ( seed - k * IQ ) - IR * k;
		if( seed < 0 ) seed += IM;
		int *const place = &iv[last / NDIV];
		last = *place;
		*place = seed;
		float fl = (float)AM * last;
		if( fl > (float)RNMX ) fl = (float)RNMX;
		*out++ = ( fl * range ) + low;
	}
	idum = seed;
	iy = last;
#ifdef HLP_CHECK_WORK
	memcpy( after, iv, sizeof( table ));
	after[NTAB] = idum;
	after[NTAB + 1] = iy;
	memcpy( iv, table, sizeof( table ));
	idum = seed0;
	iy = last0;
	for( int i = 0; i < n - 1; i++ )
		if( first[i] != COM_RandomFloat( low, high )) Con_Printf( "HLP_WORK random number %i differs\\n", i );
	if( memcmp( after, iv, sizeof( table )) || after[NTAB] != idum || after[NTAB + 1] != iy )
		Con_Printf( "HLP_WORK the generator's state differs\\n" );
#endif
}

int GAME_EXPORT COM_RandomLong( int lLow, int lHigh )
{
""")])


def beams_and_sparks(overlay):
    """The noise of a beam in one go, a spark's flight in single precision (the frame time comes as a float)."""
    edit(overlay, "ref/gl/gl_beams.c", [
        ("/*\n==============================================================\n\nBEAM MATHLIB\n",
         '#include "pocket_beam_noise.inc"\n\n/*\n==============================================================\n\nBEAM MATHLIB\n'),
        ("\t\t\tSineNoise( rgNoise, NOISE_DIVISIONS );\n\t\telse FracNoise( rgNoise, NOISE_DIVISIONS );\n",
         "\t\t\tHLP_SineNoise( rgNoise );\n\t\telse HLP_FracNoise( rgNoise );\n"),
        ("\t\t\tj = segments / 8;\n\t\t\tFracNoise( rgNoise, NOISE_DIVISIONS );\n",
         "\t\t\tj = segments / 8;\n\t\t\tHLP_FracNoise( rgNoise );\n")])
    edit(overlay, "ref/gl/gl_rpart.c", [
        ("\tpglBegin( GL_QUADS );\n\n\tfor( particle_t *p = cl_active_tracers; p; p = p->next )\n\t{\n"
         "\t\tfloat atten = (p->die - gp_cl->time);\n",
         "\tpglBegin( GL_QUADS );\n\n"
         "\tconst float hlp_step = frametime; // the engine has a float\n"
         "\tconst float hlp_now = gp_cl->time, hlp_rest = gp_cl->time - hlp_now;\n"
         "\tfor( particle_t *p = cl_active_tracers; p; p = p->next )\n\t{\n"
         "\t\tconst float hlp_left = ( p->die - hlp_now ) - hlp_rest;\n"
         "\t\tfloat atten = hlp_left;\n"
         "#ifdef HLP_CHECK_WORK\n"
         "\t\tif( atten != (float)( p->die - gp_cl->time )) gEngfuncs.Con_Printf( \"HLP_WORK the time left of a spark differs\\n\" );\n"
         "#endif\n"),
        ("\t\tVectorMA( p->org, frametime, p->vel, p->org );\n",
         "\t\tfor( int k = 0; k < 3; k++ )\n\t\t{\n"
         "\t\t\tconst float to = __builtin_fmaf( hlp_step, p->vel[k], p->org[k] );\n"
         "#ifdef HLP_CHECK_WORK\n"
         "\t\t\tif( to != (float)( p->org[k] + frametime * p->vel[k] )) gEngfuncs.Con_Printf( \"HLP_WORK the place of a spark differs\\n\" );\n"
         "#endif\n"
         "\t\t\tp->org[k] = to;\n\t\t}\n"),
        ("\t\t\tp->unused = 255 * (p->die - gp_cl->time) * 2;\n",
         "\t\t\tconst float hlp_glow = hlp_left * 510.0f;\n"
         "\t\t\tconst int hlp_whole = hlp_glow;\n"
         "\t\t\tif( hlp_glow > 256.0f && hlp_glow < 32000.0f ) p->unused = 255;\n"
         "\t\t\telse if( hlp_glow - hlp_whole > 0.001f && hlp_glow - hlp_whole < 0.999f ) p->unused = hlp_whole;\n"
         "\t\t\telse p->unused = 255 * (p->die - gp_cl->time) * 2; // too close to the next step for a float\n"
         "#ifdef HLP_CHECK_WORK\n"
         "\t\t\t{ int full = 255 * (p->die - gp_cl->time) * 2; static unsigned sparks;\n"
         "\t\t\tif( full > 255 ) full = 255;\n"
         "\t\t\tif( full != p->unused ) gEngfuncs.Con_Printf( \"HLP_WORK the glow of a spark differs: %i, %i\\n\", (int)p->unused, full );\n"
         "\t\t\tif( !( ++sparks & 1023 )) gEngfuncs.Con_Printf( \"HLP_WORK sparks %u\\n\", sparks ); }\n"
         "#endif\n")])


def glow_trace(overlay):
    """The list of what may hide a glow: turned brush models get a box too, and the search ends as soon as the answer is known."""
    edit(overlay, "engine/common/pm_trace.c", [
        ("int numents, physent_t *ents, const hlp_trace_list_t *hlp_list )\n{\n",
         "int numents, physent_t *ents, const hlp_trace_list_t *hlp_list, int hlp_first, float hlp_dist )\n{\n"),
        ("\tfor( int hlp_k = 0; hlp_k < hlp_list->count; hlp_k++ )\n", "\tfor( int hlp_k = hlp_first; hlp_k < hlp_list->count; hlp_k++ )\n"),
        ("\t\t\ttrace_total.ent = i;\n\t\t}\n\t}\n\n\treturn trace_total;\n}\n\nstatic hlp_trace_list_t hlp_vis_list;\n",
         "\t\t\ttrace_total.ent = i;\n\t\t\t// pocket_glow_trace.inc: this one hides the glow already\n"
         "\t\t\tif( hlp_dist > 0.0f && ( 1.0f - trace_total.fraction ) * hlp_dist > 8.0f )\n\t\t\t\tbreak;\n"
         "\t\t}\n\t}\n\n\treturn trace_total;\n}\n\nstatic hlp_trace_list_t hlp_vis_list;\n"),
        ("\t\t\tl->box[n] = 1;\n\t\t}\n\t\tn++;\n",
         "\t\t\tl->box[n] = 1;\n\t\t}\n"
         "\t\telse if( i != 0 && usehull == 2 && pe->solid == SOLID_BSP && pe->model )\n\t\t{\n"
         "\t\t\t// turned: the box around its turned bounds, with the matrix the trace would use\n"
         "\t\t\tmatrix4x4 m;\n\t\t\tvec3_t offset;\n"
         "\t\t\tPM_HullForBsp( &ents[i], pmove, offset );\n"
         "\t\t\tMatrix4x4_CreateFromEntity( m, pe->angles, offset, 1.0f );\n"
         "\t\t\tfor( unsigned j = 0; j < 3; j++ )\n\t\t\t{\n"
         "\t\t\t\tfloat middle = m[j][3], reach = 1.0f;\n"
         "\t\t\t\tfor( unsigned k = 0; k < 3; k++ )\n\t\t\t\t{\n"
         "\t\t\t\t\tmiddle += m[j][k] * (( pe->model->mins[k] + pe->model->maxs[k] ) * 0.5f );\n"
         "\t\t\t\t\treach += fabsf( m[j][k] ) * (( pe->model->maxs[k] - pe->model->mins[k] ) * 0.5f );\n\t\t\t\t}\n"
         "\t\t\t\tl->lo[n][j] = middle - reach;\n\t\t\t\tl->hi[n][j] = middle + reach;\n\t\t\t}\n"
         "\t\t\tl->box[n] = 1;\n\t\t}\n\t\tn++;\n"),
        ("pmtrace_t HLP_VisTraceCached( playermove_t *pmove, vec3_t start, vec3_t end, int flags, int numents, physent_t *ents, unsigned gen )\n{\n",
         "static void HLP_VisListRefresh( playermove_t *pmove, int flags, int numents, physent_t *ents, unsigned gen )\n{\n"),
        ("\treturn HLP_PlayerTraceList( pmove, start, end, flags, numents, ents, &hlp_vis_list );\n}\n",
         "}\npmtrace_t HLP_VisTraceCached( playermove_t *pmove, vec3_t start, vec3_t end, int flags, int numents, physent_t *ents, unsigned gen )\n{\n"
         "\tHLP_VisListRefresh( pmove, flags, numents, ents, gen );\n"
         "\treturn HLP_PlayerTraceList( pmove, start, end, flags, numents, ents, &hlp_vis_list, 0, 0.0f );\n}\n"
         '#include "pocket_glow_trace.inc"\n')])
    edit(overlay, "engine/client/dll_int/cl_pmove.c", [
        ("/*\n=============\nCL_GetWaterEntity\n",
         """/* What R_SpriteGlowBlend asks CL_VisTraceLine for (pocket_glow_trace.inc). */
int CL_GlowHidden( vec3_t start, vec3_t end, int flags, float dist )
{
	extern int HLP_GlowHidden( playermove_t *, vec3_t, vec3_t, int, int, physent_t *, unsigned, float );
	extern unsigned hlp_vis_gen;
	static convar_t *cv;
	if( !cv ) cv = Cvar_Get( "cl_pocket_vistrace", "1", 0, "exact prefiltered visible-entity traces" );
	if( !cv->value ) return ( 1.0f - CL_VisTraceLine( start, end, flags )->fraction ) * dist > 8.0f;
	const int old_usehull = clgame.pmove->usehull;
	clgame.pmove->usehull = 2;
	const int hidden = HLP_GlowHidden( clgame.pmove, start, end, flags, clgame.pmove->numvisent, clgame.pmove->visents, hlp_vis_gen, dist );
	clgame.pmove->usehull = old_usehull;
	return hidden;
}

/*
=============
CL_GetWaterEntity
""")])


def static_entities(overlay):
    """Say whether any leaf can have entity fragments (pocket_world_list.inc)."""
    edit(overlay, "engine/client/cl_efrag.c", [
        ("static int cl_efrags_num;\n", "static int cl_efrags_num;\nint hlp_efrags_used; /* static entities put into leaves in this level */\n"),
        ("\tcl_efrags_num = 0;\n", "\tcl_efrags_num = 0;\n\thlp_efrags_used = 0;\n"),
        ("\tr_addent = ent;\n", "\thlp_efrags_used++;\n\tr_addent = ent;\n")])


def world_walk(overlay):
    """Tell the list of the world's faces that a face got or lost a decal."""
    edit(overlay, "ref/gl/gl_decals.c", [
        ("static void R_DecalUnlink( decal_t *pdecal )\n{\n", "extern void HLP_DecalLinked( const msurface_t *surf ); /* pocket_world_list.inc */\nstatic void R_DecalUnlink( decal_t *pdecal )\n{\n\tHLP_DecalLinked( NULL );\n"),
        ("\tpdecal->pnext = NULL;\n\tdecal_t *pold = surf->pdecals;\n", "\tHLP_DecalLinked( surf );\n\tpdecal->pnext = NULL;\n\tdecal_t *pold = surf->pdecals;\n")])


def lightmap_pass(overlay):
    """With the lightmap unit most models leave nothing for the pass after them: set only the state it ends with."""
    edit(overlay, "ref/gl/gl_rsurf.c", [
        ("\tGL_SetupFogColorForSurfacesEx( r_detailtextures.value ? 3 : 2, 1.0f, true );\n",
         "\tqboolean hlp_any = r_dynamic->value && gl_lms.dynamic_surfaces;\n"
         "\tfor( int i = draw_lightmaps.first; i <= draw_lightmaps.last && !hlp_any; i++ )\n"
         "\t\thlp_any = gl_lms.lightmap_surfaces[i] != NULL;\n"
         "\tif( !hlp_any )\n\t{\n"
         "\t\tif( RI.currententity->curstate.rendermode == kRenderTransTexture )\n"
         "\t\t\tpglBlendFunc( GL_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA );\n"
         "\t\telse if( gl_overbright.value )\n"
         "\t\t\tpglBlendFunc( GL_DST_COLOR, GL_SRC_COLOR );\n"
         "\t\telse pglBlendFunc( GL_ZERO, GL_SRC_COLOR );\n"
         "\t\tpglDisable( GL_ALPHA_TEST );\n\t\tpglDisable( GL_BLEND );\n"
         "\t\tpglDepthMask( GL_TRUE );\n\t\tpglDepthFunc( GL_LEQUAL );\n"
         "\t\tpglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );\n"
         "\t\tpglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );\n"
         "\t\tGL_ResetFogColor();\n\t\treturn;\n\t}\n\n"
         "\tGL_SetupFogColorForSurfacesEx( r_detailtextures.value ? 3 : 2, 1.0f, true );\n")])


def brush_models(overlay):
    """A model at the origin of the map has the world's matrix; without a moving light nothing searches for one;
    the faces go through pocket_world_clusters.inc where their order does not matter."""
    edit(overlay, "ref/gl/gl_rsurf.c", [
        ("\t\tR_TranslateForEntity( e );\n\n\t\tVectorSubtract( RI.cullorigin, e->origin, tr.modelorg );\n",
         "\t\tif( VectorIsNull( e->origin )) R_LoadIdentity();\n\t\telse R_TranslateForEntity( e );\n\n\t\tVectorSubtract( RI.cullorigin, e->origin, tr.modelorg );\n"),
        ("\tR_PushDlightsForBmodel( clmodel, tr.dlightframecount, RI.objectMatrix );\n",
         "\tif( HLP_MovingLights() || !r_dynamic->value )\n\t\tR_PushDlightsForBmodel( clmodel, tr.dlightframecount, RI.objectMatrix );\n"),
        ("\tint num_sorted = R_SortBrushModelSurfaces( e, clmodel, mins );\n\n\tqboolean drawlightmap = R_HasLightmap();\n",
         "\tconst int hlp_faces = !allow_vbo && HLP_ModelFacesReady( e, clmodel );\n"
         "\tint num_sorted = hlp_faces ? 0 : R_SortBrushModelSurfaces( e, clmodel, mins );\n\n\tqboolean drawlightmap = R_HasLightmap();\n"),
        ("    hlp_model_run hlp_run = { .fast = !HLP_GL_LitCacheActive(), .detail = r_detailtextures.value != 0.0f };\n",
         "    hlp_model_run hlp_run = { .fast = !HLP_GL_LitCacheActive(), .detail = r_detailtextures.value != 0.0f };\n"
         "    if( hlp_faces ) HLP_DrawModelFaces( e, clmodel, mins, &hlp_run );\n")])


def glow_sprite(overlay):
    overlay.amend("ref/gl/gl_sprite.c", [
        ("static float R_SpriteGlowBlend(", "int CL_GlowHidden( vec3_t start, vec3_t end, int flags, float dist );\nstatic float R_SpriteGlowBlend("),
        ("\t\tpmtrace_t *tr = gEngfuncs.EV_VisTraceLine( RI.rvp.vieworigin, origin, r_traceglow.value ? PM_GLASS_IGNORE : (PM_GLASS_IGNORE|PM_STUDIO_IGNORE));\n\n"
         "\t\tif(( 1.0f - tr->fraction ) * dist > 8.0f )\n",
         "\t\tif( CL_GlowHidden( RI.rvp.vieworigin, origin, r_traceglow.value ? PM_GLASS_IGNORE : (PM_GLASS_IGNORE|PM_STUDIO_IGNORE), dist ))\n")])


def sprite_quad(overlay):
    """The four corners once, with the roundings of the compiled VectorMA; the renderer knows the rest of a sprite."""
    overlay.amend("ref/gl/gl_sprite.c", [
        ("static void R_DrawSpriteQuad( mspriteframe_t *frame, vec3_t org, vec3_t v_right, vec3_t v_up, float scale )\n{\n\tvec3_t\tpoint;\n\n",
         "int HLP_GL_SpriteQuad( const float v[4][3] );\n"
         "static void R_DrawSpriteQuad( mspriteframe_t *frame, vec3_t org, vec3_t v_right, vec3_t v_up, float scale )\n{\n"
         "\tconst float down = frame->down * scale, up = frame->up * scale;\n"
         "\tconst float left = frame->left * scale, right = frame->right * scale;\n"
         "\tfloat v[4][3];\n\n"
         "\tfor( int k = 0; k < 3; k++ )\n\t{\n"
         "\t\tconst float low = __builtin_fmaf( down, v_up[k], org[k] ), high = __builtin_fmaf( up, v_up[k], org[k] );\n"
         "\t\tv[0][k] = __builtin_fmaf( left, v_right[k], low );\n"
         "\t\tv[1][k] = __builtin_fmaf( left, v_right[k], high );\n"
         "\t\tv[2][k] = __builtin_fmaf( right, v_right[k], high );\n"
         "\t\tv[3][k] = __builtin_fmaf( right, v_right[k], low );\n\t}\n"),
        ("\tpglBegin( GL_QUADS );\n"
         "\t\tpglTexCoord2f( 0.0f, 1.0f );\n\t\tVectorMA( org, frame->down * scale, v_up, point );\n\t\tVectorMA( point, frame->left * scale, v_right, point );\n\t\tpglVertex3fv( point );\n"
         "\t\tpglTexCoord2f( 0.0f, 0.0f );\n\t\tVectorMA( org, frame->up * scale, v_up, point );\n\t\tVectorMA( point, frame->left * scale, v_right, point );\n\t\tpglVertex3fv( point );\n"
         "\t\tpglTexCoord2f( 1.0f, 0.0f );\n\t\tVectorMA( org, frame->up * scale, v_up, point );\n\t\tVectorMA( point, frame->right * scale, v_right, point );\n\t\tpglVertex3fv( point );\n"
         "\t\tpglTexCoord2f( 1.0f, 1.0f );\n\t\tVectorMA( org, frame->down * scale, v_up, point );\n\t\tVectorMA( point, frame->right * scale, v_right, point );\n\t\tpglVertex3fv( point );\n"
         "\tpglEnd();\n",
         "\tif( HLP_GL_SpriteQuad( v ))\n\t\treturn;\n\n\tpglBegin( GL_QUADS );\n"
         "\t\tpglTexCoord2f( 0.0f, 1.0f );\n\t\tpglVertex3fv( v[0] );\n"
         "\t\tpglTexCoord2f( 0.0f, 0.0f );\n\t\tpglVertex3fv( v[1] );\n"
         "\t\tpglTexCoord2f( 1.0f, 0.0f );\n\t\tpglVertex3fv( v[2] );\n"
         "\t\tpglTexCoord2f( 1.0f, 1.0f );\n\t\tpglVertex3fv( v[3] );\n"
         "\tpglEnd();\n")])


def model_light(overlay):
    edit(overlay, "ref/common/ref_light.c", [
        ("/*\n=================\nR_RecursiveLightPoint\n=================\n*/\n",
         '#include "pocket_light_memo.inc"\n\n/*\n=================\nR_RecursiveLightPoint\n=================\n*/\n'),
        ("\t\tcv->r = cv->g = cv->b = cv->a = 0;\n\n\t\tif( !surf->samples )\n\t\t\treturn true;\n",
         "\t\tcv->r = cv->g = cv->b = cv->a = 0;\n\n"
         "\t\thlp_light_found.surf = surf;\n\t\thlp_light_found.luxel = NULL;\n"
         "\t\thlp_light_found.state = info->deluxemap ? 0 : 2;\n\n"
         "\t\tif( !surf->samples )\n\t\t\treturn true;\n"),
        ("\t\tint size = smax * tmax;\n",
         "\t\tint size = smax * tmax;\n\t\thlp_light_found.luxel = lm;\n\t\thlp_light_found.size = size;\n"),
        ("void HLP_LightCacheReset( void )\n{\n",
         "void HLP_LightCacheReset( void )\n{\n\tmemset( hlp_light_memo, 0, sizeof( hlp_light_memo ));\n"),
        ("\tif( e0 != hlp_lbox_epoch[0] || e1 != hlp_lbox_epoch[1] || e2 != hlp_lbox_epoch[2] )\n\t{\n",
         "\tif( e0 != hlp_lbox_epoch[0] || e1 != hlp_lbox_epoch[1] || e2 != hlp_lbox_epoch[2] )\n\t{\n"
         "\t\tmemset( hlp_light_memo, 0, sizeof( hlp_light_memo ));\n"),
        ("\treturn R_RecursiveLightPoint( model, pnodes, 0.0f, 1.0f, cv, start, end );\n}\n",
         "\tif( hlp_lbox_on && model == gp_cl->models[1] )\n\t\treturn HLP_LightWalkWorld( model, pnodes, cv, start, end );\n"
         "\treturn R_RecursiveLightPoint( model, pnodes, 0.0f, 1.0f, cv, start, end );\n}\n"),
        ("static qboolean HLP_LightWalk( int slot, model_t *model, mnode_t *pnodes, colorVec *cv, const vec3_t start, const vec3_t end )\n{\n",
         LIGHT_WALK_WORLD +
         "static qboolean HLP_LightWalk( int slot, model_t *model, mnode_t *pnodes, colorVec *cv, const vec3_t start, const vec3_t end )\n{\n")])


LIGHT_WALK_WORLD = """#ifdef HLP_CHECK_WORK
static void HLP_CheckLight( const hlp_light_memo_t *m, model_t *model, mnode_t *pnodes, const vec3_t start, const vec3_t end )
{
	const float fraction = g_trace_fraction;
	colorVec walked, kept = { 0 };
	const qboolean hit = R_RecursiveLightPoint( model, pnodes, 0.0f, 1.0f, &walked, start, end );
	if( m->state == 2 ) HLP_LightAdd( m, &kept );
	if( hit != ( m->state == 2 ) || memcmp( &walked, &kept, sizeof( kept )) || ( hit && m->fraction != g_trace_fraction ) ||
		( hit && memcmp( m->spot, g_trace_lightspot, sizeof( m->spot ))))
		gEngfuncs.Con_Printf( "HLP_WORK a light walk differs\\n" );
	if( !( ++hlp_light_kept & 255 ))
		gEngfuncs.Con_Printf( "HLP_WORK light walks kept %u, made %u\\n", hlp_light_kept, hlp_light_walks );
	g_trace_fraction = fraction;
}
#endif
static qboolean HLP_LightWalkWorld( model_t *model, mnode_t *pnodes, colorVec *cv, const vec3_t start, const vec3_t end )
{
	const hlp_light_word *a = (const hlp_light_word *)start, *b = (const hlp_light_word *)end;
	const uint32_t h = a[0] * 0x9E3779B1u ^ a[1] * 0x85EBCA77u ^ ( a[2] + b[2] ) * 0xC2B2AE3Du;
	hlp_light_memo_t *m = &hlp_light_memo[( h >> 16 ) & ( HLP_LIGHT_MEMO - 1 )];
	if( m->state && !(( m->line[0] ^ a[0] ) | ( m->line[1] ^ a[1] ) | ( m->line[2] ^ a[2] ) |
		( m->line[3] ^ b[0] ) | ( m->line[4] ^ b[1] ) | ( m->line[5] ^ b[2] )))
	{
#ifdef HLP_CHECK_WORK
		HLP_CheckLight( m, model, pnodes, start, end );
#endif
		if( m->state == 1 )
		{
			cv->r = cv->g = cv->b = cv->a = 0;
			return false;
		}
		VectorCopy( m->spot, g_trace_lightspot );
		g_trace_fraction = m->fraction;
		HLP_LightAdd( m, cv );
		return true;
	}
	hlp_light_found.state = 0;
	const qboolean hit = R_RecursiveLightPoint( model, pnodes, 0.0f, 1.0f, cv, start, end );
	if( hit && hlp_light_found.state != 2 )
		return true;
	*m = hlp_light_found;
	m->state = hit ? 2 : 1;
	for( int k = 0; k < 3; k++ ) { m->line[k] = a[k]; m->line[3 + k] = b[k]; }
	VectorCopy( g_trace_lightspot, m->spot );
	m->fraction = g_trace_fraction;
#ifdef HLP_CHECK_WORK
	hlp_light_walks++;
#endif
	return hit;
}
"""
