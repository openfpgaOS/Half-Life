/* SPDX-License-Identifier: GPL-3.0-or-later
 * The floor under a model that stands still (tools/unused_work_overlay.py).
 * Included by ref_light.c in front of R_RecursiveLightPoint.
 *
 * Every picture walks from each model down to the floor, up to five times
 * (the point itself and four around it), although most of them have not
 * moved. The world does not change, so a walk between the same two points
 * ends at the same luxel: keep that, and add its light styles up again,
 * because lamps flicker. Brush models move and are always walked. */
typedef uint32_t __attribute__((may_alias)) hlp_light_word;
typedef struct
{
	uint32_t line[6];			/* start and end, bit for bit */
	const msurface_t *surf;
	const color24 *luxel;		/* of the first style; NULL: the face has no samples */
	int size;					/* luxels per style */
	float fraction, spot[3];
	int state;					/* 0 free, 1 nothing hit, 2 hit a face */
} hlp_light_memo_t;
#define HLP_LIGHT_MEMO 128
static hlp_light_memo_t hlp_light_memo[HLP_LIGHT_MEMO];
static hlp_light_memo_t hlp_light_found;	/* what the walk under way has hit; state 0: do not keep */
#ifdef HLP_CHECK_WORK
static unsigned hlp_light_kept, hlp_light_walks;
#endif

static void HLP_LightAdd( const hlp_light_memo_t *m, colorVec *cv )
{
	const color24 *lm = m->luxel;
	cv->r = cv->g = cv->b = cv->a = 0;
	for( int map = 0; lm && map < MAXLIGHTMAPS && m->surf->styles[map] != 255; map++, lm += m->size )
	{
		const uint scale = g_lightstylevalue[m->surf->styles[map]];
		cv->r += lm->r * scale;
		cv->g += lm->g * scale;
		cv->b += lm->b * scale;
	}
}
