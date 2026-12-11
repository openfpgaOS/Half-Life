/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_RENDER_GPU_H
#define HLP_RENDER_GPU_H
struct espan_s;
void HLP_GPU_Init(void);
void HLP_GPU_Sync(void);
void HLP_GPU_CacheWrite(void);
int HLP_GPU_DrawWorld(struct espan_s *spans);
#endif
