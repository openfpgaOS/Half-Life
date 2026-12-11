/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Included only by r_trialias.c, where the projection state is owned. */
#ifndef HLP_POCKET_VERTICES_H
#define HLP_POCKET_VERTICES_H
#include <stdint.h>
#include <string.h>
CVAR_DEFINE_AUTO(sw_pocket_vertices, "1", FCVAR_ARCHIVE, "Reuse identical model vertex transforms");
typedef struct {
    uint32_t key[3], generation;
    finalvert_t projected;
} hlp_vertex_entry;
static hlp_vertex_entry hlp_vertices[512];
static uint32_t hlp_vertex_generation;

void HLP_VertexCache_Init(void)
{
    gEngfuncs.Cvar_RegisterVariable(&sw_pocket_vertices);
}
static void hlp_vertex_new_transform(void)
{
    if (++hlp_vertex_generation == 0) {
        memset(hlp_vertices, 0, sizeof(hlp_vertices));
        ++hlp_vertex_generation;
    }
}
static hlp_vertex_entry *hlp_vertex_find(float x, float y, float z)
{
    union { float f; uint32_t u; } a = {x}, b = {y}, c = {z};
    uint32_t h = a.u * 0x9e3779b1u ^ b.u * 0x85ebca6bu ^ c.u;
    hlp_vertex_entry *entry = &hlp_vertices[(h ^ (h >> 16)) & 511];
    if (entry->key[0] != a.u || entry->key[1] != b.u || entry->key[2] != c.u) {
        entry->generation = 0;
        entry->key[0] = a.u; entry->key[1] = b.u; entry->key[2] = c.u;
    }
    return entry;
}
#endif
