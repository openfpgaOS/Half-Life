/* SPDX-License-Identifier: Apache-2.0 */
/* Exercise the real, unmodified game modules with narrowly scoped engine
 * callbacks. This checks the static-link ABI; it does not emulate an engine. */
#include "modules.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef float vec_t;
typedef float vec3_t[3];
struct delta_s;
struct entity_state_s;
struct playermove_s;
struct clientdata_s;
struct weapon_data_s;
struct usercmd_s;
struct netadr_s;
struct event_args_s;
struct con_nprint_s;
struct screenfade_s;
struct tagPOINT;
#include "const.h"
#include "progdefs.h"
#include "edict.h"
#include "eiface.h"
#include "cdll_int.h"

static unsigned allocations, events, variables;
static int saw_glock, saw_gauss;
static edict_t query_edicts[8];
static int entity_limit = 8;

int HLP_ServerEntityLimit(void) { return entity_limit; }

/* Engine-side Pocket hooks the game modules call (tools/build_hlsdk.py; the
 * engine defines them in src/halflife/xash and src/halflife/platform). This
 * test links no engine, so each takes the engine's own fallback: the module
 * allocator is the C heap, change notifications have no index to update, and
 * the indexed queries report "not indexed" so the modules scan as stock. */
void *hlp_game_malloc(size_t size) { return malloc(size ? size : 1); }
void *hlp_game_calloc(size_t count, size_t size) { return calloc(count ? count : 1, size ? size : 1); }
void *hlp_game_realloc(void *memory, size_t size) { return realloc(memory, size ? size : 1); }
void hlp_game_free(void *memory) { free(memory); }
void *hlp_game_new(size_t size) { return hlp_game_malloc(size); }
void *hlp_game_new_array(size_t size) { return hlp_game_malloc(size); }
void hlp_game_delete(void *memory) { free(memory); }
void hlp_game_delete_array(void *memory) { free(memory); }
void HLP_GameSinCos(float x, float *sine, float *cosine) { *sine = sinf(x); *cosine = cosf(x); }
void HLP_EntityStringStore(void *address, int value) { *(int *)address = value; }
void HLP_AimFieldChanged(const void *address) { (void)address; }
void HLP_PackFieldChanged(const void *address) { (void)address; }
void HLP_PusherFieldChanged(const void *address) { (void)address; }
void HLP_ScheduleFieldChanged(const void *address) { (void)address; }
void HLP_SpatialFieldChanged(const void *address) { (void)address; }
void HLP_EntityFlagsChanged(const void *address, unsigned flags) { (void)address; (void)flags; }
void HLP_BlockersStore(const void *address, int movetype) { (void)address; (void)movetype; }
void HLP_PhysicsChanged(void) {}
void HLP_EntityIndexInvalidate(void) {}
void HLP_EntityIndexSuspend(int suspend) { (void)suspend; }
int HLP_AimNext(int after, int limit) { (void)limit; return after + 1; }
int HLP_EntityBoxQuery(const float *lo, const float *hi, int flags, unsigned short *ids, unsigned capacity)
{
    (void)lo; (void)hi; (void)flags; (void)ids; (void)capacity;
    return -1;
}
int HLP_PlanSteps(void) { return 0; }
/* Client temp-entity collision; no world is loaded, so nothing is hit. */
void HLP_TempEntTrace(int hull, float *start, float *end, int flags, void *trace)
{
    (void)hull; (void)start; (void)end; (void)flags; (void)trace;
    assert(!"no temporary entities are simulated by this test");
}
static edict_t *entity_by_index(int index)
{
    assert(index > 0 && index < entity_limit);
    return &query_edicts[index];
}

static void check_exports(const hlp_module *module)
{
    assert(module->count > 1000);
    for (size_t i = 0; i < module->count; ++i) {
        const hlp_export *entry = &module->exports[i];
        assert(entry->address);
        if (i) assert(strcmp(module->exports[i - 1].name, entry->name) < 0);
        assert(hlp_module_find(module, entry->name) == entry->address);
    }
    assert(!hlp_module_find(module, ""));
    assert(!hlp_module_find(module, "ThisExportDoesNotExist"));
    assert(!hlp_module_find(module, "zzzzzzzzzzzzzzzz"));
    assert(!hlp_module_find(module, NULL));
    assert(!hlp_module_name(module, NULL));
}

