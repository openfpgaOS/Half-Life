/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_MESH_LOD_H
#define HLP_MESH_LOD_H
#include <stdint.h>

/* Endpoints stay on their original rigid bone. UV/normal/material seams,
 * open boundaries and joints are pinned by the caller or reducer. */
typedef struct {
    float xyz[3], bind[3], normal[3];
    int16_t uv[2];
    uint16_t vertex, norm, mesh;
    uint8_t bone, normal_bone, locked;
} hlp_lod_vertex;
typedef struct { uint16_t v[3]; } hlp_lod_triangle;

/* In-place triangle reduction. Returns the compacted triangle count, or the
 * original count on allocation/size failure. Vertices are never modified.
 * Every collapsed source is within max_error of its retained endpoint, even
 * after chained collapses. No animation or collision data is changed. */
unsigned HLP_MeshReduce(const hlp_lod_vertex *vertices, unsigned nv,
    hlp_lod_triangle *triangles, unsigned nt, unsigned target, float max_error,
    uint16_t *remap);
#endif
