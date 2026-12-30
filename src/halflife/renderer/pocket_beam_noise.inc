/* SPDX-License-Identifier: GPL-3.0-or-later
 * The noise of a beam (tools/unused_work_overlay.py). Included by gl_beams.c
 * behind FracNoise and SineNoise.
 *
 * Every beam with an amplitude makes its noise each picture, also one that is
 * culled right after, because the random numbers belong to everybody. The same
 * numbers in the same order, but drawn at once, and the halves of a step do not
 * wait for each other: FracNoise takes the upper half of a stretch first, so
 * the numbers of a stretch of n points are its own, then n/2-1 for the upper
 * half, then n/2-1 for the lower one. */
extern void HLP_RandomFloats( float *out, int count, float low, float high );

#ifdef HLP_CHECK_WORK
static const float *hlp_noise_next;
static void HLP_NoiseCheck( float *noise, int divs )
{
	const int div2 = divs >> 1;
	if( divs < 2 ) return;
	noise[div2] = ( noise[0] + noise[divs] ) * 0.5f + divs * *hlp_noise_next++;
	if( div2 > 1 )
	{
		HLP_NoiseCheck( &noise[div2], div2 );
		HLP_NoiseCheck( noise, div2 );
	}
}
#endif

static void HLP_FracNoise( float *noise )
{
	float drawn[NOISE_DIVISIONS];
	unsigned char at[NOISE_DIVISIONS]; /* the number a stretch starts with, by its first point */

	HLP_RandomFloats( drawn, NOISE_DIVISIONS - 1, -0.125f, 0.125f );
#ifdef HLP_CHECK_WORK
	float check[NOISE_DIVISIONS + 1];
	memcpy( check, noise, sizeof( check ));
	hlp_noise_next = drawn;
	HLP_NoiseCheck( check, NOISE_DIVISIONS );
#endif
	at[0] = 0;
	for( int n = NOISE_DIVISIONS; n >= 2; n >>= 1 )
	{
		const int half = n >> 1;
		const float scale = n;
		for( int i = 0; i < NOISE_DIVISIONS; i += n )
		{
			const int first = at[i];
			noise[i + half] = __builtin_fmaf( noise[i] + noise[i + n], 0.5f, scale * drawn[first] );
			at[i + half] = first + 1;
			at[i] = first + half;
		}
	}
#ifdef HLP_CHECK_WORK
	static unsigned beams;
	if( memcmp( check, noise, sizeof( check )))
		gEngfuncs.Con_Printf( "HLP_WORK the noise of a beam differs\n" );
	if( !( ++beams & 63 ))
		gEngfuncs.Con_Printf( "HLP_WORK beam noises %u\n", beams );
#endif
}

/* A sine from 0 to pi is the same for every beam. */
static void HLP_SineNoise( float *noise )
{
	static float wave[NOISE_DIVISIONS];
	static qboolean made;
	if( !made )
	{
		SineNoise( wave, NOISE_DIVISIONS );
		made = true;
	}
	memcpy( noise, wave, sizeof( wave ));
}
