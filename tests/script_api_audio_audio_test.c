// run-tests: ..\src\backend\audio_decode.c ..\src\backend\audio_mixer.c ..\src\backend\audio_sysbank.c ..\src\backend\sdk_speech.c ..\src\backend\sdkparse.c ..\src\backend\sha256.c
// run-tests: ..\src\backend\script\api\net\script_api_net.c ..\src\backend\script\api\net\script_api_net_peer.c
// run-tests-libs: ole32.lib
/* Audio Lua contract against two mods, a recording sound world and fake Wwise. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/audio/script_api_audio.h"
#include "audio_mixer.h"
#include "script/api/net/script_api_net.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "audio line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define AT(t, a, n) (*(t *)((unsigned char *)(a) + (n)))
typedef unsigned char byte_t;
static byte_t spk[3300], ai[3300], sound_door[3300], shader[256], alternate[256], sys[0x400], w[0xa100], info[2][72];
static void *sv[22], *wv[53];
static int alive = 1, played, sent, cancelled, delivered, released, ready, stops, now, next_sound;
static uint32_t mix_state = 13, pid = 100;
static int state_reads, rtpc_reads, state_writes, rtpc_writes, registered, dsp;
static float mix_value = 2.5f, doors[] = { 0.75f, 1.0f };
static volatile long *end_token;
static struct {
    const char *bus, *gun;
    float transition, aux, dry;
    byte_t override_listener;
} env = { "cave", "small", 2, .5f, .25f, 1 };
static byte_t sounds[16], emitter[0x2110];
static byte_t *emitters[1] = { emitter };

static void *resolve(uint32_t id) { return id == 41 && alive ? spk : id == (SH_NET_ID_NETWORKED | 42u) ? ai : id == 43 ? sound_door : NULL; }
static uint32_t spawn(void *e) { return e == spk ? 41u : e == sound_door ? 43u : (SH_NET_ID_NETWORKED | 42u); }
static const char *cls(void *e) { return e == spk ? "idSpeaker" : e == sound_door ? "idSoundDoor" : "idAI2"; }
static int isa(void *e, const char *name) { return !strcmp(cls(e), name) || !strcmp(name, "idEntity"); }
static int entity(lua_State *L) { sh_script_api_push_engine_entity(L, lua_toboolean(L, 1) ? ai : spk); return 1; }
static int gate(lua_State *L) { sh_script_api_push_engine_entity(L, sound_door); return 1; }
static int mark(lua_State *L) { (void)L; delivered++; return 0; }
static int retire(lua_State *L)
{
    sh_script_handle_change changes[4];
    (void)L; alive = 0;
    while (sh_script_handles_sweep(changes, 4)) {}
    return 0;
}
static void *decl(const char *type, const char *name)
{
    if (strcmp(type, "sound")) return NULL;
    return strstr(name, "bell") ? shader : strstr(name, "chime") ? alternate : NULL;
}
static const char *shader_name(const void *d) { return d == shader ? "bell" : "chime"; }
static int event(void *e, const char *name, const sh_script_earg *a, int n, sh_script_earg *r, int post)
{
    CHECK(e == spk && !post);
    if (!strcmp(name, "isPlayingSound")) { CHECK(!n); r->i = played > 0; return 1; }
    CHECK(a[0].type == 'd' && a[0].p == shader);
    if (!strcmp(name, "setSoundShader")) { CHECK(n == 1); AT(void *, e, 3208) = a[0].p; return 1; }
    CHECK(!strcmp(name, "startSoundShader") && n == 2 && a[1].i == (played ? 7 : 0));
    played++;
    return 1;
}
static int reliable(int message, const uint8_t *bytes, size_t len, int local, uint16_t mask)
{
    /* 24 low spawn bits, 32 resource bits and six channel bits, LSB first. */
    static const uint8_t expected[8] = {42, 0, 0, 0x39, 0x30, 0, 0, 7};
    CHECK(message == 0x63 && local && !mask);
    CHECK(len == sizeof expected && !memcmp(bytes, expected, sizeof expected));
    sent++;
    return 1;
}
static uint32_t hash(const char *s) { return (unsigned char)*s; }
static int state(const char *name, uint32_t *out)
{
    if (strcmp(name, "group")) return 0;
    state_reads++; *out = mix_state; return 1;
}
static int rtpc(const char *name, uint64_t obj, float *out)
{
    if (strcmp(name, "level")) return 0;
    CHECK(obj == SH_AUDIO_GAMEOBJ_GLOBAL);
    rtpc_reads++; *out = mix_value; return 1;
}
static int set_state(uint32_t group, uint32_t value)
{
    CHECK(group == 'g'); state_writes++; mix_state = value; return 1;
}
static int set_rtpc(const char *name, float value, uint64_t obj, int ms)
{
    CHECK(!strcmp(name, "level") && obj == SH_AUDIO_GAMEOBJ_GLOBAL && !ms);
    rtpc_writes++; mix_value = value; return 1;
}
static int reg(uint64_t obj, uint32_t flags) { (void)obj; (void)flags; registered++; return 1; }
static int unreg(uint64_t obj) { (void)obj; registered--; return 1; }
static int pos(uint64_t obj, const float *p, const float *f, const float *u)
{
    CHECK(obj && p[2] == 3 && f[0] == 1 && u[2] == 1); return 1;
}
static int sw(const char *g, const char *s, uint64_t o) { return *g && *s && o == 50001; }
static int aux(uint64_t o, const sh_audio_send *s, uint32_t n)
{
    dsp++; return o == 50001 && n == 1 && s->bus == 'b' && s->level == .5f;
}
static int dry(uint64_t o, float v) { dsp++; return o == 50001 && v == .75f; }
static int occ(uint64_t o, uint32_t l, float a, float b) { dsp++; return o == 50001 && l == 1 && a == .25f && b == .5f; }
static int scale(uint64_t o, float factor) { dsp++; return o == 50001 && factor == 2; }
static int pcm(void) { return 1; }
static uint32_t post(uint32_t ev, uint64_t o) { CHECK(ev && o); return ++pid; }
static uint32_t post_end(uint32_t ev, uint64_t o, volatile long *ended)
{
    end_token = ended;
    return post(ev, o);
}
static void cancel(uint32_t id) { CHECK(id > 100 && id <= pid); cancelled++; }
static int stop(uint32_t id, int ms) { (void)ms; return id != 0; }
static int action(uint32_t ev, int a, uint64_t o, int ms, int curve, uint32_t id)
{
    return ev == 'b' && a == 1 && o == SH_AUDIO_GAMEOBJ_GLOBAL && ms == 30 && curve == 4 && id == pid;
}

