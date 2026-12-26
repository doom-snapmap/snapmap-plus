/* script_api_common.h -- what every module of the mod-script API shares: the engine operations the calls go
 * through, entity arguments with their ownership check, vectors, argument checks, engine events, the game clock
 * and the per-frame animation observer.
 *
 * Every function here runs on the game thread inside the script tick. Argument checks raise at the calling script
 * line BEFORE any engine call and nothing raises after one, so a longjmp never crosses an engine frame. The engine
 * is reached only through sh_script_engine: the backend fills it at boot (sh_script_api_install) and the pure
 * tests (SH_SCRIPT_PURE) install a fake with sh_script_api_set_engine.
 *
 * Build 13954591 engine facts (both renderers):
 *   game clock      idGameLocal vtable +0x220 (game, 1) -> int milliseconds (eax, stored as an int by
 *                   idAIHealth::Heal; the slot forwards to the time object at game +0x49D210, vtable +0xC8)
 *   events          ProcessEventArgs VK 0x140B47350 / GL 0x140B46940 (obj, ret[0x18], def, n, a0..a7);
 *                   PostEventArgs VK 0x140B45700 / GL 0x140B44CF0 (obj, def, ms, n, a0...), queued for
 *                   ServiceEvents; event defs by name through the decl manager +0x90, +0x10 FindByName
 *   idAI2           vtable VK 0x142035B30 / GL 0x14204F900; health idAIHealth at +0x2B290 (vtable VK
 *                   0x142035820 / GL 0x14204F5F0): component 0 max float +0x14, current float +0x1C,
 *                   vtable +0x58 Heal(this, component, amount, overflow, allowOverMax)
 *   animWeb (idAI2) web decl at +0x225C8, current node index int16 at +0x2271C (-1 none); web +0x58 node
 *                   array, node +2 subweb index, +4 state-name index; subweb names char* at web +0x70
 *                   + 0x18 + i * 0x38 (count +0x78), state names char* at web +0x88 + i * 8 (count +0x90)
 *   idPlayer        vtable VK 0x1422A1298 / GL 0x1422BAFC8
 *   trace           the trace query VK 0x141637CE0 / GL 0x141638B60 on game +0xE0878 runs at once when
 *                   given a result (trace_t, 0x80 bytes: fraction +0, end +4, normal +0x44, the spawn id
 *                   hit +0x6C), the SnapMap laser hazard's own call shape and contents mask 0x103085 */
#ifndef SH_SCRIPT_API_COMMON_H
#define SH_SCRIPT_API_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include "../signatures.h"
#include "script_runtime.h"
#include "../../third_party/lua/lauxlib.h"

