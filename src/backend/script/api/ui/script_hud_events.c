/* Local HUD impulses on build 13954591. Keep every original call outside
 * the observer's fault boundary. Never hold a lock across the engine. */
#ifndef SH_SCRIPT_PURE
#include "script_hud_live.h"
#include "../../../hook.h"
#include "../../../backend_log.h"
#include "../player/script_api_player.h"

typedef struct observation {
    long epoch;
    uint32_t spawn;
    sh_hud_event event;
} observation;

static int start(observation *o, hud_ptr owner, const char *kind)
{
    if (!sh_hud_observing()) return 0;
    o->epoch = sh_hud_generation();
    hud_ptr p = sh_script_api_local_player();
    if (!p || (owner && p != owner) || !sh_hud_local_spawn(&o->spawn)) return 0;
    sh_script_api_now_ms(&o->event.time_ms);
    COPY(o->event.kind, kind);
    return 1;
}
static void emit(observation *o)
{
    uint32_t spawn;
    if (sh_hud_local_spawn(&spawn) && spawn == o->spawn)
        sh_hud_enqueue(&o->event, spawn, o->epoch);
}

static void (*notify)(hud_ptr, hud_ptr);
static void (*pickup)(hud_ptr, hud_ptr, int);
static void (*kill)(hud_ptr, hud_ptr);
static void (*flags)(hud_ptr, hud_ptr, hud_ptr, char, unsigned char, hud_ptr);
static void (*flash)(hud_ptr, char);
static void (*play)(hud_ptr, int, int);
static void (*stop)(hud_ptr);
static void (*popup)(hud_ptr, int, uintptr_t, uintptr_t);
static void (*transmission)(hud_ptr, int);
static void (*codex)(hud_ptr, int, hud_ptr);
static void (*callout)(hud_ptr, hud_ptr, hud_ptr, hud_ptr, int, hud_ptr);
static void (*set_visible)(hud_ptr, char, char);

static void on_notify(hud_ptr h, hud_ptr n)
{
    observation o = {0};
    int count = -1;
    __try {
        if (start(&o,h-SH_HUD_PLAYER_HUD_OFF,"notification")) {
            o.event.type_mask = INT32_AT(n,0);
            hud_ptr s = hud_list_row(n+0x48,0,0x30), id = hud_list_row(n+0x18,0,4);
            if (s) STR(o.event.pickup.text,s);
            else if (id) LABEL(o.event.pickup.text,INT32_AT(id,0));
            count = hud_count(h+0x2f0,4096);
        }
    } __except (UI_FAULT) { count = -1; }
    notify(h,n);
    __try {
        if (count >= 0 && hud_count(h+0x2f0,4096) > count) emit(&o);
    } __except (UI_FAULT) { }
}

static void on_pickup(hud_ptr h, hud_ptr item, int amount)
{
    observation o = {0};
    int count = -1;
    __try {
        if (start(&o,h-SH_HUD_PLAYER_HUD_OFF,"pickup")) {
            hud_ptr d = PTR(item,0x30);
            if (d) {
                ASSET(o.event.pickup.item_decl,d);
                ASSET(o.event.pickup.icon,PTR(d,0x108));
                o.event.is_weapon = hud_is(item,"idWeapon") || hud_is(d,"idDeclWeapon");
            }
            o.event.pickup.amount = amount;
            count = hud_count(h+0x1a0,4096);
        }
    } __except (UI_FAULT) { count = -1; }
    pickup(h,item,amount);
    __try {
        if (count >= 0 && hud_count(h+0x1a0,4096) > count) {
            STR(o.event.pickup.text,hud_list_row(h+0x1a0,count,0x30));
            emit(&o);
            if (o.event.is_weapon) { COPY(o.event.kind,"weapon_pickup"); emit(&o); }
        }
    } __except (UI_FAULT) { }
}

