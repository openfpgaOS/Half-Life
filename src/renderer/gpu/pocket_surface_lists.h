/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_SURFACE_LISTS_H
#define HLP_SURFACE_LISTS_H
#include <stddef.h>
#include <string.h>
/* All writers already register their texture/page in a separate-pass range.
 * After a pass has consumed and cleared its heads there is nothing to clear.
 * A skipped pass retains its range so the next world clears its stale heads. */
static inline void HLP_ClearSurfaceRange(void *base,size_t item,int first,int last)
{
    if(last>=first&&last>=0)memset((char *)base+(size_t)first*item,0,(size_t)(last-first+1)*item);
}
#endif
