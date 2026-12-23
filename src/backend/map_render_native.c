/* The open map's view distance setting and the native blended-environment
 * rendering boundary. */
#include "engine_build.h"
#include "map_render.h"
#include "map_settings.h"
#include "modserve.h"
#include "editor_zoom.h"
#include "engine_globals.h"
#include "patch.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

void backend_log(const char *message);
typedef float (*parm_float_fn)(void *,void *,uintptr_t);
typedef void *(*parm_decl_fn)(void *);
static parm_float_fn g_float;
static parm_decl_fn g_decl;
static const int *g_game_type;
static const unsigned char *g_editor;
static SRWLOCK g_lock=SRWLOCK_INIT;
static sh_map_render g_runtime;
static int g_ready;
static LONG g_faulted;
static sh_patch_handle g_patch;
static void *g_relay;
typedef void *(*instance_env_fn)(const unsigned char *,int);
static instance_env_fn g_instance_env;
static sh_patch_handle g_env_patches[2];
static void *g_env_relays[2];
/* idCVar::Set(cvar, text, force) and the r_zfar idCVar (value float +0x34). */
typedef unsigned char (*cvar_set_fn)(void *,const char *,unsigned char);
static cvar_set_fn g_set;
static void *g_zfar;


/* The setting belongs to the open map and is held by map_settings.c: each map parse reads it from the "render" key
 * of the settings part and each save writes it back. The map argument only names the map the caller means. */
int sh_map_render_read(void *map,sh_map_render *settings)
{
    sh_map_settings current;
    if(!map||!settings)return 0;
    sh_map_settings_current(&current);
    *settings=current.render;
    return sh_map_render_valid(settings);
}
int sh_map_render_write(void *map,const sh_map_render *settings)
{
    if(!map||!sh_map_render_valid(settings)) {
        backend_log("RENDER: map setting write failed");return 0;
    }
    sh_map_settings_set_render(settings);
    backend_log(sh_map_render_unlocked(settings)?
        "RENDER: Unlock View Distance on for this map; its next save stores it":
        "RENDER: Unlock View Distance off for this map; its next save stores no view setting");
    return 1;
}
/* An unlocked map sets r_zfar once when selected, because frames where no environment resolves leave it unchanged.
 * The blend's read and the Blueprint far plane then agree on the maximum. */
static void force_far_clip(void)
{
    if(!g_set||!g_zfar)return;
    __try {
        if(*(const float*)((unsigned char*)g_zfar+0x34)!=SH_RENDER_MAX_DISTANCE)
            (void)g_set(g_zfar,"200000",1);
    } __except(EXCEPTION_EXECUTE_HANDLER){g_set=NULL;backend_log("RENDER: far clip write disabled after an engine exception");}
}
static void publish(const sh_map_render *settings,int valid,int quiet)
{
    int unlocked=valid&&sh_map_render_unlocked(settings);
    AcquireSRWLockExclusive(&g_lock);
    if(valid)g_runtime=*settings;
    g_ready=valid;
    ReleaseSRWLockExclusive(&g_lock);
    sh_editor_zoom_set_far_floor(unlocked?SH_RENDER_MAX_DISTANCE:0);
    if(unlocked)force_far_clip();
    if(quiet)return;
    backend_log(valid?(unlocked?
        "RENDER: selected this map's unlocked view distance; far clip 200000":
        "RENDER: selected this map's original module environments"):
        "RENDER: no valid map rendering metadata; native environment retained");
}
static int is_default_base_env(const void *env)
{
    const char *name;
    if (!env) return 0;
    name = *(const char *const *)((const unsigned char *)env + 8);
    return name && !strcmp(name, "snapmap/base") &&
           !sh_modserve_replaces_resource("generated/decls/env/snapmap/base.decl");
}

/* Native conversion (SnapMapEditToSnapBuild) serves Play only and works on a disposable build copy of the editable
 * map. SnapMap initializes every placed module instance's Default Atmosphere (+0x38) to "snapmap/base" (non-NULL),
 * which prevents BuildRenderWorld from falling back to the module decl's own environment (+0x78). Clearing +0x38 on
 * Default instances whose module defines +0x78 lets BuildRenderWorld register the module's environment area without
 * mutating the saved editor map or overriding an authored Atmosphere choice. */