static void on_kill(hud_ptr h, hud_ptr source)
{
    kill(h,source);
    __try {
        observation o = {0};
        if (start(&o,h-SH_HUD_PLAYER_HUD_OFF,"kill_feed")) {
            hud_ptr list = h+0x44c0;
            hud_ptr row = hud_list_row(list,hud_count(list,6)-1,0x58);
            if (row && INT32_AT(row,0x34) == INT32_AT(source,0x40)) {
                STR(o.event.kill.victim,row);
                o.event.kill.points = INT32_AT(row,0x30);
                o.event.kill.xp = INT32_AT(row,0x38);
                emit(&o);
            }
        }
    } __except (UI_FAULT) { }
}

/* The feedback component issues the flash through the player. Match
 * nested deliveries by thread, and emit only at the accepted flash. */
static __declspec(thread) observation *feedback;
static void on_flags(hud_ptr d, hud_ptr target, hud_ptr source, char flag, unsigned char bits, hud_ptr decl)
{
    observation o = {0}, *prev = feedback;
    __try {
        if (target && start(&o,d-0x38760,"hit_confirmed")) {
            ASSET(o.event.decl,decl);
            o.event.hit.critical = bits & 1;
            o.event.hit.weakspot = !!(bits & 2);
            o.event.hit.headshot = !!(bits & 4);
            feedback = &o;
        }
    } __except (UI_FAULT) { }
    __try { flags(d,target,source,flag,bits,decl); }
    __finally { feedback = prev; }
}

static void on_flash(hud_ptr p, char critical)
{
    observation o = {0};
    int before = -1;
    __try {
        if (start(&o,p,"hit_confirmed")) before = INT32_AT(p,0x45f80);
    } __except (UI_FAULT) { o.event.kind[0] = 0; }
    flash(p,critical);
    __try {
        if (!o.event.kind[0]) return;
        int began = INT32_AT(p,0x45f80);
        long long duration = (long long)INT32_AT(p,0x45f7c) - began;
        if (duration > 0 && duration <= INT_MAX &&
            (before != began || llabs((long long)o.event.time_ms-began) <= 1)) {
            if (feedback && feedback->spawn == o.spawn && feedback->epoch == o.epoch) o = *feedback;
            o.event.time_ms = began;
            o.event.flash_ms = (int)duration;
            o.event.hit.critical = critical != 0 || o.event.hit.critical;
            o.event.hit.active = 1;
            emit(&o);
        }
    } __except (UI_FAULT) { }
}

static void speaker_info(sh_hud_speaker *s, hud_ptr ent)
{
    static const char *const kinds[] = {"vega","demonic","facility","origin","campaign","2d","3d"};
    const sh_script_engine *e = sh_script_api_engine();
    char name[256] = "", key[300];
    s->entity_index = INT32_AT(ent,0xcc0);
    s->is_global = BYTE_AT(ent,0xc90);
    ASSET(s->sound,PTR(ent,0xc88));
    COPY(s->kind,s->is_global ? "2d" : "3d");
    if (e->def_name && e->def_name(ent,name,sizeof name)) {
        const char *leaf = strrchr(name,'/');
        for (int i=0; i<_countof(kinds); i++) {
            snprintf(key,sizeof key,"%s_speaker",kinds[i]);
            if (!_stricmp(leaf ? leaf+1 : name,key)) COPY(s->kind,kinds[i]);
        }
    }
    snprintf(s->emblem,sizeof s->emblem,"textures/guis/snapmaps/entity_icons/audio/%s_speaker",s->kind);
    snprintf(key,sizeof key,"#str_snapentity_audio_%s_speaker",s->kind);
    char *label = sh_strids_label(key);
    COPY(s->label,label ? label : s->kind);
    free(label);
    snprintf(key,sizeof key,"#str_%s",s->sound);
    label = sh_strids_label(key);
    COPY(s->subtitle,label);
    free(label);
}

