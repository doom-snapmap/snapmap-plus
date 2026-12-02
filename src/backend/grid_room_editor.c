/* Extends DOOM's native module properties, including Blueprint selection. */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "grid_room_editor.h"
#include "hook.h"

void backend_log(const char *message);

#define GRID_PROPERTY_SIZE 0x53475244
#define GRID_PROPERTIES_ACTION 0x50

typedef void (*populate_fn)(void *,int,void *,void *,void *);
typedef void (*change_fn)(void *,void *,int);
typedef void (*add_vec_fn)(void *,int,const char *,const uint32_t *,const uint32_t *,
    unsigned char,const float *,float,float,float,float,unsigned char,void *,const char *,const void *);
typedef void (*set_vec_fn)(void *,const float *);
typedef uint32_t (*hash_fn)(const char *);
typedef void (*blueprint_update_fn)(void *,void *,void *);
typedef void (*blueprint_help_fn)(void *,void *);
typedef unsigned char (*pressed_fn)(void *,int);
typedef unsigned char (*blocked_fn)(void *,unsigned);
typedef void (*set_state_fn)(void *,int);
typedef void (*action_help_fn)(void *,int,int);
typedef void (*dirty_refresh_fn)(void *);
typedef void *(*menu_of_fn)(void *);
typedef void *(*screen_by_index_fn)(void *,int);
typedef void (*list_redraw_fn)(void *);
typedef unsigned char (*widget_resolve_fn)(void *);

static populate_fn g_populate;
static change_fn g_change;
static add_vec_fn g_add_vec;
static set_vec_fn g_set_vec;
static hash_fn g_hash;
static sh_grid_editor_read_fn g_read;
static sh_grid_editor_apply_fn g_apply;
static LONG g_failed;
static blueprint_update_fn g_blueprint_update;
static blueprint_help_fn g_blueprint_help;
static pressed_fn g_pressed;
static blocked_fn g_blocked;
static set_state_fn g_set_state;
static action_help_fn g_action_help;
#define MAX_PROPERTY_HANDLERS 8
static sh_native_property_handler g_property_handlers[MAX_PROPERTY_HANDLERS];
static int g_property_handler_count;
/* Optional: redraws an open sub-editor after the guard. Unbound, the guard still syncs every store and a reopen
 * shows the current size. */
static dirty_refresh_fn g_dirty_refresh;
static menu_of_fn g_menu_of;
static screen_by_index_fn g_screen_by_index;
static list_redraw_fn g_list_redraw;
static widget_resolve_fn g_widget_resolve;

