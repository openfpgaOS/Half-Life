/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_STUDIO_LOD_DATA_H
#define HLP_STUDIO_LOD_DATA_H
#include <stddef.h>
#include "studio.h"

/* A render-only studio header and one compacted body part. Bones, animation,
 * hitboxes, entity state and the source header remain owned by the engine. */
typedef struct { studiohdr_t header; mstudiomodel_t model; } hlp_studio_lod_data;
hlp_studio_lod_data *HLP_StudioLODCreate(const studiohdr_t *source,
    const mstudiomodel_t *part, float error, unsigned divisor, size_t budget);
void HLP_StudioLODDestroy(hlp_studio_lod_data *data);
#endif