static void on_play(hud_ptr ent, int pitch, int volume)
{
    uint64_t old = 0;
    __try { old = UI_FIELD(ent,0xcb8,uint64_t); } __except (UI_FAULT) { }
    play(ent,pitch,volume);
    __try {
        observation o = {0};
        if (!start(&o,NULL,"speaker_start")) return;
        speaker_info(&o.event.speaker,ent);
        if (old) { COPY(o.event.kind,"speaker_stop"); emit(&o); }
        uint64_t handle = UI_FIELD(ent,0xcb8,uint64_t);
        hud_ptr g = sh_entity_gamemgr();
        hud_ptr audio = VFN(g,0x50,hud_ptr (*)(hud_ptr))(g);
        if (handle && audio && VFN(audio,0x70,char (*)(hud_ptr,uint64_t))(audio,handle)) {
            COPY(o.event.kind,"speaker_start");
            emit(&o);
        }
    } __except (UI_FAULT) { }
}

static void on_stop(hud_ptr ent)
{
    observation o = {0};
    int seen = 0;
    __try {
        if (UI_FIELD(ent,0xcb8,uint64_t) && start(&o,NULL,"speaker_stop")) {
            speaker_info(&o.event.speaker,ent);
            seen = 1;
        }
    } __except (UI_FAULT) { }
    stop(ent);
    __try { if (seen) emit(&o); } __except (UI_FAULT) { }
}

static void on_callout(hud_ptr g, hud_ptr decl, hud_ptr who, hud_ptr tag, int team, hud_ptr extra)
{
    callout(g,decl,who,tag,team,extra);
    __try {
        observation o = {0};
        if (!decl || !start(&o,NULL,"callout")) return;
        sh_hud_callout *c = &o.event.callout;
        LABEL(c->text,INT32_AT(decl,0x90));
        if (BYTE_AT(decl,0xd0)) {
            LABEL(c->header,INT32_AT(decl,0xd4));
            LABEL(c->subheader,INT32_AT(decl,0xd8));
            hud_color(c->color,decl+0xdc);
        } else {
            LABEL(c->subheader,INT32_AT(decl,0x94));
            for (int i=0; i<4; ++i) c->color[i] = 1;
        }
        c->active = *c->text || *c->header || *c->subheader;
        if (c->active) { c->remaining_ms = 3000; emit(&o); }
    } __except (UI_FAULT) { }
}

/* Display consumes the front row. Copy before dequeue, then check that
 * this screen accepted it. The codex menu is a different manager. */
static const int lists[] = {0x218,0x238,0x258}, widgets[] = {0x1d8,0x200,0x208};
static int message_begin(observation *o, hud_ptr u, int index, int now)
{
    static const char *const kinds[] = {"popup_message","transmission","codex_notify"};
    static const char *const faces[] = {"none","Samuel","VEGA","Olivia","Doomguy","Scientist"};
    static const char *const modes[] = {"letter","word","sentence"};
    __try {
        int off = lists[index];
        if (INT32_AT(u,off+24) > now || !hud_count(u+off,4096) ||
            !start(o,NULL,kinds[index]) || u != hud_screen(sh_script_api_local_player())) return 0;
        hud_ptr data = PTR(u,off);
        if (!index) {
            STR(o->event.popup.message,data);
            o->event.popup.active = 1;
        } else if (index == 1) {
            sh_hud_transmission *t = &o->event.transmission;
            STR(t->message,data);
            STR(t->speaker,data+0x30);
            t->face = INT32_AT(data,0x68);
            COPY(t->face_name,faces[(unsigned)t->face < 6 ? t->face : 0]);
            int mode = INT32_AT(data,0x88);
            COPY(t->decryption_mode,modes[(unsigned)mode < 3 ? mode : 0]);
            t->incoming_intro = BYTE_AT(data,0x8c);
            t->encrypted = BYTE_AT(data,0x8d);
            t->active = 1;
        } else {
            sh_hud_codex_banner *c = &o->event.codex;
            o->event.show_type = INT32_AT(data,4);
            STR(c->header,data+8);
            STR(c->title,data+0x38);
            STR(c->subtitle,data+0x68);
            ASSET(c->image,PTR(data,0x1d0));
            c->active = o->event.show_type != 2;
        }
        return hud_count(u+off,4096);
    } __except (UI_FAULT) { return 0; }
}

