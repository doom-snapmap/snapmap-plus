/* Capture pre-build navigation snapshots and route per-instance AAS loads. */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nav_play.h"
#include "direct_actor_iter.h"
#include "nav_bake.h"
#include "hook.h"
#include "patch.h"
#include "config.h"
#include "nav_heap_queue.h"
#include "map_bounds.h"
#include "map_render.h"
#include "world_area_cell.h"
#include "apply_engine.h"
#include "grid_room_native.h"
#include "modserve.h"
#include "near_page.h"
#include "script/script_hooks.h"
#include "script/api/snapmap/script_node.h"
#include "script/api/weapon/script_api_weapon.h"

void backend_log(const char *message);

/* MOV RAX,RSP / PUSH RBP / PUSH R12..R15 / MOV RBP,RSP -- 15 bytes, ending on a
 * whole-instruction boundary, and every one of them position-independent (no
 * RIP-relative operand, no relative jmp or call). The installer needs >= 14. */
#define SNAPBUILD_STOLEN 15

/* Three register arguments, no stack arguments; the int return must pass through. The pinned Vulkan call site at
 * 0x4EE428 sets RCX=R14, RDX=[RBP+0x900], R8=RDI and consumes EAX. */
typedef int (*snapbuild_fn_t)(void *a, void *b, void *c);

static snapbuild_fn_t g_orig;
static __declspec(thread) const unsigned char *g_build_map;
static __declspec(thread) char g_instance_resource[384];
typedef void *(*nav_find_fn)(void *,const char *,unsigned char);
typedef void *(*nav_load_fn)(void *,const char *,unsigned char,unsigned char);
static nav_find_fn g_find;
static nav_load_fn g_load;
static sh_patch_handle g_instance_patches[2];
static void *g_instance_relays[2];
static sh_patch_handle g_volume_contents_patch;
static void *g_volume_contents_relay;
static int g_volume_contents_ready, g_instances_ready;

typedef void (*nav_heap_push_fn)(void *, const sh_nav_heap_node *, sh_nav_heap_list *);
static nav_heap_push_fn g_heap_push;
static LONG g_heap_refused;

static void nav_heap_push(void *self, const sh_nav_heap_node *item, sh_nav_heap_list *list)
{
    sh_nav_heap_node pending = *item;
    int result = sh_nav_heap_admit(list, pending);
    if (result == SH_NAV_HEAP_NATIVE) g_heap_push(self, &pending, list);
    else if (result == SH_NAV_HEAP_INVALID && !InterlockedExchange(&g_heap_refused, 1))
        backend_log("NAV: refused an invalid path-search queue insertion");
}

static int nav_heap_install(const sig_result *results, size_t count)
{
    size_t i;
    int enabled = 0;
    /* Read once at startup: a config read is too costly for every queue insertion. */
    if (!sh_config_get_bool("navmesh.enabled", &enabled, NULL) || !enabled) {
        if (g_heap_push && !hook_unpatch((void *)g_heap_push)) return 0;
        g_heap_push = NULL;
        backend_log("NAV: path-search queue capacity safeguard off with navmesh.enabled false");
        return 1;
    }
    if (g_heap_push) {
        if (hook_is_installed((void *)g_heap_push)) return 1;
        if (!hook_unpatch((void *)g_heap_push)) return 0;
        g_heap_push = NULL;
    }
    for (i = 0; i < count; ++i) {
        if (!results[i].name || strcmp(results[i].name, "NavSearchHeapPush") ||
            results[i].status != SIG_OK) continue;
        /* Three register saves: 15 whole bytes without relative operands. */
        g_heap_push = (nav_heap_push_fn)hook_prepare((void *)results[i].addr,
                                                     (void *)nav_heap_push, 15);
        if (!g_heap_push) break;
        if (hook_commit((void *)g_heap_push) == B2_PATCH_OK) {
            backend_log("NAV: path-search queue capacity safeguard installed");
            return 1;
        }
        if (hook_unpatch((void *)g_heap_push)) g_heap_push = NULL;
        break;
    }
    backend_log("NAV: path-search queue capacity safeguard unavailable");
    return 0;
}

