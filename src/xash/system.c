/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/platform.h"
#include "../../src/platform/platform.h"
#include <stdio.h>

double Platform_DoubleTime(void) { return (double)hlp_time_us() / 1000000.0; }
void Platform_Sleep(int ms) { if (ms > 0) hlp_sleep_ms((unsigned)ms); }
void Platform_ShellExecute(const char *path, const char *params)
{
    (void)params;
    Con_Printf("External applications are unavailable on Pocket: %s\n", path);
}
void Posix_Daemonize(void) {}
void Posix_SetupSigtermHandling(void) {}
int Posix_GetNetDeviceAddresses(uint64_t *addresses, int max)
{ (void)addresses; (void)max; return 0; }
platform_orientation_t Platform_GetDisplayOrientation(void) { return ORIENTATION_LANDSCAPE; }

int wai_getExecutablePath(char *out, int capacity, int *dirname_length)
{
    const char name[] = "/halflife.elf";
    const int size = sizeof(name) - 1;
    if (out && capacity >= size) memcpy(out, name, size);
    if (dirname_length) *dirname_length = 0;
    return size;
}
int wai_getModulePath(char *out, int capacity, int *dirname_length)
{ return wai_getExecutablePath(out, capacity, dirname_length); }
