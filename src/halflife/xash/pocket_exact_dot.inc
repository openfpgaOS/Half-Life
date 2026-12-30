/* SPDX-License-Identifier: GPL-3.0-or-later
 * Mod_PointVecsProduct adds three products and an offset in double precision
 * and rounds once to float. The CPU has no double unit, and a map needs some
 * 60,000 of these sums. Here the terms are fixed-point integers in units of
 * 2^-40. As long as every term fits this grid and every partial sum has at most
 * 53 bits, the double precision sums are exact too, so rounding the integer
 * once gives the same float. Anything else returns 0: use the doubles. */
static inline int HLP_ExactTerm( uint64_t m, int shift, int negative, int64_t *sum )
{
	if( shift < 0 )
	{
		if( shift < -47 || ( m & (( 1ull << -shift ) - 1 ))) return 0;
		m >>= -shift;
	}
	else
	{
		if( shift > 40 || m >> ( 53 - shift < 0 ? 0 : 53 - shift )) return 0;
		m <<= shift;
	}
	*sum += negative ? -(int64_t)m : (int64_t)m;
	const uint64_t size = *sum < 0 ? -(uint64_t)*sum : (uint64_t)*sum;
	return !( size >> 53 );
}

static int HLP_ExactPlaneDot( const float *point, const float *vecs, float *result )
{
	int64_t sum = 0;
	for( int i = 0; i < 4; i++ )
	{
		union { float f; uint32_t u; } a = { vecs[i] }, b = { i < 3 ? point[i] : 1.0f };
		const int ea = ( a.u >> 23 ) & 255, eb = ( b.u >> 23 ) & 255;
		if( ea == 255 || eb == 255 ) return 0; // infinity or no number
		if( !( a.u << 1 ) || !( b.u << 1 )) continue; // adding a zero changes nothing
		if( !ea || !eb ) return 0;
		const uint32_t ma = ( a.u & 0x7fffffu ) | 0x800000u, mb = ( b.u & 0x7fffffu ) | 0x800000u;
		if( !HLP_ExactTerm( (uint64_t)ma * mb, ea + eb - 300 + 40, ( a.u ^ b.u ) >> 31, &sum )) return 0;
	}
	if( !sum ) { *result = 0.0f; return 1; }

	// round to nearest, ties to even
	uint64_t m = sum < 0 ? -(uint64_t)sum : (uint64_t)sum;
	const uint32_t hi = m >> 32;
	const int top = hi ? 63 - __builtin_clz( hi ) : 31 - __builtin_clz( (uint32_t)m );
	int e = top - 40 + 127;
	uint32_t f;
	if( top > 23 )
	{
		const int cut = top - 23;
		const uint64_t rest = m & (( 1ull << cut ) - 1 ), half = 1ull << ( cut - 1 );
		f = m >> cut;
		if( rest > half || ( rest == half && ( f & 1 ))) f++; // 0x1000000 carries into the exponent below
	}
	else f = (uint32_t)m << ( 23 - top );
	union { uint32_t u; float f; } r = { ( sum < 0 ? 0x80000000u : 0 ) + ( (uint32_t)( e - 1 ) << 23 ) + f };
	*result = r.f;
	return 1;
}
