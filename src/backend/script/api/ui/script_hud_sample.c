/* Shared layouts for the pinned VK and GL images. Copy I_work before
 * masking. Inventory, effects, match data and POIs have independent owners. */
#ifndef SH_SCRIPT_PURE
#include "script_hud_live.h"
#include "../player/script_api_player.h"
#include "../../../engine_build.h"
#include "../../../engine_cvar_read.h"
#include "../../../typeinfo.h"

typedef struct sample {
    hud_ptr p, h, info, game, coop, model, vars;
    int now, ticks, player, team;
    sh_hud_state *out;
} sample;

static float (*health_fraction)(hud_ptr);
static const float *(*render_origin)(hud_ptr);
static const char *(*player_name)(hud_ptr);
static unsigned char (*eligible)(hud_ptr,hud_ptr);
static hud_ptr *shell;
static hud_ptr zoffsets[4];
static SRWLOCK input_lock = SRWLOCK_INIT;
static int input_since, input_held;
static long input_epoch;
static uint32_t input_spawn;

void sh_hud_attack(void *p, int down)
{
    uint32_t id;
    int time;
    if (!sh_hud_observing() || p != sh_script_api_local_player() || !sh_hud_local_spawn(&id) || !sh_script_api_now_ms(&time)) return;
    long epoch = sh_hud_generation();
    AcquireSRWLockExclusive(&input_lock);
    if (!input_held || id != input_spawn || input_epoch != epoch) input_since = time;
    input_epoch = epoch;
    input_spawn = id;
    input_held = down;
    ReleaseSRWLockExclusive(&input_lock);
}

void sh_hud_readers_init(const uint8_t *base)
{
    static const char *const offsets[] = {"poi_PlayerBaseOffset","poi_snapPlayerBaseOffset",
                                           "poi_snapAiBaseOffset","poi_snapEntityBaseOffset"};
    const void *slot = (const void *)glb_resolve(base,"cvar_system_slot",NULL);
    for (int i=0; i<4; i++) zoffsets[i] = sh_engine_cvar_find(slot,SH_IDCVAR_NAME_FOR_LOOKUP,offsets[i]);
    shell = (hud_ptr *)glb_resolve(base,"shell_ptr_slot",NULL);
    eligible = hud_sig(base,SH_SIG_HudEligible);
    health_fraction = hud_sig(base,SH_SIG_HudHealth);
    render_origin = hud_sig(base,SH_SIG_HudOrigin);
    player_name = hud_sig(base,SH_SIG_HudPlayerName);
}

static void equipment(sample *s, sh_hud_equipment *e)
{
    hud_ptr p = s->p, props = PTR(p,0x3db50), suit = PTR(p,0x55c30);
    if (!props) return;
    hud_ptr row = hud_list_row(props+0x640,INT32_AT(p,0xcb30),8);
    hud_ptr decl = row ? PTR(row,0) : NULL;
    if (!decl) return;
    e->available = 1;
    ASSET(e->decl,decl);
    LABEL(e->name,INT32_AT(decl,0xfc));
    ASSET(e->icon,PTR(decl,0x108));
    ASSET(e->quick_icon,PTR(decl,0x118));
    e->charges = INT32_AT(p,0xcb50);
    hud_ptr cap = suit ? PTR(suit,0x3f8) : NULL;
    hud_ptr cooldown = suit ? PTR(suit,0x3f0) : NULL;
    e->max_charges = cap ? INT32_AT(cap,0x234) : INT32_AT(props,0x674);
    float seconds = cooldown ? real_at(cooldown,0x230) : real_at(props,0x670);
    float length = truncf(seconds*960);
    e->ready = e->charges > 0;
    e->progress = e->charges >= e->max_charges || length <= 0 ? 1 :
        1-unit((float)((long long)INT32_AT(p,0xcb48)-s->ticks)/length);
}