static void *allocate_entity(edict_t *entity, int size)
{
    assert(size > 0 && size < 65536 && !entity->pvPrivateData);
    entity->pvPrivateData = calloc(1, (size_t)size);
    assert(entity->pvPrivateData);
    ++allocations;
    return entity->pvPrivateData;
}

static void hook_event(const char *name, void (*callback)(struct event_args_s *))
{
    assert(!strncmp(name, "events/", 7) && strstr(name, ".sc") && callback);
    assert(hlp_module_name(&hlp_client_module, (hlp_symbol)callback));
    saw_glock |= !strcmp(name, "events/glock1.sc");
    saw_gauss |= !strcmp(name, "events/gauss.sc");
    ++events;
}

static cvar_t *find_cvar(const char *name)
{
    assert(!strcmp(name, "cl_filterstuffcmd"));
    return NULL;
}

static cvar_t *register_cvar(const char *name, const char *value, int flags)
{
    static cvar_t cvars[2];
    assert(variables < 2 && flags == 0 && value && *value);
    assert(!strcmp(name, variables ? "cl_game_build_branch" : "cl_game_build_commit"));
    if (!variables) assert(strlen(value) == 40 && strcmp(value, "unknown-commit"));
    cvar_t *cvar = &cvars[variables++];
    cvar->name = name;
    cvar->string = value;
    return cvar;
}

