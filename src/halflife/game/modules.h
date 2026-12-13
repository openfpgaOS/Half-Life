/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_MODULES_H
#define HLP_MODULES_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The caller casts the result to the exact HLSDK interface signature.
 * Symbol names are the original DLL exports; addresses refer to statically
 * linked, independently namespaced client/server implementations. */
typedef void (*hlp_symbol)(void);
typedef struct { const char *name; hlp_symbol address; } hlp_export;
typedef struct { const hlp_export *exports; size_t count; } hlp_module;
extern const hlp_module hlp_server_module;
extern const hlp_module hlp_client_module;
hlp_symbol hlp_module_find(const hlp_module *module, const char *name);
const char *hlp_module_name(const hlp_module *module, hlp_symbol address);

#ifdef __cplusplus
}
#endif
#endif