static void read_vitals(sample *s, uint32_t spawn)
{
    hud_ptr p = s->p, h = s->h;
    sh_hud_vitals *v = &s->out->vitals;
    v->health = real_at(p,0x43bd4);
    v->max_health = real_at(p,0x43bcc);
    v->armor = real_at(p,0x43c20);
    v->max_armor = real_at(p,0x43c18);
    v->alive = v->health > 0;
    v->sprinting = BYTE_AT(p,0x27ca0);
    v->stamina = unit(real_at(p,0x27c78));
    v->stamina_recharging = BYTE_AT(p,0x27cac);
    v->jumping = BYTE_AT(p,0x27709);
    v->jump_count = INT32_AT(p,0x14e58+0x1e9c);
    v->max_jumps = INT32_AT(p,0x14e58+0x1ea4);
    int glide = INT32_AT(p,0x276e8);
    hud_ptr thruster = PTR(p,0x55c68);
    if (glide > 0 && thruster && PTR(thruster,0x30)) {
        float ticks = truncf(960*real_at(PTR(thruster,0x30),0x338));
        v->gliding = 1;
        if (ticks > 0) v->glide_frac = 1-unit((float)((long long)s->ticks-glide)/ticks);
    }
    v->god_mode = !!(BYTE_AT(p,0x45ea8)&2);
    v->infinite_health = !!(BYTE_AT(p,0x45ea8)&4);
    long long remaining = (long long)INT32_AT(p,0x45eac)-s->ticks;
    v->invulnerable_ms = millis(remaining);
    v->invulnerable = v->god_mode || remaining>0 || (BYTE_AT(p,0x45ea9)&1) || BYTE_AT(p,0x46e6c);
    if (BYTE_AT(p,0x46e6c)) {
        int now = VFN(s->game,0x220,int (*)(hud_ptr,int))(s->game,0);
        v->invulnerable_ms = (int)min(INT_MAX,max(v->invulnerable_ms,(long long)INT32_AT(p,0x46e68)-now));
    }
    AcquireSRWLockShared(&input_lock);
    if (input_held && input_epoch == sh_hud_generation() && spawn == input_spawn)
        v->attack_held_s = (float)max(0LL,(long long)s->out->time_ms-input_since)/1000;
    ReleaseSRWLockShared(&input_lock);
    sh_hud_hazards *z = &v->hazards;
    sh_hud_channel *channels[] = {&z->channels.fire,&z->channels.radiation,&z->channels.lava,
                                  &z->channels.bio,&z->channels.xenon};
    static const char *const names[] = {"fire","radiation","lava","bio","xenon"};
    for (int i=0; i<5; i++) {
        sh_hud_channel *c = channels[i];
        c->damage = unit(real_at(h,0x70c+4*i));
        c->warning = unit(real_at(h,0x720+4*i));
        if (!z->active && (c->damage || c->warning)) {
            z->active = 1;
            COPY(z->active_type,names[i]);
            z->warning = c->warning;
            z->damage = c->damage;
        }
    }
    hud_ptr sec = s->info+0x10e0;
    v->keys.classic_flags = INT32_AT(s->info,0xe58);
    v->keys.security = (sh_hud_security){sec[1],sec[2],sec[3],sec[8],sec[9]};
    sh_hud_keys_by_color *k = &v->keys.cards, *b = &v->keys.skulls;
    int *counts[] = {&k->red,&k->green,&k->blue,&k->yellow,&k->gray,&b->red,&b->green,&b->blue,&b->yellow,&b->gray};
    for (int i=0; s->coop && i<hud_count(p+0x28040,1024); i++) {
        hud_ptr item = hud_ref(hud_list_row(p+0x28040,i,32),"idSnapDroppable");
        hud_ptr d = item ? PTR(item,0xca0) : NULL;
        if (!d || (INT32_AT(d,0x68)!=2 && INT32_AT(d,0x68)!=3)) continue;
        for (int j=0; j<10; j++) if (PTR(s->coop,0x7750+j*8)==d) { (*counts[j])++; break; }
    }
    for (int i=0; i<hud_count(p+0x28a40,10); i++) {
        hud_ptr effect = PTR(hud_list_row(p+0x28a40,i,8),0);
        if (!effect || BYTE_AT(effect,0x3a0) || BYTE_AT(effect,0x3cc)) continue;
        hud_ptr d = PTR(effect,0x398);
        float duration = real_at(effect,0x3bc);
        int left = INT32_AT(effect,0x58);
        if (!d || (left <= 0 && duration != -1)) continue;
        sh_hud_powerup *r = &v->powerups[v->n_powerups++];
        ASSET(r->decl,d);
        LABEL(r->name,INT32_AT(d,0xd4));
        if (!*r->name) COPY(r->name,r->decl);
        ASSET(r->icon,PTR(d,0x100));
        r->duration_ms = duration;
        r->is_powerup = BYTE_AT(d,0xf7);
        r->indefinite = duration == -1;
        r->remaining_ms = max(0,left);
        r->fraction = duration > 0 ? unit(left/duration) : 1;
        r->paused = BYTE_AT(effect,0x3a1);
    }
    equipment(s,&v->equipment);
}

