/* script_ai_state.c -- Pure AI event tables, geometry/IK math, cross-thread
 * pain/wound/destructible registries and primitive compositions.
 * Lua bindings live in script_api_ai.c; DOOM 2016 engine detours live in
 * script_ai_hooks.c. Builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_ai_internal.h"
#include "../../script_api_common.h"
#include "../render/script_api_combat.h"

const char *const sh_ai_charge_fields[8] = {
    "maxSpeed", "acceleration", "arrivalRadius", "explosionRadius", "trackingDuration",
    "facingBasedTrackingDelay", "maxStuckTime", "trackingAngle"
};

const sh_ai_event_def SH_AI_EVENTS[SH_AI_EV_COUNT] = {
    { "ssaction_MoveToPoint",        "vifbv" },
    { "ssaction_Idle",               "ii" },
    { "ssaction_SetWalkState",       "i" },
    { "ssaction_SetPlayerFocus",     "ibb" },
    { "ssaction_ChangeAnimState",    "i1i" },
    { "ssaction_ChangeAnimStateVia", "i11i" },
    { "ssaction_ForceAnimState",     "i1ii" },
    { "setFocus",                    "ebbi" },
    { "clearAimFocus",               "" },
    { "clearLookFocus",              "" },
    { "setEnemy",                    "eb" },
    { "setPlayerEnemy",              "i" },
    { "isEntityVisible",             "e" },
    { "hasAwarenessOfEnemy",         "" },
    { "pullTriggerRight",            "" },
    { "releaseTriggerRight",         "" },
    { "equipInventoryItemByIndex",   "i" },
    { "setLaserState",               "bs" },
    { "ae_startLaserSweep",          "4s" },
    { "ae_setOverrideFocusTagName",  "4is" },
    { "ae_clearOverrideFocusTag",    "4i" },
    { "setScriptAbort",              "bb" },
    { "setScriptAbortFlags",         "bb" },
    { "ae_setLaserState",            "4bs" },
    { "getMonsterType",              "" },
    { "pullTriggerLeft",             "" },
    { "releaseTriggerLeft",          "" },
    { "setFireMode",                 "i" },
    { "ae_aIPullTrigger",            "4sb" },
    { "enableBodyRotation",          "b" },
    { "enableHeadTracking",          "b" },
    { "tempMemory_Remove",           "s" },
    { "ssaction_MoveToEntity",       "eifbv" },
};

/* ------------------------------------------------------------------ pure */

const char *const SH_AI_ORDER_KEYS[4] = {
    NULL, "snapmap_forceFollowPath", "snapmap_forceFollowEntity", "snapmap_forceMoveToPosition",
};

static int has_scripted_combat(const uint8_t *memory, const char *atom)
{
    const char *const *keys = (const char *const *)(memory + SH_AI_TEMP_KEYS);
    const int *values = (const int *)memory;
    int i;
    for (i = 0; i < SH_AI_TEMP_SLOTS; ++i)
        if (keys[i] == atom && values[i] == 1) return 1;
    return 0;
}

int sh_ai_ensure_scripted_combat(void *memory, const char *atom, void (*set)(void *, const void *, int))
{
    if (!memory || !atom) return 0;
    if (has_scripted_combat(memory, atom)) return 1;
    if (!set) return 0;
    set(memory, &atom, 1);
    return has_scripted_combat(memory, atom);
}

int sh_ai_order_find(const char *const *keys, const uint32_t *values, int n, sh_ai_order *out)
{
    int i, k;
    if (!keys || !values || !out) return 0;
    memset(out, 0, sizeof *out);
    for (i = 0; i < n; ++i) {
        if (!keys[i]) continue;
        for (k = SH_AI_ORDER_PATH; k <= SH_AI_ORDER_POSITION; ++k) {
            if (strcmp(keys[i], SH_AI_ORDER_KEYS[k])) continue;
            if (k == SH_AI_ORDER_POSITION) {
                if (i + 2 >= n || !keys[i + 1] || !keys[i + 2] || strcmp(keys[i + 1], keys[i]) ||
                    strcmp(keys[i + 2], keys[i])) break;
                memcpy(out->pos, values + i, sizeof out->pos);
            } else out->spawn_id = values[i];
            out->kind = k;
            return 1;
        }
    }
    return 0;
}

int sh_ai_args_fit(const char *format, const sh_ai_arg *args, int n)
{
    int i;
    if (!format || n != (int)strlen(format) || n > 8 || (n && !args)) return 0;
    for (i = 0; i < n; i++) {
        char f = format[i], t = args[i].type;
        if (f != t) return 0;
        if ((f == 's' || f == '1') && !args[i].s) return 0;
        if (f == 'e' && !args[i].ent) return 0;
        if (f == '4' && args[i].ent) return 0;
        if (f != 'v' && f != 'i' && f != 'f' && f != 'b' && f != 's' && f != '1' && f != 'e' && f != '4') return 0;
    }
    return 1;
}

int sh_ai_event_format_ok(int ev, const char *registry_format)
{
    if (ev < 0 || ev >= SH_AI_EV_COUNT || !registry_format) return 0;
    return strcmp(SH_AI_EVENTS[ev].format, registry_format) == 0;
}

const char *const SH_AI_AIMPOINT_NAMES[13] = {
    "ORIGIN", "HEAD", "TORSO", "CENTER", "LEGS", "FEET", "LEFT_SHOULDER", "RIGHT_SHOULDER", "LEFT_FOOT", "RIGHT_FOOT",
    "BEST", "EYELEVEL", "LOOKAHEAD"
};

int sh_ai_order_interrupt(int kind)
{
    switch (kind) {
    case SH_AI_ORDER_CHANGE:    return SH_AI_INTR_BLEND_MULTI;   /* DOOM Eternal's command default */
    case SH_AI_ORDER_FORCE_VIA: return SH_AI_INTR_BLEND_MULTI;   /* ForceAndChangeState */
    default:                    return -1;                       /* ForceState's YES; the via's second leg */
    }
}

int sh_ai_force_via_next(unsigned flags, int asked, uint32_t frames_since_issue, uint32_t give_up_frames)
{
    if (flags & SH_SCRIPT_ANIM_DEST) return SH_AI_FORCE_VIA_DONE;
    if (flags & SH_SCRIPT_ANIM_VIA_IN) return asked ? SH_AI_FORCE_VIA_WAIT : SH_AI_FORCE_VIA_ASK_DEST;
    return frames_since_issue > give_up_frames ? SH_AI_FORCE_VIA_DONE : SH_AI_FORCE_VIA_WAIT;
}

int sh_ai_fsm_code_yields(int code)
{
    return code == 232 || code == 233 || code == 237 || code == 238 || code == 242;
}

int sh_ai_pain_take_next(int alive, int playing, int now_ms, int until_ms)
{
    return alive && playing == SH_COMBAT_PAIN_NONE && now_ms <= until_ms;
}

int sh_ai_request_pain_admits(int reaction, int current, const char **why)
{
    const char *w = NULL;
    if (reaction <= SH_COMBAT_PAIN_NONE || reaction >= SH_AI_PAIN_REACTIONS) w = "it is not a pain reaction";
    else if (reaction >= SH_AI_PAIN_DEATH) w = "a death is not a pain to ask for";
    else if (current >= reaction) w = "the demon already plays a pain at least as strong";
    if (why) *why = w;
    return w == NULL;
}

int sh_ai_fsm_state_find(const char *const *names, int n, const char *want)
{
    int i;
    if (!names || !want) return -1;
    for (i = 0; i < n; i++)
        if (names[i] && !strcmp(names[i], want)) return i;
    return -1;
}

int sh_ai_av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

void *sh_ai_vfn(void *self, size_t slot)
{
    __try {
        const uint8_t *vt;
        if (!self) return NULL;
        vt = *(const uint8_t * const *)self;
        return vt ? *(void * const *)(vt + slot) : NULL;
    } __except (sh_ai_av_only(GetExceptionCode())) { return NULL; }
}