static void *system_ptr(void) { return sys; }
static byte_t *sound_world(void *s) { CHECK(s == sys); return w; }
static uint64_t *start(byte_t *world, uint64_t *out, const char *salt, const void *d, const float *p,
                       const float *axis, int listener, const int *emitter_number, const void *parms)
{
    CHECK(world == w && *salt && d == shader && p[0] == 1 && axis[8] == 1 && listener == -1);
    CHECK(*emitter_number == 0x3fff && parms && next_sound < 15);
    AT(uint64_t,emitter,0x58) = (uint64_t)next_sound + 1;
    memcpy(emitter + 0x2018, p, sizeof(float)*3);
    *out = ++next_sound; sounds[*out] = 1; return out;
}
static byte_t valid(byte_t *world, uint64_t h) { return world == w && h < 16 && sounds[h]; }
static byte_t paused(byte_t *world, uint64_t h) { (void)world; (void)h; return 0; }
static byte_t move(byte_t *world, uint64_t h, const float *p, const float *axis, int listener)
{
    return valid(world, h) && p[1] == 2 && axis[0] == 1 && listener == -1;
}
static byte_t fade(byte_t *world, uint64_t h, float v, float seconds)
{
    int offset = v == 3 ? 0x20bc : 0x20ac;
    AT(int,emitter,offset + 4) = 250;
    AT(float,emitter,offset + 12) = v;
    return valid(world, h) && (v == -6 || v == 3 || v == -60) && seconds == .25f;
}
static void stop_sound(byte_t *world, uint64_t h) { CHECK(valid(world, h)); stops++; sounds[h] = 0; }
static float level(byte_t *world, uint64_t h) { CHECK(valid(world, h)); return .5f; }
static byte_t audible(byte_t *world, void *l, const uint64_t *h) { return l == w+0x140 && valid(world, *h); }
static int sound_time(byte_t *world) { CHECK(world == w); return now; }
static int area(byte_t *world, const float *p) { return world == w && p[0] == 1 ? 0 : -1; }
static const char **bus(byte_t *world, const char **out, int id)
{
    CHECK(world == w && !id); *out = env.bus; return out;
}
static void intern(const char **dest, const char *name) { CHECK(!strcmp(name, "room")); *dest = "room"; }
static byte_t set_env(byte_t *world, int id, const char **b, const char *g, float *t, float *a, float *d, byte_t over)
{
    CHECK(world == w && !id);
    env.bus = *b; env.gun = !strcmp(g, "small") ? "small" : "large";
    env.transition = *t; env.aux = *a; env.dry = *d; env.override_listener = over; return 1;
}
static void portal(byte_t *world, int id, float v) { CHECK(world == w && (id == 0 || id == 1)); doors[id] = v; }
static uint64_t *query(byte_t *world, uint64_t *out, int l, const float *p)
{
    CHECK(world == w && l == 9 && p[1] == 2 && !AT(uint64_t,w,0x9ff0));
    *out = AT(uint64_t,w,0x9ff0) = 99; return out;
}
static byte_t complete(byte_t *world, const uint64_t *key) { CHECK(world == w && *key == 99); return (byte_t)ready; }
static byte_t distance(byte_t *world, const uint64_t *key, float *out)
{
    CHECK(complete(world, key)); *out = 321; return 1;
}
static void release(byte_t *world, const uint64_t *key)
{
    CHECK(world == w && *key == 99 && AT(uint64_t,w,0x9ff0) == *key);
    AT(uint64_t,w,0x9ff0) = 0; released++;
}

