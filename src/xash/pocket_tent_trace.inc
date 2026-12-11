/* SPDX-License-Identifier: GPL-3.0-or-later
 * Temporary entities that collide with the world (casings, blood drips,
 * debris) ask for one world-only point trace each per frame while they fly:
 * about 130 per frame in a firefight. A resting one clears its collision flag
 * and is not traced, so every one of these moves; they are cheap walks over
 * hull 0 of the world, buried in generic machinery around them.
 *
 * HLP_PM_WorldTrace gives the same pmtrace_t as CL_PlayerTrace, which is
 *   *tr = PM_PlayerTraceExt( pmove, start, end, flags, numphysent, physents, -1, NULL )
 * and for a world-only trace without a filter takes PM_PlayerTraceExt's first
 * branch into HLP_PlayerTraceWorld. The statements are HLP_PlayerTraceWorld's,
 * written into the caller's trace instead of three by-value copies; the
 * endpoint and plane distance it computes for a trace that does not hit are
 * thrown away there (the result keeps the untouched trace_total), so they are
 * computed only for a hit. Everything else falls back to PM_PlayerTraceExt.
 *
 * The walk is PM_RecursiveHullCheck's, starting at a region root of the
 * temporary entities' own (pocket_hull_region.inc explains why any root whose
 * subtree holds a box around the trace gives bit-identical results). Its two
 * shared regions serve a monster's many traces around one place; scattered
 * debris replaced one of them at almost every trace. Here the regions are the
 * cells of a 32-unit grid, each grown by 16 units on every side, remembered
 * in a small table indexed by the cell of the start: the box holds the start
 * and, for the steps of a flying entity, nearly always the end. Whether it
 * holds both is tested before its root is used; a trace that leaves its cell's
 * box asks the shared regions. A root that is a leaf other than solid ends
 * the walk at once: the original would mark the trace open or in water,
 * which no result keeps, and leave it unhit. */
#define HLP_TENT_CELLS 128u
#define HLP_TENT_CELL 32
#define HLP_TENT_GROW 16
/* cell coordinates and root: 8 bytes per cell */
static struct { short x,y,z,root; } hlp_tent_cells[HLP_TENT_CELLS];
static unsigned hlp_tent_generation=~0u;
/* The node to start from for a trace between a and b of the world's first
 * hull; *finite: both points lie in a finite box. */