const char *sh_ai_state_name_of(const uint8_t *state, uint32_t data_offset, uint32_t name_offset)
{
    const uint8_t *data = state ? *(const uint8_t *const *)(state + data_offset) : NULL;
    return data ? *(const char *const *)(data + name_offset) : NULL;
}

const uint8_t *sh_ai_named_fsm_state(const uint8_t *fsm, const char *name, const sh_ai_path_fields *fields)
{
    const uint8_t *const *states = *(const uint8_t *const *const *)(fsm + SH_AI_FSM_STATES);
    int i, count = *(const int *)(fsm + SH_AI_FSM_STATE_COUNT);
    if (!states || count < 0 || count > FSM_STATES_MAX) return NULL;
    for (i = 0; i < count; i++) {
        const char *actual = sh_ai_state_name_of(states[i], fields->data, fields->name);
        if (actual && !strcmp(actual, name)) return states[i];
    }
    return NULL;
}

int sh_ai_state_is(const uint8_t *state, const char *name)
{
    typedef const char *const *(*type_fn)(const void *);
    type_fn get_type = (type_fn)sh_ai_vfn((void *)state, 0);
    const char *const *type = get_type ? get_type(state) : NULL;
    return type && *type && !strcmp(*type, name);
}

int sh_ai_fsm_has_native_path(const uint8_t *alert, const sh_ai_path_fields *fields)
{
    typedef const uint8_t *(*find_fn)(void *, const char *);
    const uint8_t *branch, *data, *linked, *child, *follow;
    const char *name;
    void *manager;
    find_fn find;
    if (!alert || !fields || !sh_ai_named_fsm_state(alert, "ac_snapmap_check", fields)) return 0;
    branch = sh_ai_named_fsm_state(alert, "behaviors_snapmap", fields);
    if (!sh_ai_state_is(branch, "idShared_ExecuteChildFSM")) return 0;
    data = *(const uint8_t *const *)(branch + fields->data);
    name = *(const char *const *)(data + fields->selector);
    if (!name || !*name) return 0;
    /* ExecuteChildFSM looks up its declared name on the parent manager before binding childFSM. */
    manager = *(void *const *)(alert + fields->manager);
    find = (find_fn)sh_ai_vfn(manager, SH_AI_FSM_FIND_CHILD_SLOT);
    child = find ? find(manager, name) : NULL;
    linked = *(const uint8_t *const *)(branch + fields->linked);
    if (!child || (linked && linked != child)) return 0;
    follow = sh_ai_named_fsm_state(child, "sm_force_followPath", fields);
    return sh_ai_state_is(follow, "idSnapMap_ForceFollowPath");
}

void sh_ai_fsm_move_init(unsigned char rec[SH_AI_FSM_MOVE_SIZE], const void *code_vtable, const void *target)
{
    int code = SH_AI_FSM_MOVE_IMMEDIATE;
    memset(rec, 0, SH_AI_FSM_MOVE_SIZE);
    memcpy(rec + SH_AI_FSM_MOVE_TARGET, &target, sizeof target);
    memcpy(rec + SH_AI_FSM_MOVE_CODE_VT, &code_vtable, sizeof code_vtable);
    memcpy(rec + SH_AI_FSM_MOVE_CODE, &code, sizeof code);
}

int sh_ai_park_holds(int alive, int pain_requested, int pain_reaction)
{
    return alive && !pain_requested && pain_reaction == SH_COMBAT_PAIN_NONE;
}

int sh_ai_park_drives(const sh_ai_park_slot *s, uint32_t id_now)
{
    return s && s->ai && id_now != SH_SCRIPT_SPAWN_ID_NONE && id_now == (uint32_t)s->spawn_id && !s->released;
}

void sh_ai_park_release(sh_ai_park_slot *s)
{
    InterlockedExchange(&s->released, 1);
    InterlockedExchange(&s->pain_until, 0);
}

void sh_ai_park_take(sh_ai_park_slot *s) { InterlockedExchange(&s->released, 0); }

/* A cached address can outlive its actor. Only the engine's current spawn-ID lookup may return it. */
void *sh_ai_record_entity(void *address, uint32_t id)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *live;
    if (!address || id == SH_SCRIPT_SPAWN_ID_NONE || !e || !e->resolve) return NULL;
    live = e->resolve(id);
    return live == address ? live : NULL;
}

int sh_ai_park_slot_for(const sh_ai_park_slot *slots, int used, int cap, void *ai, uint32_t id)
{
    int i;
    for (i = 0; i < used; i++)
        if (slots[i].ai == ai && (uint32_t)slots[i].spawn_id == id) return i;
    for (i = 0; i < used; i++)
        if (!slots[i].fsm_busy && !sh_ai_record_entity(slots[i].ai, (uint32_t)slots[i].spawn_id)) return i;
    return used < cap ? used : -1;
}

void sh_ai_move_issue(sh_ai_move *m, uint32_t frame)
{
    m->state = SH_AI_MOVE_RUNNING;
    m->seen = 0;
    m->issued = frame;
}

int sh_ai_move_step(sh_ai_move *m, int status, uint32_t frame)
{
    if (m->state != SH_AI_MOVE_RUNNING) return m->state;
    if (status >= 5) { m->state = SH_AI_MOVE_FAILED; return m->state; }
    if (status > 0) { m->seen = 1; return m->state; }
    if (status == 0) {
        if (m->seen || frame - m->issued >= SH_AI_MOVE_SETTLE) m->state = SH_AI_MOVE_ARRIVED;
    }
    return m->state;
}

const char *sh_ai_awareness_name(int level)
{
    switch (level) {
    case SH_AI_AWARE_UNAWARE: return "unaware";
    case SH_AI_AWARE_LOST: return "lost";
    case SH_AI_AWARE_SUSPECTED: return "suspected";
    case SH_AI_AWARE_CONFIRMED: return "confirmed";
    default: return NULL;
    }
}

const char *sh_ai_respect_name(int respect)
{
    static const char *const k[] = { "min", "peon", "minion", "peer", "leader", "worship", "max" };
    return respect >= 0 && respect < (int)(sizeof k / sizeof k[0]) ? k[respect] : NULL;
}

const char *sh_ai_emotion_name(int emotion)
{
    static const char *const k[] = { "min", "terrified", "fear", "wary", "destroy_at_all_costs", "destroy", "hate",
                                     "anger", "dislike", "annoyed", "neutral", "friendly", "squadmate", "partner",
                                     "max" };
    return emotion >= 0 && emotion < (int)(sizeof k / sizeof k[0]) ? k[emotion] : NULL;
}

float sh_ai_angle_to(const float from[3], float yaw, const float to[3])
{
    double dx = to[0] - from[0], dy = to[1] - from[1], a;
    if (dx == 0 && dy == 0) return 0.0f;
    a = atan2(dy, dx) * 180.0 / AI_PI - yaw;
    while (a > 180.0) a -= 360.0;
    while (a <= -180.0) a += 360.0;
    return (float)a;
}

void sh_ai_ring(const float center[3], const float toward[3], float r, int count, float (*out)[3])
{
    double base = atan2(toward[1] - center[1], toward[0] - center[0]);
    int i;
    for (i = 0; i < count; i++) {
        double a = base + 2.0 * AI_PI * i / count;
        out[i][0] = (float)(center[0] + r * cos(a));
        out[i][1] = (float)(center[1] + r * sin(a));
        out[i][2] = center[2];
    }
}

float sh_ai_position_score(float dist_to_target, float ideal, float path_len, float path_weight)
{
    return fabsf(dist_to_target - ideal) + path_len * path_weight;
}

/* The index of `word` in `names` (n entries, the first `prefix` characters
 * of each optional), -1 for none. */
static int enum_parse(const char *const *names, int n, size_t prefix, const char *word)
{
    int i;
    if (!word || !*word) return -1;
    for (i = 0; i < n; i++)
        if (!_stricmp(word, names[i]) || !_stricmp(word, names[i] + prefix)) return i;
    return -1;
}