static void grid_add_vec(void *panel,int id,const char *name,const uint32_t *label,const uint32_t *help,
    unsigned char enabled,const float *value,float min,float max,float step,float big_step,
    unsigned char integral,void *context,const char *extra,const void *extra_value)
{
    /* Native AddVec3 clears the context's values but appends to its separate float-pair range list. The panel reuses
     * that context for Grid Offset and room dimensions, so stale ranges would win on numeric entry. Only the range
     * count is reset; native code keeps ownership of the allocation and rebuilds the three ranges. */
    __try {
        unsigned char *c=(unsigned char*)context;
        int n=*(int*)(c+0xa8),cap=*(int*)(c+0xac);
        if(n>=0&&cap>=n&&cap<=65536&&(!cap||*(void**)(c+0xa0)))
            *(int*)(c+0xa8)=0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { }
    g_add_vec(panel,id,name,label,help,enabled,value,min,max,step,big_step,integral,context,extra,extra_value);
}

int sh_grid_editor_set_property_handler(sh_native_property_handler handler)
{
    int i;
    if(!g_change||!hook_is_installed((void*)g_change)||!handler)return 0;
    for(i=0;i<g_property_handler_count;++i)
        if(g_property_handlers[i]==handler)return 1;
    if(g_property_handler_count>=MAX_PROPERTY_HANDLERS)return 0;
    g_property_handlers[g_property_handler_count++]=handler;
    return 1;
}

static int blueprint_grid(void *normal,void *editor)
{
    unsigned char *e=(unsigned char*)editor,*data;sh_grid_size size;int instance;
    if(InterlockedCompareExchange(&g_failed,0,0)||*(int*)(e+0x23618)!=1||
       *(int*)(e+0x212b8+0x2c)!=1||(*(unsigned char*)((char*)normal+0x10)&0x10))return -1;
    data=*(unsigned char**)(e+0x204d0);if(!data)return -1;
    instance=*(int*)(data+0x20);
    if(instance<0||!g_read(data,instance,&size)||g_blocked(e+0x20990,0x1000))return -1;
    return instance;
}

static int grid_open_blueprint(unsigned char *e,int instance)
{
    int count=*(int*)(e+0x21078),*stack=*(int**)(e+0x21070);
    unsigned capacity=*(unsigned*)(e+0x2107c)&0x3fffffff;
    if(count<0||count>1024||(count&&(!stack||(unsigned)count>capacity)))return 0;
    /* Matches the native properties selection, replaces its stack top and runs the native Exit/Enter lifecycle.
     * OpenProperties also requests the Object camera, which Blueprint must not take; an empty stack closes through
     * the native camera-dependent default state. */
    *(int*)(e+0x22ef8)=instance;
    if(count)stack[count-1]=4;
    g_set_state(e,4);
    return *(int*)(e+0x23618)==4;
}

static void grid_blueprint_update(void *normal,void *mode,void *editor)
{
    unsigned char *e=(unsigned char*)editor;int instance;
    /* This one-frame refresh flag is consumed by the native handler; no panel is opened in a frame native selection
     * processing skips. */
    unsigned char refresh=e[0x2120c];
    g_blueprint_update(normal,mode,editor);
    if(refresh)return;
    __try {
        instance=blueprint_grid(normal,editor);
        if(instance>=0&&g_pressed(e+0x20,GRID_PROPERTIES_ACTION)) {
            /* Runs before EditorFrame clears the engine's input edges. */
            if(grid_open_blueprint(e,instance))backend_log("GRID: Blueprint opened selected room properties");
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        InterlockedExchange(&g_failed,1);
        backend_log("GRID: Blueprint properties shortcut disabled after an engine exception");
    }
}

static void grid_blueprint_help(void *normal,void *editor)
{
    g_blueprint_help(normal,editor);
    __try {
        if(blueprint_grid(normal,editor)>=0)
            g_action_help((unsigned char*)editor+0x211a8,GRID_PROPERTIES_ACTION,0x9f);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        InterlockedExchange(&g_failed,1);
        backend_log("GRID: Blueprint properties prompt disabled after an engine exception");
    }
}

/* What this panel last showed for its room, so a room whose size changed under an open panel (undo, a console edit or
 * a module index shift after a deletion) is never edited from stale panel values. */
static struct {void *panel,*map;int instance,valid;sh_grid_size size;} g_shown;
static void remember(void *panel,void *map,int instance,const sh_grid_size *size)
{g_shown.panel=panel;g_shown.map=map;g_shown.instance=instance;g_shown.size=*size;g_shown.valid=1;}
static void report(const char *format,int instance,const sh_grid_size *size)
{
    char message[200];
    snprintf(message,sizeof message,format,instance,size?size->xyz[0]:0,size?size->xyz[1]:0,size?size->xyz[2]:0);
    backend_log(message);
}

/* The native XYZ inspector keeps three copies of its value: the row value (+0x100, via SetVec3), the cancel-restore
 * value (+0xe8) and the open-time value (+0xf4, used by revert and the dirty marker). The open sub-editor's draft is
 * in the numeric-entry context (+0xd8 = panel+0x280): three entries (stride 0x38, float +0x30) in a list at +0x58,
 * plus snapshots at +0x70 (dirty comparison) and +0x88 (copied from the draft on open, restored by both cancel routes),
 * so a size shown after an outside change must reach the draft and every snapshot a cancel or revert can restore. */
static int show_entries(unsigned char *list,const float dims[3])
{
    unsigned char *entries=*(unsigned char**)list;int count=*(int*)(list+8),capacity=*(int*)(list+12);unsigned i;
    if(!entries||count!=3||capacity<count||capacity>65536)return 0;
    for(i=0;i<3;++i)*(float*)(entries+i*0x38+0x30)=dims[i];
    return 1;
}
/* The open sub-editor is idMenuManager_ContextList_Vec (menu +0xa10) screen 10, bound to this context at +0x1b8 and
 * +0x1e8 when the row highlights. Its text and the row's dirty marker (+0xc8) are recomputed only by native code, so
 * this runs the native key-path redraw once the stores hold the shown size. */
static void show_redraw(unsigned char *inspector,unsigned char *ctx)
{
    unsigned char *owner,*menu,*manager,*screen;
    g_dirty_refresh(inspector);
    if(!inspector[0x29])return; /* the sub-editor is not open */
    owner=*(unsigned char**)(inspector+0x48);if(!owner)return;
    menu=(unsigned char*)g_menu_of(owner);if(!menu)return;
    manager=*(unsigned char**)(menu+0xa10);if(!manager)return;
    screen=(unsigned char*)g_screen_by_index(manager,10);
    if(!screen||*(unsigned char**)(screen+0x1b8)!=ctx||*(unsigned char**)(screen+0x1e8)!=ctx)return;
    if(g_widget_resolve(screen))g_list_redraw(screen);
}
static void show_size(unsigned char *panel,unsigned char *inspector,const float dims[3],int outside)
{
    unsigned char *ctx;
    g_set_vec(inspector,dims);
    __try {
        ctx=*(unsigned char**)(inspector+0xd8);
        if(!ctx||ctx!=panel+0x280||!show_entries(ctx+0x58,dims))return;
        if(outside){
            /* An outside size becomes the baseline for every cancel and revert; a limited user edit (outside == 0)
             * keeps them, so its cancel returns to the size the user last accepted. */
            memcpy(inspector+0xe8,dims,sizeof(float)*3);
            memcpy(inspector+0xf4,dims,sizeof(float)*3);
            show_entries(ctx+0x70,dims);
            show_entries(ctx+0x88,dims);
        }
        if(g_list_redraw)show_redraw(inspector,ctx);
    } __except(EXCEPTION_EXECUTE_HANDLER) { }
}

static void grid_changed(void *panel,void *inspector,int action)
{
    unsigned char *p=(unsigned char*)panel,*v=(unsigned char*)inspector;
    sh_grid_size current,next;sh_grid_warp check;
    float dims[3],requested[3];unsigned i;int instance,adjusted=0,outside=0;void *map;
    /* The null guard at the original entry precedes our detour, and other native IDs reach their original dispatcher
     * with unchanged arguments. The hook serves the settings tab and entity properties whether or not the Grid Room
     * inspector installed. */
    {
        int hi;
        for(hi=0;hi<g_property_handler_count;++hi)
            if(g_property_handlers[hi](panel,inspector,action))return;
    }
    if(!g_populate||*(const int*)(v+0x40)!=GRID_PROPERTY_SIZE){g_change(panel,inspector,action);return;}
    if(InterlockedCompareExchange(&g_failed,0,0)){
        backend_log("GRID: room size edit ignored; the properties adapter was disabled by an earlier engine exception");return;}
    __try {
        map=*(void**)(p+0x1c0);instance=*(int*)(p+0x1dc);
        if(!g_read(map,instance,&current)){
            report("GRID: room size edit ignored; module %d is no longer a Grid Room",instance,NULL);return;}
        if(g_shown.valid&&g_shown.panel==panel&&g_shown.map==map&&g_shown.instance==instance&&
           memcmp(g_shown.size.xyz,current.xyz,sizeof current.xyz)){
            report("GRID: module %d changed size since this panel showed it (now %u x %u x %u); showing the current size, edit again",
                instance,&current);
            goto stale;
        }
        memcpy(requested,v+0x100,sizeof requested);
        if(!sh_grid_clamp(current.kind,requested,&next))goto restore;
        for(i=0;i<3;++i){
            dims[i]=(float)next.xyz[i];
            if(dims[i]!=requested[i])adjusted=1;
        }
        {
            if(!sh_grid_warp_init(&next,&check)||!g_apply(map,instance,&next))goto restore;
            if(!g_read(map,instance,&next))goto restore;
            for(i=0;i<3;++i){dims[i]=(float)next.xyz[i];if(dims[i]!=requested[i])adjusted=1;}
        }
        remember(panel,map,instance,&next);
        if(adjusted)show_size(p,v,dims,0);
        return;
stale:
        outside=1;
restore:
        /* The adapter has logged why; the row and the sub-editor show what the room really is, so no later Esc,
         * cancel or reopen applies a value the room does not have. */
        for(i=0;i<3;++i)dims[i]=(float)current.xyz[i];
        remember(panel,map,instance,&current);
        show_size(p,v,dims,outside);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        InterlockedExchange(&g_failed,1);
        backend_log("GRID: native properties disabled after an engine exception");
    }
}

static void grid_populate(void *panel,int instance,void *map,void *settings,void *editor_settings)
{
    unsigned char *p=(unsigned char*)panel;sh_grid_size size;float dims[3];
    uint32_t label,description;unsigned i;
    g_populate(panel,instance,map,settings,editor_settings);
    if(InterlockedCompareExchange(&g_failed,0,0))return;
    __try {
        /* A rejected native panel enter must not expose stale panel storage. */
        if(*(void**)(p+0x1c0)!=map||*(int*)(p+0x1dc)!=instance||!g_read(map,instance,&size))return;
        for(i=0;i<3;++i)dims[i]=(float)size.xyz[i];
        label=g_hash("#str_smp_grid_room_size");
        description=g_hash(size.kind==SH_GRID_MODERN?
            "#str_smp_grid_room_modern_help":"#str_smp_grid_room_classic_help");
        /* +0x280 is the panel's constructed numeric-entry context, reused by native grid-offset XYZ settings; its
         * owner outlives this inspector. The edit adapter checks per-axis door limits and the shared native XYZ
         * inspector supplies the overall numeric range. */
        grid_add_vec(panel,GRID_PROPERTY_SIZE,"Grid Room Size",&label,&description,
            1,dims,1,65534,1,16,1,p+0x280,NULL,NULL);
        remember(panel,map,instance,&size);
        {void *list=*(void**)(p+0x258);
            if(list)((void(*)(void*))(*(void***)list)[3])(list);}
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        InterlockedExchange(&g_failed,1);
        backend_log("GRID: native properties construction failed");
    }
}


int sh_native_property_hook_install(const sig_result *results,size_t count)
{
    const sig_result *change;
    if(g_change)return hook_is_installed((void*)g_change);
    change=sig_ok(results,count,"GridPropertyChanged");
    if(!change)return 0;
    /* Change's entry has a null branch, so its non-null body is hooked at +9 and 17 position-independent bytes are
     * stolen; the branch and its destination are untouched. */
    g_change=(change_fn)hook_prepare((void*)(change->addr+9),(void*)grid_changed,17);
    if(!g_change)return 0;
    if(hook_commit((void*)g_change)!=B2_PATCH_OK){
        if(hook_unpatch((void*)g_change))g_change=NULL;
        return 0;
    }
    return 1;
}

int sh_grid_editor_install(const sig_result *results,size_t count,
                            sh_grid_editor_read_fn read,sh_grid_editor_apply_fn apply)
{
    const sig_result *populate,*add,*set,*hash,*update,*help,*pressed,*blocked,*state,*action_help;
    if(!read||!apply)return 0;
    if(g_populate&&g_add_vec&&g_blueprint_update&&g_blueprint_help&&
        hook_is_installed((void*)g_populate)&&hook_is_installed((void*)g_add_vec)&&
       hook_is_installed((void*)g_blueprint_update)&&hook_is_installed((void*)g_blueprint_help))return 1;
    if(g_populate||g_add_vec||g_blueprint_update||g_blueprint_help)return 0;
    if(!sh_native_property_hook_install(results,count))return 0;
    populate=sig_ok(results,count,"GridModuleProperties");
    add=sig_ok(results,count,"GridAddVec3");set=sig_ok(results,count,"GridSetVec3");hash=sig_ok(results,count,"StridsHash");
    update=sig_ok(results,count,"GridBlueprintUpdate");help=sig_ok(results,count,"GridBlueprintHelp");
    pressed=sig_ok(results,count,"GridInputPressed");blocked=sig_ok(results,count,"GridPropertiesBlocked");
    state=sig_ok(results,count,"GridSetEditorState");action_help=sig_ok(results,count,"GridAddActionHelp");
    if(!populate||!add||!set||!hash||!update||!help||!pressed||!blocked||!state||!action_help)return 0;
    g_read=read;g_apply=apply;g_set_vec=(set_vec_fn)set->addr;g_hash=(hash_fn)hash->addr;
    g_pressed=(pressed_fn)pressed->addr;g_blocked=(blocked_fn)blocked->addr;
    g_set_state=(set_state_fn)state->addr;g_action_help=(action_help_fn)action_help->addr;
    {const sig_result *dirty=sig_ok(results,count,"GridPropertyDirtyRefresh"),*menu=sig_ok(results,count,"GridMenuOf"),
        *screen=sig_ok(results,count,"MenuScreenByIndex"),*redraw=sig_ok(results,count,"ContextListRedraw"),
        *resolve=sig_ok(results,count,"SwfWidgetResolve");
     if(dirty&&menu&&screen&&redraw&&resolve){
        g_dirty_refresh=(dirty_refresh_fn)dirty->addr;g_menu_of=(menu_of_fn)menu->addr;
        g_screen_by_index=(screen_by_index_fn)screen->addr;g_widget_resolve=(widget_resolve_fn)resolve->addr;
        g_list_redraw=(list_redraw_fn)redraw->addr;
     } else backend_log("GRID: sub-editor redraw unavailable (signatures not resolved); after an outside size change, reopen the X/Y/Z editor to see the current size");}
    /* Populate steals 16 register/stack-only bytes. The change hook is shared with the settings tab and stays
     * installed whatever happens below. */
    g_populate=(populate_fn)hook_prepare((void*)populate->addr,(void*)grid_populate,16);
    /* AddVec3's first 18 bytes only save registers and establish its frame. */
    g_add_vec=(add_vec_fn)hook_prepare((void*)add->addr,(void*)grid_add_vec,18);
    /* The normal Blueprint handlers' first 15 bytes are complete instructions without relative operands in both
     * renderers. */
    g_blueprint_update=(blueprint_update_fn)hook_prepare((void*)update->addr,(void*)grid_blueprint_update,15);
    g_blueprint_help=(blueprint_help_fn)hook_prepare((void*)help->addr,(void*)grid_blueprint_help,15);
    if(g_populate&&g_add_vec&&g_blueprint_update&&g_blueprint_help&&
        hook_commit((void*)g_populate)==B2_PATCH_OK&&
        hook_commit((void*)g_add_vec)==B2_PATCH_OK&&
        hook_commit((void*)g_blueprint_update)==B2_PATCH_OK&&hook_commit((void*)g_blueprint_help)==B2_PATCH_OK){
        backend_log("GRID: native module dimension inspector and Blueprint X shortcut installed");return 1;}
    if(g_blueprint_help&&hook_unpatch((void*)g_blueprint_help))g_blueprint_help=NULL;
    if(g_blueprint_update&&hook_unpatch((void*)g_blueprint_update))g_blueprint_update=NULL;
    if(g_add_vec&&hook_unpatch((void*)g_add_vec))g_add_vec=NULL;
    if(g_populate&&hook_unpatch((void*)g_populate))g_populate=NULL;
    return 0;
}
