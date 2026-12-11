/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by the GPU-only gl_studio.c overlay. Desktop-sized fixed arrays
 * consume 2.3 MiB even in an empty scene. Grow scratch for the actual model,
 * preserving the upstream source-vertex limit and the 16-bit draw indices.
 * GPU commands own copies of submitted vertices, so mesh scratch can be
 * reused as soon as GL_DrawRangeElements returns, without a GPU fence.
 */
extern void *hlp_zone_pool_malloc(size_t, const char *);
extern void hlp_zone_free(void *);
extern void HLP_RendererMemoryShort(const char *, unsigned);
static void *hlp_studio_source, *hlp_studio_arrays;
static unsigned hlp_studio_source_capacity, hlp_studio_vertex_capacity;
static unsigned hlp_studio_element_capacity;
static unsigned hlp_studio_command_vertices,hlp_studio_command_elements;
/* Immutable command streams are validated once. Four ways prevent the
 * adjacent meshes of a character from evicting one another every draw. */
static struct {
    const void *header;
    const short *commands;
    unsigned length,vertices,elements,age;
} hlp_studio_commands[256];
static unsigned hlp_studio_commands_age;
/* Caches keyed like these streams (pocket_studio_debris.inc) go with them. */
static void (*hlp_studio_commands_reset)(void);
void HLP_GL_InvalidateStudioCommands(void)
{
    memset(hlp_studio_commands,0,sizeof hlp_studio_commands);
    hlp_studio_commands_age=0;
    if(hlp_studio_commands_reset)hlp_studio_commands_reset();
}
extern int HLP_GL_DrawStudio(const short *,unsigned,unsigned,unsigned short *,
    const float *,unsigned,const float *,unsigned,float,float,float);
extern int HLP_GL_DrawStudioChrome(const short *,unsigned,unsigned,unsigned short *,
    const float *,unsigned,const float *,unsigned,const float *,float,float,float);

void HLP_GL_ReleaseStudioScratch(void)
{
    HLP_GL_InvalidateStudioCommands();
    hlp_zone_free(hlp_studio_source);
    hlp_zone_free(hlp_studio_arrays);
    hlp_studio_source = hlp_studio_arrays = NULL;
    hlp_studio_source_capacity = hlp_studio_vertex_capacity = hlp_studio_element_capacity = 0;
    g_studio.verts = g_studio.norms = g_studio.lightvalues = g_studio.arrayverts = NULL;
    g_studio.chrome = g_studio.arraycoord = NULL;
    g_studio.normaltable = NULL;
    g_studio.lightpos = NULL;
    g_studio.arraycolor = NULL;
    g_studio.arrayelems = NULL;
}

static qboolean HLP_StudioSourceScratch(void)
{
    if(!m_pSubModel || m_pSubModel->numverts < 0 || m_pSubModel->numnorms < 0 ||
       m_pSubModel->numverts > MAXSTUDIOVERTS || m_pSubModel->numnorms > MAXSTUDIOVERTS ||
       m_pSubModel->nummesh < 0 || m_pSubModel->nummesh > MAXSTUDIOMESHES) {
        gEngfuncs.Host_Error("Pocket studio: invalid submodel dimensions\n");
        return false;
    }
    unsigned count = Q_max(m_pSubModel->numverts, m_pSubModel->numnorms);
    if(count <= hlp_studio_source_capacity) return true;
    count = (count + 255u) & ~255u;
    hlp_zone_free(hlp_studio_source);
    hlp_studio_source = hlp_zone_pool_malloc(count *
        (3 * sizeof(vec3_t) + sizeof(vec2_t) + sizeof(int) + MAX_LOCALLIGHTS * sizeof(vec4_t)),
        "Pocket GPU");
    hlp_studio_source_capacity = 0;
    if(!hlp_studio_source) {
        /* Skip this model's draw instead of ending the game; retried later. */
        HLP_RendererMemoryShort("studio model scratch", count);
        return false;
    }
    byte *p = hlp_studio_source;
#define HLP_STUDIO_ARRAY(field) do { g_studio.field = (void *)p; p += count * sizeof(*g_studio.field); } while(0)
    HLP_STUDIO_ARRAY(verts);
    HLP_STUDIO_ARRAY(norms);
    HLP_STUDIO_ARRAY(lightvalues);
    HLP_STUDIO_ARRAY(chrome);
    HLP_STUDIO_ARRAY(normaltable);
    HLP_STUDIO_ARRAY(lightpos);
#undef HLP_STUDIO_ARRAY
    hlp_studio_source_capacity = count;
    return true;
}

