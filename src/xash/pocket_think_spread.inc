/* SPDX-License-Identifier: GPL-3.0-or-later
 * Monsters think every 100 ms. The game gives each its own moment, but the
 * engine runs at most one think per entity and frame and moves one that is
 * overdue to the start of the frame: after a single frame longer than 100 ms
 * every monster thinks in the same frame, and from then on always. A dozen of
 * them then cost 50 ms more in every second or third frame and nothing in
 * those between, and the next frame longer than 100 ms comes sooner.
 *
 * A frame that already did its share of monster work leaves the next monster
 * to the following frame. It keeps its deadline and cannot be left again, so
 * a think is at most one frame late, and it stays on its new moment after.
 * The share is the recent mean plus a quarter: the work done per second does
 * not change, only its distribution. Work is counted in walking steps, not in
 * time, so a run repeats exactly. */
#define HLP_THINK_BASE 8u      /* one think without a step, about 0.7 ms */
#define HLP_THINK_FLOOR 48u    /* a share is never smaller, about 4 ms */
unsigned hlp_think_steps;      /* counted by SV_MoveStep */
static struct {
    unsigned frame,work,mean16; /* mean of the work per frame, times 16 */
    unsigned short left[1024];       /* frame in which a monster was left */
    unsigned left_total;
} hlp_spread;
static int HLP_ThinkLater(unsigned entity,unsigned frame,int enabled)
{
    hlp_spread.work+=hlp_think_steps;hlp_think_steps=0;
    if(hlp_spread.frame!=frame){
        unsigned quiet=frame-hlp_spread.frame;
        hlp_spread.mean16+=hlp_spread.work-hlp_spread.mean16/16;
        /* Frames without a monster think count as well. */
        if(quiet>64)hlp_spread.mean16=0;
        else while(--quiet)hlp_spread.mean16-=hlp_spread.mean16/16;
        hlp_spread.frame=frame;hlp_spread.work=0;
    }
    unsigned share=hlp_spread.mean16/16;share+=share/4;
    if(share<HLP_THINK_FLOOR)share=HLP_THINK_FLOOR;
    unsigned short *left=&hlp_spread.left[entity&1023];
    if(enabled&&hlp_spread.work>=share&&*left!=(unsigned short)(frame-1)){
        *left=(unsigned short)frame;hlp_spread.left_total++;
        return 1;
    }
    hlp_spread.work+=HLP_THINK_BASE;
    return 0;
}
