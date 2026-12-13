/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_RENDER_SLERP_H
#define HLP_RENDER_SLERP_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "render_math.h"
#include "memo_storage.h"
/* Client studio slerp: omega = acos(cosom) and sin(omega) depend on cosom
 * alone, and keyframe pairs repeat far more often than their fractions.
 * Same calls as the original (float acos, visual sine kernel); without
 * memo storage (memo_storage.h) both are computed every time. */
static inline void HLP_RenderSlerpAngle(float cosom, float *omega, float *sinom)
{
    if (!hlp_memo) {
        *omega = acosf(cosom);
        *sinom = hlp_render_sin(*omega);
        return;
    }
    uint32_t key;
    memcpy(&key, &cosom, sizeof key);
    uint32_t h = key ^ (key >> 16);
    h *= 0x7feb352du;
    __typeof__(hlp_memo->render_slerp[0]) *entry = &hlp_memo->render_slerp[(h ^ (h >> 15)) & (HLP_RENDER_SLERP_SLOTS - 1)];
    if (!entry->valid || entry->key != key) {
        entry->omega = acosf(cosom);
        entry->sine = hlp_render_sin(entry->omega);
        entry->key = key;
        entry->valid = 1;
    }
    *omega = entry->omega;
    *sinom = entry->sine;
}
/* Client studio AngleQuaternion results, keyed by all three angle bits.
 * Animation channels that hold a value across frames repeat them. NULL
 * without memo storage: the caller computes into its own output. */
static inline float *HLP_RenderQuatSlot(const float *angles, int *hit)
{
    *hit = 0;
    if (!hlp_memo) return NULL;
    uint32_t key[3];
    memcpy(key, __builtin_assume_aligned(angles, 4), sizeof key);
    uint32_t h = key[0] * 2654435761u ^ key[1] * 2246822519u ^ key[2] * 3266489917u;
    h ^= h >> 15;
    h *= 0x7feb352du;
    __typeof__(hlp_memo->render_quat[0]) *entry = &hlp_memo->render_quat[(h >> 22) & (HLP_RENDER_QUAT_SLOTS - 1)];
    *hit = entry->valid && entry->key[0] == key[0] && entry->key[1] == key[1] && entry->key[2] == key[2];
    if (!*hit) {
        memcpy(entry->key, key, sizeof key);
        entry->valid = 1;
    }
    return entry->q;
}
#endif
