/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/platform.h"
#include "client.h"
#include "vid_common.h"
#include "../../src/platform/platform.h"
#include "modules.h"

#if HLP_GPU_RENDERER
extern const hlp_module hlp_renderer_module;
static void *renderer_function(const char *name)
{ return (void *)hlp_module_find(&hlp_renderer_module, name); }
#endif

extern unsigned hlp_engine_frames, hlp_engine_frame_limit;
void hlp_diagnostics_frame(void);
static vidmode_t pocket_mode = {"320 x 240", HLP_WIDTH, HLP_HEIGHT};

void HLP_PocketDrawPerformance(int height)
{
#if HLP_GPU_RENDERER
    extern const char *HLP_ProfileLine(unsigned);
    static const char *(*line)(unsigned);
    if(!line)line=renderer_function("HLP_GL_PerformanceLine");
    if(!line)return;
    const char *first=line(0);
    if(!first)return;
    const byte color[4]={255,255,255,255};
    for(unsigned i=0;i<11;i++){
        const char *text=i==0?first:i<2?line(i):i<6?HLP_ProfileLine(i-2):i<9?line(i-4):i==9?HLP_ProfileLine(4):line(5);
        if(text)Con_DrawString(4,height+10*i,text,color);
    }
#else
    (void)height;
#endif
}

/* Renderer cache/pressure counters (HLP_GL_PressureStats), zero if absent. */
void HLP_PocketPressureStats(unsigned out[13])
{
    for(unsigned i=0;i<13;i++)out[i]=0;
#if HLP_GPU_RENDERER
    static void (*stats)(unsigned *);
    if(!stats)stats=renderer_function("HLP_GL_PressureStats");
    if(stats)stats(out);
#endif
}

void HLP_PocketReleaseWorldCaches(void)
{
#if HLP_GPU_RENDERER
    void (*release)(void) = renderer_function("HLP_GL_ReleaseLevel");
    if (release) release();
#endif
}

qboolean R_Init_Video(ref_graphic_apis_t type)
{
#if HLP_GPU_RENDERER
    if (type != REF_GL) return false;
    int (*init)(void *) = renderer_function("HLP_GL_Init");
    if (!init || !init(NULL)) return false;
    VID_SetMode();
    void (*extensions)(void) = renderer_function("GL_InitExtensions");
    if (!extensions) return false;
    extensions();
    glw_state.software = false;
#else
    if (type != REF_SOFTWARE) return false;
    glw_state.software = true;
#endif
    host.renderinfo_changed = false;
    return VID_SetMode();
}
void R_Free_Video(void)
{
#if HLP_GPU_RENDERER
    void (*shutdown)(void) = renderer_function("HLP_GL_Shutdown");
    if (shutdown) shutdown();
#endif
}
qboolean VID_SetMode(void)
{
    R_SaveVideoMode(HLP_WIDTH, HLP_HEIGHT, HLP_WIDTH, HLP_HEIGHT, false);
    return true;
}
rserr_t R_ChangeDisplaySettings(int width, int height, window_mode_t mode)
{
    (void)width; (void)height; (void)mode;
    VID_SetMode();
    return rserr_ok;
}
int R_MaxVideoModes(void) { return 1; }
vidmode_t *R_GetVideoMode(int n) { return n == 0 ? &pocket_mode : NULL; }
void *GL_GetProcAddress(const char *name)
{
#if HLP_GPU_RENDERER
    void *(*resolve)(const char *) = renderer_function("HLP_GL_GetProcAddress");
    return resolve ? resolve(name) : NULL;
#else
    (void)name; return NULL;
#endif
}
void GL_UpdateSwapInterval(void) {}
int GL_SetAttribute(int attr, int value) { (void)attr; (void)value; return 0; }
int GL_GetAttribute(int attr, int *value)
{
    if (!value) return -1;
    switch (attr) {
    case REF_GL_RED_SIZE: case REF_GL_BLUE_SIZE: *value=5; break;
    case REF_GL_GREEN_SIZE: *value=6; break;
    case REF_GL_DEPTH_SIZE: *value=16; break;
    case REF_GL_DOUBLEBUFFER: *value=1; break;
    default: *value=0; break;
    }
    return 0;
}
void GL_SwapBuffers(void)
{
#if HLP_GPU_RENDERER
    void (*present)(void) = renderer_function("HLP_GL_EndFrame");
    if (present) present();
    ++hlp_engine_frames;
    hlp_diagnostics_frame();
    if (hlp_engine_frame_limit && hlp_engine_frames == hlp_engine_frame_limit)
        Cbuf_AddText("quit\n");
#endif
}
void *SW_LockBuffer(void) { return hlp_video_lock(); }
void SW_UnlockBuffer(void)
{
    hlp_video_present();
    ++hlp_engine_frames;
    hlp_diagnostics_frame();
    if (hlp_engine_frame_limit && hlp_engine_frames == hlp_engine_frame_limit)
        Cbuf_AddText("quit\n");
}
qboolean SW_CreateBuffer(int width, int height, uint *stride, uint *bpp, uint *r, uint *g, uint *b)
{
    if (width != HLP_WIDTH || height != HLP_HEIGHT) return false;
    *stride = HLP_WIDTH;
    *bpp = 2;
    *r = 0xf800; *g = 0x07e0; *b = 0x001f;
    return true;
}
void Platform_Minimize_f(void) {}
ref_window_type_t R_GetWindowHandle(void **handle, ref_window_type_t type)
{ (void)type; if (handle) *handle = NULL; return REF_WINDOW_TYPE_NULL; }
void VID_Info_f(void) { Con_Printf("Pocket 320x240 RGB565 renderer: %s\n", DEFAULT_ACCELERATED_RENDERER); }