static void ammo_pools(hud_ptr list, sh_hud_ammo_pools *a)
{
    static const char *const names[] = {"bullets","shells","rockets","cells","bfg","fuel"};
    sh_hud_pool *pools[] = {&a->bullets,&a->shells,&a->rockets,&a->cells,&a->bfg,&a->fuel};
    hud_ptr ammo[256];
    int n = 0;
    for (int i=0; i<hud_count(list,4096) && n<_countof(ammo); i++) {
        hud_ptr item = hud_ref(hud_list_row(list,i,32),"idAmmoItem");
        if (item && PTR(item,0x30)) ammo[n++] = item;
    }
    for (int i=0; i<n && a->n_list<_countof(a->list); i++) {
        hud_ptr item = ammo[i], d = PTR(item,0x30);
        /* Shared aliases are already in this same list. Only read roots,
         * so a malformed cycle can never reach a recursive native getter. */
        hud_ptr shared = PTR(d,0x338);
        int skip = shared != NULL;
        for (int j=0; j<i; j++)
            if (item==ammo[j]) { skip=1; break; }
        if (skip) continue;
        sh_hud_ammo *r = &a->list[a->n_list++];
        ASSET(r->decl,d);
        LABEL(r->label,INT32_AT(d,0xfc));
        r->count = VFN(item,0x90,int (*)(hud_ptr))(item);
        r->max = VFN(item,0x98,int (*)(hud_ptr))(item);
        const char *prefix = "ammo/zion/sharedammopool/";
        if (!_strnicmp(r->decl,prefix,strlen(prefix)))
            for (int j=0; j<6; j++) if (!_stricmp(r->decl+strlen(prefix),names[j]))
                *pools[j] = (sh_hud_pool){r->count,r->max,1};
    }
}

static void weapon(sample *s)
{
    hud_ptr info = s->info, item = hud_ref(info+0xe0,"idWeapon");
    if (!item) {
        hud_ptr cur = VFN(s->p,0xb28,hud_ptr (*)(hud_ptr))(s->p);
        if (hud_is(cur,"idWeapon")) item = cur;
    }
    hud_ptr d = item ? PTR(item,0x30) : PTR(info,0x148);
    hud_ptr row = info+0x278;
    if (d && PTR(row,0x18)!=d && PTR(row,0x40)==d) row += 0x28;
    if (!d) d = PTR(row,0x18);
    sh_hud_weapon *w = &s->out->stock_weapon;
    ammo_pools(s->p+0x9900,&w->ammo_pools);
    ASSET(w->decl,d);
    LABEL(w->title,d ? INT32_AT(d,0xfc) : INT32_AT(row,0));
    ASSET(w->icon,d ? PTR(d,0x108) : PTR(row,0x20));
    w->count = INT32_AT(row,4);
    w->max = INT32_AT(row,8);
    w->low = row[0x10];
    w->uses_ammo = row[0x11];
    w->insufficient = row[0x12];
    w->no_reserve = row[0x14];
    w->infinite = !!(BYTE_AT(s->p,0xce47)&128) || (d && BYTE_AT(d,0x4b8));
    if (item && !PTR(row,0x18)) {
        int fire_mode = INT32_AT(item,0x8d4);
        if ((unsigned)fire_mode < 4) {
            w->uses_ammo = VFN(item,0x3e8,unsigned char (*)(hud_ptr,int))(item,fire_mode) != 0;
            hud_ptr clip_item = VFN(item,0x3f0,hud_ptr (*)(hud_ptr,int))(item,fire_mode);
            hud_ptr ammo_decl = clip_item ? PTR(clip_item,0x30) : NULL;
            if (w->uses_ammo && clip_item && ammo_decl) {
                int matched = 0;
                if (d && !BYTE_AT(d,0x4b9)) {
                    hud_ptr root = PTR(ammo_decl,0x338) ? PTR(ammo_decl,0x338) : ammo_decl;
                    const char *rname = sh_script_reflect_name_of(root);
                    for (int k=0; rname && *rname && k<w->ammo_pools.n_list; k++) {
                        if (!_stricmp(w->ammo_pools.list[k].decl,rname)) {
                            w->count = w->ammo_pools.list[k].count;
                            w->max = w->ammo_pools.list[k].max;
                            matched = 1;
                            break;
                        }
                    }
                }
                if (!matched) {
                    w->count = VFN(clip_item,0x90,int (*)(hud_ptr))(clip_item);
                    w->max = VFN(clip_item,0x98,int (*)(hud_ptr))(clip_item);
                }
                int low_thresh = INT32_AT(ammo_decl,0x4c0);
                w->low = !w->infinite && w->count < w->max && w->count <= low_thresh;
            }
        }
    }
    w->empty = row[0x13] || (w->uses_ammo && !w->infinite && w->count==0);
    w->reloading = info[0x2cb];
    w->zoom = unit(real_at(info,0x128));
    w->spread = real_at(info,0x124);
    w->hostile_target = info[0x153];
    w->lock_target = info[0x151];
    w->lock_frac = unit(real_at(info,0x158));
    w->heat = unit(real_at(info,0x160));
    w->cooling_frac = unit(real_at(info,0x168));
    w->charge_frac = unit(real_at(info,0x16c));
    w->gauge_count = INT32_AT(info,0x174);
    w->gauge_max = INT32_AT(info,0x178);
    hud_ptr mod = PTR(info,0xe48);
    if (mod) {
        ASSET(w->mod_decl,mod);
        LABEL(w->mod_name,INT32_AT(mod,0x70));
        ASSET(w->mod_icon,PTR(mod,0x80));
    }
    for (int i=0; i<min(16,INT32_AT(info,0x4d0)); i++) {
        hud_ptr slot = info+0x2d0+i*32;
        sh_hud_slot *r = &w->slots[w->n_slots++];
        hud_ptr decl = PTR(slot,8) ? PTR(slot,8) : PTR(slot,0x10);
        r->slot = i+1;
        ASSET(r->decl,decl);
        if (decl) ASSET(r->icon,PTR(decl,0x108));
        r->count = INT32_AT(slot,0);
        r->uses_ammo = slot[0x18];
        r->low = slot[0x19];
        r->empty = slot[0x1a];
        r->owned = slot[0x1b];
        r->equipped = d && decl == d;
    }
    hud_ptr manager = PTR(s->p,0x14070);
    if (!manager || INT32_AT(manager,8)!=0) return;
    hud_ptr ref = hud_list_row(manager+0x4d0,INT32_AT(manager,0x350),8);
    hud_ptr screen = ref ? PTR(ref,0) : NULL;
    if (!hud_is(screen,"idMenuScreen_WeaponSelect") || !PTR(screen,0x248)) return;
    sh_hud_wheel *wheel = &w->wheel;
    hud_ptr list = PTR(screen,0x248);
    wheel->open = 1;
    wheel->page = INT32_AT(screen,0x260);
    for (int i=1; i<=8; i++) {
        hud_ptr child = hud_list_row(list+0x78,i,8);
        hud_ptr b = child ? PTR(child,0) : NULL;
        if (!b) continue;
        hud_ptr decl = PTR(b,0x298);
        sh_hud_wedge *r = &wheel->wedges[wheel->n_wedges++];
        r->index = i;
        ASSET(r->decl,decl);
        if (decl) ASSET(r->icon,PTR(decl,0x108));
        r->ammo = INT32_AT(b,0x290);
        r->selected = b[0x294];
        r->active = b[0x2a1];
        r->owned = b[0x2a2];
        if (screen[0x1d0] && INT32_AT(list,0x1d0)==i) {
            wheel->hovered_index = i;
            COPY(wheel->hovered_decl,r->decl);
        }
    }
}

