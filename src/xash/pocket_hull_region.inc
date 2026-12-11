/* SPDX-License-Identifier: GPL-3.0-or-later
 * A walking monster asks for dozens of short traces around one place, each
 * from the root of the world's collision tree. For a box around such a trace
 * this remembers the deepest node whose subtree holds the whole box: every
 * plane above it has the box, so every point of a trace inside it, on one
 * side, and the upstream loop would step down to that node without computing
 * anything else. Traces start there; results are bit for bit the same.
 * Only the world's hulls, which do not change during a map, are remembered. */
#define HLP_REGION_HULLS 4u
#define HLP_REGION_GAP 0.05f /* units from a plane; rounding is below 0.01 */
static const hull_t *hlp_region_world;
static struct { float lo[3],hi[3]; int root; } hlp_regions[HLP_REGION_HULLS][2];
static unsigned char hlp_region_last[HLP_REGION_HULLS];
/* Hulls whose every node from firstclipnode up to the highest child index
 * reachable that way (an upward scan: BSP children follow their parents)
 * has a plane with a finite distance and normal components within 2: the
 * walk may compare plane values with distances directly (HLP_ExactHull16).
 * A child below firstclipnode, or past 32767, leaves the hull unverified. */
static unsigned char hlp_region_checked[HLP_REGION_HULLS];
/* Counts resets: caches of roots elsewhere (pocket_tent_trace.inc) start over. */
static unsigned hlp_region_generation;
static int hlp_region_verify(const hull_t *hull)
{
    if(!hull->planes||!hull->clipnodes16||hull->firstclipnode<0||hull->firstclipnode>=hull->lastclipnode)return 0;
    int end=hull->firstclipnode;
    for(int n=hull->firstclipnode;n<=end;n++){
        const mplane_t *p=hull->planes+hull->clipnodes16[n].planenum;
        if(!(fabsf(p->dist)<=1e30f)||!(fabsf(p->normal[0])<=2.0f)||!(fabsf(p->normal[1])<=2.0f)||!(fabsf(p->normal[2])<=2.0f))return 0;
        for(unsigned j=0;j<2;j++){
            int c=hull->clipnodes16[n].children[j];
            if(c<0)continue;
            if(c<hull->firstclipnode)return 0;
            if(c>end)end=c;
        }
    }
    return 1;
}
void HLP_RegionReset(const hull_t *hulls)
{
    hlp_region_world=world.version==QBSP2_VERSION?NULL:hulls;
    hlp_region_generation++;

    for(unsigned i=0;i<HLP_REGION_HULLS;i++){
        for(unsigned j=0;j<2;j++){hlp_regions[i][j].lo[0]=1;hlp_regions[i][j].hi[0]=0;}
        hlp_region_checked[i]=hlp_region_world&&hlp_region_verify(hlp_region_world+i);
    }
}
static int hlp_region_descend(const hull_t *hull,const float *lo,const float *hi)
{
    int num=hull->firstclipnode;
    while(num>=0){
        const mplane_t *p=hull->planes+hull->clipnodes16[num].planenum;
        float a,b;
        if(p->type<3){a=lo[p->type];b=hi[p->type];}
        else{
            a=b=0;
            for(unsigned k=0;k<3;k++){
                float n=p->normal[k],x=n*lo[k],y=n*hi[k];
                if(n<0){a+=y;b+=x;}else{a+=x;b+=y;}
            }
        }
        if(a-p->dist>HLP_REGION_GAP)num=hull->clipnodes16[num].children[0];
        else if(b-p->dist<-HLP_REGION_GAP)num=hull->clipnodes16[num].children[1];
        else break;
    }
    return num;
}
static inline int hlp_region_holds(unsigned hull,unsigned at,const float *p)
{
    const float *lo=hlp_regions[hull][at].lo,*hi=hlp_regions[hull][at].hi;
    return p[0]>=lo[0]&&p[0]<=hi[0]&&p[1]>=lo[1]&&p[1]<=hi[1]&&p[2]>=lo[2]&&p[2]<=hi[2];
}
/* The node to start from for anything between a and b; build: remember the
 * surroundings if the box is small enough to be one of many. */
static int hlp_region_root_k(const hull_t *hull,size_t k,const float *a,const float *b,int build)
{
    unsigned last=hlp_region_last[k];
    if(hlp_region_holds(k,last,a)&&hlp_region_holds(k,last,b))return hlp_regions[k][last].root;
    last^=1;
    if(hlp_region_holds(k,last,a)&&hlp_region_holds(k,last,b)){hlp_region_last[k]=last;return hlp_regions[k][last].root;}
    if(!build||!(fabsf(a[0]-b[0])<=96)||!(fabsf(a[1]-b[1])<=96)||!(fabsf(a[2]-b[2])<=96))return hull->firstclipnode;
    static const float reach[3]={24,24,20};
    float *lo=hlp_regions[k][last].lo,*hi=hlp_regions[k][last].hi;
    for(unsigned i=0;i<3;i++){
        lo[i]=(a[i]<b[i]?a[i]:b[i])-reach[i];hi[i]=(a[i]<b[i]?b[i]:a[i])+reach[i];
    }
    hlp_region_last[k]=last;
    return hlp_regions[k][last].root=hlp_region_descend(hull,lo,hi);
}
static int hlp_region_root(const hull_t *hull,const float *a,const float *b,int build)
{
    size_t k=((uintptr_t)hull-(uintptr_t)hlp_region_world)/sizeof *hull;
    if(!hlp_region_world||k>=HLP_REGION_HULLS)return hull->firstclipnode;
    return hlp_region_root_k(hull,k,a,b,build);
}
/* Contents of a point of the world if its surroundings are known: 1. */
int HLP_RegionContents(const hull_t *hull,const float *p,int *contents)
{
    int num=hlp_region_root(hull,p,p,0);
    if(num==hull->firstclipnode)return 0;
    while(num>=0){
        const mplane_t *plane=hull->planes+hull->clipnodes16[num].planenum;
        num=hull->clipnodes16[num].children[PlaneDiff(p,plane)<0];
    }
    *contents=num;
    return 1;
}
void HLP_RegionPrepare(const hull_t *hull,const float *lo,const float *hi)
{
    if(hull->planes&&hull->firstclipnode<hull->lastclipnode)(void)hlp_region_root(hull,lo,hi,1);
}
