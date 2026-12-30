/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POCKET_GL_H
#define HLP_POCKET_GL_H
#include "gl_local.h"
#define Com_Printf gEngfuncs.Con_Printf
#define Cvar_Get(name, value, flags) gEngfuncs.Cvar_Get(name, value, flags, "Pocket GPU renderer")
#ifndef GL_MAX_TEXTURE_UNITS
#define GL_MAX_TEXTURE_UNITS GL_MAX_TEXTURE_UNITS_ARB
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 GL_TEXTURE0_ARB
#endif
#ifndef GL_TEXTURE1
#define GL_TEXTURE1 GL_TEXTURE1_ARB
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812f
#endif
int HLP_GL_Init(void *size);
int HLP_GL_SetMode(int width, int height);
void HLP_GL_EndFrame(void);
void HLP_GL_Shutdown(void);
void *HLP_GL_GetProcAddress(const char *name);
#endif