static void translate(char *dst, size_t size, const char *key)
{
    char *label = sh_strids_label(key);
    hud_copy(dst,size,label ? label : key);
    free(label);
}
static void duration(char *out, size_t size, int ms)
{
    snprintf(out,size,"%02dm %02ds",ms/60000,ms/1000%60);
}
static int variable(sample *s, hud_ptr param)
{
    int index = INT32_AT(param,4), kind = INT32_AT(param,0);
    hud_ptr v = s->vars, row = NULL;
    switch (kind) {
    case 0: row = hud_list_row(v+0x138,index,4); break;
    case 5: row = hud_list_row(v+0x1e0,index,24); if (row) row += s->player*4; break;
    case 6:
        if ((unsigned)s->team >= 4) return 0;
        row = hud_list_row(v+0x210,index,28);
        if (row) row += s->team*4;
        break;
    case 9: row = hud_list_row(v+0x240,index,4); break;
    }
    return row ? INT32_AT(row,0) : 0;
}
static int number_param(sample *s, hud_ptr param)
{
    return INT32_AT(param,4)==-1 ? INT32_AT(param,8) : variable(s,param);
}

static void corner(sample *s, hud_ptr data, sh_hud_corner *r)
{
    static const char *const kinds[] = {"player_score","leading_player","team_score","leading_team",
        "play_time","par_time","custom","variable","personal_best","top_score"};
    static const char *const tags[] = {"#str_metric_player_score",NULL,"#str_metric_team_score",NULL,
        "#str_online_time","#str_metric_par_time",NULL,NULL,"#str_metric_your_best_score","#str_metric_best_score"};
    hud_ptr c = s->coop, v = s->vars;
    int type = INT32_AT(data,12), color = INT32_AT(data,0x74), value=0;
    if ((unsigned)type >= _countof(kinds)) return;
    r->active = 1;
    r->kind = type;
    COPY(r->kind_name,kinds[type]);
    hud_ptr rgba = color == -1 ? data+0x78 : hud_list_row(v+0x1b0,color,16);
    if (rgba) hud_color(r->color,rgba);
    if (tags[type]) translate(r->label,sizeof r->label,tags[type]);
    else STR(r->label,data+16);
    if (type<2) {
        hud_ptr player = type ? VFN(c,0x1080,hud_ptr (*)(hud_ptr))(c) : s->p;
        if (!player) player = s->p;
        if (type && player_name) COPY(r->label,player_name(player));
        for (int i=0; i<hud_count(c+0x11a0,12); i++) {
            hud_ptr row = hud_list_row(c+0x11a0,i,0x2f0);
            if (hud_ref(row,NULL)==player) { value = INT32_AT(row,0xa0); break; }
        }
    } else if (type==2) {
        if ((unsigned)s->team >= 4) return;
        value = VFN(c,0x10b8,int (*)(hud_ptr,int))(c,s->team);
    } else if (type==3) {
        int n = hud_count(c+0x3590,6), quit = INT32_AT(c,0x7248), best = -1, tied = 0;
        int teams = VFN(c,0xa48,int (*)(hud_ptr))(c);
        for (int i=0; i<min(n,teams); ++i) {
            if ((unsigned)quit < 2 && i != 1-quit) continue;
            int score = INT32_AT(hud_list_row(c+0x3590,i,0x58),0x48);
            if (best < 0 || score>value) { value=score; best=i; tied=0; }
            else if (score==value) tied=1;
        }
        if (tied) translate(r->label,sizeof r->label,"#str_snap_hud_tied");
        else if (best>=0) snprintf(r->label,sizeof r->label,"Team %d",best+1);
    } else if (type<=5) {
        if (type==4 && s->out->match.waiting) {
            translate(r->value,sizeof r->value,"#str_online_waiting");
            return;
        }
        value = type==4 ? s->out->match.play_time_ms : s->out->match.par_time_ms;
        char *dest = r->value;
        if (type==4 && s->out->match.over_par) { COPY(r->value,"^1"); dest += 2; }
        duration(dest,sizeof r->value-2,value);
    } else if (type==6) {
        STR(r->value,data+0x40);
        return;
    } else if (type==7) {
        int var = INT32_AT(data,0), index = INT32_AT(data,4);
        if (var==1 || var==2 || var==4) {
            hud_ptr row = var==1 ? hud_list_row(v+0x168,index,4) :
                          var==2 ? hud_list_row(v+0x1c8,index,1) : hud_list_row(v+0x198,index,48);
            if (!row) return;
            if (var==4) STR(r->value,row);
            else if (var==2) translate(r->value,sizeof r->value,
                *row ? "#str_snapproperty_boolean_true" : "#str_snapproperty_boolean_false");
            else {
                r->has_numeric = 1; r->numeric = real_at(row,0);
                snprintf(r->value,sizeof r->value,"%.2f",r->numeric);
            }
            return;
        }
        if (var!=0 && var!=5 && var!=6 && var!=9) return;
        value = variable(s,data);
    } else {
        hud_ptr sh = shell ? *shell : NULL;
        if (!sh || !VFN(sh,type==8?0x4d0:0x4e8,char (*)(hud_ptr))(sh)) {
            translate(r->value,sizeof r->value,"#str_snap_no_scores");
            return;
        }
        value = VFN(sh,type==8?0x4c8:0x4e0,int (*)(hud_ptr))(sh);
        if (type==9 && VFN(sh,0x4c8,int (*)(hud_ptr))(sh)==value)
            translate(r->label,sizeof r->label,"#str_metric_best_score_me");
    }
    if (!*r->value) snprintf(r->value,sizeof r->value,"%d",value);
    r->numeric = (float)value;
    r->has_numeric = 1;
}