static void apply_module_default_envs(void *map)
{
    unsigned char *records;
    int i, n;
    if (!map || InterlockedCompareExchange(&g_faulted, 0, 0)) return;
    __try {
        records = *(unsigned char **)((unsigned char *)map + 0x750);
        n = *(const int *)((const unsigned char *)map + 0x758);
        if (!records || n <= 0 || n > 4096) return;
        for (i = 0; i < n; i++) {
            unsigned char *rec = records + (size_t)i * 0x98;
            const unsigned char *mod = *(const unsigned char *const *)rec;
            void *mod_env = mod ? *(void *const *)(mod + 0x78) : NULL;
            if (mod_env && is_default_base_env(*(void *const *)(rec + 0x38)))
                *(void **)(rec + 0x38) = NULL;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (!InterlockedExchange(&g_faulted, 1))
            backend_log("RENDER: module default environment disabled after an engine exception");
    }
}

void sh_map_render_build(void *map)
{
    sh_map_render settings;int valid=sh_map_render_read(map,&settings);
    publish(&settings,valid,0);
    apply_module_default_envs(map);
}
/* After a successful parse: select the parsed map's setting, already current in map_settings.c. NULL clears the
 * selection silently. */
void sh_map_render_loaded(void *map)
{
    sh_map_render settings;int valid;
    if(!map){publish(NULL,0,1);return;}
    valid=sh_map_render_read(map,&settings);
    publish(&settings,valid,0);
}
void sh_map_render_select(const sh_map_render *settings)
{
    publish(settings,settings&&sh_map_render_valid(settings),0);
}

/* The view owns its blend state (+0x858), start snapshot (+0x878), output (+0x8a8)
 * and authored parm overrides (+0xd10). Use the actual forced and resolved targets.
 * The camera's explicit FX preview and mode 4's selected FX are authored sources. */
static int editor_default_view(const unsigned char *view)
{
    const unsigned char *target, *camera;
    const char *name;
    int mode;
    if (!g_editor || !g_editor[9] || *(const int *)(g_editor + 0x23618) != 2)
        return 0;
    camera = g_editor + 0x170;
    mode = *(const int *)(camera + 0x268);
    if (mode < 2 || mode > 3 ||
        ((camera[0xcc] & 8) && *(void *const *)(camera + 0x278)))
        return 0;
    target = *(const unsigned char *const *)(view + 0x858);
    if (!target || !view[0xd04] || view[0x8ec] ||
        target != *(const unsigned char *const *)(view + 0xcf0))
        return 0;
    name = *(const char *const *)(target + 8);
    return name && !strcmp(name, "snapmap/base") &&
           !sh_modserve_replaces_resource("generated/decls/env/snapmap/base.decl");
}

static int view_overrides_parm(const unsigned char *block, short id)
{
    const unsigned char *ops = *(const unsigned char *const *)block;
    int count = *(const int *)(block + 8);
    if (count < 0 || (count && !ops)) return 1;
    for (int i = 0; i < count; i++)
        if (*(const short *)(ops + (size_t)i * 8 + 2) == id) return 1;
    return 0;
}

/* On entry to a new environment DOOM snapshots the last displayed block. Keep
 * its fog contribution while blending toward a clear Default. The engine treats
 * a clock reset as a completed blend. An explicit fog override wins at any weight. */
static float default_fog_scale(unsigned char *view, void *fog_decl)
{
    float now = (float)*(int *)(view + 0x8e0) * 0.001f;
    float start = *(float *)(view + 0x868), duration = *(float *)(view + 0x86c);
    if (now >= start && duration > 0 && now < start + duration)
        return g_float(view + 0x878, fog_decl, 0) * (1.0f - (now - start) / duration);
    return 0;
}

/* The block is the view's own copy, rebuilt every frame. The op and its 16-byte
 * value share an index. Only literal ops have a value to overwrite. */
static void write_view_literals(void *block,float distance)
{
    unsigned char *b=(unsigned char*)block,*ops=*(unsigned char**)b;
    unsigned char *view=b-0x8a8;
    float *values=*(float**)(b+24);int i,j,n=*(int*)(b+8);
    int clear_default = editor_default_view(view);
    if(n<0||n>4096||n>*(int*)(b+32)||!ops||!values)return;
    for(i=0;i<n;i++) {
        void *resource;const char *name;float value;
        if((*(unsigned short*)(ops+(size_t)i*8)&31)!=0)continue;
        resource=g_decl(ops+(size_t)i*8);if(!resource)continue;
        /* The resource registry canonicalizes declaration names to lowercase. */
        name=*(const char**)((unsigned char*)resource+8);
        if(name&&!strcmp(name,SH_RENDER_DISTANCE_PARM)) value=distance;
        else if(clear_default && name && !strcmp(name,"fogscale") &&
                !view_overrides_parm(view+0xd10,*(short*)(ops+(size_t)i*8+2)))
            value=default_fog_scale(view,resource);
        else continue;
        for(j=0;j<4;j++)values[(size_t)i*4+j]=value;
    }
}

/* Reads the blended environment's maxViewDistance after every environment source has been merged; the engine raises
 * the result to at least 256 and writes it to r_zfar. With Unlock View Distance on it returns the maximum and
 * updates the view's distance and Default editor preview. Off returns the engine's own read. */
static float render_clip_value(void *block,void *decl,uintptr_t context)
{
    sh_map_render settings;int ready;float native;
    if(!g_game_type||*g_game_type!=1||InterlockedCompareExchange(&g_faulted,0,0))
        return g_float(block,decl,context);
    AcquireSRWLockShared(&g_lock);ready=g_ready;settings=g_runtime;ReleaseSRWLockShared(&g_lock);
    if(!ready||!sh_map_render_unlocked(&settings))return g_float(block,decl,context);
    native=g_float(block,decl,context);
    __try {
        write_view_literals(block,sh_map_render_distance(&settings));
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        if(!InterlockedExchange(&g_faulted,1))backend_log("RENDER: environment override disabled after an engine exception");
        return native;
    }
    /* Return the map distance even when the block has no literal to change. */
    return sh_map_render_distance(&settings);
}

/* In the editor's Blueprint frames the editor camera also forces r_zfar, so editor_zoom raises this value under the
 * editor's own condition. */
static float render_clip(void *block,void *decl,uintptr_t context)
{
    return sh_editor_zoom_far_plane(render_clip_value(block,decl,context));
}

static void *editor_instance_env(const unsigned char *list, int index)
{
    void *env = g_instance_env(list, index);
    if (!g_game_type || *g_game_type != 1 || InterlockedCompareExchange(&g_faulted, 0, 0))
        return env;
    __try {
        if (list && index >= 0 && index < *(const int *)(list + 8) && is_default_base_env(env)) {
            const unsigned char *records = *(const unsigned char *const *)list;
            const unsigned char *mod = records ? *(const unsigned char *const *)(records + (size_t)index * 0x98) : NULL;
            void *mod_env = mod ? *(void *const *)(mod + 0x78) : NULL;
            if (mod_env) return mod_env;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (!InterlockedExchange(&g_faulted, 1))
            backend_log("RENDER: editor module environment disabled after an engine exception");
    }
    return env;
}

static void *near_relay(uintptr_t call,void *handler)
{
    SYSTEM_INFO info;uintptr_t step,center,delta;
    GetSystemInfo(&info);step=info.dwAllocationGranularity;center=call&~(step-1);
    for(delta=step;delta<0x7fff0000u;delta+=step) {
        uintptr_t candidates[]={center>=delta?center-delta:0,center+delta};int i;
        for(i=0;i<2;i++) {
            MEMORY_BASIC_INFORMATION mbi;unsigned char *relay;DWORD old;uintptr_t address=candidates[i];
            if(address<(uintptr_t)info.lpMinimumApplicationAddress||address>(uintptr_t)info.lpMaximumApplicationAddress||
               !VirtualQuery((void*)address,&mbi,sizeof mbi)||mbi.State!=MEM_FREE)continue;
            relay=(unsigned char*)VirtualAlloc((void*)address,4096,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
            if(!relay)continue;
            relay[0]=0xff;relay[1]=0x25;memset(relay+2,0,4);memcpy(relay+6,&handler,8);
            if(!VirtualProtect(relay,4096,PAGE_EXECUTE_READ,&old)){VirtualFree(relay,0,MEM_RELEASE);return NULL;}
            FlushInstructionCache(GetCurrentProcess(),relay,14);return relay;
        }
    }
    return NULL;
}
/* The RenderClipRead site is a rel32 call (byte 0 E8) to the parm float reader: copy its five bytes to `bytes` and
 * give the callee. Returns 0 when the site is not that call. */
int sh_map_render_decode_read(uintptr_t site,unsigned char bytes[5],uintptr_t *callee)
{
    int32_t relative;
    memcpy(bytes,(void*)site,5);if(bytes[0]!=0xe8)return 0;
    memcpy(&relative,bytes+1,4);*callee=site+5+relative;return 1;
}
static int patch_rel32_call(const sig_result *site,const unsigned char before[5],void *handler,
                            void **out_relay,sh_patch_handle *out_patch)
{
    unsigned char after[5];int32_t relative;intptr_t distance;
    void *relay=near_relay(site->addr,handler);
    if(!relay)return 0;
    distance=(intptr_t)relay-(intptr_t)(site->addr+5);
    if(distance<INT32_MIN||distance>INT32_MAX){VirtualFree(relay,0,MEM_RELEASE);return 0;}
    relative=(int32_t)distance;after[0]=0xe8;memcpy(after+1,&relative,4);
    if(code_patch_sig(site,before,after,5,out_patch)!=B2_PATCH_OK){VirtualFree(relay,0,MEM_RELEASE);return 0;}
    *out_relay=relay;return 1;
}
int sh_map_render_install(const sig_result *results,size_t count,const uint8_t *base)
{
    const sig_result *read,*decl,*set,*env_a,*env_b;unsigned char before[5],env_before[2][5];
    void **slot;unsigned char *system;void **vars;int i,n;
    if(g_patch.live)return g_relay!=NULL;
    read=sig_ok(results,count,"RenderClipRead");decl=sig_ok(results,count,"RenderParmFromOp");
    set=sig_ok(results,count,"CvarSetString");
    env_a=sig_ok(results,count,"EditorModuleEnvCallA");env_b=sig_ok(results,count,"EditorModuleEnvCallB");
    if(!read||!decl)return 0;
    __try {
        slot=(void**)glb_resolve(base,"cvar_system_slot",NULL);if(!slot||!*slot)return 0;
        system=(unsigned char*)*slot;vars=*(void***)(system+8);n=*(int*)(system+16);
        if(!vars||n<1||n>100000)return 0;
        for(i=0;i<n;i++)if(vars[i]) {
            const char *name=*(const char**)((unsigned char*)vars[i]+SH_IDCVAR_NAME);
            if(name&&!strcmp(name,"com_gameType"))g_game_type=(const int*)((unsigned char*)vars[i]+0x30);
            else if(name&&!strcmp(name,"r_zfar"))g_zfar=vars[i];
        }
        g_editor=(const unsigned char*)glb_resolve(base,"editor_singleton",NULL);
        if(!g_game_type||!g_editor)return 0;
        /* Without the setter or r_zfar only frames with no environment keep their previous far clip. */
        if(set&&g_zfar)g_set=(cvar_set_fn)set->addr;
        else backend_log("RENDER: r_zfar setter unavailable; frames without an environment keep their previous far clip");
        {uintptr_t callee;
            if(!sh_map_render_decode_read(read->addr,before,&callee))return 0;
            g_float=(parm_float_fn)callee;}
        g_decl=(parm_decl_fn)decl->addr;
        if(!patch_rel32_call(read,before,(void*)render_clip,&g_relay,&g_patch))return 0;
        if(env_a&&env_b) {
            uintptr_t callee_a=0,callee_b=0;
            if(sh_map_render_decode_read(env_a->addr,env_before[0],&callee_a)&&
               sh_map_render_decode_read(env_b->addr,env_before[1],&callee_b)&&callee_a==callee_b) {
                g_instance_env=(instance_env_fn)callee_a;
                if(!patch_rel32_call(env_a,env_before[0],(void*)editor_instance_env,&g_env_relays[0],&g_env_patches[0])||
                   !patch_rel32_call(env_b,env_before[1],(void*)editor_instance_env,&g_env_relays[1],&g_env_patches[1]))
                    backend_log("RENDER: editor module default environment hook partially unavailable");
            }
        }
        backend_log("RENDER: native per-map view distance installed");return 1;
    } __except(EXCEPTION_EXECUTE_HANDLER){return 0;}
}