static const char *program;
static const char second[] =
    "api = 1\non.map_start(function()\n"
    "  assert(audio.set_state('group', 82) and audio.set_rtpc('level', 31))\n"
    "  assert(audio.set_portal_openness(0, .125) and audio.set_area_environment({1,2,3}, 'room', {dry=1}))\n"
    "  assert(not audio.stop_playing(101) and audio.stop_all() and audio.stop_all_voices())\n"
    "end)\n";

static const char first[] =
    "api = 1\n"
    "on.before_entity_sound('audio',function(e, shader, channel)\n"
    "  assert(e:exists() and shader == 'bell')\n"
    "  if channel == 7 then return false end\n"
    "  return 'chime'\n"
    "end)\n"
    "on.map_start(function()\n"
    "  local p, e = {1,2,3}, source()\n"
    "  assert(sound == nil and e:exists())\n"
    "  assert(e:set_sound('bell') and e:sound() == 'bell')\n"
    "  assert(e:play_sound('bell') and e:play_sound('bell','weapon') and e:is_playing())\n"
    "  assert(audio.play_ai_sound('local', source(true), 'bell', 7))\n"
    "  assert(not audio.play_ai_sound('local',e,'bell'))\n"
    "  assert(audio.id('bell') == 98 and audio.event_info('bell').name == 'bell')\n"
    "  assert(audio.event_info(98).id==98 and audio.event_info('missing')==nil and audio.event_info(99)==nil)\n"
    "  assert(audio.state('group') == 13 and audio.rtpc('level') == 2.5)\n"
    "  assert(not audio.set_state('missing', 7) and not audio.set_rtpc('missing', 2))\n"
    "  assert(audio.set_state('group', 81) and audio.set_rtpc('level', 30))\n"
    "  assert(audio.register_obj(50001) and audio.set_position(50001,p))\n"
    "  assert(audio.set_switch('grp','water',50001))\n"
    "  assert(audio.set_aux_sends(50001, {{bus='bus',level=.5}}))\n"
    "  assert(audio.set_dry_level(50001,.75) and audio.set_occlusion(50001,.25,.5,1))\n"
    "  assert(audio.set_attenuation_scale(50001,2) and audio.unregister_obj(50001))\n"
    "  assert(audio.register_obj(50002))\n"
    "  local ok, id = audio.post_event('bell', nil, {on_end=function(i) assert(i==101) mark() end})\n"
    "  assert(ok and id == 101 and audio.event_action('bell','pause',nil,30))\n"
    "  local snd = audio.play_at('bell',p,{volume=-5, looping=true})\n"
    "  assert(snd:exists() and snd:is_playing() and snd:is_audible() and snd:amplitude()==.5)\n"
    "  assert(snd:set_volume(-6,250) and snd:set_pitch(3,250) and snd:set_position(p))\n"
    "  assert(snd:volume()==-3 and snd:pitch()==1.5 and snd:position().y==2)\n"
    "  assert(snd:stop() and not snd:exists() and not snd:is_playing() and not snd:stop() and snd:position()==nil and snd:volume()==nil and snd:pitch()==nil)\n"
    "  assert(audio.play_at('bell',p):stop(250) and audio.play_at('bell',p):exists())\n"
    "  assert(audio.area_environment(p).bus=='cave' and audio.portal_openness(0)==.75)\n"
    "  assert(audio.set_area_environment(p,'room',{gun_environment='large',aux=1,transition=4,override_listener=false}))\n"
    "  assert(audio.area_environment(p).aux==1 and audio.set_portal_openness(0,.5))\n"
    "  assert(audio.portal_openness(0)==.5 and audio.portal_openness(2)==nil)\n"
    "  assert(audio.portal_openness(gate())==1 and audio.set_portal_openness(gate(),.25))\n"
    "  assert(audio.portal_openness(1)==.25 and audio.portal_openness(e)==nil and not audio.set_portal_openness(e,.5))\n"
    "  assert(not audio.set_portal_openness(2,.5) and not audio.set_area_environment({0,0,0},'room'))\n"
    "  assert(audio.occluded_distance(p,function(d)\n"
    "    assert(d==321) mark()\n"
    "    assert(audio.occluded_distance(p,function() error('late query') end))\n"
    "    local ok2, id2 = audio.post_event('bell',nil,{on_end=function() error('late event') end})\n"
    "    assert(ok2 and audio.stop_playing(id2) and not audio.stop_playing(id2))\n"
    "    assert(audio.post_event('bell',nil,{on_end=function() error('late event') end}))\n"
    "    retire() assert(not e:exists() and not e:is_playing() and not e:set_sound('bell') and e:sound()==nil)\n"
    "  end))\n"
    "  assert(not audio.occluded_distance(p,mark))\n"
    "  assert(audio.pcm_available() and not audio.play_wav('missing.wav') and not audio.play_speech('missing'))\n"
    "  local speech_ok, voice = audio.speak('Hello') assert(type(speech_ok)=='boolean') if speech_ok then assert(audio.stop_voice(voice)) end\n"
    "  local good, v = audio.play_pcm({.1,-.1,.2,-.2},8000,{loop=true,seek=.000125,position=p})\n"
    "  assert(good and audio.voice_state(v).time > 0 and audio.is_voice_playing(v))\n"
    "  assert(audio.set_voice_volume(v,.5) and audio.voice_volume(v)==.5)\n"
    "  assert(audio.set_voice_pitch(v,2) and audio.voice_pitch(v)==2)\n"
    "  assert(audio.voice_state(v,0).time==0 and audio.voice_state(v).loop)\n"
    "  assert(audio.stop_voice(v) and not audio.is_voice_playing(v))\n"
    "  assert(audio.play_pcm({0,1,0,-1},8000,{loop=true}))\n"
    "end)\n";

