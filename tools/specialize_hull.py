"""Specialize Xash's ordered collision traversal for 16/32-bit BSP nodes."""


ORIGINAL_SHA256 = '600900641767e12430526ec59cd2200fd38279c5f01e802a768862d9c2cd3f58'

FAST16 = r'''static int HLP_HullContents16(hull_t *hull,int num,const vec3_t p)
{
    if(!hull||!hull->planes)return CONTENTS_NONE;
    const mclipnode16_t *nodes=hull->clipnodes16;
    const mplane_t *planes=hull->planes;
    while(num>=0){
        const mplane_t *plane=&planes[nodes[num].planenum];
        num=nodes[num].children[PlaneDiff(p,plane)<0];
    }
    return num;
}
static qboolean HLP_RecursiveHull16( hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, pmtrace_t *trace, int top )
{
	const mclipnode16_t *nodes = hull->clipnodes16;
	const mplane_t *planes = hull->planes;
	const int first = hull->firstclipnode, last = hull->lastclipnode;
	const mplane_t *plane;
	int child0, child1;
	float t1, t2;
	float frac, midf;
	int side;
	vec3_t mid;
loc0:
	// check for empty
	if( num < 0 )
	{
		if( num != CONTENTS_SOLID )
		{
			trace->allsolid = false;
			if( num == CONTENTS_EMPTY )
				trace->inopen = true;
			else trace->inwater = true;
		}
		else trace->startsolid = true;
		return true; // empty
	}

	if( first >= last )
	{
		// empty hull?
		trace->allsolid = false;
		trace->inopen = true;
		return true;
	}

	// num < first || num > last, with first < last
	if( (unsigned)( num - first ) > (unsigned)( last - first ))
		Host_Error( "%s: bad node number %i\n", "PM_RecursiveHullCheck", num );

	// find the point distances
	child0 = nodes[num].children[0];
	child1 = nodes[num].children[1];
	plane = planes + nodes[num].planenum;

	t1 = PlaneDiff( p1, plane );
	t2 = PlaneDiff( p2, plane );

	if( t1 >= 0.0f && t2 >= 0.0f )
	{
		num = child0;
		goto loc0;
	}

	if( t1 < 0.0f && t2 < 0.0f )
	{
		num = child1;
		goto loc0;
	}

	// put the crosspoint DIST_EPSILON pixels on the near side
	side = (t1 < 0.0f);

	if( side ) frac = ( t1 + DIST_EPSILON ) / ( t1 - t2 );
	else frac = ( t1 - DIST_EPSILON ) / ( t1 - t2 );

	// IS_NAN( frac ) || frac < 0.0f
	if( !( frac >= 0.0f ))
		frac = 0.0f;
	if( frac > 1.0f ) frac = 1.0f;

	midf = p1f + ( p2f - p1f ) * frac;
	VectorLerp( p1, frac, p2, mid );

	// move up to the node
	if( !HLP_RecursiveHull16( hull, side ? child1 : child0, p1f, midf, p1, mid, trace, top ))
		return false;

	// this recursion can not be optimized because mid would need to be duplicated on a stack
	if( HLP_HullContents16( hull, side ? child0 : child1, mid ) != CONTENTS_SOLID )
	{
		// go past the node
		return HLP_RecursiveHull16( hull, side ? child0 : child1, midf, p2f, mid, p2, trace, top );
	}

	// never got out of the solid area
	if( trace->allsolid )
		return false;

	// the other side of the node is solid, this is the impact point
	if( !side )
	{
		VectorCopy( plane->normal, trace->plane.normal );
		trace->plane.dist = plane->dist;
	}
	else
	{
		VectorNegate( plane->normal, trace->plane.normal );
		trace->plane.dist = -plane->dist;
	}

	while( HLP_HullContents16( hull, top, mid ) == CONTENTS_SOLID )
	{
		// shouldn't really happen, but does occasionally
		frac -= 0.1f;

		// IS_NAN( frac ) || frac < 0.0f
		if( !( frac >= 0.0f ))
		{
			trace->fraction = midf;
			VectorCopy( mid, trace->endpos );
			Con_Reportf( S_WARN "trace backed up past 0.0\n" );
			return false;
		}

		midf = p1f + ( p2f - p1f ) * frac;
		VectorLerp( p1, frac, p2, mid );
	}

	trace->fraction = midf;
	VectorCopy( mid, trace->endpos );

	return false;
}
'''