/* Walkable solid geometry must not register as an avoidance obstacle, though the marker is stored independently.
 * Native collision and flag behavior are kept; the derived policy is added only to marked Blocking Boxes, inside
 * their contents update (spawned and copied boxes included). */
static unsigned char nav_volume_clear_obstacle(const unsigned char *entity)
{
    int enabled=0;
    if(entity[0xc8e])return 1;
    return entity[0xc89]&&(entity[0x3ea]&0x40)&&
        sh_config_get_bool("navmesh.enabled",&enabled,NULL)&&enabled;
}

static void *nav_instance_find(void *self,const char *name,unsigned char flags,
                               const unsigned char *record)
{
    g_instance_resource[0]=0;
    __try {
        if(g_build_map) {
            const unsigned char *base=*(const unsigned char *const *)(g_build_map+0x750);
            int count=*(const int *)(g_build_map+0x758);
            uintptr_t offset=(uintptr_t)record-(uintptr_t)base;
            if(base&&count>0&&count<=SH_NAVR_MAX_INSTANCES&&offset<(uintptr_t)count*0x98&&offset%0x98==0 &&
               sh_nav_bake_instance_name((int)(offset/0x98),name,g_instance_resource,
                                        sizeof g_instance_resource))return NULL;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { g_instance_resource[0]=0; }
    return g_find(self,name,flags);
}

static void *nav_instance_load(void *self,const char *name,unsigned char a,unsigned char b)
{
    void *result;
    const char *selected=g_instance_resource[0]?g_instance_resource:name;
    __try { result=g_load(self,selected,a,b); }
    __finally { g_instance_resource[0]=0; }
    return result;
}

/* Leaf relays preserve the call frame. The find-site relay passes its live R14 instance record as the fourth
 * argument, the placement-name relay its R13 record; the load relay leaves all four arguments intact. */
static void *nav_near_relay(uintptr_t call,void *handler,int instance)
{
    /* The patched CALL's rel32 is relative to its end, call + 5. */
    unsigned char *relay=(unsigned char*)sh_near_page_alloc(call+5);DWORD old;int at=0;
    if(!relay)return NULL;
    if(instance==1){relay[at++]=0x4d;relay[at++]=0x8b;relay[at++]=0xce;}
    if(instance==2){relay[at++]=0x48;relay[at++]=0x8b;relay[at++]=0xcb;}
    if(instance==3){relay[at++]=0x4d;relay[at++]=0x8b;relay[at++]=0xcd;}
    relay[at++]=0xff;relay[at++]=0x25;
    memset(relay+at,0,4);at+=4;memcpy(relay+at,&handler,8);at+=8;
    if(!VirtualProtect(relay,SH_NEAR_PAGE_BYTES,PAGE_EXECUTE_READ,&old)){
        VirtualFree(relay,0,MEM_RELEASE);return NULL;}
    FlushInstructionCache(GetCurrentProcess(),relay,at);return relay;
}

/* The contents gate's expected bytes (cmp byte [rbx+0xc8e],0; je +0xa), and the E8 the three call sites
 * hold: checked here, by the installs and by the image test on the executables' own code. */
static const unsigned char k_gate_expected[9]={0x80,0xbb,0x8e,0x0c,0,0,0,0x74,0x0a};
/* 1 and the call's target when the site is an E8 near call. */
static int nav_play_call_target(uintptr_t site,uintptr_t *target)
{
    int32_t relative;
    if(*(const unsigned char*)site!=0xe8)return 0;
    memcpy(&relative,(const void*)(site+1),4);*target=site+5+(intptr_t)relative;return 1;
}

static sh_patch_handle g_actor_source_patch;
static void *g_actor_source_relay;
static int g_actor_source_ready;
static void (*g_set_play_text)(void *, const char *, int);
static sh_play_actor_text_fn g_actor_text;

/* MapEntityForSnapEntity keeps the editor entry in R14 and copies this text into the runtime declaration.
 * Only that copy is edited, preserving the saved record and its generated instance name. */
static void nav_set_actor_source(void *dest, const char *source, int length, const unsigned char *entry)
{
    const char *text = source;
    char *owned = NULL;
    const unsigned char *record = *(const unsigned char *const *)(entry + 0x150);
    const char *inherit = record ? *(const char *const *)(record + 0x58) : NULL;
    const char *cls = record ? *(const char *const *)(record + 0x60) : NULL;
    if (record) text = g_actor_text(inherit, cls, source, &owned);
    __try {
        g_set_play_text(dest, text, text == source ? length : 0);
        if (g_build_map && source && text == source && cls && !_stricmp(cls, "idAI2") && sh_modserve_iterator_uses(inherit)) {
            /* MapEntityForSnapEntity assigned this full instance name before copying the editable text. */
            sh_direct_iter_place(*(const char *const *)((const uint8_t *)dest + 8), inherit);
        }
    }
    __finally { free(owned); }
}

int sh_nav_play_install_actor_source(const sig_result *results, size_t count, sh_play_actor_text_fn project)
{
    const sig_result *site;
    sig_result call;
    uintptr_t target;
    unsigned char expected[5], replacement[5] = {0xe8};
    int32_t relative;
    if (g_actor_source_ready) return 1;
    if (!project) return 0;
    if (g_actor_source_patch.live && code_unpatch(&g_actor_source_patch) != B2_PATCH_OK) return 0;
    if (g_actor_source_relay) { VirtualFree(g_actor_source_relay, 0, MEM_RELEASE); g_actor_source_relay = NULL; }
    for (size_t i = 0; i < count; ++i) {
        site = &results[i];
        if (!site->name || strcmp(site->name, "SnapEntityPlayText") || site->status != SIG_OK) continue;
        call = *site;
        call.addr += 21;
        call.rva += 21;
        if (!nav_play_call_target(call.addr, &target)) break;
        g_actor_source_relay = nav_near_relay(call.addr, nav_set_actor_source, 1);
        if (!g_actor_source_relay) break;
        relative = (int32_t)((intptr_t)g_actor_source_relay - (intptr_t)(call.addr + 5));
        memcpy(replacement + 1, &relative, 4);
        memcpy(expected, (void *)call.addr, 5);
        g_actor_text = project;
        g_set_play_text = (void (*)(void *, const char *, int))target;
        if (code_patch_call_sig(&call, expected, replacement, &g_actor_source_patch) == B2_PATCH_OK) {
            g_actor_source_ready = 1;
            return 1;
        }
        if (!g_actor_source_patch.live) { VirtualFree(g_actor_source_relay, 0, MEM_RELEASE); g_actor_source_relay = NULL; }
        break;
    }
    return 0;
}

int sh_nav_play_install_volume_contents(const sig_result *results,size_t count)
{
    const unsigned char *expected=k_gate_expected;
    unsigned char patch[9]={0xe8,0,0,0,0,0x84,0xc0,0x74,0x0a};
    size_t i;intptr_t distance;int32_t relative;
    nav_heap_install(results, count);
    if(g_volume_contents_patch.live) {
        if(g_volume_contents_ready)return 1;
        if(code_unpatch(&g_volume_contents_patch)!=B2_PATCH_OK)return 0;
        VirtualFree(g_volume_contents_relay,0,MEM_RELEASE);g_volume_contents_relay=NULL;
    }
    g_volume_contents_ready=0;
    for(i=0;i<count;i++)if(results[i].name&&
        !strcmp(results[i].name,"BlockingVolumeObstacleGate")&&results[i].status==SIG_OK) {
        g_volume_contents_relay=nav_near_relay(results[i].addr,
                                              (void*)nav_volume_clear_obstacle,2);
        if(!g_volume_contents_relay)break;
        distance=(intptr_t)g_volume_contents_relay-(intptr_t)(results[i].addr+5);
        if(distance>=INT32_MIN&&distance<=INT32_MAX) {
            relative=(int32_t)distance;memcpy(patch+1,&relative,4);
            if(code_patch_sig(&results[i],expected,patch,sizeof patch,
                              &g_volume_contents_patch)==B2_PATCH_OK) {
                g_volume_contents_ready=1;
                backend_log("NAV: marked-volume obstacle policy installed");return 1;
            }
        }
        if(!g_volume_contents_patch.live) {
            VirtualFree(g_volume_contents_relay,0,MEM_RELEASE);g_volume_contents_relay=NULL;
        } else backend_log("NAV: obstacle patch rollback incomplete; relay retained");
        break;
    }
    backend_log("NAV: marked-volume obstacle policy unavailable");return 0;
}

int sh_nav_play_install_instances(const sig_result *results,size_t count)
{
    const sig_result *sites[2]={NULL,NULL};size_t i;int k;
    if(g_instances_ready)return 1;
    if(g_instance_patches[0].live||g_instance_patches[1].live)goto failed;
    if(!hook_is_installed((void *)g_orig))return 0;
    for(i=0;i<count;i++)if(results[i].name) {
        if(!strcmp(results[i].name,"BuildAASFindCall"))sites[0]=&results[i];
        if(!strcmp(results[i].name,"BuildAASLoadCall"))sites[1]=&results[i];
    }
    for(k=0;k<2;k++)if(!sites[k]||sites[k]->status!=SIG_OK)goto failed;
    for(k=0;k<2;k++) {
        unsigned char expected[5],patch[5]={0xe8};int32_t relative;intptr_t distance;
        uintptr_t target;
        if(!nav_play_call_target(sites[k]->addr,&target))goto failed;
        memcpy(expected,(void*)sites[k]->addr,5);
        if(k==0)g_find=(nav_find_fn)target;
        else g_load=(nav_load_fn)target;
        g_instance_relays[k]=nav_near_relay(sites[k]->addr,
            k==0?(void*)nav_instance_find:(void*)nav_instance_load,k==0);
        if(!g_instance_relays[k])goto failed;
        distance=(intptr_t)g_instance_relays[k]-(intptr_t)(sites[k]->addr+5);
        if(distance<INT32_MIN||distance>INT32_MAX)goto failed;
        relative=(int32_t)distance;memcpy(patch+1,&relative,4);
        if(code_patch_sig(sites[k],expected,patch,5,&g_instance_patches[k])!=B2_PATCH_OK)goto failed;
    }
    sh_nav_bake_enable_instances(1);
    g_instances_ready=1;
    backend_log("NAV: instance-specific temporary AAS loads installed");return 1;
failed:
    for(k=1;k>=0;k--) {
        if(g_instance_patches[k].live)code_unpatch(&g_instance_patches[k]);
        if(g_instance_relays[k]&&!g_instance_patches[k].live){VirtualFree(g_instance_relays[k],0,MEM_RELEASE);g_instance_relays[k]=NULL;}
    }
    backend_log("NAV: instance-specific AAS loads unavailable");return 0;
}

/* Read the played map's entity sh_props, Script node names, and variable names
 * from the JSON of the map being converted. sh_props load for every Play (so
 * Weapon Pickups, Give Weapon actions, and custom entities work with or without
 * Lua scripts); Relay/Logic_Fire hooks commit only when scripts are open. */
static void nav_script_nodes(const void *build_map)
{
    char *json = NULL;
    size_t len = 0;
    int scripts_open = sh_script_hooks_open();
    if (!sh_apply_engine_map_json(build_map, &json, &len)) json = NULL;
    sh_script_node_play_begin_ex(json, len, scripts_open);
    sh_script_weapon_play_begin();
    free(json);
}

static int nav_snapbuild_detour(void *a, void *b, void *c)
{
    /* Capture the final snapshot before conversion; contain faults at the
     * hook boundary.
     */
    __try {
        sh_direct_iter_reset();
        sh_map_render_build(b);
        sh_map_bounds_build(b);
        /* Before the native build subdivides the map into world areas. */
        sh_world_area_cell_build(b);
        /* `b` is the idSnapMapEdit the SnapBuild wrapper made from the map
         * being played (editor+0x23C98); the navigation snapshot reads it. */
        sh_apply_engine_nav_build_begin(b);
        sh_nav_bake_build_begin();
        /* Mods: the cut-content gates hold for the level load. */
        sh_modserve_play_begin();
        /* Mod scripts: the Script nodes and map variables of the map being
         * converted, by name, before its spawns. */
        nav_script_nodes(b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("NAV: the pre-build editor snapshot faulted");
    }
    sh_apply_engine_nav_build_end();
    g_build_map=(const unsigned char*)b;
    __try {
        return g_orig(a, b, c);
    } __finally {
        g_build_map=NULL;g_instance_resource[0]=0;
        sh_world_area_cell_build_end();
        sh_nav_bake_build_end();
    }
}

int sh_nav_play_install(void *snapbuild_fn)
{
    char line[200];
    void *tramp;

    if (g_orig) {
        if (hook_is_installed((void *)g_orig)) return 1;
        if (!hook_unpatch((void *)g_orig)) return 0;
        g_orig = NULL;
    }
    if (snapbuild_fn == NULL) {
        backend_log("NAV: pre-build live read SKIPPED -- SnapMapEditToSnapBuild not resolved");
        return 0;
    }
    tramp = hook_prepare(snapbuild_fn, (void *)nav_snapbuild_detour, SNAPBUILD_STOLEN);
    if (tramp == NULL) {
        backend_log("NAV: pre-build live read FAIL -- trampoline preparation failed");
        return 0;
    }
    g_orig = (snapbuild_fn_t)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_orig = NULL;
        backend_log("NAV: pre-build hook commit failed; retained callbacks require restoration");
        return 0;
    }

    _snprintf_s(line, sizeof line, _TRUNCATE,
                "NAV: pre-build live read installed at %p (trampoline %p, stolen %d) -- "
                "a volume ticked this session is baked on Play without saving first",
                snapbuild_fn, tramp, SNAPBUILD_STOLEN);
    backend_log(line);
    return 1;
}

/* The placement grid is a stock model per module and class, loaded by the name the native surface rebuild composes.
 * Where the bake cut a copy's floor, that name becomes a private one the resource hook serves, so the native rebuild
 * loads, shows and hides the cut model itself. */
typedef void *(*nav_concat_fn)(void *,const void *,const char *);
typedef void (*nav_assign_fn)(void *,const char *);
static nav_concat_fn g_concat;
static nav_assign_fn g_assign;
static sh_patch_handle g_overlay_patch;
static void *g_overlay_relay;
static int g_overlay_ready;

static void *nav_overlay_name(void *dest,const void *lhs,const char *rhs,const unsigned char *record)
{
    void *result=g_concat(dest,lhs,rhs);
    __try {
        /* idStr: length at +8, text at +0x10. */
        const char *name=*(const char *const *)((const unsigned char *)result+0x10);
        char private_name[512];
        int instance=sh_grid_native_record_instance(record);
        if(instance>=0&&name&&
           sh_nav_bake_overlay_name(instance,name,private_name,sizeof private_name))
            g_assign(result,private_name);
    } __except(EXCEPTION_EXECUTE_HANDLER) { }
    return result;
}

int sh_nav_play_install_overlay(const sig_result *results,size_t count)
{
    const sig_result *site=NULL;size_t i;
    unsigned char expected[5],patch[5]={0xe8};int32_t relative;intptr_t distance;
    if(g_overlay_ready)return 1;
    if(g_overlay_patch.live)goto failed;
    for(i=0;i<count;i++)if(results[i].name) {
        if(!strcmp(results[i].name,"PlacementModelNameCall"))site=&results[i];
        if(!strcmp(results[i].name,"IdStrAssignCStr")&&results[i].status==SIG_OK)
            g_assign=(nav_assign_fn)results[i].addr;
    }
    if(!site||site->status!=SIG_OK||!g_assign)goto failed;
    {uintptr_t target;if(!nav_play_call_target(site->addr,&target))goto failed;g_concat=(nav_concat_fn)target;}
    memcpy(expected,(void*)site->addr,5);
    g_overlay_relay=nav_near_relay(site->addr,(void*)nav_overlay_name,3);
    if(!g_overlay_relay)goto failed;
    distance=(intptr_t)g_overlay_relay-(intptr_t)(site->addr+5);
    if(distance<INT32_MIN||distance>INT32_MAX)goto failed;
    relative=(int32_t)distance;memcpy(patch+1,&relative,4);
    if(code_patch_sig(site,expected,patch,5,&g_overlay_patch)!=B2_PATCH_OK)goto failed;
    g_overlay_ready=1;
    backend_log("NAV: editor placement grid follows the floor cut");return 1;
failed:
    if(g_overlay_relay&&!g_overlay_patch.live){VirtualFree(g_overlay_relay,0,MEM_RELEASE);g_overlay_relay=NULL;}
    backend_log("NAV: editor placement grid keeps its stock models");return 0;
}