static int list(void *ctx, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)ctx; (void)salt; fn(fc, "main.lua"); return 1;
}
static int read_script(void *ctx, const char *salt, const char *path, char **text, size_t *len)
{
    (void)ctx; (void)path;
    *text = _strdup(!strcmp(salt, "audio1") ? program : second); *len = strlen(*text); return 1;
}
static void release_script(void *ctx, char *text) { (void)ctx; free(text); }
static sh_script_source src = { NULL, list, read_script, release_script };
static sh_script_mod_desc mods[] = { {"audio1","Audio one"}, {"audio2","Audio two"} };
static void running(const char *salt)
{
    if (sh_script_status(salt) != SH_SCRIPT_RUNNING) {
        char *line = sh_script_stop_line_dup(salt);
        fprintf(stderr, "%s: %s\n", salt, line ? line : "(no stop line)");
        free(line);
        exit(1);
    }
}
static void refused(const char *script, const char *why)
{
    char *line;
    program = script;
    (void)sh_script_map_start(mods, 1, &src, 42, 0);
    line = sh_script_stop_line_dup("audio1");
    if (!line || !strstr(line, why)) fprintf(stderr, "expected %s, got %s\n", why, line ? line : "(none)");
    CHECK(line && strstr(line, why));
    free(line);
    sh_script_map_end();
}
#define RUN(body) "api = 1\non.map_start(function()\n" body "\nend)\n"

