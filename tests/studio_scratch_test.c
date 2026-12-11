/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
typedef unsigned char byte, GLubyte;
typedef float vec2_t[2], vec3_t[3], vec4_t[4];
typedef int qboolean;
#define true 1
#define false 0
#define MAXSTUDIOVERTS 16384
#define MAXSTUDIOMESHES 256
#define MAX_LOCALLIGHTS 4
#define Q_max(a,b) ((a) > (b) ? (a) : (b))
static struct { int numverts, numnorms, nummesh; } model, *m_pSubModel = &model;
static struct { int length; } *m_pStudioHeader;
static struct {
    vec3_t *verts, *norms, *lightvalues, *arrayverts;
    vec2_t *chrome, *arraycoord;
    int *normaltable;
    vec4_t (*lightpos)[MAX_LOCALLIGHTS];
    GLubyte (*arraycolor)[4];
    unsigned short *arrayelems;
} g_studio;
static int errors, allocations;
static void host_error(const char *format, ...) { (void)format; errors++; }
static struct { void (*Host_Error)(const char *, ...); } gEngfuncs = {host_error};
void *hlp_zone_pool_malloc(size_t bytes, const char *pool)
{
    assert(!strcmp(pool, "Pocket GPU"));
    void *memory = malloc(bytes);
    assert(memory); allocations++;
    return memory;
}
void hlp_zone_free(void *memory) { if(memory) allocations--; free(memory); }
void HLP_RendererMemoryShort(const char *what, unsigned amount) { (void)what; (void)amount; }
#include "pocket_studio_scratch.inc"

static short *stream(unsigned length)
{
    HLP_GL_InvalidateStudioCommands();
    free(m_pStudioHeader);
    m_pStudioHeader = calloc(1, sizeof(*m_pStudioHeader) + length * sizeof(short));
    assert(m_pStudioHeader);
    m_pStudioHeader->length = sizeof(*m_pStudioHeader) + length * sizeof(short);
    return (short *)(m_pStudioHeader + 1);
}

int main(void)
{
    model.numverts = 300; model.numnorms = 600; model.nummesh = 4;
    assert(HLP_StudioSourceScratch());
    assert(hlp_studio_source_capacity == 768 && allocations == 1);
    for(unsigned i=0; i<768; i++) {
        for(unsigned j=0;j<3;j++) {
            g_studio.verts[i][j] = 1;
            g_studio.norms[i][j] = 2;
            g_studio.lightvalues[i][j] = 3;
        }
        g_studio.chrome[i][0] = 4; g_studio.chrome[i][1] = 5;
        g_studio.normaltable[i] = 6;
        for(unsigned j=0;j<4;j++) for(unsigned k=0;k<4;k++) g_studio.lightpos[i][j][k] = 7;
    }
    for(unsigned i=0;i<768;i++) assert(g_studio.verts[i][0]==1 && g_studio.norms[i][2]==2 &&
        g_studio.lightvalues[i][0]==3 && g_studio.chrome[i][1]==5 && g_studio.normaltable[i]==6);
    void *previous = hlp_studio_source;
    model.numverts = 25; model.numnorms = 20;
    assert(HLP_StudioSourceScratch() && previous == hlp_studio_source);
    model.numverts = MAXSTUDIOVERTS;
    assert(HLP_StudioSourceScratch() && hlp_studio_source_capacity == MAXSTUDIOVERTS);
    model.numverts++;
    assert(!HLP_StudioSourceScratch() && errors == 1);
    model.numverts = 1;

    short *p = stream(1 + 4*3 + 1 + 4*7 + 1);
    p[0] = 3; p[13] = -7;
    assert(HLP_StudioArrayScratch(p));
    assert(hlp_studio_vertex_capacity == 256 && hlp_studio_element_capacity == 256);
    previous = hlp_studio_arrays;
    assert(HLP_StudioArrayScratch(p) && previous == hlp_studio_arrays);
    assert(hlp_studio_command_vertices==10 && hlp_studio_command_elements==18);
    /* A reclaimed model can reuse both the address and length. Explicit
     * lifecycle invalidation must force validation of its replacement. */
    HLP_GL_InvalidateStudioCommands();
    p[0]=2;
    assert(!HLP_StudioArrayScratch(p) && errors==2);
    errors--;p[0]=3;
    assert(HLP_StudioArrayScratch(p));
    /* Four large strips fill every representable unsigned-short vertex. */
    p = stream(4*(1 + 4*16384) + 1);
    for(unsigned j=0;j<4;j++) p[j*(1 + 4*16384)] = 16384;
    assert(HLP_StudioArrayScratch(p) && hlp_studio_vertex_capacity == 65536);
    for(unsigned i=0;i<hlp_studio_vertex_capacity;i++) {
        memset(g_studio.arrayverts[i], 1, sizeof(vec3_t));
        memset(g_studio.arraycoord[i], 2, sizeof(vec2_t));
        memset(g_studio.arraycolor[i], 3, 4);
    }
    for(unsigned i=0;i<hlp_studio_element_capacity;i++) g_studio.arrayelems[i] = i;
    assert(g_studio.arraycolor[65535][3] == 3);
    p = stream(2); p[0] = 3;
    assert(!HLP_StudioArrayScratch(p) && errors == 2); /* truncated command */
    p = stream(10); p[0] = 2;
    assert(!HLP_StudioArrayScratch(p) && errors == 3); /* incomplete triangle */
    p = stream(4*(1 + 4*16384) + 1 + 4*3 + 1);
    for(unsigned j=0;j<4;j++) p[j*(1 + 4*16384)] = 16384;
    p[4*(1 + 4*16384)] = 3;
    assert(!HLP_StudioArrayScratch(p) && errors == 4); /* index overflow */
    HLP_GL_ReleaseStudioScratch();
    HLP_GL_ReleaseStudioScratch();
    assert(!allocations && !g_studio.verts && !g_studio.arrayelems);
    free(m_pStudioHeader);
    puts("studio scratch: sizes, reuse, array bounds and malformed streams passed");
    return 0;
}
