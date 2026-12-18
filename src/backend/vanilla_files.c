/* A resource owns its bytes. A one-shot reader owns its file view. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#include <intrin.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "hook.h"
#include "backend_log.h"
#endif

typedef unsigned char *vf_file;
typedef struct vf_reader_scope {
    const unsigned char *site;
    vf_file file;
    int seen;
} vf_reader_scope;

static const void *file_type;
static __declspec(thread) vf_reader_scope *reader;

static void vf_finish_view(vf_file file)
{
    /* Only the temporary wrapper is ours. The backing resource may already
     * be gone. Never inspect or free its byte buffer. */
    if (file && file_type && *(void **)file == file_type &&
        *(unsigned *)(file + 0x140) == 0 && !file[0x178]) {
        typedef void *(*delete_fn)(void *, unsigned);
        (*(delete_fn **)file)[0](file, 1);
    }
}

static void vf_capture_view(const void *site, vf_file file)
{
    if (reader && reader->site == site) {
        /* Refuse ambiguous ownership if a single-view call ever changes. */
        reader->file = reader->seen ? NULL : file;
        reader->seen = 1;
    }
}

#ifndef SH_VANILLA_WORLD_TEST
typedef vf_file (*view_fn)(void *, uintptr_t, uintptr_t, uintptr_t);
typedef uintptr_t (*sound_fn)(void *, void *);
typedef void (*ambient_fn)(void *, void *);
typedef unsigned char (*flight_fn)(void *, const void *);
typedef void (*tome_fn)(void *, const void *, unsigned, unsigned char);
static view_fn make_view;
static sound_fn read_sound;
static ambient_fn read_ambient;
static flight_fn load_flight;
static tome_fn load_tome;
static const uint8_t *sound_end, *ambient_end, *flight_site, *tome_site;

/* Sound and ambient readers have other callers which already close their
 * views. Only the two verified factory -> reader sequences transfer one. */
static uintptr_t vf_sound(void *self, void *file)
{
    int owned = _ReturnAddress() == sound_end && sh_vanilla_fixes_enabled();
    uintptr_t result = read_sound(self, file);
    if (owned) vf_finish_view(file);
    return result;
}

static void vf_ambient(void *self, void *file)
{
    int owned = _ReturnAddress() == ambient_end && sh_vanilla_fixes_enabled();
    read_ambient(self, file);
    if (owned) vf_finish_view(file);
}

/* Flight reads inline. Umbra wraps the file in a stack adapter. Match both
 * the exact factory caller and the enclosing synchronous load on this thread. */
static vf_file vf_make_view(void *resource, uintptr_t a, uintptr_t b, uintptr_t c)
{
    const void *site = _ReturnAddress();
    vf_file file = make_view(resource, a, b, c);
    vf_capture_view(site, file);
    return file;
}

static unsigned char vf_flight(void *self, const void *name)
{
    vf_reader_scope scope = { flight_site }, *previous = reader;
    unsigned char result;
    if (!sh_vanilla_fixes_enabled()) return load_flight(self, name);
    reader = &scope;
    __try { result = load_flight(self, name); }
    __finally { reader = previous; }
    vf_finish_view(scope.file);
    return result;
}

static void vf_tome(void *self, const void *name, unsigned index, unsigned char flag)
{
    vf_reader_scope scope = { tome_site }, *previous = reader;
    if (!sh_vanilla_fixes_enabled()) {
        load_tome(self, name, index, flag);
        return;
    }
    reader = &scope;
    __try { load_tome(self, name, index, flag); }
    __finally { reader = previous; }
    vf_finish_view(scope.file);
}

void sh_vanilla_files_install(const sig_result *results, size_t count)
{
    uint8_t *factory = sig_pointer(results, count, "VfFileView");
    uint8_t *build = sig_pointer(results, count, "VfSoundBuild");
    uint8_t *ambient = sig_pointer(results, count, "VfAmbientShMissing");
    uint8_t *sound = sig_pointer(results, count, "VfSoundRead");
    uint8_t *lighting = sig_pointer(results, count, "VfAmbientRead");
    uint8_t *flight = sig_pointer(results, count, "VfFlightLoad");
    uint8_t *tome = sig_pointer(results, count, "VfTomeLoad");
    int installed = 0;
    file_type = vf_vtable(vf_call(factory, 0x32), 0x3d, 0);
    if (!file_type) return;
    if (build && sound) {
        sound_end = build + 0x3cb;
        read_sound = (sound_fn)hook_prepare(sound, vf_sound, 15);
        if (read_sound && hook_commit(read_sound) == B2_PATCH_OK) ++installed;
    }
    if (ambient && lighting) {
        ambient_end = ambient + 0x10d;
        read_ambient = (ambient_fn)hook_prepare(lighting, vf_ambient, 15);
        if (read_ambient && hook_commit(read_ambient) == B2_PATCH_OK) ++installed;
    }
    if (flight || tome) {
        make_view = (view_fn)hook_prepare(factory, vf_make_view, 15);
        if (make_view && hook_commit(make_view) == B2_PATCH_OK) {
            if (flight) {
                flight_site = flight + 0xf4;
                load_flight = (flight_fn)hook_prepare(flight, vf_flight, 16);
                if (load_flight && hook_commit(load_flight) == B2_PATCH_OK) ++installed;
            }
            if (tome) {
                tome_site = tome + 0x70;
                load_tome = (tome_fn)hook_prepare(tome, vf_tome, 15);
                if (load_tome && hook_commit(load_tome) == B2_PATCH_OK) ++installed;
            }
        }
    }
    if (installed != 4) backend_log("VANILLA_FIXES: some file view repairs unavailable");
}
#endif