int main(void)
{
    sh_script_engine se = {0};
    sh_script_audio_engine a = {0};
    sh_script_net_engine net = {0};
    site_audio_entity_sound f = {0};
    uint64_t out = 71;
    se.resolve = resolve; se.spawn_id = spawn; se.class_name = cls; se.is_class = isa;
    se.event = event; se.decl = decl;
    sh_script_api_set_engine(&se);
    sh_script_api_register();
    sh_script_handles_set_resolver(resolve);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "source", entity);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "gate", gate);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "mark", mark);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "retire", retire);
    AT(void **,sys,0) = sv; AT(void **,w,0) = wv;
    AT(uint32_t,shader,32) = 12345;
    AT(void *,sys,0x388) = info; AT(int,sys,0x390) = 2;
    AT(uint32_t,info[1],0) = 'b'; AT(const char *,info[1],8) = "bell";
    AT(void *,w,0x110) = &env; AT(int,w,0x118) = 1;
    AT(float *,w,0x128) = doors; AT(int,w,0x130) = 2;
    AT(int,sound_door,3224) = 1;
    AT(byte_t **,w,0x1f70) = emitters; AT(int,w,0x1f78) = 1;
    w[0x140] = 1; AT(int,w,0x180) = 9; AT(int,w,0x1f60) = 1;
    sv[7] = sound_world;   /* No slot 21. */
    wv[7] = start; wv[11] = move; wv[12] = wv[13] = fade;
    wv[14] = valid; wv[15] = paused; wv[18] = stop_sound; wv[22] = level;
    wv[36] = set_env; wv[37] = bus; wv[39] = audible; wv[35] = area; wv[42] = portal;
    wv[43] = query; wv[44] = distance; wv[45] = complete; wv[46] = release; wv[52] = sound_time;
    a.id_from_string = hash; a.post_event = post; a.post_end = post_end; a.cancel_end = cancel;
    a.stop_playing = stop; a.action = action; a.pcm_available = pcm;
    a.state = state; a.rtpc = rtpc; a.set_state = set_state; a.set_rtpc = set_rtpc;
    a.register_obj = reg; a.unregister_obj = unreg; a.set_switch = sw; a.set_position = pos;
    a.aux = aux; a.dry = dry; a.occlusion = occ; a.scale = scale;
    a.system = system_ptr; a.intern = intern; a.shader_name = shader_name; a.send_ai = sh_script_net_play_ai_sound;
    net.send_reliable = reliable;
    sh_script_net_set_engine(&net);
    sh_script_audio_set_engine(&a);
    sh_script_audio_register();
    now = 125;
    program = first;
    (void)sh_script_map_start(mods, 2, &src, 42, 0);
    running("audio1"); running("audio2");
    CHECK(played == 2 && sent == 1 && dsp == 4 && stops == 1 && !delivered);
    CHECK(state_reads == 2 && rtpc_reads == 2 && mix_state == 82 && mix_value == 31);
    CHECK(doors[0] == .125f && doors[1] == .25f && env.dry == 1 && sh_audio_mixer_active_count() == 1);
    f.p0 = spk; f.p1 = &out; f.p3 = shader;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_ENTITY_SOUND, sh_audio_push_sound, sh_audio_filter_sound, &f);
    CHECK(!f.skip && f.p3 == alternate && out == 71);
    f.p3 = shader; f.p2 = 7;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_ENTITY_SOUND, sh_audio_push_sound, sh_audio_filter_sound, &f);
    CHECK(f.skip && f.ret == &out && !out);
    InterlockedExchange(end_token, 1);
    CHECK(!delivered);
    sh_script_tick(.01, .01);
    running("audio1");
    CHECK(delivered == 1 && !released && stops == 1);
    ready = 1; now = 375;
    sh_script_tick(.25, .24);
    running("audio1");
    CHECK(delivered == 2 && released == 1 && stops == 2);
    sh_script_map_end();
    CHECK(released == 2 && cancelled == 2 && delivered == 2 && stops == 3 && !registered);
    CHECK(!AT(uint64_t,w,0x9ff0) && sh_audio_mixer_active_count() == 0);
    CHECK(state_writes == 3 && rtpc_writes == 3 && mix_state == 13 && mix_value == 2.5f);
    CHECK(doors[0] == .75f && doors[1] == 1 && !strcmp(env.bus,"cave") && !strcmp(env.gun,"small"));
    CHECK(env.override_listener && env.aux == .5f && env.dry == .25f && env.transition == 2);
    alive = 1;
    /* Stock SnapMap modules have reverb areas but no sound doors. */
    AT(float *,w,0x128) = NULL; AT(int,w,0x130) = 0;
    program = RUN("assert(audio.area_environment({1,2,3}) and audio.portal_openness(0)==nil)\n"
                  "assert(audio.set_portal_openness(0,.5)==false and audio.portal_openness(gate())==nil)");
    (void)sh_script_map_start(mods, 1, &src, 42, 0);
    running("audio1");
    sh_script_map_end();
    CHECK(doors[0] == .75f && doors[1] == 1);
    refused(RUN("audio.set_aux_sends(source(),{})"), "entity emitters");
    refused(RUN("audio.set_dry_level(source(),1)"), "entity emitters");
    refused(RUN("audio.set_occlusion(source(),0,0)"), "entity emitters");
    refused(RUN("audio.set_attenuation_scale(source(),1)"), "entity emitters");
    refused(RUN("source():play_sound('bell','loud')"), "sound channel");
    refused(RUN("audio.play_pcm({2},8000)"), "PCM sample values");
    CHECK(dsp == 4);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    refused(RUN("audio.play_ai_sound('local',source(true),'bell')"), "host");
    refused(RUN("source():set_sound('bell')"), "host");
    CHECK(sent == 1);
    sh_script_set_realm(SH_API_REALM_SERVER);
    puts("Audio engine API tests passed.");
    return 0;
}