static void message_end(observation *o, hud_ptr u, int index, int now, int count)
{
    __try {
        int off = lists[index];
        int remaining = millis((long long)INT32_AT(u,off+24) - now);
        if (count && hud_count(u+off,4096) < count) {
            if (!index) o->event.popup.duration_ms = remaining;
            else if (index == 1) o->event.transmission.duration_ms = remaining;
            else o->event.codex.remaining_ms = remaining;
            emit(o);
        }
        uint32_t hide, show, special, force;
        sh_script_hud_stock_masks(&hide,&show,&special,&force);
        uint32_t spawn;
        if ((hide & 0x100) && remaining && set_visible && sh_hud_local_spawn(&spawn) &&
            u == hud_screen(sh_script_api_local_player())) {
            hud_ptr widget = PTR(u,widgets[index]);
            if (widget && PTR(widget,8)) set_visible(PTR(widget,8),0,0);
        }
    } __except (UI_FAULT) { }
}

static void on_popup(hud_ptr u, int now, uintptr_t a, uintptr_t b)
{
    observation o = {0};
    int count = message_begin(&o,u,0,now);
    popup(u,now,a,b);
    message_end(&o,u,0,now,count);
}
static void on_transmission(hud_ptr u, int now)
{
    observation o = {0};
    int count = message_begin(&o,u,1,now);
    transmission(u,now);
    message_end(&o,u,1,now,count);
}
static void on_codex(hud_ptr u, int now, hud_ptr p)
{
    observation o = {0};
    int count = message_begin(&o,u,2,now);
    codex(u,now,p);
    message_end(&o,u,2,now,count);
}

static struct {
    sh_sig_id id;
    size_t stolen;
    void *detour;
    void **original;
    void *target;
} observers[] = {
    {SH_SIG_HudFlags, 14, on_flags, (void **)&flags},
    {SH_SIG_HudFlash, 16, on_flash, (void **)&flash},
    {SH_SIG_HudKill, 17, on_kill, (void **)&kill},
    {SH_SIG_HudPlay, 20, on_play, (void **)&play},
    {SH_SIG_HudStop, 20, on_stop, (void **)&stop},
    {SH_SIG_HudPopup, 18, on_popup, (void **)&popup},
    {SH_SIG_HudTransmission, 21, on_transmission, (void **)&transmission},
    {SH_SIG_HudCodex, 21, on_codex, (void **)&codex},
    {SH_SIG_HudCallout, 21, on_callout, (void **)&callout},
    {SH_SIG_HudPickup, 14, on_pickup, (void **)&pickup},
    {SH_SIG_UiNotify, 15, on_notify, (void **)&notify},
};

void sh_hud_observe(const uint8_t *base)
{
    sh_hud_readers_init(base);
    set_visible = hud_sig(base,SH_SIG_SwfSpriteSetVisible);
    for (int i=0; i<_countof(observers); i++)
        observers[i].target = hud_sig(base,observers[i].id);
}

/* Install on first use, after boot has resolved all modules. The update
 * sound action changes pitch and volume only. It never changes identity. */
void sh_hud_observe_start(void)
{
    static int installed;
    if (installed) return;
    installed = 1;
    sh_script_player_observe_attack(sh_hud_attack);
    for (int i=0; i<_countof(observers); i++) {
        void *target = observers[i].target, *handler = observers[i].detour;
        size_t bytes = observers[i].stolen;
        void *t = NULL;
        if (target) switch (observers[i].id) {
        case SH_SIG_HudFlags: t = hook_prepare_relative_jcc(target,handler,bytes,3); break;
        case SH_SIG_HudStop: t = hook_prepare_rip_load(target,handler,bytes,13); break;
        case SH_SIG_HudPickup: t = hook_prepare_relative_call(target,handler,bytes,9); break;
        default: t = hook_prepare(target,handler,bytes); break;
        }
        *observers[i].original = t;
        if (!t || hook_commit(t) != B2_PATCH_OK) {
            if (t) hook_unpatch(t);
            *observers[i].original = NULL;
            char message[128];
            _snprintf_s(message,sizeof message,_TRUNCATE,"HUD: observer %s unavailable",sh_sig_name(observers[i].id));
            backend_log(message);
        }
    }
}
#endif