def exact16():
    """FAST16 for the world's hulls with verified planes (pocket_hull_region.inc:
    finite distances, normal components within 2) and endpoints within 1e30:
    every plane value a is then finite, and for finite a, a - dist >= 0 and
    a - dist < 0 (IEEE, gradual underflow) are exactly a >= dist and
    a < dist, one the negation of the other. The comparisons wait for the
    loads, not for the subtraction, and select the child without a branch;
    the differences are still computed, identically, where a node is split."""
    body = FAST16.replace('HLP_RecursiveHull16', 'HLP_ExactHull16').replace('HLP_HullContents16', 'HLP_ExactContents16')
    contents = 'num=nodes[num].children[PlaneDiff(p,plane)<0];'
    node = """\tt1 = PlaneDiff( p1, plane );
\tt2 = PlaneDiff( p2, plane );

\tif( t1 >= 0.0f && t2 >= 0.0f )
\t{
\t\tnum = child0;
\t\tgoto loc0;
\t}

\tif( t1 < 0.0f && t2 < 0.0f )
\t{
\t\tnum = child1;
\t\tgoto loc0;
\t}
"""
    if body.count(contents) != 1 or body.count(node) != 1:
        raise ValueError('Review the 16-bit walk')
    body = body.replace(contents, 'num=nodes[num].children[(plane->type<3?p[plane->type]:DotProduct(p,plane->normal))<plane->dist];')
    # The far side of a split: the original asks for the contents of the
    # split point below the far child, then walks the far piece from that
    # child. The piece starts at that point and reaches its leaf first (each
    # step follows the point's side; the near piece of a split goes first),
    # writing nothing on the way. So walk once, as a probe: a solid first
    # leaf returns 2 with nothing written, and the impact code follows as
    # before; any other leaf is the walk the original makes next.
    # Verified hulls only: their nodes are in range, as the walk checks.
    fused = [
        ('static qboolean HLP_ExactHull16( hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, pmtrace_t *trace, int top )',
         'static int HLP_ExactHull16( hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, pmtrace_t *trace, int top, int probe )'),
        ("""\tif( num < 0 )
\t{
\t\tif( num != CONTENTS_SOLID )""", """\tif( num < 0 )
\t{
\t\tif( probe && num == CONTENTS_SOLID )
\t\t\treturn 2; // the probe's solid first leaf
\t\tif( num != CONTENTS_SOLID )"""),
        ("""\tif( !HLP_ExactHull16( hull, side ? child1 : child0, p1f, midf, p1, mid, trace, top ))
\t\treturn false;

\t// this recursion can not be optimized because mid would need to be duplicated on a stack
\tif( HLP_ExactContents16( hull, side ? child0 : child1, mid ) != CONTENTS_SOLID )
\t{
\t\t// go past the node
\t\treturn HLP_ExactHull16( hull, side ? child0 : child1, midf, p2f, mid, p2, trace, top );
\t}
""", """\t{
\t\t// a probe's first leaf is on the near side
\t\tconst int near = HLP_ExactHull16( hull, side ? child1 : child0, p1f, midf, p1, mid, trace, top, probe );
\t\tif( near != true )
\t\t\treturn near;
\t}

\t// the contents of mid below the far child, probed by walking the far piece
\t{
\t\tconst int far = HLP_ExactHull16( hull, side ? child0 : child1, midf, p2f, mid, p2, trace, top, 1 );
\t\tif( far != 2 )
\t\t\treturn far; // go past the node
\t}
"""),
    ]
    for before, after in fused:
        if body.count(before) != 1:
            raise ValueError('Review the 16-bit walk probe')
        body = body.replace(before, after)
    return body.replace(node, """\t{
\t\tconst float d = plane->dist;
\t\tfloat a1, a2;

\t\tif( plane->type < 3 )
\t\t{
\t\t\ta1 = p1[plane->type];
\t\t\ta2 = p2[plane->type];
\t\t}
\t\telse
\t\t{
\t\t\ta1 = DotProduct( p1, plane->normal );
\t\t\ta2 = DotProduct( p2, plane->normal );
\t\t}

\t\t// both on one side: child0 for a >= d, child1 for a < d (no branch
\t\t// on the side itself, which is unpredictable)
\t\tint c1 = a1 >= d;
\t\tconst int c2 = a2 >= d;
\t\tif( c1 == c2 )
\t\t{
\t\t\t__asm__( "" : "+r"( c1 )); // keep the mask: no branch on c1
\t\t\tnum = child1 ^ (( child0 ^ child1 ) & -c1 );
\t\t\tgoto loc0;
\t\t}

\t\tt1 = a1 - d;
\t\tt2 = a2 - d;
\t}
""")