int sh_ai_fire_mode_parse(const char *word) { return enum_parse(SH_AI_FIREMODE_NAMES, SH_AI_FIREMODE_MAX, 11, word); }
int sh_ai_idle_turn_parse(const char *word) { return enum_parse(SH_AI_IDLETURN_NAMES, SH_AI_IDLETURN_MAX, 11, word); }

const char *sh_ai_fire_mode_name(int mode)
{
    return mode >= 0 && mode <= SH_AI_FIREMODE_MAX ? SH_AI_FIREMODE_NAMES[mode] : NULL;
}

const char *sh_ai_idle_turn_name(int turn)
{
    return turn >= 0 && turn <= SH_AI_IDLETURN_MAX ? SH_AI_IDLETURN_NAMES[turn] : NULL;
}

int sh_ai_muzzle_mode_parse(const char *word)
{
    if (!word) return -1;
    if (!_stricmp(word, "pull")) return SH_AI_MUZZLE_PULL;
    if (!_stricmp(word, "firing")) return SH_AI_MUZZLE_FIRING;
    if (!_stricmp(word, "plain")) return SH_AI_MUZZLE_PLAIN;
    return -1;
}

/* ---- posed legs (script_api_ai.h) */

static void legq_mul(const float a[4], const float b[4], float o[4])
{
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x; o[1] = y; o[2] = z; o[3] = w;
}

static void legq_rot(const float q[4], const float v[3], float o[3])
{
    float ax = q[1] * v[2] - q[2] * v[1] + q[3] * v[0];
    float ay = q[2] * v[0] - q[0] * v[2] + q[3] * v[1];
    float az = q[0] * v[1] - q[1] * v[0] + q[3] * v[2];
    float x = v[0] + 2.0f * (q[1] * az - q[2] * ay);
    float y = v[1] + 2.0f * (q[2] * ax - q[0] * az);
    float z = v[2] + 2.0f * (q[0] * ay - q[1] * ax);
    o[0] = x; o[1] = y; o[2] = z;
}

/* A joint's model transform: its local one under each parent's in turn. */
static int leg_model(const sh_ai_leg_pose *p, int joint, float t[3], float q[4])
{
    int at = joint, steps = 0;
    if (joint < 0 || joint >= p->joints) return 0;
    memcpy(t, p->lt + (size_t)joint * (size_t)p->lt_stride, 3 * sizeof(float));
    memcpy(q, p->lq + (size_t)joint * (size_t)p->lq_stride, 4 * sizeof(float));
    for (;;) {
        float pt[3], pq[4];
        int up = p->parents[at];
        if (up < 0) return 1;
        if (up >= p->joints || ++steps > p->joints) return 0;
        memcpy(pt, p->lt + (size_t)up * (size_t)p->lt_stride, sizeof pt);
        memcpy(pq, p->lq + (size_t)up * (size_t)p->lq_stride, sizeof pq);
        legq_rot(pq, t, t);
        t[0] += pt[0]; t[1] += pt[1]; t[2] += pt[2];
        legq_mul(pq, q, q);
        at = up;
    }
}

int sh_ai_fk_reference_named(const void *chain_address, int effector)
{
    const uint8_t *sub, *effs;
    int count;
    if (!chain_address || effector < 0) return 0;
    sub = *(const uint8_t * const *)chain_address;
    if (!sub) return 0;
    effs = *(const uint8_t * const *)(sub + SH_AI_FK_SUBGRAPH_EFFECTORS);
    count = *(const int *)(sub + SH_AI_FK_SUBGRAPH_EFFECTORS + 8);
    if (!effs || effector >= count) return 0;
    return *(const int *)(effs + (size_t)effector * SH_AI_FK_EFFECTOR_SIZE + SH_AI_FK_EFFECTOR_REF_LEN) > 0;
}

int sh_ai_posed_leg(const sh_ai_leg_pose *p, const sh_ai_leg_joints *j, sh_ai_leg_solve_fn solve, void *leg)
{
    float hip_t[3], hip_q[4], par_t[3], par_q[4], thigh_t[3], thigh_q[4], foot_t[3], foot_q[4];
    float base_t[3] = { 0, 0, 0 }, base_q[4] = { 0, 0, 0, 1 }, inv[4], solved[4], d[4], ax[3], v[3], out_t[3], out_q[4];
    float len, half, pole[4];
    int up;
    if (!p || !j || !solve || !p->parents || !p->lt || !p->lq || p->joints <= 0) return 0;
    if (j->target < 0 || j->target >= p->joints || j->pole < 0 || j->pole >= p->joints) return 0;
    if (!leg_model(p, j->hip, hip_t, hip_q) || !leg_model(p, j->parent, par_t, par_q) ||
        !leg_model(p, j->thigh, thigh_t, thigh_q) || !leg_model(p, j->foot, foot_t, foot_q))
        return 0;
    ax[0] = foot_t[0] - hip_t[0]; ax[1] = foot_t[1] - hip_t[1]; ax[2] = foot_t[2] - hip_t[2];
    len = sqrtf(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
    if (!(len > 1e-6f)) return 0;
    ax[0] /= len; ax[1] /= len; ax[2] /= len;
    if (!solve(leg, hip_t, par_q, foot_t, foot_q, solved)) return 0;
    /* what turns the solved thigh to the posed one, and its part about the hip-to-target line */
    inv[0] = -solved[0]; inv[1] = -solved[1]; inv[2] = -solved[2]; inv[3] = solved[3];
    legq_mul(thigh_q, inv, d);
    half = atan2f(d[0] * ax[0] + d[1] * ax[1] + d[2] * ax[2], d[3]);
    pole[0] = sinf(half); pole[1] = 0; pole[2] = 0; pole[3] = cosf(half);
    up = p->parents[j->target];
    if (up >= 0 && !leg_model(p, up, base_t, base_q)) return 0;
    inv[0] = -base_q[0]; inv[1] = -base_q[1]; inv[2] = -base_q[2]; inv[3] = base_q[3];
    v[0] = foot_t[0] - base_t[0]; v[1] = foot_t[1] - base_t[1]; v[2] = foot_t[2] - base_t[2];
    legq_rot(inv, v, out_t);
    legq_mul(inv, foot_q, out_q);
    memcpy(p->lt + (size_t)j->target * (size_t)p->lt_stride, out_t, sizeof out_t);
    memcpy(p->lq + (size_t)j->target * (size_t)p->lq_stride, out_q, sizeof out_q);
    memcpy(p->lq + (size_t)j->pole * (size_t)p->lq_stride, pole, sizeof pole);
    return 1;
}

typedef struct wound_effect_row {
    struct wound_effect_row *next;
    void *owner, *wound;
    uint32_t spawn_id;
    int condition;
} wound_effect_row;
static SRWLOCK g_effect_lock = SRWLOCK_INIT;
static wound_effect_row *g_wound_effects;

int sh_ai_set_wound_effect(void *owner, uint32_t id, void *wound, int condition)
{
    wound_effect_row *row;
    if (!owner || !wound || id == SH_SCRIPT_SPAWN_ID_NONE || condition < 0) return 0;
    AcquireSRWLockExclusive(&g_effect_lock);
    for (row = g_wound_effects; row; row = row->next)
        if (row->owner == owner && row->spawn_id == id && row->wound == wound) break;
    if (!row) {
        row = (wound_effect_row *)malloc(sizeof *row);
        if (row) {
            row->owner = owner; row->spawn_id = id; row->wound = wound;
            row->next = g_wound_effects; g_wound_effects = row;
        }
    }
    if (row) row->condition = condition;
    ReleaseSRWLockExclusive(&g_effect_lock);
    return row != NULL;
}

int sh_ai_wound_effect_at(void *owner, uint32_t id, void *wound, int show,
                          const void *call_return, const void *accepted_return)
{
    wound_effect_row *row;
    int effect = -1;
    if (!show || !accepted_return || call_return != accepted_return) return -1;
    AcquireSRWLockShared(&g_effect_lock);
    for (row = g_wound_effects; row; row = row->next) {
        if (row->owner == owner && row->spawn_id == id && row->wound == wound) {
            effect = row->condition;
            break;
        }
    }
    ReleaseSRWLockShared(&g_effect_lock);
    return effect;
}

void sh_ai_remove_wound_effects(uint32_t id)
{
    wound_effect_row **link, *row;
    AcquireSRWLockExclusive(&g_effect_lock);
    link = &g_wound_effects;
    while ((row = *link) != NULL) {
        if (id == SH_SCRIPT_SPAWN_ID_NONE || row->spawn_id == id) {
            *link = row->next;
            free(row);
        } else link = &row->next;
    }
    ReleaseSRWLockExclusive(&g_effect_lock);
}

/* ------------------------------------------- the brain's calls: pure parts */

static const struct { const char *word; unsigned bits; } k_tests[] = {
    { "TF_NAV_DIRECT", SH_AI_TF_NAV_DIRECT },
    { "TF_NAV_ENDPOINT", SH_AI_TF_NAV_ENDPOINT },
    { "TF_NAV_GROUND", SH_AI_TF_NAV_ENDPOINT },
    { "TF_CLAMP_TO_GROUND", SH_AI_TF_CLAMP_TO_GROUND },
    { "TF_BOUNDS", SH_AI_TF_BOUNDS },
    { "TF_EYE_VISIBILITY", SH_AI_TF_EYE_VISIBILITY },
    { "TF_MUZZLE_VISIBILITY", SH_AI_TF_MUZZLE_VISIBILITY },
    { "TF_TRANSLATION_TO_ENEMY_FORCE", SH_AI_TF_TO_ENEMY_FORCE },
    { "TF_AVOID_ENEMY_FOV", SH_AI_TF_AVOID_ENEMY_FOV },
    { "VALIDATE_ANIM_DELTA", SH_AI_TF_ANIM_DELTA },
    { "TF_FLIGHT_LINE", SH_AI_TF_FLIGHT_LINE },
};

unsigned sh_ai_tests_parse(const char *words, char *bad, size_t cap)
{
    unsigned bits = 0;
    const char *p = words;
    if (bad && cap) bad[0] = 0;
    if (!words) return 0;
    while (*p) {
        const char *s;
        size_t n, k;
        int found = 0;
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '|') p++;
        if (!*p) break;
        s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '|') p++;
        n = (size_t)(p - s);
        for (k = 0; k < sizeof k_tests / sizeof k_tests[0]; k++)
            if (strlen(k_tests[k].word) == n && !_strnicmp(s, k_tests[k].word, n)) { bits |= k_tests[k].bits; found = 1; }
        if (!found) {
            if (bad && cap) _snprintf_s(bad, cap, _TRUNCATE, "%.*s", (int)n, s);
            return 0;
        }
    }
    return bits;
}

