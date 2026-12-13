/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_LOD_ALLOC_H
#define HLP_LOD_ALLOC_H
#ifdef __OPENFPGAOS__
/* Load-time reduction scratch must return to the game's shared page arena.
 * libc's separate heap can retain those large temporary buffers, starving
 * world geometry caches even after the reducer frees every allocation. */
extern void *hlp_zone_pool_malloc(size_t,const char *);
extern void hlp_zone_free(void *);
static void *hlp_lod_calloc(size_t count,size_t size)
{
    if(size&&count>SIZE_MAX/size)return NULL;
    size_t bytes=count*size;
    void *p=hlp_zone_pool_malloc(bytes,"Pocket GPU cache");
    if(p)memset(p,0,bytes);
    return p;
}
#define malloc(n) hlp_zone_pool_malloc((n),"Pocket GPU cache")
#define calloc(n,s) hlp_lod_calloc((n),(s))
#define free(p) hlp_zone_free(p)
#endif
#endif