int main(void)
{
    puts("HLP_HLSDK_START");
    check_exports(&hlp_server_module);
    check_exports(&hlp_client_module);
    assert(!hlp_module_find(NULL, "Initialize"));
    hlp_symbol server_pm = hlp_module_find(&hlp_server_module, "PM_Move");
    hlp_symbol client_pm = hlp_module_find(&hlp_client_module, "PM_Move");
    assert(server_pm && client_pm && server_pm != client_pm);

    typedef void (*give_fn)(enginefuncs_t *, globalvars_t *);
    typedef int (*api_fn)(DLL_FUNCTIONS *, int);
    typedef int (*api2_fn)(DLL_FUNCTIONS *, int *);
    typedef int (*initialize_fn)(cl_enginefunc_t *, int);
    typedef int (*hull_fn)(int, float *, float *);
    give_fn give = (give_fn)hlp_module_find(&hlp_server_module, "GiveFnptrsToDll");
    api_fn api = (api_fn)hlp_module_find(&hlp_server_module, "GetEntityAPI");
    api2_fn api2 = (api2_fn)hlp_module_find(&hlp_server_module, "GetEntityAPI2");
    initialize_fn initialize = (initialize_fn)hlp_module_find(&hlp_client_module, "Initialize");
    hull_fn client_hull = (hull_fn)hlp_module_find(&hlp_client_module, "HUD_GetHullBounds");
    assert(give && api && api2 && initialize && client_hull);
    enginefuncs_t engine = {0};
    globalvars_t globals = {0};
    engine.pfnPvAllocEntPrivateData = allocate_entity;
    engine.pfnPEntityOfEntIndex = entity_by_index;
    globals.maxClients = 1;
    globals.maxEntities = 1024;
    globals.pStringBase = "";
    give(&engine, &globals);

    DLL_FUNCTIONS functions = {0};
    int version = INTERFACE_VERSION - 1;
    assert(!api(&functions, version));
    assert(!api2(&functions, &version) && version == INTERFACE_VERSION);
    assert(api2(&functions, &version));
    assert(api(&functions, INTERFACE_VERSION));
    assert(functions.pfnSpawn && functions.pfnThink && functions.pfnStartFrame);
    assert(functions.pfnSave && functions.pfnRestore && functions.pfnPM_Move);
    assert((hlp_symbol)functions.pfnPM_Move == server_pm);

    cl_enginefunc_t client_engine = {0};
    client_engine.pfnGetCvarPointer = find_cvar;
    client_engine.pfnRegisterVariable = register_cvar;
    client_engine.pfnHookEvent = hook_event;
    assert(!initialize(&client_engine, CLDLL_INTERFACE_VERSION - 1));
    assert(!events && !variables);
    assert(initialize(&client_engine, CLDLL_INTERFACE_VERSION));
    assert(events == 20 && variables == 2 && saw_glock && saw_gauss);

    static const float expected[3][3] = {{16, 16, 36}, {16, 16, 18}, {0, 0, 0}};
    for (int hull = 0; hull < 3; ++hull) {
        float server_min[3], server_max[3], client_min[3], client_max[3];
        assert(functions.pfnGetHullBounds(hull, server_min, server_max));
        assert(client_hull(hull, client_min, client_max));
        for (int axis = 0; axis < 3; ++axis) {
            assert(server_min[axis] == -expected[hull][axis]);
            assert(server_max[axis] == expected[hull][axis]);
            assert(client_min[axis] == server_min[axis]);
            assert(client_max[axis] == server_max[axis]);
        }
    }
    float untouched[3] = {123, 456, 789};
    assert(!functions.pfnGetHullBounds(3, untouched, untouched));
    assert(!client_hull(-1, untouched, untouched));
    assert(untouched[0] == 123 && untouched[1] == 456 && untouched[2] == 789);

    const char *entities[] = {"player", "monster_scientist", "monster_barney",
        "monster_headcrab", "weapon_crowbar", "weapon_9mmhandgun", "item_healthkit"};
    for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
        typedef void (*create_fn)(entvars_t *);
        create_fn create = (create_fn)hlp_module_find(&hlp_server_module, entities[i]);
        assert(create);
        assert(!strcmp(hlp_module_name(&hlp_server_module, (hlp_symbol)create), entities[i]));
        edict_t *entity = &query_edicts[i + 1];
        entity->v.pContainingEntity = entity;
        create(&entity->v);
        assert(entity->pvPrivateData && allocations == i + 1);
        void *instance = entity->pvPrivateData;
        create(&entity->v);
        assert(entity->pvPrivateData == instance && allocations == i + 1);
        entity->v.flags = i >= 1 && i <= 3 ? FL_MONSTER : 0;
    }
    /* Real DLL queries use the engine's allocated prefix, not maxEntities.
     * Include the last allocated index, holes, filters and result limits. */
    typedef int (*box_fn)(void **, int, const float *, const float *, int);
    typedef int (*sphere_fn)(void **, int, const float *, float);
    box_fn box = (box_fn)hlp_module_find(&hlp_server_module,
        "_Z18UTIL_EntitiesInBoxPP11CBaseEntityiRK6VectorS4_i");
    sphere_fn sphere = (sphere_fn)hlp_module_find(&hlp_server_module,
        "_Z21UTIL_MonstersInSpherePP11CBaseEntityiRK6Vectorf");
    assert(box && sphere);
    void *found[8];
    const float lo[3] = {-1, -1, -1}, hi[3] = {1, 1, 1}, center[3] = {0, 0, 0};
    assert(box(found, 8, lo, hi, 0) == 7 && found[6] == query_edicts[7].pvPrivateData);
    assert(box(found, 2, lo, hi, 0) == 2);
    assert(box(found, 8, lo, hi, FL_MONSTER) == 3);
    assert(sphere(found, 8, center, 1) == 3);
    query_edicts[3].free = 1;
    assert(box(found, 8, lo, hi, 0) == 6);
    assert(sphere(found, 8, center, 1) == 2);
    for (int i = 4; i < 8; i++) query_edicts[i].free = 1;
    entity_limit = 4;
    assert(box(found, 8, lo, hi, 0) == 2);
    entity_limit = 8;
    for (int i = 1; i < 8; i++) free(query_edicts[i].pvPrivateData);
    printf("HLP_HLSDK_OK server_exports=%u client_exports=%u entities=%u events=%u hulls=3\n",
           (unsigned)hlp_server_module.count, (unsigned)hlp_client_module.count,
           allocations, events);
    return 0;
}
