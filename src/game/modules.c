/* SPDX-License-Identifier: Apache-2.0 */
#include "modules.h"
#include <string.h>

hlp_symbol hlp_module_find(const hlp_module *module, const char *name)
{
    if (!module || !name) return NULL;
    size_t low = 0, high = module->count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int order = strcmp(name, module->exports[middle].name);
        if (!order) return module->exports[middle].address;
        if (order < 0) high = middle;
        else low = middle + 1;
    }
    return NULL;
}

const char *hlp_module_name(const hlp_module *module, hlp_symbol address)
{
    if (!module || !address) return NULL;
    for (size_t i = 0; i < module->count; ++i)
        if (module->exports[i].address == address) return module->exports[i].name;
    return NULL;
}
