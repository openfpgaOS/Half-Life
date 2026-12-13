"""Occlusion records (pocket_detail.c) must not depend on where objects sit in memory."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def slot_code():
    text = (ROOT / 'src/halflife/renderer/gpu/pocket_detail.c').read_text()
    start = text.index('#define HLP_OCC_SIZE')
    end = text.index('static float HLP_Focal')
    return text[start:end]


class OcclusionSlotTests(unittest.TestCase):
    def test_records_independent_of_addresses(self):
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { int marker; } model_t;
static model_t world_a, world_b, *world = &world_a;
#define WORLDMODEL world
static struct { int realframecount; } tr;
''' + slot_code() + r'''
/* The same objects at two layouts: a dense array and a sparse, shuffled one. */
#define OBJECTS 900
static char dense[OBJECTS * 16], sparse[OBJECTS * 1032 + 4096];
static const void *addr( int layout, int id )
{
    if( !layout ) return dense + id * 16;
    return sparse + 4096 + (( id * 389 ) % OBJECTS ) * 1032 + ( id & 7 ) * 8;
}
/* Reference: a record per object id, same rules, no hashing. */
static struct { int live, seen, used; unsigned char hint, phase, small, corner; } ref[OBJECTS];
static unsigned ref_count, ref_spares, ref_expired; static unsigned char ref_order;
static unsigned seed = 197;
static unsigned rnd( void ) { return seed = seed * 1664525u + 1013904223u; }
static void reset_ref( void ) { memset( ref, 0, sizeof ref ); ref_count = 0; ref_order = 0; }
typedef struct { int seen, used; unsigned char hint, phase, small, corner; } view_t;
static view_t ref_query( int id, int now, int *tracked )
{
    if( !ref[id].live )
    {
        int track = 1;
        if( ref_count >= HLP_OCC_SIZE - HLP_OCC_SIZE / 8u )
        {
            for( int j = 0; j < OBJECTS; j++ )
                if( ref[j].live && now - ref[j].used > HLP_OCC_STALE ) { ref[j].live = 0; ref_count--; ref_expired++; }
            if( ref_count >= HLP_OCC_SIZE - HLP_OCC_SIZE / 8u ) { track = 0; ref_spares++; }
        }
        ref[id].seen = now; ref[id].hint = ref[id].phase = ref[id].small = 0;
        ref[id].corner = ref_order++ & 7u;
        if( track ) { ref[id].live = 1; ref_count++; }
        *tracked = track;
    }
    else *tracked = 1;
    ref[id].used = now;
    view_t v = { ref[id].seen, ref[id].used, ref[id].hint, ref[id].phase, ref[id].small, ref[id].corner };
    if( !*tracked ) ref[id].live = 0;
    return v;
}
static int run( int layout, view_t *log, int steps )
{
    memset( hlp_occ, 0, sizeof hlp_occ ); hlp_occ_world = NULL; reset_ref();
    world = &world_a; seed = 197; int n = 0;
    for( int frame = 1; frame <= steps; frame++ )
    {
        tr.realframecount = frame;
        if( frame == steps / 2 ) world = &world_b; /* level change */
        int queries = frame % 500 < 8 ? 80 : 20 + (int)( rnd() % 60 );
        /* Bursts of new objects fill the table; a working set recurs. */
        int base = ( frame / 40 ) * 37 % OBJECTS;
        for( int q = 0; q < queries; q++ )
        {
            int id = ( rnd() & 3 ) ? ( base + rnd() % 120 ) % OBJECTS : rnd() % OBJECTS;
            /* Every 500 frames a burst of ~640 distinct objects fills the table. */
            if( frame % 500 < 8 ) id = ( frame % 500 * 80 + q ) % OBJECTS;
            if( frame == steps / 2 && q == 0 ) reset_ref();
            hlp_occ_t *s = HLP_OccSlot( addr( layout, id ));
            int tracked;
            view_t r = ref_query( id, frame, &tracked );
            assert( s->seen == r.seen && s->used == r.used && s->corner == r.corner );
            assert( s->hint == r.hint && s->phase == r.phase && s->small == r.small );
            assert(( s == &hlp_occ_spare ) == !tracked );
            assert( hlp_occ_count == ref_count );
            /* What the renderer then writes back. */
            unsigned char h = rnd() % 15, p = rnd() % 14, sm = rnd() & 1;
            int seen = ( rnd() & 1 ) ? frame : s->seen;
            s->hint = h; s->phase = p; s->small = sm; s->seen = seen;
            if( tracked ) { ref[id].hint = h; ref[id].phase = p; ref[id].small = sm; ref[id].seen = seen; }
            log[n++] = (view_t){ seen, frame, h, p, sm, s->corner };
        }
        /* Every live record is still reachable by probing. */
        for( int id = 0; id < OBJECTS; id++ )
            if( ref[id].live )
            {
                unsigned i = HLP_OccHome( addr( layout, id ));
                while( hlp_occ[i].key && hlp_occ[i].key != addr( layout, id )) i = ( i + 1u ) & ( HLP_OCC_SIZE - 1u );
                assert( hlp_occ[i].key == addr( layout, id ));
            }
    }
    return n;
}
static view_t log_a[400000], log_b[400000];
int main( void )
{
    int na = run( 0, log_a, 4000 ), nb = run( 1, log_b, 4000 );
    assert( na == nb && !memcmp( log_a, log_b, sizeof( view_t ) * na ));
    assert( ref_expired && ref_spares ); /* the full-table paths ran */
    printf( "Occlusion records: %d queries (%u expired, %u untracked), identical at two layouts and to the reference\n", na, ref_expired, ref_spares );
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            (p / 'test.c').write_text(code)
            subprocess.run(['cc', '-std=c11', '-O2', '-fsanitize=address,undefined',
                            str(p / 'test.c'), '-o', str(p / 'test')], check=True)
            subprocess.run([str(p / 'test')], check=True,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})


if __name__ == '__main__':
    unittest.main()