def specialize_hull(original):
    signature = 'qboolean PM_RecursiveHullCheck('
    assert original.startswith(signature)
    begin = original.index('\tif( world.version == QBSP2_VERSION )')
    end = original.index('\n\tt1 = PlaneDiff', begin)
    branch = original[begin:end]
    expected = '''\tif( world.version == QBSP2_VERSION )
\t{
\t\tchildren[0] = hull->clipnodes32[num].children[0];
\t\tchildren[1] = hull->clipnodes32[num].children[1];
\t\tplane = hull->planes + hull->clipnodes32[num].planenum;
\t}
\telse
\t{
\t\tchildren[0] = hull->clipnodes16[num].children[0];
\t\tchildren[1] = hull->clipnodes16[num].children[1];
\t\tplane = hull->planes + hull->clipnodes16[num].planenum;
\t}'''
    if branch.rstrip() != expected:
        raise ValueError('Review changed hull node representation')
    # The 16-bit walk, written out: the hull's fields and the node's children
    # in registers, one unsigned range check, NaN tests as comparisons. The
    # plane math, comparisons, recursion order and every store are the
    # original's (src/halflife/tests/test_trace_bounds.py compares both on random trees).
    import hashlib
    if hashlib.sha256(original.rstrip().encode()).hexdigest() != ORIGINAL_SHA256:
        raise ValueError('Review changed PM_RecursiveHullCheck for the 16-bit walk')
    variants = [FAST16, exact16()]
    for bits in (32,):
        point = f'''static int HLP_HullContents{bits}(hull_t *hull,int num,const vec3_t p)
{{
    if(!hull||!hull->planes)return CONTENTS_NONE;
    while(num>=0){{
        mplane_t *plane=&hull->planes[hull->clipnodes{bits}[num].planenum];
        num=hull->clipnodes{bits}[num].children[PlaneDiff(p,plane)<0];
    }}
    return num;
}}
'''
        body = original.replace(branch, f'''\tchildren[0] = hull->clipnodes{bits}[num].children[0];
\tchildren[1] = hull->clipnodes{bits}[num].children[1];
\tplane = hull->planes + hull->clipnodes{bits}[num].planenum;''')
        body = body.replace('qboolean PM_RecursiveHullCheck(', f'static qboolean HLP_RecursiveHull{bits}(')
        body = body.replace('PM_RecursiveHullCheck(', f'HLP_RecursiveHull{bits}(')
        body = body.replace('PM_HullPointContents(', f'HLP_HullContents{bits}(')
        body = body.replace('__func__', '"PM_RecursiveHullCheck"')
        # Where the search for the contents of a point of this trace may begin
        # (pocket_hull_region.inc).
        count = body.count('trace )')
        if count != 3 or body.count('hull->firstclipnode, mid )') != 1:
            raise ValueError('Review changed hull recursion')
        body = body.replace('trace )', 'trace, int top )', 1).replace('trace )', 'trace, top )')
        body = body.replace('hull->firstclipnode, mid )', 'top, mid )')
        variants.append(point + body)
    wrapper = '''#include "pocket_hull_region.inc"
qboolean PM_RecursiveHullCheck( hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, pmtrace_t *trace )
{
    if(world.version==QBSP2_VERSION)return HLP_RecursiveHull32(hull,num,p1f,p2f,p1,p2,trace,hull->firstclipnode);
    int top=hull->firstclipnode;
    size_t k=((uintptr_t)hull-(uintptr_t)hlp_region_world)/sizeof *hull;
    if(hlp_region_world&&k<HLP_REGION_HULLS){
        if(num==top&&top<hull->lastclipnode){
            num=hlp_region_root_k(hull,k,p1,p2,1);
            if(num>=0)top=num;
        }
        if(hlp_region_checked[k]&&fabsf(p1[0])<=1e30f&&fabsf(p1[1])<=1e30f&&fabsf(p1[2])<=1e30f&&
           fabsf(p2[0])<=1e30f&&fabsf(p2[1])<=1e30f&&fabsf(p2[2])<=1e30f)
            return HLP_ExactHull16(hull,num,p1f,p2f,p1,p2,trace,top,0);
    }
    return HLP_RecursiveHull16(hull,num,p1f,p2f,p1,p2,trace,top);
}'''
    return '\n\n'.join(variants+[wrapper])