static void match_info(sample *s)
{
    static const char *const states[] = {"none","waiting_to_start","waiting_safe_zone","in_progress",
        "in_progress_overtime","calculating_stats","end_of_round","start_new_round","epilogue","game_over","fiction"};
    sh_hud_match *m = &s->out->match;
    int state = INT32_AT(s->game,0x2980e8);
    if ((unsigned)state<_countof(states)) COPY(m->state,states[state]);
    m->waiting = state<=2;
    if (s->coop) {
        m->par_time_ms = INT32_AT(s->coop,0x7910);
        if (!m->waiting) m->play_time_ms = millis((long long)s->now-INT32_AT(s->coop,0x34fc));
        m->over_par = m->par_time_ms>0 && m->play_time_ms>m->par_time_ms;
    }
    hud_ptr cd = s->info+0xe6c;
    if (cd[0]) {
        sh_hud_countdown *t = &m->countdown;
        t->active = 1;
        COPY(t->kind,cd[5] ? "respawn" : cd[2] ? "pre_round" : cd[3] ? "round_end" : "round");
        t->remaining_ms = millis((long long)INT32_AT(cd,cd[5]?8:cd[2]?20:cd[3]?16:12)-s->now);
    }
    if (!s->model) return;
    hud_ptr ref = hud_list_row(s->model+0xca0,s->player,32);
    hud_ptr settings = ref ? hud_ref(ref,"idSnapMapGameEntity_HUDSettings") : NULL;
    if (!settings) return;
    corner(s,settings+0xc88,&m->corners.top_left);
    corner(s,settings+0xd10,&m->corners.top_right);
    corner(s,settings+0xd98,&m->corners.bottom);
}