const char *sh_ai_monster_name(uint32_t value)
{
    int k;
    if (value == 0) return SH_AI_MONSTER_NAMES[0];
    for (k = 1; k < SH_AI_MONSTER_TYPES; k++) if (value == (1u << (k - 1))) return SH_AI_MONSTER_NAMES[k];
    return NULL;
}

void sh_ai_line_offset(const float a[3], const float b[3], float t, float offset, float roll_deg, float out[3])
{
    double d[3], h, left[3], dir[3], r = roll_deg * AI_PI / 180.0;
    int k;
    for (k = 0; k < 3; k++) d[k] = (double)b[k] - a[k];
    h = sqrt(d[0] * d[0] + d[1] * d[1]);
    if (h > 1e-6) { left[0] = -d[1] / h; left[1] = d[0] / h; } else { left[0] = 0; left[1] = 1; }
    left[2] = 0;
    dir[0] = sin(r) * left[0];
    dir[1] = sin(r) * left[1];
    dir[2] = cos(r);
    for (k = 0; k < 3; k++) out[k] = (float)(a[k] + d[k] * t + dir[k] * offset);
}

float sh_ai_table_at(const sh_ai_table *tb, float t)
{
    int i;
    if (!tb || tb->n <= 0) return 0.0f;
    if (t < tb->t[0]) {
        if (tb->t[0] <= 0.0f) return tb->v[0];
        return t <= 0.0f ? 0.0f : tb->v[0] * (t / tb->t[0]);           /* from 0 at the start */
    }
    for (i = 0; i + 1 < tb->n; i++) {
        if (t <= tb->t[i + 1]) {
            float span = tb->t[i + 1] - tb->t[i];
            float f = span > 1e-6f ? (t - tb->t[i]) / span : 1.0f;
            return tb->v[i] + (tb->v[i + 1] - tb->v[i]) * f;
        }
    }
    if (tb->t[tb->n - 1] >= 1.0f) return tb->v[tb->n - 1];
    return t >= 1.0f ? 0.0f : tb->v[tb->n - 1] * ((1.0f - t) / (1.0f - tb->t[tb->n - 1]));   /* to 0 at the end */
}

int sh_ai_spline_points(const float from[3], const float to[3], const sh_ai_table *tb, float roll_deg,
                        float (*out)[3], int cap)
{
    double dx = (double)to[0] - from[0], dy = (double)to[1] - from[1];
    float h = (float)sqrt(dx * dx + dy * dy);
    int n = 0, i;
    if (cap < 2) return 0;
    memcpy(out[n++], from, sizeof out[0]);
    for (i = 0; tb && i < tb->n && n < cap - 1; i++) {
        float t = tb->t[i];
        if (!(t > 0.0f && t < 1.0f)) continue;
        sh_ai_line_offset(from, to, t, tb->v[i] * h, roll_deg, out[n++]);
    }
    memcpy(out[n++], to, sizeof out[0]);
    return n;
}

int sh_ai_position_kind(const char *word)
{
    if (!word || !_stricmp(word, "any")) return SH_AI_POS_ANY;
    if (!_stricmp(word, "new")) return SH_AI_POS_NEW;
    if (!_stricmp(word, "superior")) return SH_AI_POS_SUPERIOR;
    if (!_stricmp(word, "reposition")) return SH_AI_POS_REPOSITION;
    return -1;
}

/* ------------------------------------ per-demon records other threads read */

/* One record per demon with a pain string or a block standing. Engine threads read the records without a lock,
 * so the table never moves: it holds one record per entity the game can hold (SH_SCRIPT_ENGINE_ENTITIES),
 * readers stay below the high-water mark, and a gone demon's record is reused. */
#define AI_PAIN_RECORDS SH_SCRIPT_ENGINE_ENTITIES
typedef struct ai_pain_rec {
    void *volatile        ai;
    volatile LONG         spawn_id;
    const char *volatile  pain_string;
    volatile LONG         until[SH_AI_PAIN_REACTIONS];   /* game ms; 0 none */
} ai_pain_rec;
static ai_pain_rec g_pain[AI_PAIN_RECORDS];
static volatile LONG g_pain_used;   /* high-water mark: engine threads read only below it */

void sh_ai_pain_records_reset(void)
{
    int i;
    int used = (int)InterlockedExchange(&g_pain_used, 0);
    for (i = 0; i < used; i++) InterlockedExchangePointer((PVOID volatile *)&g_pain[i].ai, NULL);
    memset(g_pain, 0, (size_t)used * sizeof g_pain[0]);
}

static ai_pain_rec *pain_find(void *ai, uint32_t id)
{
    int i, used = (int)g_pain_used;
    if (!used || !ai || id == SH_SCRIPT_SPAWN_ID_NONE) return NULL;
    for (i = 0; i < used; i++)
        if (g_pain[i].ai == ai && (uint32_t)g_pain[i].spawn_id == id) return &g_pain[i];
    return NULL;
}

/* Game thread only: the record of (ai, id), made when missing (a slot whose
 * demon is another one may be reused; the writer publishes the key last). */
