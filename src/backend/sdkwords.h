/* sdkwords.h -- every word a mod author writes or reads in the Graphics SDK, in one table (SDK_W(...)) that the
 * compilers, script calls and their messages share. A row is X(ID, "word"); IDs never reach an author. */
#ifndef SNAPMAP_PLUS_SDKWORDS_H
#define SNAPMAP_PLUS_SDKWORDS_H

#include <math.h>

#define SDK_WORDS(X)                                                                                               \
    /* the first key of every SDK file, and its kinds */                                                           \
    X(TYPE, "type") X(KIND_EFFECT, "effect") X(KIND_ENVIRONMENT, "environment") X(KIND_WOUND, "wound")             \
    X(KIND_ENEMY, "enemy") X(KIND_ENTITY, "entity") X(KIND_WEAPON, "weapon")                                       \
    /* frontier SDK kinds (Phase 8 additive archetypes) */                                                         \
    X(KIND_PLAYABLE_DEMON, "playable_demon") X(KIND_VEHICLE, "vehicle") X(KIND_TURRET, "turret")                   \
    X(KIND_EQUIPMENT, "equipment") X(KIND_POWERUP, "powerup") X(KIND_STATUS_EFFECT, "status_effect")               \
    X(KIND_PERK, "perk") X(KIND_LOOT_DROP, "loot_drop") X(KIND_GUI_TERMINAL, "gui_terminal")                       \
    X(KIND_MUSIC_PACK, "music_pack") X(KIND_AUDIOLOG, "audiolog") X(KIND_CODEX_ENTRY, "codex_entry")               \
    X(KIND_ATMOSPHERE_THEME, "atmosphere_theme") X(KIND_SQUADMATE, "squadmate") X(KIND_WAVE_DIRECTOR, "wave_director") \
    /* enemy / entity / weapon archetypes */                                                                       \
    X(A_NAME, "name") X(A_STANDIN, "standin") X(A_HEALTH, "health") X(A_ANIMWEB, "animweb") X(A_FX, "fx")          \
    X(A_GORE, "gore") X(A_DAMAGE, "damage") X(A_BEHAVIOR, "behavior") X(A_TARGETING, "targeting")                  \
    X(A_FOV, "fov") X(A_CHAINSAW_FUEL, "chainsaw_fuel") X(A_DROPS, "drops") X(A_BURNAWAY, "burnaway")              \
    X(A_TELEPORT_IN, "teleport_in") X(A_HEIGHT, "height") X(A_STAGGER, "stagger")                                  \
    X(A_SCRIPTED_COMBAT, "scripted_combat") X(A_BASE, "base") X(A_SCALE, "scale")                                  \
    X(A_VIEWMODEL, "viewmodel") X(A_WORLDMODEL, "worldmodel") X(A_AMMO, "ammo") X(A_SLOT, "slot")                  \
    /* frontier archetype fields */                                                                                \
    X(A_AVATAR, "avatar") X(A_CAMERA_DISTANCE, "camera_distance") X(A_CAMERA_UP, "camera_up")                      \
    X(A_CAMERA_RIGHT, "camera_right") X(A_HUD_THEME, "hud_theme") X(A_DURATION, "duration")                        \
    X(A_COOLDOWN, "cooldown") X(A_ARMOR, "armor") X(A_SPEED_SCALE, "speed_scale")                                  \
    X(A_GRAVITY_SCALE, "gravity_scale") X(A_FLIGHT, "flight") X(A_ABILITIES, "abilities")                          \
    X(A_YAW_LIMIT, "yaw_limit") X(A_PITCH_LIMIT, "pitch_limit") X(A_MUZZLE_TAG, "muzzle_tag")                      \
    X(A_SEAT_OFFSET, "seat_offset") X(A_PROJECTILE, "projectile") X(A_EFFECT_CLASS, "effect_class")                \
    X(A_RESTRICT, "restrict") X(A_SCREEN_ANCHOR, "screen_anchor") X(A_VIDEO, "video") X(A_STEMS, "stems")          \
    X(A_SPEAKER, "speaker") X(A_SUBTITLE, "subtitle") X(A_PAGES, "pages") X(A_REVERB_BUS, "reverb_bus")            \
    X(A_SKYBOX, "skybox") X(A_WEATHER_FX, "weather_fx") X(A_TEAM, "team") X(A_FOLLOW_RADIUS, "follow_radius")      \
    X(A_WAVES, "waves") X(A_MAX_ALIVE, "max_alive") X(A_SOUND_ENTER, "sound_enter") X(A_SOUND_EXIT, "sound_exit")  \
    X(A_FX_ENTER, "fx_enter") X(A_FX_EXIT, "fx_exit") X(A_MODE, "mode")                                            \
    /* a wound */                                                                                                  \
    X(W_KIND, "kind") X(W_PARTS, "parts") X(W_OPENS, "opens") X(W_INONEHIT, "inonehit") X(W_SHOWS, "shows")         \
    X(W_CUTS, "cuts") X(W_BLOOD, "blood") X(W_THROWS, "throws") X(W_WHILEALIVE, "whilealive") X(W_RAGDOLL, "ragdoll") \
    X(V_SMALL, "small") X(V_BIG, "big") X(V_HEADSHOT, "headshot") X(V_LIMB, "limb") X(V_SPRAY, "spray")             \
    X(V_POOL, "pool") X(V_BOTH, "both")                                                                            \
    /* an effect's items */                                                                                        \
    X(IT_LIGHT, "light") X(IT_DECAL, "decal") X(IT_SHAKE, "shake") X(IT_FLASH, "flash") X(IT_SCREEN, "screen")     \
    X(IT_BLUR, "blur") X(IT_FOCUS, "focus") X(IT_FLARE, "flare") X(IT_TRAIL, "trail") X(IT_MODEL, "model")         \
    X(IT_SOUND, "sound") X(IT_GLOW, "glow") X(IT_ENVIRONMENT, "environment") X(IT_WIND, "wind")                    \
    X(IT_PARTICLES, "particles")                                                                                   \
    /* timing and placement, any item (and `lasts` on the effect) */                                               \
    X(F_STARTS, "starts") X(F_LASTS, "lasts") X(F_FADEIN, "fadein") X(F_FADEOUT, "fadeout") X(F_REPEATS, "repeats") \
    X(F_OFFSET, "offset") X(F_AT, "at") X(F_WHEN, "when") X(F_REACH, "reach") X(F_FADESFROM, "fadesfrom")          \
    X(F_TURN, "turn") X(F_FOLLOWS, "follows") X(F_FACING, "facing") X(F_RESTARTS, "restarts") X(F_UNTIL, "until") \
    X(F_EVERYTAG, "everytag")                                                                                      \
    X(V_FIXED, "fixed") X(V_PARENT, "parent")                                                                      \
    /* item fields */                                                                                              \
    X(F_COLOUR, "colour") X(F_BRIGHTNESS, "brightness") X(F_FLICKER, "flicker") X(F_SHAPE, "shape")                \
    X(F_SHINE, "shine") X(F_SHADOWS, "shadows") X(F_IMAGE, "image") X(F_MATERIAL, "material") X(F_SIZE, "size")    \
    X(F_DEPTH, "depth") X(F_ANGLE, "angle") X(F_GLOW, "glow") X(F_GLOWLASTS, "glowlasts") X(F_STAYS, "stays")      \
    X(F_STRENGTH, "strength") X(F_STYLE, "style") X(F_TILES, "tiles") X(F_MIRROR, "mirror") X(F_BOTTOM, "bottom")  \
    X(F_NEAR, "near") X(F_FOCUS, "focus") X(F_FAR, "far") X(F_USE, "use") X(F_MODEL, "model") X(F_SOUND, "sound")  \
    X(F_STOPS, "stops") X(F_VALUE, "value") X(F_SEENFROM, "seenfrom") X(F_ONSCREEN, "onscreen") X(F_ANGLES, "angles")   \
    X(F_MOVE, "move")                                                                        \
    /* light flicker presets, shake and blur styles */                                                             \
    X(V_NONE, "none") X(V_FIRE, "fire") X(V_RADIAL, "radial") X(V_SOFT, "soft") X(V_YES, "yes") X(V_NO, "no")      \
    /* particles */                                                                                                \
    X(F_COUNT, "count") X(F_BURST, "burst") X(F_LIFE, "life") X(F_FROM, "from") X(F_DIRECTION, "direction")        \
    X(F_SPREAD, "spread") X(F_SPEED, "speed") X(F_FALL, "fall") X(F_DRAG, "drag")                \
    X(F_FACES, "faces") X(F_LIGHTING, "lighting") X(F_BOUNCE, "bounce") X(F_FRAMES, "frames")  \
    X(F_FRAMERATE, "framerate") X(F_OPACITY, "opacity")                                                            \
    X(V_POINT, "point") X(V_SPHERE, "sphere") X(V_RING, "ring") X(V_BOX, "box") X(V_DISC, "disc")                  \
    X(V_SURFACE, "surface") X(V_UP, "up") X(V_OUTWARD, "outward") X(V_CAMERA, "camera") X(V_MOTION, "motion")      \
    X(V_GROUND, "ground") X(V_FREE, "free") X(V_UNLIT, "unlit")              \
    X(V_LIT, "lit") X(V_STICK, "stick")                                                                            \
    /* values that change over time */                                                                             \
    X(V_PULSE, "pulse") X(V_FLICKER, "flicker") X(V_FADE, "fade") X(V_CURVE, "curve") X(F_RATE, "rate")            \
    X(F_LOW, "low") X(F_HIGH, "high") X(F_FADEFROM, "from") X(F_FADETO, "to") X(F_OVER, "over") X(F_LOOP, "loop")  \
    /* an environment */                                                                                           \
    X(E_FOG, "fog") X(E_FOGDENSITY, "fogdensity") X(E_FOGSTART, "fogstart") X(E_FOGEND, "fogend")                  \
    X(E_BLOOM, "bloom") X(E_EXPOSURE, "exposure") X(E_SATURATION, "saturation") X(E_TINT, "tint")                  \
    X(E_VIGNETTE, "vignette") X(E_VIGNETTECOLOUR, "vignettecolour") X(E_GRAIN, "grain")  \
    X(E_FRINGE, "fringe") X(E_BLEND, "blend")                                                                      \
    /* recolouring */                                                                                              \
    X(R_PRIMARY, "primary") X(R_SECONDARY, "secondary") X(R_PATTERN, "pattern") X(R_SCRATCHES, "scratches")        \
    X(R_DIRT, "dirt") X(R_GLOW, "glow") X(R_SECONDS, "seconds")                                                    \
    X(R_REGIONS, "regions") X(R_PATTERN_COLOURS, "patterncolours") X(R_DETAIL, "detail") X(R_SHINE, "shine")       \
    /* script calls */                       \
    X(C_PLAY_EFFECT, "play_effect") X(C_SET_ENVIRONMENT, "set_environment") X(C_CLEAR_ENVIRONMENT, "clear_environment")     \
    X(C_SHOW_TEXT, "show_text")                                                                                            \
    X(C_ENVIRONMENT_AREA, "environment_area") X(C_RECOLOUR, "recolour") X(C_GAME, "native")