/* The game's icon switch is not ordinal. In particular 51/52 select
 * survival/miniboss, and the second Quake entry uses the third asset. */
static hud_ptr icon(sample *s, int id)
{
    static const int offsets[] = {
        0x7fe0,0x7fe8,0x7ff0,0x7ff8,0x8000,0x8008,0x8090,0x8098,0x80a0,0x80a8,
        0x8010,0x8018,0x80b0,0x80b8,0x8020,0x8028,0x80c0,0x8030,0x8038,0x80c8,
        0x80d0,0x8040,0x80d8,0x80e0,0x80e8,0x80f0,0x8048,0x80f8,0x8050,0x8058,
        0x8100,0x8108,0x8110,0x8118,0x8120,0x8128,0x8130,0x8138,0x8060,0x8140,
        0x8068,0x8070,0x8148,0x8150,0x8078,0x8158,0x8080,0x8088,0x8160,0x8168,
        0x8170,0x8178,0x8180,0x8188,0x8190,0x8198,0x81a0,0x81a8,0x81b0
    };
    return s->coop && (unsigned)id<_countof(offsets) ? PTR(s->coop,offsets[id]) : NULL;
}

static int passes(sample *s, hud_ptr row)
{
    if (INT32_AT(row,0)==0x1fffffe) return 1;
    return eligible && hud_ref(row,NULL) && eligible(row,s->p);
}

static void objective(sample *s, hud_ptr row, int type)
{
    static const char *const modes[] = {"plain","timer","counter","health","resource"};
    sh_hud_objectives *o = &s->out->objectives;
    if (type>=1 && type<=4) {
        static const char *const names[] = {"countdown","user","boss","wave"};
        sh_hud_countdown *cd = &s->out->match.countdown;
        int left = millis((long long)INT32_AT(row,0xac)-s->now);
        if (left>0) {
            cd->active=1; cd->remaining_ms=left;
            COPY(cd->kind,names[type-1]);
        }
        return;
    }
    if (type<5 || type>9 || o->n_items>=_countof(o->items)) return;
    sh_hud_objective *r = &o->items[o->n_items++];
    r->id = INT32_AT(row,0x24);
    COPY(r->mode,modes[type-5]);
    STR(r->text,row+0x48);
    STR(r->sub_text,row+0x78);
    if (!*r->text) LABEL(r->text,INT32_AT(row,0x40));
    r->icon = INT32_AT(row,0x2c);
    ASSET(r->icon_material,icon(s,r->icon));
    hud_color(r->color,row+0x30);
    r->center_bar = row[0x104];
    r->has_bar = 1;
    if (type==5) {
        float val = real_at(row,0xb4);
        r->has_bar = val >= 0;
        r->progress = unit(val/100);
    } else if (type==6) {
        int pause = INT32_AT(row,0xb0), end = INT32_AT(row,0xac);
        r->has_remaining_ms = r->has_current = r->has_goal = 1;
        r->remaining_ms = millis((long long)end-(pause>0?pause:s->now));
        r->current = (float)r->remaining_ms;
        r->goal = (float)millis((long long)end-INT32_AT(row,0xa8));
        duration(r->formatted_value,sizeof r->formatted_value,r->remaining_ms);
    } else if (type==7) {
        int a = number_param(s,row+0xd8), b = number_param(s,row+0xec);
        r->has_current = r->has_goal = 1;
        r->current = (float)a; r->goal = (float)b;
        snprintf(r->formatted_value,sizeof r->formatted_value,"%d/%d",a,b);
    } else if (type==8) {
        if (health_fraction && INT32_AT(row,0xb8)>0 && INT32_AT(row,0xc8)==hud_count(row+0xc0,4096))
            r->progress = unit(health_fraction(row));
        snprintf(r->formatted_value,sizeof r->formatted_value,"%.2f%%",100*r->progress);
    } else {
        int value = variable(s,row+0x108);
        r->has_current = 1;
        r->current = (float)value;
        r->has_bar = 0;
        snprintf(r->formatted_value,sizeof r->formatted_value,"%d",value);
    }
    if (r->has_goal && r->goal>0) r->progress = unit(r->current/r->goal);
}

