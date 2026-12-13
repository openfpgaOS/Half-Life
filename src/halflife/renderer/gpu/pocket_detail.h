/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POCKET_DETAIL_H
#define HLP_POCKET_DETAIL_H
/* Pocket detail trade-offs; see pocket_detail.c. kind: 0 studio, 2 brush. */
void HLP_DetailInit( void );
void HLP_DetailStats( void );
int HLP_OccludedBox( const void *key, const float *mins, const float *maxs, int kind );
int HLP_OccludedSegment( const void *key, const float *a, const float *b );
int HLP_BeamSegments( const float *source, const float *delta, int segments );
#endif