typedef enum sdk_word_id {
#define SDK_WORD_ENUM(id, w) SDK_##id,
    SDK_WORDS(SDK_WORD_ENUM)
#undef SDK_WORD_ENUM
    SDK_WORD_COUNT
} sdk_word_id;

/* The word an author writes for `id`. Header only, so every caller (the compilers, the script calls) reads the one
 * table without linking anything. */
static __inline const char *sdk_word(sdk_word_id id)
{
    static const char *const words[SDK_WORD_COUNT] = {
#define SDK_WORD_TEXT(id_, w_) w_,
        SDK_WORDS(SDK_WORD_TEXT)
#undef SDK_WORD_TEXT
    };
    return (unsigned)id < SDK_WORD_COUNT ? words[id] : "";
}

/* The parser's sRGB decode of a colour parm's constant (VK 0x141a035e0 / GL 0x141a1f680): below 0 (or NaN) 0, from 1
 * up 1, else the sRGB curve. A colour written where no parser decodes it (an fx value, a per-entity parm) is
 * decoded the same way, so it draws as the same constant would in a material. */
static __inline double sdk_srgb_decode(double x)
{
    if (!(x > 0)) return 0;
    if (x >= 1) return 1;
    if (x <= 0.04045) return x / 12.92;
    return pow((x + 0.055) / 1.055, 2.4);
}
#define SDK_W(id) sdk_word(SDK_##id)

#endif /* SNAPMAP_PLUS_SDKWORDS_H */