static int hlp_tent_root(const hull_t *hull,const float *a,const float *b,int *finite)
{
    if(hlp_tent_generation!=hlp_region_generation){
        /* a new world: no cell is known (no point maps to x -32768) */
        hlp_tent_generation=hlp_region_generation;
        for(unsigned i=0;i<HLP_TENT_CELLS;i++)hlp_tent_cells[i].x=-32768;
    }
    /* false for NaN and infinities too: those traces ask the shared regions */
    if(fabsf(a[0])<16384.0f&&fabsf(a[1])<16384.0f&&fabsf(a[2])<16384.0f){
        /* floor of a/32 for |a| < 16384 (a cell off by one at an edge would
         * only fail the box test below) */
        const int x=(int)(a[0]*(1.0f/HLP_TENT_CELL)+1024.0f)-1024;
        const int y=(int)(a[1]*(1.0f/HLP_TENT_CELL)+1024.0f)-1024;
        const int z=(int)(a[2]*(1.0f/HLP_TENT_CELL)+1024.0f)-1024;
        const float lo[3]={(float)(x*HLP_TENT_CELL-HLP_TENT_GROW),(float)(y*HLP_TENT_CELL-HLP_TENT_GROW),(float)(z*HLP_TENT_CELL-HLP_TENT_GROW)};
        const float hi[3]={lo[0]+(HLP_TENT_CELL+2*HLP_TENT_GROW),lo[1]+(HLP_TENT_CELL+2*HLP_TENT_GROW),lo[2]+(HLP_TENT_CELL+2*HLP_TENT_GROW)};
        if(a[0]>=lo[0]&&a[0]<=hi[0]&&a[1]>=lo[1]&&a[1]<=hi[1]&&a[2]>=lo[2]&&a[2]<=hi[2]&&
           b[0]>=lo[0]&&b[0]<=hi[0]&&b[1]>=lo[1]&&b[1]<=hi[1]&&b[2]>=lo[2]&&b[2]<=hi[2]){
            *finite=1;
            const unsigned h=((unsigned)x*73856093u^(unsigned)y*19349663u^(unsigned)z*83492791u)%HLP_TENT_CELLS;
            if(hlp_tent_cells[h].x==x&&hlp_tent_cells[h].y==y&&hlp_tent_cells[h].z==z)return hlp_tent_cells[h].root;
            const int root=hlp_region_descend(hull,lo,hi);
            if(root==(short)root){
                hlp_tent_cells[h].x=(short)x;hlp_tent_cells[h].y=(short)y;hlp_tent_cells[h].z=(short)z;hlp_tent_cells[h].root=(short)root;
            }
            return root;
        }
    }
    *finite=fabsf(a[0])<=1e30f&&fabsf(a[1])<=1e30f&&fabsf(a[2])<=1e30f&&fabsf(b[0])<=1e30f&&fabsf(b[1])<=1e30f&&fabsf(b[2])<=1e30f;
    return hlp_region_root_k(hull,0,a,b,1);
}
/* trace_total of HLP_PlayerTraceWorld, the result of a trace that hits nothing */
static inline void hlp_tent_unhit( pmtrace_t *tr, const vec3_t endpos )
{
	HLP_ZeroTrace( tr, sizeof( *tr ));
	VectorCopy( endpos, tr->endpos );
	tr->fraction = 1.0f;
	tr->ent = -1;
}
void HLP_PM_WorldTrace( playermove_t *pmove, vec3_t start, vec3_t end, int flags, pmtrace_t *tr )
{
	physent_t *ents = pmove->physents;
	const int numents = pmove->numphysent;

	// PM_PlayerTraceExt's own test for HLP_PlayerTraceWorld (no filter)
	if( !(( flags & PM_WORLD_ONLY ) && numents > 0 && ents[0].solid != SOLID_CUSTOM &&
		ents[0].model != NULL && ( ents[0].solid != SOLID_BSP || VectorIsNull( ents[0].angles ))))
	{
		*tr = PM_PlayerTraceExt( pmove, start, end, flags, numents, ents, -1, NULL );
		return;
	}

	// HLP_PlayerTraceWorld with ignore_pe -1; tr is written last, as the
	// original copies its result, so start and end may lie in it
	physent_t *pe = &ents[0];
	if(( pe->model != NULL && pe->solid == SOLID_NOT && pe->skin != CONTENTS_NONE ) ||
		(( flags & PM_GLASS_IGNORE ) && pe->rendermode != kRenderNormal ))
	{
		hlp_tent_unhit( tr, end );
		return;
	}

	vec3_t offset, start_l, end_l;
	hull_t *hull = PM_HullForBsp( pe, pmove, offset );

	VectorSubtract( start, offset, start_l );
	VectorSubtract( end, offset, end_l );

	pmtrace_t trace_bbox;
	if( world.version != QBSP2_VERSION && hlp_region_world && hull == hlp_region_world )
	{
		// PM_RecursiveHullCheck( hull, hull->firstclipnode, 0, 1, start_l, end_l, &trace_bbox ), k == 0
		int num = hull->firstclipnode, top = num, finite = 1;
		if( top < hull->lastclipnode )
		{
			num = hlp_tent_root( hull, start_l, end_l, &finite );
			if( num >= 0 ) top = num;
			else if( num != CONTENTS_SOLID )
			{
				// the walk would only clear allsolid and set inopen or inwater
				hlp_tent_unhit( tr, end );
				return;
			}
		}
		else finite = fabsf( start_l[0] ) <= 1e30f && fabsf( start_l[1] ) <= 1e30f && fabsf( start_l[2] ) <= 1e30f &&
			fabsf( end_l[0] ) <= 1e30f && fabsf( end_l[1] ) <= 1e30f && fabsf( end_l[2] ) <= 1e30f;
		HLP_InitPMTrace( &trace_bbox, end );
		if( hlp_region_checked[0] && finite )
			HLP_ExactHull16( hull, num, 0, 1, start_l, end_l, &trace_bbox, top, 0 );
		else HLP_RecursiveHull16( hull, num, 0, 1, start_l, end_l, &trace_bbox, top );
	}
	else
	{
		HLP_InitPMTrace( &trace_bbox, end );
		PM_RecursiveHullCheck( hull, hull->firstclipnode, 0, 1, start_l, end_l, &trace_bbox );
	}

	if( trace_bbox.allsolid )
		trace_bbox.startsolid = true;

	if( trace_bbox.startsolid )
		trace_bbox.fraction = 0.0f;

	// trace_total has fraction 1: a trace that does not get below it is not copied
	if( !( trace_bbox.fraction < 1.0f ))
	{
		hlp_tent_unhit( tr, end );
		return;
	}

	if( !trace_bbox.startsolid )
	{
		VectorLerp( start, trace_bbox.fraction, end, trace_bbox.endpos );
		trace_bbox.plane.dist = DotProduct( trace_bbox.endpos, trace_bbox.plane.normal );
	}

	*tr = trace_bbox;
	tr->ent = 0;
}