static qboolean HLP_StudioArrayScratch(const short *commands)
{
    unsigned vertices = 0, elements = 0;
    int reason = 0, count = 0;
    const byte *end = (const byte *)m_pStudioHeader + m_pStudioHeader->length;
    unsigned bucket=(((uintptr_t)commands>>3)*2654435761u)&63u;
    unsigned best=bucket*4;
    for(unsigned i=best;i<bucket*4+4;i++){
        if(hlp_studio_commands[i].commands==commands &&
           hlp_studio_commands[i].header==m_pStudioHeader &&
           hlp_studio_commands[i].length==(unsigned)m_pStudioHeader->length){
            vertices=hlp_studio_commands[i].vertices;
            elements=hlp_studio_commands[i].elements;
            best=i;
            goto counted;
        }
        if(!hlp_studio_commands[i].commands ||
           hlp_studio_commands[i].age<hlp_studio_commands[best].age)best=i;
    }
    /* One count per strip/fan, not a second walk over its vertices. Check
     * stream bounds before allocating; a malformed count cannot overflow
     * either the scratch arrays or GL_UNSIGNED_SHORT indices. */
    for(const short *p = commands;;) {
        if((const byte *)p < (const byte *)m_pStudioHeader ||
           (const byte *)p + sizeof(*p) > end) { reason=1; goto invalid; }
        int n = *p++;
        if(!n) break;
        if(n < 0) n = -n;
        count=n;
        if(n < 3 || vertices + n > 65536u ||
           (size_t)(end - (const byte *)p) / (4 * sizeof(*p)) < (unsigned)n) { reason=2; goto invalid; }
        vertices += n;
        elements += 3u * (n - 2);
        p += 4 * n;
    }
    hlp_studio_commands[best].commands=commands;
    hlp_studio_commands[best].header=m_pStudioHeader;
    hlp_studio_commands[best].length=m_pStudioHeader->length;
    hlp_studio_commands[best].vertices=vertices;
    hlp_studio_commands[best].elements=elements;
counted:
    hlp_studio_commands[best].age=++hlp_studio_commands_age;
    hlp_studio_command_vertices=vertices;hlp_studio_command_elements=elements;
    if(vertices <= hlp_studio_vertex_capacity && elements <= hlp_studio_element_capacity) return true;
    vertices = (vertices + 255u) & ~255u;
    elements = (elements + 255u) & ~255u;
    vertices = Q_max(vertices, hlp_studio_vertex_capacity);
    elements = Q_max(elements, hlp_studio_element_capacity);
    hlp_zone_free(hlp_studio_arrays);
    hlp_studio_arrays = hlp_zone_pool_malloc(vertices *
        (sizeof(vec3_t) + sizeof(vec2_t) + 4) + elements * sizeof(unsigned short), "Pocket GPU");
    hlp_studio_vertex_capacity = hlp_studio_element_capacity = 0;
    if(!hlp_studio_arrays) {
        HLP_RendererMemoryShort("studio draw scratch", vertices);
        return false;
    }
    byte *p = hlp_studio_arrays;
    g_studio.arrayverts = (void *)p; p += vertices * sizeof(vec3_t);
    g_studio.arraycoord = (void *)p; p += vertices * sizeof(vec2_t);
    g_studio.arraycolor = (void *)p; p += vertices * 4;
    g_studio.arrayelems = (void *)p;
    hlp_studio_vertex_capacity = vertices;
    hlp_studio_element_capacity = elements;
    return true;
invalid:
    gEngfuncs.Host_Error("Pocket studio: invalid triangle stream (length=%d offset=%u vertices=%u count=%d check=%d)\n",
        m_pStudioHeader->length, (unsigned)((const byte *)commands-(const byte *)m_pStudioHeader), vertices,count,reason);
    return false;
}
