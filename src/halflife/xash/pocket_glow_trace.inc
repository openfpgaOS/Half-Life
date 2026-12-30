/* SPDX-License-Identifier: GPL-3.0-or-later
 * Is a glow hidden (tools/unused_work_overlay.py)? Included by pm_trace.c
 * behind HLP_VisTraceCached.
 *
 * R_SpriteGlowBlend drops a glow when the line from the eye ends more than
 * eight units in front of it. The line ends at the nearest of all things in its
 * way, so the first thing that ends it that early settles the matter, and
 * most often that is the world. It is asked first, before the list of the
 * other things is made. */
#ifdef HLP_CHECK_WORK
static unsigned hlp_glows, hlp_glows_world, hlp_glows_other;
#endif
int HLP_GlowHidden( playermove_t *pmove, vec3_t start, vec3_t end, int flags, int numents, physent_t *ents, unsigned gen, float dist )
{
	const physent_t *world = &ents[0];
	int first = 0, hidden = 0;

	/* the condition of PM_PlayerTraceExt for the same shortcut */
	if( numents > 0 && world->solid != SOLID_CUSTOM && world->model != NULL &&
		( world->solid != SOLID_BSP || VectorIsNull( world->angles )))
	{
		const float fraction = HLP_PlayerTraceWorld( pmove, start, end, flags, &ents[0], -1 ).fraction;
		hidden = ( 1.0f - fraction ) * dist > 8.0f;
		first = 1;
	}
#ifdef HLP_CHECK_WORK
	hlp_glows++;
	if( hidden ) hlp_glows_world++;
#endif
	if( !hidden )
	{
		HLP_VisListRefresh( pmove, flags, numents, ents, gen );
		hidden = ( 1.0f - HLP_PlayerTraceList( pmove, start, end, flags, numents, ents, &hlp_vis_list, first, dist ).fraction ) * dist > 8.0f;
#ifdef HLP_CHECK_WORK
		if( hidden ) hlp_glows_other++;
#endif
	}
#ifdef HLP_CHECK_WORK
	{
		const float fraction = PM_PlayerTraceExt( pmove, start, end, flags, numents, ents, -1, NULL ).fraction;
		if( hidden != (( 1.0f - fraction ) * dist > 8.0f ))
			Con_Printf( "HLP_WORK a glow differs: hidden %i, fraction %f at %f units\n", hidden, fraction, dist );
		if( !( hlp_glows & 63 ))
			Con_Printf( "HLP_WORK glows %u, hidden by the world %u, by something else %u\n", hlp_glows, hlp_glows_world, hlp_glows_other );
	}
#endif
	return hidden;
}