static void objectives(sample *s)
{
    sh_hud_objectives *o = &s->out->objectives;
    hud_ptr b = s->model, c = s->coop, cap = s->h+0xd8;
    o->capture.active = cap[0];
    o->capture.contested = cap[1];
    o->capture.progress = unit(real_at(cap,4));
    o->capture.owner_team = o->capture.capturing_team = -1;
    for (int i=0; c && o->capture.active && i<hud_count(c+0x7a48,1024); i++) {
        hud_ptr pt = hud_ref(hud_list_row(c+0x7a48,i,32),"idSnapMapGameEntity_ControlPoint");
        if (!pt || !(pt[0x6f0]&1) || (pt[0x3ea]&1) || !pt[0x4404+s->player] || !passes(s,pt+0x4428)) continue;
        o->capture.owner_team = INT32_AT(pt,0xb7c);
        o->capture.capturing_team = INT32_AT(pt,0x43c8);
        break;
    }
    if (!b) return;
    for (int i=0; i<hud_count(b+0xd38,4096); i++) {
        hud_ptr row = hud_list_row(b+0xd38,i,0x110);
        if (INT32_AT(row,0x24)>=0 && passes(s,row)) objective(s,row,INT32_AT(row,0x20));
    }
    hud_ptr main = b+0xd50;
    o->main.id = INT32_AT(main,0x24);
    o->main.active = o->main.id>=0 && main[0x104];
    if (o->main.active) {
        STR(o->main.title,main+0x48);
        STR(o->main.sub_text,main+0x78);
    }
    for (int i=0; i<hud_count(b+0xe60,4096) && o->n_subs<_countof(o->subs); i++) {
        hud_ptr row = hud_list_row(b+0xe60,i,0x110);
        if (INT32_AT(row,0x24)<0 || !passes(s,row)) continue;
        sh_hud_sub *sub = &o->subs[o->n_subs++];
        sub->id = INT32_AT(row,0x24);
        STR(sub->text,row+0x48);
        sub->completed = number_param(s,row+0xd8)==2;
        sub->progress = sub->completed ? 1.f : 0.f;
    }
    o->main.sub_count = o->n_subs;
    /* The row's count controls animation. The entity owns progress. */
    const sh_script_engine *e = sh_script_api_engine();
    if (!o->n_subs || !e->slots || !e->slot_spawn_id || !e->resolve) return;
    int slots = e->slots();
    for (int i=0; i<slots; i++) {
        uint32_t id = e->slot_spawn_id(i);
        if (id==SH_SCRIPT_SPAWN_ID_NONE) continue;
        hud_ptr sub = e->resolve(id);
        if (!hud_is(sub,"idSnapMapGameEntity_ObjectiveSub")) continue;
        for (int j=0; j<o->n_subs; j++) {
            sh_hud_sub *r = &o->subs[j];
            if (r->id!=INT32_AT(sub,0xce8)) continue;
            r->goal = number_param(s,sub+0xcc0);
            r->current = number_param(s,sub+0xcd4);
            if (r->goal>0 && !r->completed) r->progress=unit((float)r->current/r->goal);
        }
    }
}

static float zoffset(int i)
{
    static const float defaults[] = {40,30,15,105};
    return zoffsets[i] ? real_at(zoffsets[i],0x34) : defaults[i];
}

static int position(hud_ptr row, float xyz[3])
{
    hud_ptr target = hud_ref(row,NULL);
    if (!target) {
        if (INT32_AT(row,0)!=0x1fffffe) return 0;
        memcpy(xyz,row+0xa4,12);
        xyz[2] += zoffset(3);
    } else if (hud_is(target,"idDemonPlayer")) {
        VFN(target,0x718,void (*)(hud_ptr,float *))(target,xyz);
        xyz[2] += VFN(target,0xca0,float (*)(hud_ptr))(target) + zoffset(1);
    } else if (hud_is(target,"idPlayer")) {
        float delta[3] = {0};
        if (!render_origin) return 0;
        memcpy(xyz,render_origin(target),12);
        VFN(target,0xad0,void (*)(hud_ptr,float *))(target,delta);
        xyz[2] += delta[2]+zoffset(0)+zoffset(1);
    } else if (hud_is(target,"idAI2")) {
        VFN(target,0x718,void (*)(hud_ptr,float *))(target,xyz);
        xyz[2] += 32+zoffset(2);
    } else {
        hud_ptr model = VFN(target,0xe8,hud_ptr (*)(hud_ptr))(target);
        if (model && PTR(model,0) && render_origin) memcpy(xyz,render_origin(target),12);
        else if (!sh_script_api_engine()->origin || !sh_script_api_engine()->origin(target,xyz)) return 0;
        if (hud_is(target,"idProp2")) for (int i=0; i<3; ++i) xyz[i]-=real_at(target,0x13bc+i*4);
        xyz[2] += zoffset(3);
    }
    return isfinite(xyz[0]) && isfinite(xyz[1]) && isfinite(xyz[2]);
}