static ai_pain_rec *pain_make(void *ai, uint32_t id)
{
    ai_pain_rec *r = pain_find(ai, id);
    const sh_script_engine *e = sh_script_api_engine();
    int i, used = (int)g_pain_used;
    if (r || !ai || id == SH_SCRIPT_SPAWN_ID_NONE) return r;
    for (i = 0; i < used && !r; i++) {
        /* a free record, one with nothing standing, or one whose demon is gone */
        int k, idle = !g_pain[i].ai || g_pain[i].pain_string == NULL;
        for (k = 0; k < SH_AI_PAIN_REACTIONS && idle && g_pain[i].ai; k++) if (g_pain[i].until[k]) idle = 0;
        if (idle || (e && e->resolve && e->resolve((uint32_t)g_pain[i].spawn_id) != g_pain[i].ai)) r = &g_pain[i];
    }
    if (!r && used < AI_PAIN_RECORDS) r = &g_pain[used];
    if (!r) return NULL;                /* every entity the game can hold is a demon with a standing record */
    InterlockedExchangePointer((PVOID volatile *)&r->ai, NULL);
    r->pain_string = NULL;
    for (i = 0; i < SH_AI_PAIN_REACTIONS; i++) r->until[i] = 0;
    InterlockedExchange(&r->spawn_id, (LONG)id);
    InterlockedExchangePointer((PVOID volatile *)&r->ai, ai);
    if (r - g_pain >= used) InterlockedExchange(&g_pain_used, (LONG)(r - g_pain) + 1);
    return r;
}

int sh_ai_pain_string_set(void *ai, uint32_t id, const char *interned)
{
    ai_pain_rec *r = interned ? pain_make(ai, id) : pain_find(ai, id);
    if (!r) return interned == NULL;
    InterlockedExchangePointer((PVOID volatile *)&r->pain_string, (PVOID)interned);
    return 1;
}

const char *sh_ai_pain_string_get(void *ai, uint32_t id)
{
    ai_pain_rec *r = pain_find(ai, id);
    return r ? r->pain_string : NULL;
}

int sh_ai_block_set(void *ai, uint32_t id, int reaction, int until_ms)
{
    ai_pain_rec *r;
    if (reaction <= 0 || reaction >= SH_AI_PAIN_REACTIONS) return 0;
    r = pain_make(ai, id);
    if (!r) return 0;
    InterlockedExchange(&r->until[reaction], (LONG)(until_ms ? until_ms : 1));
    return 1;
}

int sh_ai_blocked(void *ai, uint32_t id, int reaction, int now_ms)
{
    ai_pain_rec *r;
    LONG until;
    if (reaction <= 0 || reaction >= SH_AI_PAIN_REACTIONS) return 0;
    r = pain_find(ai, id);
    if (!r) return 0;
    until = r->until[reaction];
    return until != 0 && now_ms < (int)until;
}

/* ------------------------------------------- wound damage counts (script_api_ai.h) */

float sh_wound_count_threshold(float total, float relative, float max_health)
{
    return relative < 0.0f ? total : relative * max_health;
}

int sh_wound_count_step(float threshold, float *sum, float damage, int gates_passed)
{
    if (!gates_passed || !sum) return 0;
    if (damage > 0.0f && damage <= 3.402823466e+38f) *sum += damage;
    if (!(threshold > 0.0f)) return 1;
    return *sum >= threshold;
}

