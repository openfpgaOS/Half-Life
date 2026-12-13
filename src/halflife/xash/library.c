/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "library.h"
#include "modules.h"

extern const hlp_module hlp_filesystem_module, hlp_renderer_module, hlp_menu_module;

void *COM_LoadLibrary(const char *name, int ordinals, qboolean direct)
{
    (void)ordinals; (void)direct;
    if (!name) return NULL;
    const char *base = COM_FileWithoutPath(name);
    const hlp_module *module = NULL;
    if (!strncmp(base, "filesystem_stdio", 16)) module = &hlp_filesystem_module;
    else if (!strncmp(base, "ref_soft", 8) || !strcmp(base, "ref_gl")) module = &hlp_renderer_module;
    else if (!strncmp(base, "client", 6)) module = &hlp_client_module;
    else if (!strcmp(base, "server") || !strcmp(base, "hl") || !strncmp(base, "hl.", 3) || !strncmp(base, "hl_", 3)) module = &hlp_server_module;
    else if (!strncmp(base, "menu", 4)) module = &hlp_menu_module;
    if (module) Con_Printf("HLP_MODULE: %s (%u exports)\n", name, (unsigned)module->count);
    else {
        Con_Printf("HLP_LIBRARY_MISSING: %s\n", name);
        COM_PushLibraryError("Library is not linked into the Pocket build");
    }
    return (void *)module;
}
void COM_FreeLibrary(void *handle) { (void)handle; }
void *COM_GetProcAddress(void *handle, const char *name)
{ return (void *)hlp_module_find(handle, name); }
void *COM_FunctionFromName(void *handle, const char *name)
{ return COM_GetProcAddress(handle, name); }
const char *COM_NameForFunction(void *handle, void *address)
{ return hlp_module_name(handle, (hlp_symbol)address); }
void *COM_GetProcAddressFromDependency(void *handle, const char *dependency, const char *name)
{ (void)handle; (void)dependency; (void)name; return NULL; }