static void points(sample *s)
{
    hud_ptr manager = s->h+0x738, list = manager+0x1708;
    int n = INT32_AT(list,4);
    if (!list[0] || (unsigned)n>48) return;
    for (int i=0; i<n; i++) {
        hud_ptr row = list+8+0xb8*i;
        if (!(row[0xa0]&1) || INT32_AT(row,0x78)!=0x30) continue;
        float xyz[3] = {0};
        if (!position(row,xyz)) continue;
        sh_hud_poi *r = &s->out->pois[s->out->n_pois++];
        r->id = INT32_AT(row,0x94);
        r->icon = INT32_AT(row,0x7c);
        ASSET(r->icon_material,icon(s,r->icon));
        STR(r->label,row+0x48);
        if (!*r->label) LABEL(r->label,INT32_AT(row,0x20));
        hud_color(r->color,row+0x38);
        r->x = xyz[0]; r->y = xyz[1]; r->z = xyz[2];
        double d = 0;
        for (int j=0; j<3; j++) {
            double dx = (double)xyz[j]-real_at(s->p,0x2764c+j*4);
            d += dx*dx;
        }
        /* DOOM world units are 19.05 mm, as in asset_export.c. */
        r->distance_m = (float)(sqrt(d)*0.01905);
        r->alpha = unit(real_at(row,0xb4));
        r->show_distance = !!(row[0xa1]&16);
        r->show_offscreen = !!(row[0xa1]&32);
        r->visible_only = !!(row[0xa1]&64);
        r->show_compass = !!(row[0xa1]&128);
        for (int j=0; (row[0xa1]&4) && j<48; j++) {
            hud_ptr clip = manager+0x3990+j*16;
            if (INT32_AT(clip,8)==r->id) { r->has_occluded=1; r->occluded=clip[12]; break; }
        }
    }
}

static void comms(sample *s)
{
    sh_hud_comms *c = &s->out->comms;
    hud_ptr modal = PTR(s->p,0xe620+8*26);
    c->codex_banner.modal_open = modal && INT32_AT(modal,8)>=0 && s->p[0xc45a];
    hud_ptr v = s->h+0x308;
    c->voice_comm.active = s->h[0x330] || UI_FIELD(v,0x18,uint64_t)!=0;
    if (c->voice_comm.active) {
        LABEL(c->voice_comm.speaker,INT32_AT(v,4));
        c->voice_comm.face = INT32_AT(v,0x10);
        ASSET(c->voice_comm.sound,PTR(v,8));
    }
    for (int which=0; which<2; which++) {
        hud_ptr list = s->h+(which?0x1d8:0x1b8);
        for (int i=0; i<hud_count(list,1024) && c->n_ticker<_countof(c->ticker); i++) {
            hud_ptr row = hud_list_row(list,i,0x48);
            int left = millis((long long)INT32_AT(row,0x34)-s->ticks);
            if (!left) continue;
            sh_hud_ticker *t = &c->ticker[c->n_ticker++];
            STR(t->text,row);
            t->remaining_ms = left;
            t->self = row[0x40];
        }
    }
}

#define READ_GROUP(fn) __try { fn; } __except (UI_FAULT) { }

/* InternalUpdate can also be called on alternate screens. Only the
 * validated local embedded HUD may replace the last published snapshot. */
void sh_hud_sample(void *hud, void *work, uint32_t spawn, uint32_t elements, uint32_t special)
{
    static volatile LONG sampling, frames;
    static sh_hud_state scratch;
    long epoch = sh_hud_generation();
    sample s = {0};
    int ok = 0;
    if (InterlockedCompareExchange(&sampling,1,0)) return;
    __try {
        s.h = hud;
        s.p = s.h-SH_HUD_PLAYER_HUD_OFF;
        s.info = work;
        s.out = &scratch;
        s.game = sh_entity_gamemgr();
        s.player = INT32_AT(s.p,8);
        s.team = INT32_AT(s.p,0xb7c);
        if ((unsigned)s.player>=4 || !s.game || hud_ref(s.h+0x650,NULL)!=s.p || s.team==5) __leave;
        memset(&scratch,0,sizeof scratch);
        if (!sh_script_api_now_ms(&scratch.time_ms)) __leave;
        scratch.frame = InterlockedIncrement(&frames);
        scratch.stock_elements = elements;
        scratch.stock_weapon.special_mask = special;
        s.vars = s.game+0x49c510;
        VFN(s.game,0x810,void (*)(hud_ptr,int *,int))(s.game,&s.ticks,1);
        VFN(s.game,0x828,void (*)(hud_ptr,int *))(s.game,&s.now);
        s.coop = hud_ref(s.game+0xb4bc8,"idGameChallenge_Coop");
        if (s.coop) {
            s.model = hud_ref(s.coop+0x7ea0,"idGameChallenge_Coop_HudInfo");
            if (s.model && PTR(s.model,0xc88)!=s.coop) s.model = NULL;
        }
        read_vitals(&s,spawn);
        READ_GROUP(weapon(&s))
        READ_GROUP(match_info(&s))
        READ_GROUP(objectives(&s))
        READ_GROUP(points(&s))
        READ_GROUP(comms(&s))
        ok = sh_script_api_engine()->spawn_id(s.p)==spawn;
    } __except (UI_FAULT) { ok = 0; }
    sh_hud_publish(ok ? &scratch : NULL,spawn,epoch);
    InterlockedExchange(&sampling,0);
}
#endif