uint32_t sh_wound_count_mark(const void *record)
{
    const uint8_t *p = (const uint8_t *)record;
    uint32_t h = 2166136261u;
    int i;
    if (!p) return 0;
    for (i = 0; i < 16; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

/* One record per demon that asked; few demons ask (a ported demon's script),
 * and a record whose demon is gone is reused. */
#define AI_WCOUNT_DEMONS 64
typedef struct {
    const void *wound;
    float       sum;
    const void *last_record;   /* the hit last counted, so the same hit offered again counts once */
    uint32_t    last_mark;
} ai_wcount_row;
typedef struct {
    void          *ai;
    uint32_t       spawn_id;
    int            n;
    ai_wcount_row  row[SH_WOUND_COUNT_WOUNDS];
} ai_wcount_rec;
static ai_wcount_rec g_wcount[AI_WCOUNT_DEMONS];
static int g_wcount_used;
static SRWLOCK g_wcount_lock = SRWLOCK_INIT;

static ai_wcount_rec *wcount_find(void *ai, uint32_t id)
{
    int i;
    if (!ai || id == SH_SCRIPT_SPAWN_ID_NONE) return NULL;
    for (i = 0; i < g_wcount_used; i++)
        if (g_wcount[i].ai == ai && g_wcount[i].spawn_id == id) return &g_wcount[i];
    return NULL;
}

void sh_wound_count_reset(void)
{
    AcquireSRWLockExclusive(&g_wcount_lock);
    memset(g_wcount, 0, (size_t)g_wcount_used * sizeof g_wcount[0]);
    g_wcount_used = 0;
    ReleaseSRWLockExclusive(&g_wcount_lock);
}

int sh_wound_count_set(void *ai, uint32_t id, int on)
{
    const sh_script_engine *e = sh_script_api_engine();
    ai_wcount_rec *r;
    int i, ok = 1;
    if (!ai || id == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    AcquireSRWLockExclusive(&g_wcount_lock);
    r = wcount_find(ai, id);
    if (!on) {
        if (r) memset(r, 0, sizeof *r);
    } else if (!r) {
        for (i = 0; i < g_wcount_used && !r; i++)
            if (!g_wcount[i].ai || (e && e->resolve && e->resolve(g_wcount[i].spawn_id) != g_wcount[i].ai))
                r = &g_wcount[i];
        if (!r && g_wcount_used < AI_WCOUNT_DEMONS) r = &g_wcount[g_wcount_used++];
        if (r) {
            memset(r, 0, sizeof *r);
            r->ai = ai;
            r->spawn_id = id;
        } else ok = 0;
    }
    ReleaseSRWLockExclusive(&g_wcount_lock);
    return ok;
}

int sh_wound_count_on(void *ai, uint32_t id)
{
    int on;
    AcquireSRWLockShared(&g_wcount_lock);
    on = wcount_find(ai, id) != NULL;
    ReleaseSRWLockShared(&g_wcount_lock);
    return on;
}

int sh_wound_count_hit(void *ai, uint32_t id, const void *wound, const void *record, uint32_t mark,
                       float threshold, float damage, int gates_passed)
{
    ai_wcount_rec *r;
    ai_wcount_row *w = NULL;
    int i, st = -1;
    if (!wound) return -1;
    AcquireSRWLockExclusive(&g_wcount_lock);
    r = wcount_find(ai, id);
    if (r) {
        for (i = 0; i < r->n; i++) if (r->row[i].wound == wound) { w = &r->row[i]; break; }
        if (!w && r->n < SH_WOUND_COUNT_WOUNDS) {
            w = &r->row[r->n++];
            memset(w, 0, sizeof *w);
            w->wound = wound;
        }
    }
    if (w) {
        if (gates_passed && record && w->last_record == record && w->last_mark == mark) damage = 0.0f;
        st = sh_wound_count_step(threshold, &w->sum, damage, gates_passed);
        if (gates_passed) { w->last_record = record; w->last_mark = mark; }
    }
    ReleaseSRWLockExclusive(&g_wcount_lock);
    return st;
}

float sh_wound_count_sum(void *ai, uint32_t id, const void *wound)
{
    ai_wcount_rec *r;
    float s = 0.0f;
    int i;
    AcquireSRWLockShared(&g_wcount_lock);
    r = wcount_find(ai, id);
    for (i = 0; r && i < r->n; i++) if (r->row[i].wound == wound) { s = r->row[i].sum; break; }
    ReleaseSRWLockShared(&g_wcount_lock);
    return s;
}

void sh_wound_count_gone(uint32_t id)
{
    int i;
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return;
    AcquireSRWLockExclusive(&g_wcount_lock);
    for (i = 0; i < g_wcount_used; i++)
        if (g_wcount[i].ai && g_wcount[i].spawn_id == id) memset(&g_wcount[i], 0, sizeof g_wcount[i]);
    ReleaseSRWLockExclusive(&g_wcount_lock);
}

/* --------------------------------------------- compositions over primitives */

#define AI_KNEE        24.0f     /* the low line of TF_BOUNDS */
#define AI_CHEST       64.0f     /* the high line of TF_BOUNDS */
#define AI_EYE_DEFAULT 64.0f     /* the eye height when the engine cannot say */
#define AI_MUZZLE_PART 0.75f     /* weapon height as a part of the eye height */
#define AI_SPLINE_RAISE 32.0f    /* spline_clear traces this far above each point */
#define AI_STEP        48.0f     /* the most a clip's end may sit above or below the ground under it */
#define AI_TARGET_RAISE 40.0f    /* sights aim this far above the target's origin */
#define AI_LINE_MIN    1.0f      /* TF_NAV_LINE: a clip whose end lies closer than this needs no line */

static float dist3(const float a[3], const float b[3])
{
    double x = (double)a[0] - b[0], y = (double)a[1] - b[1], z = (double)a[2] - b[2];
    return (float)sqrt(x * x + y * y + z * z);
}

static float dist2(const float a[3], const float b[3])
{
    double x = (double)a[0] - b[0], y = (double)a[1] - b[1];
    return (float)sqrt(x * x + y * y);
}

/* The eye's height above the demon's origin. */
static float eye_height(const sh_script_ai_engine *e, void *ai, const float origin[3])
{
    float eye[3];
    if (e->eye && e->eye(ai, eye) && eye[2] > origin[2]) return eye[2] - origin[2];
    return AI_EYE_DEFAULT;
}

/* 1 when from `from` the target point is seen (nothing in between, or the
 * target is the first thing hit); 0 when not; -1 when the engine cannot say. */
static int sees(const sh_script_ai_engine *e, void *ai, const float from[3], const float to[3], void *target)
{
    if (!e->sight) return -1;
    return e->sight(ai, from, to, target);
}

int sh_ai_firing_run(const sh_script_ai_engine *e, void *ai, const sh_ai_position_query *q, int key_base,
                     float out[3])
{
    float at[3], center[3], (*ring)[3], best[3], head, cur_score = 1e30f, best_score = 0;
    int count, i, have = 0, searching = 0, r;
    if (!e || !ai || !q || !e->origin || !e->path || !e->origin(ai, at)) return -1;
    memcpy(center, q->at, sizeof center);
    if (q->target && !e->origin(q->target, center)) return 2;
    count = q->count < 2 ? 2 : q->count;
    ring = (float (*)[3])malloc((size_t)count * sizeof *ring);   /* as many candidates as asked */
    if (!ring) return -1;
    head = eye_height(e, ai, at);
    /* the current place: within the band, and (when asked) seeing the target */
    {
        float d = dist2(at, center), from[3], to[3];
        int ok = d >= q->min && d <= q->max;
        if (ok && q->visible) {
            from[0] = at[0]; from[1] = at[1]; from[2] = at[2] + head;
            to[0] = center[0]; to[1] = center[1]; to[2] = center[2] + AI_TARGET_RAISE;
            ok = sees(e, ai, from, to, q->target) == 1;
        }
        if (ok) cur_score = sh_ai_position_score(d, q->ideal, 0, q->path_weight);
    }
    if (q->kind == SH_AI_POS_REPOSITION) {
        /* the far side: the ring begins opposite the demon */
        float away[3];
        away[0] = 2 * center[0] - at[0]; away[1] = 2 * center[1] - at[1]; away[2] = at[2];
        sh_ai_ring(center, away, q->ideal, count, ring);
    } else {
        sh_ai_ring(center, at, q->ideal, count, ring);
    }
    for (i = 0; i < count; i++) {
        float p[3], g[3], len = 0, score, from[3], to[3];
        int st;
        memcpy(p, ring[i], sizeof p);
        if (q->kind != SH_AI_POS_ANY && dist2(p, at) < SH_AI_POS_MOVE_MIN) continue;
        if (q->kind == SH_AI_POS_REPOSITION) {
            /* only the half of the ring away from the demon */
            double ax = (double)at[0] - center[0], ay = (double)at[1] - center[1];
            double px = (double)p[0] - center[0], py = (double)p[1] - center[1];
            if (ax * px + ay * py > 0) continue;
        }
        if (e->ground) {
            float above[3];
            above[0] = p[0]; above[1] = p[1]; above[2] = p[2] + AI_CHEST;
            if (!e->ground(above, g)) continue;   /* nothing to stand on there */
            p[2] = g[2];
        }
        if (q->visible) {
            from[0] = p[0]; from[1] = p[1]; from[2] = p[2] + head;
            to[0] = center[0]; to[1] = center[1]; to[2] = center[2] + AI_TARGET_RAISE;
            if (sees(e, ai, from, to, q->target) != 1) continue;
        }
        st = e->path(ai, p, key_base + i % SH_AI_KEY_SPAN, &len);
        if (st == 1) { searching = 1; continue; }
        if (st != 0) continue;
        score = sh_ai_position_score(dist2(p, center), q->ideal, len, q->path_weight);
        if (!have || score < best_score) { have = 1; best_score = score; memcpy(best, p, sizeof best); }
    }
    free(ring);
    if (q->kind == SH_AI_POS_ANY && cur_score < 1e29f && (!have || cur_score <= best_score)) {
        memcpy(out, at, sizeof best);
        return 0;
    }
    if (have && q->kind == SH_AI_POS_SUPERIOR && !(best_score + SH_AI_POS_MARGIN < cur_score)) have = 0;
    if (have) { memcpy(out, best, sizeof best); return 0; }
    r = searching ? 1 : 2;
    return r;
}

int sh_ai_spline_run(const sh_script_ai_engine *e, void *ai, const sh_ai_spline_query *q, float (*out)[3], int cap,
                     int *n)
{
    float from[3];
    int count, i;
    if (n) *n = 0;
    if (!e || !ai || !q || !out || cap < 2 || !e->origin || !e->origin(ai, from)) return -1;
    count = sh_ai_spline_points(from, q->to, &q->table, q->roll, out, cap);
    if (q->nav_ground) {
        if (!e->ground) return -1;
        for (i = 0; i < count; i++) {
            float above[3], g[3];
            above[0] = out[i][0]; above[1] = out[i][1]; above[2] = out[i][2] + AI_SPLINE_RAISE;
            if (!e->ground(above, g) || fabsf(g[2] - out[i][2]) > AI_STEP * 2) return 0;
            out[i][2] = g[2];
        }
    }
    for (i = 0; i + 1 < count; i++) {
        float a[3], b[3];
        int s;
        memcpy(a, out[i], sizeof a); a[2] += AI_SPLINE_RAISE;
        memcpy(b, out[i + 1], sizeof b); b[2] += AI_SPLINE_RAISE;
        s = sees(e, ai, a, b, q->target);
        if (s < 0) return -1;
        if (!s) return 0;
    }
    if (n) *n = count;
    return 1;
}

/* SH_AI_TF_NAV_LINE: the clip's end is on the world's floor (within a step) and the straight line to it is
 * clear of world geometry at knee and chest height, actors ignored. A clip ending where it starts needs
 * neither test. 1 fits, 0 not. */
int sh_ai_nav_line(const sh_script_ai_engine *e, void *ai, const float at[3], const float end[3])
{
    float above[3], g[3], from[3], to[3], h[2] = { AI_KNEE, AI_CHEST };
    float dx = end[0] - at[0], dy = end[1] - at[1];
    int k;
    if (!e->world_ground || !e->world_clear) return 0;
    if (dx * dx + dy * dy < AI_LINE_MIN * AI_LINE_MIN && fabsf(end[2] - at[2]) <= AI_STEP) return 1;
    above[0] = end[0]; above[1] = end[1]; above[2] = end[2] + AI_STEP;
    if (!e->world_ground(ai, above, g) || fabsf(g[2] - end[2]) > AI_STEP) return 0;
    for (k = 0; k < 2; k++) {
        from[0] = at[0]; from[1] = at[1]; from[2] = at[2] + h[k];
        to[0] = end[0]; to[1] = end[1]; to[2] = g[2] + h[k];
        if (e->world_clear(ai, from, to) != 1) return 0;
    }
    return 1;
}

int sh_ai_anim_key(int key_base, const char *node, int index)
{
    unsigned h = 2166136261u;                                   /* FNV-1a of the node's name */
    for (; node && *node; node++) { h ^= (unsigned char)*node; h *= 16777619u; }
    return key_base + (int)((h % (SH_AI_KEY_SPAN / 64)) * 64) + (index & 63);
}

/* Mirrors DOOM Eternal's Shared_AnimationValid (0x1409FCA40): the node's animations are tried in a shuffled
 * order and the first that passes wins; `seed` sets the order (0: in order). */
int sh_ai_anim_valid_run(const sh_script_ai_engine *e, void *ai, const char *node, unsigned tests, int side,
                         unsigned seed, int key_base, int *index)
{
    float at[3], d[3], yaw = 0, head, enemy_at[3];
    void *enemy;
    int count = 0, first, last, n, i, k, pending = 0, order[64];
    if (index) *index = -1;
    if (!e || !ai || !node || !e->anim_delta || !e->origin || !e->origin(ai, at)) return -1;
    if (e->anim_delta(ai, node, 0, d, &count) < 0) return -1;
    if (count <= 0) return 0;                                   /* a node with no animation never fits */
    if (e->yaw) e->yaw(ai, &yaw);
    head = eye_height(e, ai, at);
    enemy = e->enemy ? e->enemy(ai) : NULL;
    if (enemy && !e->origin(enemy, enemy_at)) enemy = NULL;
    if ((tests & SH_AI_TF_TO_ENEMY_FORCE) && enemy)             /* the clip is played facing the enemy */
        yaw = (float)(atan2((double)enemy_at[1] - at[1], (double)enemy_at[0] - at[0]) * 180.0 / AI_PI);
    first = side >= 0 ? side % count : 0;
    last = side >= 0 ? first : count - 1;
    if (last > 63) last = 63;
    for (n = 0; n <= last - first; n++) order[n] = first + n;
    if (side < 0 && seed) {                                     /* Fisher-Yates over the seed's LCG */
        unsigned x = seed;
        for (i = n - 1; i > 0; i--) {
            int j, t;
            x = x * 1664525u + 1013904223u;
            j = (int)((x >> 8) % (unsigned)(i + 1));
            t = order[i]; order[i] = order[j]; order[j] = t;
        }
    }
    for (k = 0; k < n; k++) {
        float end[3], c, s, from[3], to[3], g[3];
        i = order[k];
        double r = yaw * AI_PI / 180.0;
        int ok = 1;
        if (e->anim_delta(ai, node, i, d, &count) != 1) continue;
        c = (float)cos(r); s = (float)sin(r);
        end[0] = at[0] + d[0] * c - d[1] * s;
        end[1] = at[1] + d[0] * s + d[1] * c;
        end[2] = at[2] + d[2];
        if (tests & (SH_AI_TF_NAV_ENDPOINT | SH_AI_TF_CLAMP_TO_GROUND)) {
            float above[3];
            above[0] = end[0]; above[1] = end[1]; above[2] = end[2] + AI_STEP;
            if (e->ground && e->ground(above, g)) {
                if ((tests & SH_AI_TF_NAV_ENDPOINT) && fabsf(g[2] - end[2]) > AI_STEP) ok = 0;
                end[2] = g[2];
            } else if (tests & SH_AI_TF_NAV_ENDPOINT) {
                ok = 0;
            }
        }
        if (ok && (tests & SH_AI_TF_BOUNDS)) {
            float h[2] = { AI_KNEE, AI_CHEST };
            int k;
            for (k = 0; k < 2 && ok; k++) {
                from[0] = at[0]; from[1] = at[1]; from[2] = at[2] + h[k];
                to[0] = end[0]; to[1] = end[1]; to[2] = end[2] + h[k];
                if (sees(e, ai, from, to, NULL) != 1) ok = 0;
            }
        }
        if (ok && (tests & SH_AI_TF_NAV_LINE))
            ok = sh_ai_nav_line(e, ai, at, end);
        if (ok && (tests & SH_AI_TF_FLIGHT_LINE))
            ok = e->flight_anim_line && e->flight_anim_line(ai, at, d);
        if (ok && (tests & (SH_AI_TF_EYE_VISIBILITY | SH_AI_TF_MUZZLE_VISIBILITY))) {
            if (!enemy) ok = 0;
            else {
                to[0] = enemy_at[0]; to[1] = enemy_at[1]; to[2] = enemy_at[2] + AI_TARGET_RAISE;
                from[0] = end[0]; from[1] = end[1];
                if (tests & SH_AI_TF_EYE_VISIBILITY) {
                    from[2] = end[2] + head;
                    if (sees(e, ai, from, to, enemy) != 1) ok = 0;
                }
                if (ok && (tests & SH_AI_TF_MUZZLE_VISIBILITY)) {
                    from[2] = end[2] + head * AI_MUZZLE_PART;
                    if (sees(e, ai, from, to, enemy) != 1) ok = 0;
                }
            }
        }
        if (ok && (tests & SH_AI_TF_AVOID_ENEMY_FOV) && enemy && e->yaw) {
            float ey;
            if (e->yaw(enemy, &ey) && fabsf(sh_ai_angle_to(enemy_at, ey, end)) < SH_AI_FOV_CENTRE_DEG) ok = 0;
        }
        if (ok && (tests & SH_AI_TF_NAV_DIRECT)) {
            float len = 0;
            int st = e->path ? e->path(ai, end, sh_ai_anim_key(key_base, node, i), &len) : -1;
            if (st == 1) { pending = 1; continue; }
            if (st != 0 || len > dist2(at, end) * 1.5f + AI_STEP) ok = 0;
        }
        if (ok) {
            if (index) *index = i;
            return 1;
        }
    }
    return pending ? 2 : 0;
}

/* ---- destructibles: DOOM Eternal's activation of a gore breakable's pieces (script_api_ai.h) */

/* The map's destructibles: any number of defs, each with any number of pieces. */
typedef struct { char *def; sh_ai_destruct_spec spec; } ai_destruct_def;
static ai_destruct_def *g_dd;
static int g_dd_cap;
static volatile LONG g_dd_n;
static SRWLOCK g_dd_lock = SRWLOCK_INIT;

int sh_ai_destructible_add(const char *def, const sh_ai_destruct_spec *spec)
{
    int i, n, ok = 0;
    sh_ai_destruct_piece *pieces;
    char *name = NULL;
    if (!def || !def[0] || !spec || spec->n < 1 || !spec->piece) return 0;
    pieces = (sh_ai_destruct_piece *)malloc(sizeof *pieces * (size_t)spec->n);
    if (!pieces) return 0;
    memcpy(pieces, spec->piece, sizeof *pieces * (size_t)spec->n);
    AcquireSRWLockExclusive(&g_dd_lock);
    n = (int)g_dd_n;
    for (i = 0; i < n; i++) if (!_stricmp(g_dd[i].def, def)) break;
    if (i == n && n == g_dd_cap) {
        int cap = g_dd_cap ? g_dd_cap * 2 : 16;
        ai_destruct_def *grown = (ai_destruct_def *)realloc(g_dd, sizeof *grown * (size_t)cap);
        if (grown) { g_dd = grown; g_dd_cap = cap; }
    }
    if (i < n || (n < g_dd_cap && (name = _strdup(def)) != NULL)) {
        if (i < n) free(g_dd[i].spec.piece);
        else g_dd[i].def = name;
        g_dd[i].spec = *spec;
        g_dd[i].spec.piece = pieces;
        pieces = NULL;
        if (i == n) InterlockedExchange(&g_dd_n, n + 1);
        ok = 1;
    }
    ReleaseSRWLockExclusive(&g_dd_lock);
    free(pieces);
    return ok;
}

int sh_ai_destructible_find(const char *const *names, int n, sh_ai_destruct_spec *out)
{
    int i, k, used, found = 0;
    if (!g_dd_n || !names || n <= 0) return 0;
    AcquireSRWLockShared(&g_dd_lock);
    used = (int)g_dd_n;
    for (k = 0; k < n && !found; k++) {
        if (!names[k]) continue;
        for (i = 0; i < used; i++) {
            if (_stricmp(g_dd[i].def, names[k])) continue;
            if (out) *out = g_dd[i].spec;
            found = 1;
            break;
        }
    }
    ReleaseSRWLockShared(&g_dd_lock);
    return found;
}

void sh_ai_destructible_reset(void)
{
    int i;
    AcquireSRWLockExclusive(&g_dd_lock);
    for (i = 0; i < (int)g_dd_n; i++) { free(g_dd[i].def); free(g_dd[i].spec.piece); }
    InterlockedExchange(&g_dd_n, 0);
    ReleaseSRWLockExclusive(&g_dd_lock);
}

/* idAngles::ToMat3 in both games (DOOM Eternal 0x1403ABBE0): degrees; rows forward, left, up. */
static void dd_angles(float pitch, float yaw, float roll, float m[9])
{
    const float k = 0.017453292f;
    float sp = sinf(pitch * k), cp = cosf(pitch * k), sy = sinf(yaw * k), cy = cosf(yaw * k);
    float sr = sinf(roll * k), cr = cosf(roll * k);
    m[0] = cp * cy; m[1] = cp * sy; m[2] = -sp;
    m[3] = sr * sp * cy - cr * sy; m[4] = sr * sp * sy + cr * cy; m[5] = sr * cp;
    m[6] = cr * sp * cy + sr * sy; m[7] = cr * sp * sy - sr * cy; m[8] = cr * cp;
}

/* v * m: v taken in the rows' frame (both games' idVec3 * idMat3). */
static void dd_vmul(const float v[3], const float m[9], float out[3])
{
    int c;
    for (c = 0; c < 3; c++) out[c] = v[0] * m[c] + v[1] * m[3 + c] + v[2] * m[6 + c];
}

float sh_ai_dd_len(const float v[3]) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

void sh_ai_dd_unit(float v[3])
{
    float l = sh_ai_dd_len(v);
    if (l > 1e-12f) { v[0] /= l; v[1] /= l; v[2] /= l; }
}

/* A direction's frame (DOOM Eternal 0x1403B9F20): rows the direction, its horizontal normal, their cross. */
static void dd_dir_frame(const float d[3], float m[9])
{
    float h = d[0] * d[0] + d[1] * d[1], hl;
    if (h <= 1e-12f) {
        float s = d[2] >= 0.0f ? 1.0f : -1.0f;
        m[0] = 0.0f; m[1] = 0.0f; m[2] = s; m[3] = 1.0f; m[4] = 0.0f; m[5] = 0.0f; m[6] = 0.0f; m[7] = s; m[8] = 0.0f;
        return;
    }
    m[0] = d[0]; m[1] = d[1]; m[2] = d[2];
    sh_ai_dd_unit(m);
    hl = 1.0f / sqrtf(h);
    m[3] = -d[1] * hl; m[4] = d[0] * hl; m[5] = 0.0f;
    m[6] = m[5] * m[1] - m[4] * m[2];           /* the first row crossed with the second */
    m[7] = m[3] * m[2] - m[5] * m[0];
    m[8] = m[4] * m[0] - m[3] * m[1];
}

static float dd_between(sh_ai_rand_fn rnd, void *rs, float lo, float hi) { return lo + rnd(rs) * (hi - lo); }

int sh_ai_destruct_fx_model(unsigned char *phys)
{
    unsigned char *fx;
    void *model;
    int n, i, given = 0;
    if (!phys) return 0;
    fx = *(unsigned char **)(phys + SH_AI_FXB_EXPLOSION_FX);
    n = *(const int *)(phys + SH_AI_FXB_EXPLOSION_FX + 8);
    model = *(void **)(phys + SH_AI_FXB_MODEL);
    if (!fx || !model || n <= 0 || n > 64) return 0;
    for (i = 0; i < n; i++) {
        void **rm = (void **)(fx + (size_t)i * SH_AI_FXM_SIZE + SH_AI_FXM_RM);
        if (!*rm) { *rm = model; given++; }
    }
    return given;
}

void sh_ai_destruct_velocity(const sh_ai_destruct_piece *p, const float org[3], const float axis[9], const float ext[3],
                             const float piece[3], float max_speed, float max_spin, sh_ai_rand_fn rnd, void *rs,
                             float lin[3], float ang[3])
{
    float d[3] = { 0.0f, 0.0f, 1.0f }, m[9], e[9], f[3], w[3], s_lin = 0.0f, s_spin = 0.0f, l;
    int k, drawn = 0;
    dd_dir_frame(ext, e);
    switch (p->preset) {
    case SH_AI_PRESET_RANDOM:                   /* (0, 0, 1) plus a random forward, normalised */
        dd_angles(rnd(rs) * 200.0f - 100.0f, rnd(rs) * 360.0f, 0.0f, m);
        for (k = 0; k < 3; k++) d[k] += m[k];
        sh_ai_dd_unit(d);
        drawn = 1;
        break;
    case SH_AI_PRESET_CONE: {
        float yaw = dd_between(rnd, rs, -p->yaw * 0.5f, p->yaw * 0.5f);
        float pitch = dd_between(rnd, rs, -p->pitch * 0.5f, p->pitch * 0.5f);
        dd_angles(pitch, yaw, 0.0f, m);
        dd_vmul(e, m, d);
        drawn = 1;
        break;
    }
    case SH_AI_PRESET_SPHERICAL: {              /* any direction above restrictBottomAngle below the horizon */
        float r = p->bottom < 0.0f ? 0.0f : (p->bottom > 90.0f ? 90.0f : p->bottom);
        dd_angles(rnd(rs) * ((90.0f - r) + 90.0f) - 90.0f, rnd(rs) * 360.0f, 0.0f, m);
        d[0] = m[0]; d[1] = m[1]; d[2] = m[2];
        drawn = 1;
        break;
    }
    case SH_AI_PRESET_ANGEL_WINGS:              /* the owner's left (or the hit frame's third row), level, to the piece's side */
        if (p->owner_frame) { w[0] = axis[3]; w[1] = axis[4]; }
        else { w[0] = e[6]; w[1] = e[7]; }
        w[2] = 0.0f;
        if (p->random_dir) {
            if (rnd(rs) < 0.5f) { w[0] = -w[0]; w[1] = -w[1]; }
        } else if ((piece[0] - org[0]) * w[0] + (piece[1] - org[1]) * w[1] < 0.0f) {
            w[0] = -w[0]; w[1] = -w[1];
        }
        sh_ai_dd_unit(w);
        dd_angles(dd_between(rnd, rs, -p->pitch * 0.5f, p->pitch * 0.5f), dd_between(rnd, rs, -p->yaw * 0.5f, p->yaw * 0.5f),
                  0.0f, m);
        dd_vmul(w, m, f);
        if (sh_ai_dd_len(f) > 0.0f) { d[0] = f[0]; d[1] = f[1]; d[2] = f[2]; }
        drawn = 1;
        break;
    default:                                    /* custom (and a preset not carried): no preset speed */
        break;
    }
    if (drawn) {
        s_lin = dd_between(rnd, rs, p->lin_min, p->lin_max);
        s_spin = dd_between(rnd, rs, p->spin_min, p->spin_max);
    }
    sh_ai_dd_unit(d);
    f[0] = p->dir[0]; f[1] = p->dir[1]; f[2] = p->dir[2];
    sh_ai_dd_unit(f);
    dd_vmul(f, axis, w);                        /* the force's direction in the owner's axes */
    for (k = 0; k < 3; k++) {
        lin[k] = d[k] * s_lin + w[k] * p->speed;
        ang[k] = d[k] * s_spin + w[k] * p->spin;    /* the preset's own spin axis is never read: its direction */
    }
    if (max_speed > 0.0f && (l = sh_ai_dd_len(lin)) > max_speed) for (k = 0; k < 3; k++) lin[k] *= max_speed / l;
    if (max_spin > 0.0f && (l = sh_ai_dd_len(ang)) > max_spin) for (k = 0; k < 3; k++) ang[k] *= max_spin / l;
}