#ifdef __cplusplus
extern "C" {
#endif

struct sh_animation_sample;
struct sh_pose_driver;

/* What an entity is, for the calls whose engine path depends on it. */
#define SH_SCRIPT_KIND_GONE         0
#define SH_SCRIPT_KIND_OTHER        1
#define SH_SCRIPT_KIND_AI           2     /* idAI2 */
#define SH_SCRIPT_KIND_PLAYER       3     /* idPlayer */
#define SH_SCRIPT_KIND_DEMON_PLAYER 4     /* idDemonPlayer and subclasses */

void sh_script_api_register_demon_vtable(const void *vt);

/* One engine event argument or return value. type is the engine's
 * idEventArg type character:
 *   'i' int (a bool too: the engine's argument copy carries a bool as 'i'),
 *   'f' float, 'v' vector (v), 'a' angles (v: pitch, yaw, roll in degrees),
 *   's' text (s, copied by the engine), 'e' entity (p, an engine entity),
 *   'd' decl (p), '1' animWeb path text (s), '2' joint name text (s),
 *   'E' entity or none (p, NULL for none; sent as 'e'),
 *   '4' no animation (always NULL), 'c' a color (v and w: red, green, blue,
 *   alpha), 'r' any game object (p).
 * A return of type 0 means the receiver did not handle the event. */
typedef struct sh_script_earg {
    char        type;
    int         i;
    float       f;
    float       v[3];
    float       w;
    const char *s;
    void       *p;
} sh_script_earg;

#define SH_SCRIPT_EVENT_ARGS 8

/* A world trace's result. */
typedef struct sh_script_trace {
    float    fraction;   /* 0..1 of the way from start to end; 1 = nothing hit */
    float    end[3];
    float    normal[3];
    uint32_t hit_spawn_id;  /* SH_SCRIPT_SPAWN_ID_NONE when the world (or nothing) was hit */
} sh_script_trace;

/* One clip-model hit returned by a synchronous KD-tree bounds query (idClip::ClipModelsTouchingBounds). */
typedef struct sh_script_bounds_hit {
    uint32_t spawn_id;
    float    mins[3];
    float    maxs[3];
} sh_script_bounds_hit;

typedef struct sh_script_affiliation {
    int team;
    void *faction_decl;
    const void *graph_name;     /* idAtomicString's interned character pointer */
} sh_script_affiliation;

/* The engine operations. Each returns 0 (or NULL) when the engine could not
 * answer, and never raises. Entities are engine pointers resolved this
 * frame; none is kept. */
typedef struct sh_script_engine {
    void    *(*resolve)(uint32_t spawn_id);         /* the entity a spawn id names, or NULL */
    uint32_t (*spawn_id)(void *ent);                /* SH_SCRIPT_SPAWN_ID_NONE when unreadable */
    int      (*slots)(void);                        /* entity numbers to scan (players first) */
    uint32_t (*slot_spawn_id)(int number);          /* spawn id of an entity number, NONE when free */
    int      (*kind)(void *ent);                    /* SH_SCRIPT_KIND_* */
    int      (*origin)(void *ent, float out[3]);
    int      (*axis)(void *ent, float out[9]);      /* rows: forward, left, up */
    int      (*place)(void *ent, const float *origin, const float *axis);   /* either may be NULL */
    int      (*def_name)(void *ent, char *out, size_t cap);
    /* run (post 0) or queue for this frame's event service (post 1) */
    int      (*event)(void *ent, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret, int post);
    int      (*ai_health)(void *ai, float *cur, float *max);
    int      (*ai_heal)(void *ai, float amount);
    int      (*ai_set_health)(void *ai, float value);   /* lowers only; value >= 1 */
    char    *(*anim_node)(void *ai);   /* the "subweb/state" playing, whole (malloc'd; free); NULL when none */
    void    *(*spawn)(const char *def, const float origin[3], float yaw, const char **why);
    int      (*trace)(const float from[3], const float to[3], uint32_t ignore_spawn_id, sh_script_trace *out);
    int      (*game_time_ms)(int *ms);
    /* The floor under pos (1 found, with the point in out). */
    int      (*ground)(const float pos[3], float out[3]);
    /* The game difficulty, 0 easy .. 4 nightmare (1 when read). */
    int      (*difficulty)(int *level);
    /* The md6Def tag `name` of a demon (a named point on a parent joint) in world space: 1 with its position and
     * axis (rows forward, left, up), 0 when the model has no such tag (or the entity is no demon), -1 unreadable. */
    int      (*tag)(void *ent, const char *name, float pos[3], float axis[9]);
    /* The argument format of the engine event `name` ("" when it takes none): 1, or 0 when the game has no such event. */
    int      (*event_format)(const char *name, char *format, size_t cap);
    /* trace, and a Blocking Box with Block Demons ticked is solid too (the plain trace passes through it). */
    int      (*trace_as_demon)(const float from[3], const float to[3], uint32_t ignore_spawn_id, sh_script_trace *out);
    /* The flags of the engine event `name` (idEventDef.flags: 1 skippable, 2 suppressible, 4 client safe, 8 no
     * script, 16 passive marker) after setting the bits of `set`, or -1 when there is no such event. A set bit stays
     * for the life of the process. */
    int      (*event_flags)(const char *name, int set);
    /* The loaded decl `name` of decl type `type` ("renderParm", ...) by the game's own find, or NULL. */
    void    *(*decl)(const char *type, const char *name);
    int      (*hud_text)(void *player, const char *name, int slot, const char *text, const float rgba[4]);
    int      (*bounds_center)(void *ent, float out[3]);  /* center used by ae_launchProjectileAtTarget */
    int      (*body_axis)(void *ent, float out[9]);      /* the axis SetAxis changes on this entity */
    int      (*spawn_ids)(uint32_t *out, int count);     /* one snapshot of the existing entity slots */
    int      (*affiliation)(void *ai, sh_script_affiliation *out);
    int      (*tag_pose)(void *ai, const char *name, float pos[3], float axis[9], int *parent_joint);
    void    *(*entity_def)(void *ent);
    /* Available joint event records for a verified same-frame pose source. */
    int      (*synchronous_joint_event_room)(void *ent);
    sh_script_handle (*record_spawn)(void *ent, uint32_t spawn_id, int *full);
    int      (*set_faction_name)(void *ai, const void *graph_name);
    /* Final model-space matrices and the time carried by their completed animation job. */
    int      (*joint_snapshot)(void *ent, const int *joints, size_t count, float *matrices, int *ticks);
    int      (*sweep_body)(void *ai, const float to[3], sh_script_trace *out);
    size_t   (*animation_sample)(void *ent, struct sh_animation_sample *out, size_t capacity);
    /* Native MD6 pose-driver injection and phase sync (no 128-event cap). */
    void    *(*pose_bind)(void *const *entities, size_t nroles);
    int      (*pose_publish)(void *group, size_t role_idx, const struct sh_pose_driver *drivers, size_t count);
    void     (*pose_unbind)(void *group);
    /* Typed handles: 1 when the entity's engine class is `class_name` or descends from it, 0 when it is not, -1
     * when its class cannot be read; and that class's name (NULL when unreadable). */
    int      (*is_class)(void *ent, const char *class_name);
    const char *(*class_name)(void *ent);
    /* Synchronous KD-tree bounds query (idClip::ClipModelsTouchingBounds, VK 0x14162BA30 / GL 0x14162CAD0).
     * Writes clip-model hits (spawn_id + world-space absBounds); caller deduplicates multi-clip entities.
     * Returns hit count (0..max_hits), or -1 when unavailable. */
    int      (*touching_bounds)(const float mins[3], const float maxs[3], uint32_t content_mask,
                                sh_script_bounds_hit *out, int max_hits);
    /* Native game time-scaling / slow-motion (idGameTimeManagerLocal at game + 0x49D210):
     *   time_get_scale:    vtable +0x130 (group 1) -> 1 with scale in *out_scale
     *   time_set_scale:    vtable +0x050 (scale, group 1) -> 1 when applied
     *   time_start_slowmo: vtable +0x178 (ease_in_s, duration_s, ease_out_s, scale) -> 1 when started
     *   time_exit_slowmo:  vtable +0x180 () -> 1 when exited
     *   time_reset:        exits slow-motion and snaps gameplay time groups 1 & 2 to 1.0f immediately */
    int      (*time_get_scale)(float *out_scale);
    int      (*time_set_scale)(float scale);
    int      (*time_start_slowmo)(float scale, float ease_in_sec, float duration_sec, float ease_out_sec);
    int      (*time_exit_slowmo)(void);
    int      (*time_reset)(void);
    /* This machine's locally controlled idPlayer* (sh_entity_local_player), or NULL when none is in the map. */
    void    *(*local_player)(void);
    /* The object's vtable pointer, which names its most derived class (the kind cache's key); NULL when unreadable. */
    void    *(*vtable_of)(void *ent);
    /* The entityDef decl's inherit name (the parse's interned pointer at +0x58), "" for none: 1, 0 when unreadable. */
    int      (*decl_inherit)(void *decl, char *out, size_t cap);
    int      (*landing)(void *actor, const float to[3], sh_script_trace *out);
} sh_script_engine;

/* The floor under pos from the world trace: straight down from SH_SCRIPT_GROUND_ABOVE above pos for
 * SH_SCRIPT_GROUND_DEPTH, the first surface hit counting when its normal is at least SH_SCRIPT_GROUND_FLAT up.
 * 1 with the point; 0 none. Pure: the engine side answers ground with it and the tests run it over a fake trace. */
#define SH_SCRIPT_GROUND_ABOVE 16.0f
#define SH_SCRIPT_GROUND_DEPTH 4096.0f
#define SH_SCRIPT_GROUND_FLAT  0.7f
int sh_script_api_ground_trace(int (*trace)(const float from[3], const float to[3], uint32_t ignore_spawn_id,
                                            sh_script_trace *out),
                               const float pos[3], float out[3]);

/* Map a global joint-pool handle (as stored at +0x1C in an md6Def tag row) to
 * the skeleton's local joint index, matching idMD6Skel::GetJointHandle
 * (VK 0x1416CFCA0, GL 0x1416D0960). Returns -1 if absent or invalid. */
int sh_script_skel_joint_index(const uint8_t *skeleton, int16_t global_handle);

void sh_script_api_set_engine(const sh_script_engine *engine);
const sh_script_engine *sh_script_api_engine(void);

/* The Graphics SDK's files as the server holds them (sdk_runtime.c), for the fx and set_environment calls. Each
 * answers the entityDef to spawn (malloc'd), or NULL when the mod has no such file; opening it also compiles it.
 * Unset (the tests), every answer is NULL. */
typedef struct sh_script_env_area {
    void *world, *scene, *decl;
    float bounds[6];
} sh_script_env_area;

typedef struct sh_script_sdk_runtime {
    char *(*effect_emitter)(const char *fx_name);       /* "mods/<salt>/<name>" */
    char *(*environment_emitter)(const char *env_name); /* "mods/<salt>/<name>" */
    void  (*log)(const char *line);                     /* the backend log, for a skip that is never an error */
    int (*add_area)(const char *env_name, sh_script_env_area *area);
    int (*remove_area)(sh_script_env_area *area);
} sh_script_sdk_runtime;
void sh_script_set_sdk_runtime(const sh_script_sdk_runtime *rt);
const sh_script_sdk_runtime *sh_script_sdk_runtime_get(void);

/* Boot: resolves the private signatures and the decl registry, fills the engine table and registers every call of
 * the entity, animation, world and time groups. Each signature is its own: one that did not resolve turns off the
 * engine operations that need it (they answer nothing) and the rows that name it in their `needs` (they raise the
 * availability sentence, sh_script_set_signature_check). Also sets the console the mods' lines reach and the
 * singleton resolver. Returns 1 when the entity calls work (the event and lookup signatures resolved), else 0 with
 * one log line per missing signature. */
int sh_script_api_install(const sig_result *results, size_t count, const uint8_t *module_base);

/* The engine object behind any handle at `arg` (an entity, or a handle of another kind by its owner's ops) and its
 * reflected class, for the generic field route; raises for a value that is no handle; NULL when the object is gone,
 * which the caller answers by the stale rule. */
void *sh_script_api_object(lua_State *L, int arg, const char *call, const char **class_name);

/* The game's decl registry (idDeclManager), accepted only when its vtable holds the functions the signatures found;
 * the manager of one decl type; and a loaded decl by type and name (NULL when missing, failed or not loaded). The
 * product's one copy: every module's decl calls use these. NULL in a build without the engine (SH_SCRIPT_PURE, where
 * sh_script_decl_find asks the fake engine's decl). */
void *sh_script_decl_manager(void);
void *sh_script_decl_type_manager(const char *type);
void *sh_script_decl_find(const char *type, const char *name);

/* Every spawn route asks before it spawns: NULL when `def_decl` (an entityDef decl) may define an entity now, else the
 * sentence the call refuses with. In co-op (this machine is a client, or remote peers are in the session,
 * sh_script_remote_peers) a decl that create_decl made is refused: it exists on this machine only. The decl route
 * names its decls through sh_script_api_set_decl_created. */
const char *sh_script_api_spawn_refusal(const void *def_decl);
/* A serialized child must be able to name its master on every machine. */
int sh_script_api_can_reference(void *child, void *master);
int sh_script_api_shared_actor(void *actor);
void sh_script_api_set_decl_created(int (*created)(const void *decl));

/* Add the calls of script_api_entity.c and script_api_physics_world.c to every state opened afterwards. Idempotent. */
void sh_script_api_register(void);
void sh_script_api_entity_register(void);
void sh_script_api_world_register(void);

/* Mandatory map-end teardown for slow-motion / time scale so time scaling never leaks into Editor or Vanilla Play. */
void sh_script_time_reset(void);
void sh_script_time_changed(void);

/* Once per host game frame of a Play, before sh_script_tick: observe the
 * animation of every entity whose script asked for one (animation_event,
 * animation_finished). */
void sh_script_api_frame(void);
/* Run fn at the end of every sh_script_api_frame (the AI calls finish a
 * forced animation through a via node there). Up to 8; idempotent. */
void sh_script_api_on_frame(void (*fn)(void));

/* One trace of the static world from the game thread (the particle planes,
 * particlemotion_planes.c): a hit on a player or a demon is passed through
 * (up to 4 times) so only the world is found. 1 and the hit's end and normal,
 * 0 for no hit or outside a Play. */
int sh_script_api_world_trace(const float from[3], const float to[3], float end[3], float normal[3]);

/* The game holds at most SH_SCRIPT_ENGINE_ENTITIES entities at once (MAX_GENTITIES less the world and none); one
 * more is a fatal engine error ("No free managed instances"). A script's spawn or fire therefore needs a free
 * slot beyond SH_SCRIPT_ENGINE_RESERVE kept for the game's own spawns. The free count is read once a frame and
 * each spawn or launch takes one; sh_script_api_check_room raises "<call> cannot add an entity now: ..." when
 * there is no room, and for no other reason. */
#define SH_SCRIPT_ENGINE_ENTITIES 16382
#define SH_SCRIPT_ENGINE_RESERVE  256
void sh_script_api_check_room(lua_State *L, const char *call);

/* The same check without the refusal: 1 (and one slot taken) when there is room, 0 near the entity limit. For a
 * call whose entity is decoration (an effect), which is skipped instead of refused. */
int sh_script_api_has_room(void);

/* Spawns the entityDef `def` (a full name: this mod's or one the product serves) at `pos` facing `yaw` degrees,
 * recorded as this mod's entity, and pushes it (or nil). Raises only for an engine refusal with a reason. */
int sh_script_api_spawn_def(lua_State *L, const char *def, const float pos[3], double yaw);

/* The game clock in milliseconds (idGameLocal vtable +0x220). 1 when read. */
int sh_script_api_now_ms(int *ms);

/* The engine entity behind the entity object at `arg`: NULL when it is gone (the caller returns nil). Raises
 * naming `call` when the value is not an entity. *h (may be NULL) gets the handle. An entity this frame's spawn
 * just made (not yet delivered) resolves too. */
void *sh_script_api_entity(lua_State *L, int arg, const char *call, sh_script_handle *h);

/* 1 when `h` is this mod's own entity. */
int sh_script_api_owns(lua_State *L, sh_script_handle h);

/* A position: a table {x=, y=, z=} (or {x, y, z}) of numbers. Raises
 * "<call> needs <what> (a position with x, y and z), got <type>". */
void sh_script_api_check_vec(lua_State *L, int arg, const char *call, const char *what, float out[3]);
/* The same, or 0 when the argument is absent or nil. */
int  sh_script_api_opt_vec(lua_State *L, int arg, const char *call, const char *what, float out[3]);
/* A position or an entity (its position). 0 when the entity is gone. */
int  sh_script_api_check_point(lua_State *L, int arg, const char *call, const char *what, float out[3]);

/* A finite number. Raises "<call> needs <what> as a number, got <type>". */
double sh_script_api_check_number(lua_State *L, int arg, const char *call, const char *what);
/* The same, or 0 when absent or nil (then *out is untouched). */
int  sh_script_api_opt_number(lua_State *L, int arg, const char *call, const char *what, double *out);
/* Text of at most max_len bytes (SH_SCRIPT_TEXT_ANY: any length, for a name the game looks up itself). */
#define SH_SCRIPT_TEXT_ANY ((size_t)-1 >> 1)
const char *sh_script_api_check_text(lua_State *L, int arg, const char *call, const char *what, size_t max_len);

/* A new table {x=, y=, z=}. */
void sh_script_api_push_vec(lua_State *L, const float v[3]);

/* Push the script object for an engine entity: its handle (a mod's entity keeps its own; any other gets a
 * reference no mod owns), or nil when the entity is NULL or the handle table is full. */
void sh_script_api_push_engine_entity(lua_State *L, void *ent);
/* The handle for an engine entity (recording a reference when needed), or 0. */
sh_script_handle sh_script_api_handle_of(void *ent);
/* This machine's locally controlled idPlayer*, or NULL when unavailable; *out_supported is 1 when the engine
 * table supplies local_player. */
void *sh_script_api_local_player_ex(int *out_supported);
void *sh_script_api_local_player(void);

/* The entity's kind (SH_SCRIPT_KIND_*). */
int sh_script_api_kind(void *ent);

/* The handle kind (SH_API_KIND_*) of an entity: the most derived kind of the API table whose engine class the
 * entity's class is or descends from. -1 when the engine cannot say (no type information, or an unreadable
 * entity); the handle then stays untyped and each call's own check decides. */
int sh_script_api_handle_kind(void *ent);

/* The player's velocity goes through idPhysics_Player: script_api_player supplies the route and
 * script_api_entity's velocity()/set_velocity() take it for a player, so the two modules stay apart in the pure
 * tests. */
typedef int (*sh_script_player_vel_get_fn)(void *player, float out[3]);
typedef int (*sh_script_player_vel_set_fn)(void *player, const float vel[3]);
void sh_script_api_set_player_velocity(sh_script_player_vel_get_fn get_fn, sh_script_player_vel_set_fn set_fn);
int  sh_script_api_player_get_velocity(void *player, float out[3]);
int  sh_script_api_player_set_velocity(void *player, const float vel[3]);

/* Decoupled client -> host physical modifier key bridge (script_api_net supplies it when registered;
 * script_api_player uses it so pure tests that omit script_api_net still link cleanly). */
typedef int     (*sh_script_net_send_mods_fn)(uint8_t mod_mask);
typedef uint8_t (*sh_script_net_peer_mods_fn)(int peer);
typedef int     (*sh_script_net_player_peer_fn)(void *player);
typedef void    (*sh_script_net_ensure_recv_fn)(void);
void sh_script_api_set_net_input_mods(sh_script_net_send_mods_fn send_fn,
                                      sh_script_net_peer_mods_fn peer_mods_fn,
                                      sh_script_net_player_peer_fn player_peer_fn,
                                      sh_script_net_ensure_recv_fn ensure_recv_fn);
int  sh_script_api_net_send_input_mods(uint8_t mod_mask);
int  sh_script_api_net_remote_input_mods(void *player, uint8_t *out_mask);
void sh_script_api_net_ensure_recv(void);

/* Run an event on an entity at once, with the result in *ret (may be NULL). 1 when the engine ran it (ret->type 0:
 * the receiver did not answer). */
int sh_script_api_event(void *ent, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret);
/* Queue an event for this frame's event service. 1 when queued. */
int sh_script_api_post(void *ent, const char *name, const sh_script_earg *args, int n);

/* A demon's or a player's health and its maximum. 1 when it has health (any other entity, or an unreadable one,
 * answers 0). */
int sh_script_api_health(void *ent, float *cur, float *max);

/* Argument builders. */
sh_script_earg sh_script_earg_int(int v);
sh_script_earg sh_script_earg_float(float v);
sh_script_earg sh_script_earg_vec(const float v[3]);
sh_script_earg sh_script_earg_text(char type, const char *s);   /* 's' or '1' */
sh_script_earg sh_script_earg_entity(void *ent);
sh_script_earg sh_script_earg_no_anim(void);

/* The request a script made of an entity's animWeb (animation_state, force_animation), observed every frame from
 * the node playing. */
#define SH_SCRIPT_ANIM_VIA_IN    0x01u   /* the via node became the node playing */
#define SH_SCRIPT_ANIM_VIA_OUT   0x02u   /* after the via node, another node played */
#define SH_SCRIPT_ANIM_DEST      0x04u   /* the destination node became the node playing */
#define SH_SCRIPT_ANIM_FINISHED  0x08u   /* the destination played and the web moved on */

void sh_script_api_anim_request(sh_script_handle h, const char *dest, const char *via);
/* The event bits of h's last request; *requested 0 when there was none. */
unsigned sh_script_api_anim_flags(sh_script_handle h, void *ent, int *requested);
/* The same destination, in place (valid until the next request or frame), or NULL. */
char *sh_script_api_anim_dest_of(sh_script_handle h);
/* Observe one entity (also done every frame). */
void sh_script_api_anim_observe(sh_script_handle h, void *ent);
/* Forget every request (a new map). */
void sh_script_api_anim_reset(void);

#ifdef __cplusplus
}
#endif
#endif
