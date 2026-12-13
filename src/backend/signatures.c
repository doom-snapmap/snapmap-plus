/* Signature resolution (signatures.h): a signature resolves at its recorded RVA for the host's renderer, and
 * only when the whole pattern holds. sig_scan_one is the masked whole-image scan that derives and audits those
 * RVAs. */
#include "image_view.h"
#include "safe_read.h"
#include "signatures.h"
#include "host_image.h"
#include <string.h>

const sig_entry NAV_RENDER_TARGET_GL_SIGNATURE = { "NavRenderTargetGL",
    "48 89 4C 24 08 53 55 57 41 55 48 83 EC 38 48 8B D9 B9 40 8D 00 00 "
    "45 8B E9 41 8B E8 48 8B FA 48 85 D2 75 18 FF 15 ?? ?? ?? ?? "
    "B9 01 00 00 00 89 4B 28",
    0x0u, 0x188FD60u
};

/* Pattern compilation and matching. */

#define SIG_MAX_PATTERN 256   /* Maximum supported pattern length. */

static int parse_token(const char *tok, size_t len, uint8_t *b, uint8_t *m)
{
    if (len == 1 && tok[0] == '?') { *b = 0; *m = 0; return 1; }
    if (len == 2 && tok[0] == '?' && tok[1] == '?') { *b = 0; *m = 0; return 1; }
    if (len != 2) return 0;
    int hi = -1, lo = -1;
    for (int i = 0; i < 2; i++) {
        char c = tok[i];
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else return 0;
        if (i == 0) hi = v; else lo = v;
    }
    *b = (uint8_t)((hi << 4) | lo);
    *m = 0xFF;
    return 1;
}

static size_t compile_pattern(const char *pattern, uint8_t *pat, uint8_t *mask, size_t cap)
{
    size_t n = 0;
    const char *p = pattern;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *tok = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        size_t len = (size_t)(p - tok);
        if (n >= cap) return 0;
        if (!parse_token(tok, len, &pat[n], &mask[n])) return 0;
        n++;
    }
    return n;
}

#ifdef SH_SIGNATURE_SCAN_TESTING
static void longest_fixed_run(const uint8_t *mask, size_t n, size_t *off, size_t *len)
{
    size_t best_off = 0, best_len = 0, cur_off = 0, run = 0;
    for (size_t i = 0; i < n; i++) {
        if (mask[i]) {
            if (run == 0) cur_off = i;
            run++;
            if (run > best_len) { best_len = run; best_off = cur_off; }
        } else {
            run = 0;
        }
    }
    *off = best_off; *len = best_len;
}

static int matches_at(const uint8_t *blob, const uint8_t *pat, const uint8_t *mask, size_t n, size_t i)
{
    for (size_t k = 0; k < n; k++)
        if (mask[k] && blob[i + k] != pat[k]) return 0;
    return 1;
}

static long find_bytes(const uint8_t *blob, size_t end, const uint8_t *needle, size_t nn, size_t start)
{
    if (nn == 0 || nn > end) return -1;
    size_t last = end - nn;
    for (size_t i = start; i <= last; i++) {
        if (blob[i] == needle[0] && memcmp(blob + i, needle, nn) == 0)
            return (long)i;
    }
    return -1;
}
#endif

/* Mapped executable sections. */

typedef struct exec_section {
    const uint8_t *base;   /* module_base + VirtualAddress (mapped) */
    uint32_t       vaddr;  /* RVA of the section */
    uint32_t       vsize;  /* mapped size to scan */
} exec_section;

#define MAX_SECTIONS 64

static int collect_exec_sections(const uint8_t *module_base, exec_section *out, int cap)
{
    const IMAGE_NT_HEADERS64 *nt = sh_pe_headers(module_base);
    if (!nt) return -1;

    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int n = nt->FileHeader.NumberOfSections;
    int count = 0;
    for (int i = 0; i < n && count < cap; i++) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint32_t vsize = sh_pe_section_span(&sec[i]);
        if (vsize == 0) continue;
        out[count].base  = module_base + sec[i].VirtualAddress;
        out[count].vaddr = sec[i].VirtualAddress;
        out[count].vsize = vsize;
        count++;
    }
    return count;
}

static void reset(const sig_entry *sig, sig_result *out)
{
    out->name = sig->name;
    out->status = SIG_NOT_FOUND;
    out->addr = 0;
    out->rva = 0;
}

#ifdef SH_SIGNATURE_SCAN_TESTING
/* Scanning (the developer tool that derives and audits recorded RVAs). */

sig_status sig_scan_one(const uint8_t *module_base, const sig_entry *sig, sig_result *out)
{
    uint8_t pat[SIG_MAX_PATTERN], mask[SIG_MAX_PATTERN];
    exec_section secs[MAX_SECTIONS];
    size_t n, a_off, a_len;
    int nsec, hits = 0;
    uintptr_t found_addr = 0;
    uint32_t found_rva = 0;
    reset(sig, out);

    n = compile_pattern(sig->pattern, pat, mask, SIG_MAX_PATTERN);
    if (n == 0) { out->status = SIG_BAD_PATTERN; return out->status; }
    nsec = collect_exec_sections(module_base, secs, MAX_SECTIONS);
    if (nsec < 0) { out->status = SIG_BAD_MODULE; return out->status; }
    longest_fixed_run(mask, n, &a_off, &a_len);
    if (a_len == 0) { out->status = SIG_BAD_PATTERN; return out->status; }  /* all-wildcard: not a real sig */
    const uint8_t *anchor = pat + a_off;

    for (int s = 0; s < nsec && hits < 2; s++) {
        const uint8_t *blob = secs[s].base;
        uint32_t       size = secs[s].vsize;
        if (size < n) continue;
        size_t scan_end = size;
        size_t pos = a_off;
        __try {
            for (;;) {
                long apos = find_bytes(blob, scan_end, anchor, a_len, pos);
                if (apos < 0) break;
                long start = apos - (long)a_off;
                if (start < 0) { pos = (size_t)apos + 1; continue; }
                if ((size_t)start + n > scan_end) break;
                if (matches_at(blob, pat, mask, n, (size_t)start)) {
                    hits++;
                    if (hits == 1) {
                        found_rva  = secs[s].vaddr + (uint32_t)start;
                        found_addr = (uintptr_t)(blob + start);
                    } else {
                        break;
                    }
                }
                pos = (size_t)apos + 1;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            /* Stops this section at an unreadable page, keeping the matches found so far. */
        }
    }

    if (hits == 0) return out->status;
    if (hits > 1) { out->status = SIG_AMBIGUOUS; return out->status; }
    out->status = SIG_OK;
    out->addr = found_addr;
    out->rva = found_rva;
    return SIG_OK;
}
#endif

/* Resolution. */

sig_status sig_resolve_one(const uint8_t *module_base, const sig_entry *sig, sig_result *out)
{
    uint8_t pat[SIG_MAX_PATTERN], mask[SIG_MAX_PATTERN], live[SIG_MAX_PATTERN];
    exec_section secs[MAX_SECTIONS];
    size_t n, i;
    uint32_t rva;
    int nsec, s;
    reset(sig, out);

    n = compile_pattern(sig->pattern, pat, mask, SIG_MAX_PATTERN);
    if (n == 0) { out->status = SIG_BAD_PATTERN; return out->status; }
    nsec = collect_exec_sections(module_base, secs, MAX_SECTIONS);
    if (nsec < 0) { out->status = SIG_BAD_MODULE; return out->status; }
    rva = sh_host_image_rva(module_base, sig->rva_vk, sig->rva_gl);
    if (rva == 0) return out->status;   /* not the supported build, or none for this renderer */
    for (s = 0; s < nsec; s++)
        if (rva >= secs[s].vaddr && rva - secs[s].vaddr <= secs[s].vsize &&
            n <= secs[s].vsize - (rva - secs[s].vaddr)) break;
    if (s == nsec || !sh_safe_read(module_base + rva, live, n)) return out->status;
    out->rva = rva;
    for (i = 0; i < n; i++)
        if (mask[i] && live[i] != pat[i]) { out->status = SIG_CHANGED; return out->status; }
    out->status = SIG_OK;
    out->addr = (uintptr_t)(module_base + rva);
    return SIG_OK;
}

size_t sig_db_count(void)
{
    size_t n = 0;
    while (BACKEND_ENGINE_SIGNATURES[n].name != NULL) n++;
    return n;
}

size_t sig_resolve_all(const uint8_t *module_base, sig_result *results, size_t cap)
{
    size_t ok = 0;
    for (size_t i = 0; BACKEND_ENGINE_SIGNATURES[i].name != NULL && i < cap; i++)
        if (sig_resolve_one(module_base, &BACKEND_ENGINE_SIGNATURES[i], &results[i]) == SIG_OK) ok++;
    return ok;
}

uintptr_t sig_addr_by_name(const sig_result *results, size_t n, const char *name)
{
    return (uintptr_t)sig_pointer(results, n, name);
}

static const struct { const char *name, *reason; } sig_status_text[] = {
    {"OK", "found"},
    {"NOT_FOUND", "not found at its recorded address"},
    {"AMBIGUOUS", "the pattern matches more than once"},
    {"BAD_PATTERN", "the signature is malformed"},
    {"BAD_MODULE", "the game image is unreadable"},
    {"CHANGED", "the game's code there has been changed in memory, probably by another program"}
};

const char *sig_status_reason(sig_status status)
{
    if ((unsigned)status > SIG_CHANGED) status = SIG_NOT_FOUND;
    return sig_status_text[status].reason;
}

const char *sig_status_name(sig_status status)
{
    return (unsigned)status <= SIG_CHANGED ? sig_status_text[status].name : "?";
}

/* Engine signatures for build 13954591: each function's RVA in the Vulkan executable (SHA256
 * 3D8B4393649F80BDAE85C19AE2C985C45EC9AC54F74AB04A18816E30EAD63C21) and the OpenGL executable (SHA256
 * 1BDDECAA4E86850412F96E3117978BCE1EC7BB701AE1B5A33120C21E4421E51E); the renderers are separate links, so no
 * uniform delta holds. A zero RVA means not on that renderer. sig_test proves each pattern matches once, at its
 * RVA, on each executable (tests/run-tests.ps1 -Doom <Vulkan> -DoomAlt <OpenGL>); CI has no game image to check
 * them. */
const sig_entry BACKEND_ENGINE_SIGNATURES[] = {
    /* Resized-room containment. */
    { "GridRefreshPlacementSurfaces",
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 89 6C 24 50 "
      "48 89 74 24 58 49 8B E8 48 8B F2 48 8B D9 E8 ?? ?? ?? ?? 8B BE 58 07 00 00 3B 7B 0C", 0x1198880u, 0x1197AB0u },
    { "GridContainingModule",
      "48 8B C4 48 89 58 08 48 89 68 10 57 48 81 EC B0 00 00 00 F3 0F 10 05 ?? ?? ?? ?? 4C 8D 4C 24 40 F3 0F 10 0D ?? ?? ?? ?? 48 8B DA", 0x11EEFC0u, 0x11EE2F0u },
    { "GridModuleRay",
      "40 55 53 57 48 8D 6C 24 90 48 81 EC 70 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 30 80 79 48 00 48 8B DA 48 8B 95 B8 00 00 00 49 8B F9 75 40 48 C7 45 88 00 00 00 00", 0x11EF740u, 0x11EEA70u },
    /* Native map rendering controls and the environment far-clip read. Each binding is unique in both renderer
     * images. */
    { "RenderSettingsEnter",
      "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 48 8B 9A 88 10 02 00 48 8B E9 48 8B F2 48 8B BB E0 09 00 00 48 8B CF 48 8B 07 FF 90 E8 00 00 00", 0x118F880u, 0x118EA00u },
    { "RenderSettingsExit",
      "40 53 48 83 EC 20 48 8B 82 88 10 02 00 48 8B DA 48 8B 88 E0 09 00 00 48 8B 01 FF 90 F0 00 00 00 48 8B 8B 88 10 02 00 C6 83 24 36 02 00 00 E8 ?? ?? ?? ??", 0x118F960u, 0x118EAE0u },
    { "RenderSettingsPopulate",
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 F0 BF FF FF B8 10 41 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 45 A0 FE FF FF FF 48 89 9C 24 60 41 00 00", 0x1282DB0u, 0x1282400u },
    { "RenderSettingsApply",
      "40 53 48 83 EC 20 0F B6 01 48 8B D9 48 8B 51 48 48 81 C2 28 36 02 00 88 02 0F B6 41 01 88 42 01 0F B6 41 02 88 42 02 0F B6 41 03 88 42 03 0F B6 41 04", 0x118EB40u, 0x118DCD0u },
    { "RenderSettingsReset",
      "40 53 48 83 EC 20 48 8B 51 48 48 8B D9 48 81 C2 28 36 02 00 0F B6 02 88 01 0F B6 42 01 88 41 01 0F B6 42 02 88 41 02 0F B6 42 03 88 41 03 0F B6 42 04", 0x118EAA0u, 0x118DC30u },
    { "RenderSettingsDirtyCall",
      "E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? C7 44 24 30 16 00 00 00 45 33 C0 48 8D 54 24 30 48 8B CB E8 ?? ?? ?? ?? C6 47 08 01 48 8D 15 ?? ?? ?? ??", 0x118F716u, 0x118E896u },
    { "RenderAddTitle",
      "48 8B C4 57 41 56 41 57 48 81 EC 90 00 00 00 48 C7 40 98 FE FF FF FF 48 89 58 10 48 89 68 18 48 89 70 20 48 8B DA 48 8B E9 B9 20 00 00 00 E8 ?? ?? ?? ??", 0x12807B0u, 0x127FD60u },
    { "RenderClipRead",
      "E8 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 57 DB 44 0F 28 84 24 D0 00 00 00 F3 0F 10 D8 F3 0F 10 05 ?? ?? ?? ?? 0F 28 CA F3 0F 5F CB 0F 2E C1 7A ??", 0x17B8EB5u, 0x17B9F75u },
    { "RenderParmFromOp",
      "0F B7 41 02 B9 3F 09 00 00 66 3B C1 7D ?? 48 8B 0D ?? ?? ?? ?? 0F BF D0 E9 ?? ?? ?? ?? 33 C0 C3 48 83 EC 58 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 40", 0x15B8330u, 0x15B91E0u },
    { "DeserializeFromJson",
      "40 55 56 57 48 8D 6C 24 90 48 81 EC 70 01 00 00 48 C7 44 24 68 FE FF FF FF",
      0x12466A0u, 0x1245CD0u },
    /* Native saved-map builder checks unsigned (idStr length - 1) before
     * hashing/compression. */
    { "SnapMapSaveSizeLimit",
      "3D FF FF 9F 00 77 12 48 8B D1 49 8B 4F 10 E8 ?? ?? ?? ?? 89 06 B0 01",
      0x11C538Eu, 0x11C475Eu },
    /* Saved/published map reader: signed positive length, then 10 MiB ceiling. Upper branch is at +21. */
    { "SnapMapReadSizeLimit",
      "83 F8 01 7D 0A BB 94 01 00 00 E9 ?? ?? ?? ?? 3B 05 ?? ?? ?? ?? "
      "7E 07 BB 93 01 00 00 EB ?? 33 C0 48 89 44 24 38 89 44 24 40 88 44 24 44",
      0x11DDC83u, 0x11DCFB3u },
    { "SerializeToJson",
      "40 53 56 57 48 81 EC E0 00 00 00 48 C7 44 24 70 FE FF FF FF",
      0x124EC70u, 0x124E2A0u },
    { "EditorMapToJson", /* Constructs an idSnapMap from idSnapMapEdit, serializes,
                          * and destroys the temporary. No save-slot writes. */
      "40 53 56 57 48 81 EC B0 07 00 00 48 C7 44 24 20 FE FF FF FF "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 A0 07 00 00 "
      "41 0F B6 F0 48 8B FA 48 8B D9 48 8D 4C 24 30 E8 ?? ?? ?? ?? "
      "90 48 8D 54 24 30 48 8B CB E8 ?? ?? ?? ?? 44 0F B6 C6 48 8B D7",
      0x11F8EB0u, 0x11F80D0u },
    { "NavRenderBegin",
      "40 56 57 41 56 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 58 48 89 6C 24 60 48 8B EA 48 8B D9 80 B9 EC 00 00 00 00",
      0x1A660F0u, 0x1A7F2F0u },
    { "NavRenderEnd",
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B D9 C6 81 EC 00 00 00 00",
      0x1A66310u, 0x1A7F510u },
    { "NavRenderMatrix",
      "48 89 5C 24 18 55 56 57 48 8D 6C 24 B9 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 37 48 63 81 AC FB 00 00 48 8B F2 48 63 91 B4 FB 00 00 48 8B D9 44 8B 84 91 70 94 00 00 44 0B 84 81 70 94 00 00 48 63 81 B8 FB 00 00 44 0B 84 81 70 94 00 00 48 63 81 B0 FB 00 00 44 0B 84 81 70 94 00 00 44 85 81 7C B9 00 00 74 ?? B2 01 E8 ?? ?? ?? ?? 48 8D 45 27 48 8B CE 48 8D 7B 60 48 89 7C 24 28 4C 8D 4D 17 4C 8D 45 07 48 89 44 24 20 48 8D 55 F7 E8 ?? ?? ?? ?? 0F 28 45 F7",
      0x17E4650u, 0x17E54F0u },
    { "NavRenderLines",
      "40 55 48 83 EC 30 48 8B 69 18",
      0x183A540u, 0x183B4B0u },
    { "NavRenderStage",
      "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 81 EC A0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 90 00 00 00",
      0x17B6F60u, 0x17B81A0u },
    { "NavPostProcessSlot", /* Registered renderer job, not a renderer-specific function RVA. */
      "48 8B 15 ?? ?? ?? ?? 41 B1 01 48 8B CE E8 ?? ?? ?? ??",
      0x17B77CCu, 0x17B8A0Cu },
    { "BuildAASFindCall", /* R14 is the exact compiled module-instance record. */
      "E8 ?? ?? ?? ?? 48 8B F8 48 85 C0 75 44 45 33 C9 45 33 C0 48 8B 55 A8 "
      "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B F8 41 B4 01",
      0x114CFB9u, 0x114C1B9u },
    { "BuildAASLoadCall", /* Temporary-resource branch, released after merge. */
      "E8 ?? ?? ?? ?? 48 8B F8 41 B4 01 48 85 C0 75 23 48 8D 4D 98 E8 ?? ?? ?? ?? "
      "90 48 8D 4D C8 E8 ?? ?? ?? ?? 44 0F B6 64 24 40 48 8B 7C 24 48",
      0x114CFD7u, 0x114C1D7u },
    { "PlacementModelNameCall", /* Appends ".bmodel" to a placement-display model name;
      * R13 is the module-instance record, R12D the navigation class. */
      "E8 ?? ?? ?? ?? 90 48 8D 4D 28 E8 ?? ?? ?? ?? 90 48 8D 4D 58 E8 ?? ?? ?? ?? "
      "45 32 FF 33 FF 41 39 7E 20 7E 68",
      0x1198E7Fu, 0x11980AFu },
    { "NavSearchHeapPush", /* Same verified leaf on Vulkan and OpenGL. */
      "48 89 5C 24 08 48 89 74 24 18 48 89 7C 24 20 4D 8B 08 33 C9 "
      "44 0F B7 1A 49 8B D8 48 8B FA 66 41 39 49 04",
      0x496790u, 0x494E90u },
    { "BlockingVolumeObstacleGate", /* The native affectsNavmesh contents mask gate. */
      "80 BB 8E 0C 00 00 00 74 0A 81 A3 94 0C 00 00 FF FF FD FF "
      "48 8B 8B 08 08 00 00 41 83 C8 FF 8B 93 94 0C 00 00 48 8B 01 FF 50 30",
      0xAE48C8u, 0xAE3968u },
    { "SnapMapIterateAI", /* idSnapMapGameEntityIterator_AI: walk the director's live 64-byte trackers. */
      "41 56 48 83 EC 20 4C 8B F1 48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 0F 84 A6 00 00 00 "
      "48 8B 0D ?? ?? ?? ?? 48 89 6C 24 38 48 89 7C 24 48 E8 ?? ?? ?? ?? 33 FF 48 8B E8 39 B8 10 0D 00 00",
      0xA076C0u, 0xA068D0u },
    { "SnapEntityPlayText", /* MapEntityForSnapEntity: R14 is the saved entry, then its text is copied into the Play decl. */
      "49 8D 8E 50 01 00 00 E8 ?? ?? ?? ?? 48 8B D0 45 33 C0 48 8B CF E8 ?? ?? ?? ?? "
      "33 D2 48 8B CF E8 ?? ?? ?? ?? 48 8B 57 08 49 8B 86 50 01 00 00 48 85",
      0x11521D6u, 0x1151306u },
    { "SnapMapEditToSnapBuild", /* int(edit map, build map, ctx). Entry precedes all three BuildAAS calls
                                 * (+0x35C/+0x373/+0x38A), so nav_play reads live marks here
                                 * before conversion invalidates the editable entity state. */
      "48 8B C4 55 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 60 48 C7 45 C0 FE FF FF FF "
      "48 89 58 08 48 89 70 18 48 89 78 20 4D 8B E0 48 8B F2 4C 8B E9 "
      "4C 8D 05 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 8D 4D E0 E8 ?? ?? ?? ?? 90 "
      "4C 8D 05 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 8D 4D C8",
      0x1153590u, 0x1152850u },
    { "AddCommand",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 "
      "41 54 41 56 41 57 48 83 EC 20 48 63 69 10",
      0x297380u, 0x2975E0u },
    { "SpawnByEntityDef",
      "40 57 48 83 EC 40 48 C7 44 24 30 FE FF FF FF 48 89 5C 24 58 48 89 74 24 60 49 8B C0",
      0x38DB50u, 0x38D3F0u },
    { "NameHash",          /* Case-insensitive h=h*31+tolower(c), used by cvar lookup/insertion.
                            * The multiply and lowercase branch distinguish the leaf. */
      "0F B6 01 45 33 C0 4C 8B C9 84 C0 74 ?? 0F 1F 00 8D 50 BF 80 FA 19 77 ?? "
      "04 20 45 6B C0 1F 49 FF C1 0F BE C8 41 0F B6 01 44 03 C1",
      0x33D5F0u, 0x33D240u },
    { "GetDeclsOfType",
      "48 89 5C 24 08 57 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 48 8B F9 48 85 DB 74 ?? "
      "0F 1F 80 00 00 00 00 48 8B 4B 10",
      0x1572010u, 0x15731A0u },
    /* Native declaration registration contracts: DeclRegistryAnchor decodes MOV RCX,[rip+slot] at +0x10;
     * DeclRegisterFile is registry vtable +0x38 (const idStr *source, a 48-byte name); DeclTypeByName is
     * registry +0x58; DeclFind is manager/name/makeDefault (0 when classifying shadows); DeclSourceFind maps
     * manager/name to a source record without creating a decl, so omit .decl. */
    { "DeclRegistryAnchor",
      "40 53 48 83 EC 30 48 8B D9 4C 8D 05 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? "
      "48 8B D3 48 8B 01 FF 90 C0 00 00 00",
      0x1686030u, 0x1687150u },
    { "DeclRegisterFile",
      "40 57 48 81 EC A0 00 00 00 48 C7 44 24 20 FE FF FF FF 48 89 9C 24 C8 00 00 00 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 90 00 00 00 49 8B F8 48 8B D9 "
      "48 8D 4C 24 30 E8 ?? ?? ?? ?? 90 48 8D 4C 24 30 E8 ?? ?? ?? ?? "
      "48 8D 4C 24 30 E8 ?? ?? ?? ??",
      0x155E9A0u, 0x155FC70u },
    { "DeclTypeByName",
      "48 89 6C 24 18 56 48 83 EC 20 48 8B EA 48 8B F1 48 85 D2 74 ?? 80 3A 00 74 ?? "
      "48 89 5C 24 30 33 DB 48 89 7C 24 38 39 59 10",
      0x155BAF0u, 0x155CDC0u },
    { "DeclFind",
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 F0 FD FF FF 48 81 EC 10 03 00 00 "
      "48 C7 44 24 68 FE FF FF FF 48 89 9C 24 68 03 00 00",
      0x155AE90u, 0x155C160u },
    { "DeclSourceFind",
      "48 8B C4 55 57 41 54 41 56 41 57 48 8D A8 38 FE FF FF 48 81 EC A0 02 00 00 "
      "48 C7 44 24 20 FE FF FF FF 48 89 58 18 48 89 70 20",
      0x155AC80u, 0x155BF50u },
    { "ResourceGenericLoad", /* void(idResource*): reads a source and runs native post-parse; VK 0x16C6050, GL
                              * 0x16C6D30. Detoured over its 20-byte head to attribute nested loads to the load
                              * that opens them (modserve_engine.c). */
      "48 8B C4 57 48 81 EC 00 09 00 00 48 C7 44 24 40 FE FF FF FF 48 89 58 10 "
      "48 89 70 18 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 F0 08 00 00 48 8B F9 "
      "48 89 4C 24 38 48 8B 01 FF 50 10 48 8B C8 E8 ?? ?? ?? ?? 4C 8B C0 48 8B 57 08 "
      "48 8B CF E8 ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ??",
      0x16C6050u, 0x16C6D30u },
    { "GameMgrLea",        /* Game-manager getter starts with MOV RAX,[rip+slot]. Decode the
                            * pointer slot and dereference lazily; it may be NULL at startup. */
      "48 8B 05 ?? ?? ?? ?? 48 83 B8 A0 54 0A 00 00 0F 94 C0",
      0xD4A710u, 0xD49DC0u },
    /* idSnapMap::AddTag("map:branch"): add-if-absent on the map's tag list. Save becomes Save As when the map
     * carries "map:new" or "map:branch", so tagging a substituted map opens a rawmap as a new map; save-as
     * removes the tag before writing and restores it on failure. The prologue has a byte-identical twin at
     * 0x1180590, so the pattern runs through `add rdi,0x998`. */
    { "SnapMapAddBranchTag",
      "4C 8B DC 57 48 83 EC 60 49 C7 43 B8 FE FF FF FF 49 89 5B 10 49 89 73 18 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 58 48 8B F9 48 8D 15 ?? ?? ?? ?? "
      "49 8D 4B C0 E8 ?? ?? ?? ?? 90 48 81 C7 98 09 00 00 8B 77 08 83 EE 01",
      0x11F4E80u, 0x11F40A0u },


    { "LocalMapReadCall",
      "E8 ?? ?? ?? ?? 8B D8 85 C0 75 1A 48 8B D7 48 8B 4C 24 38 E8 ?? ?? ?? ?? 84 C0 75 07 BB 04 00 00 00",
      0x11C2C76u, 0x11C2046u },
    { "ReadLocalSavedMapText",
      /* (localId, idStr *text, ...): reads the slot's map.decl and inflates it into *text, returning 4 when the
       * read or inflate fails. Detoured by editor_frame.c (steal 17) so a rawmap reload never reads the
       * borrowed saved map. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 48 C7 45 10 FE FF FF FF "
      "48 89 9C 24 B0 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 50 4C 8B E2 4C 8B F9 E8",
      0x11CBCD0u, 0x11CB0A0u },
    { "DeleteBadSaveSlots",
      /* idSnapBrowserHelper::DeleteBadSaveSlots(helper, idList<idStr> *names): deletes the save slots the
       * savegame manager could not read, then queues GDM 0x8D. Replaced by saved_map_guard.c (steal 19) so no
       * slot is deleted. */
      "48 8B C4 55 41 56 41 57 48 8D 68 A1 48 81 EC F0 00 00 00 48 C7 44 24 28 FE FF FF FF "
      "48 89 58 08 48 89 70 18 48 89 78 20 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 37 4C 8B F2 8B 72 08 "
      "40 32 FF 48 8D 4C 24 20 E8",
      0xFCEE30u, 0xFCE320u },

    { "WriteLocalSavedMapText",
      /* (localId, const idLocalSavedMapModel *, text): writes the model as the slot's "metadata" and the text
       * as map.decl. Hooked by modpublish.c (steal 20; the __chkstk call after it stays), so the pattern
       * includes the fixed bytes after the steal. No wildcards. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 20 BE FF FF B8 E0 42 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 45 50 "
      "FE FF FF FF",
      0x11D2DC0u, 0x11D20F0u },
    { "EditorFrame",       /* idSnapEditorLocal's per-frame Think: the first execution point on the main thread
                            * at a frame boundary (editor_frame.c). Editor state id +0x23618, mid-transition
                            * field +0x224dc; 11 insns / 33 bytes, no wildcards, a legal steal. */
      "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC 90 00 00 00 48 C7 45 C7 FE FF FF FF 48 89 58 18",
      0x1182E80u, 0x1181FE0u },
    { "EditorLoadMap",     /* idSnapEditorLocal::LoadMap: swaps the map in place; the idStr id (data at +0x10)
                            * is a 20-hex uppercase save-directory id. Call it only at a frame boundary: a no-op
                            * from the menu, a deadlock from the command-buffer drain. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 89 6C 24 48 48 89 74 24 50 48 8B F2 48 8B D9",
      0x1184F40u, 0x11840A0u },
    { "CursorWorldTraceCall",
      "E8 4E 00 00 00 8B 47 0C 39 47 14 75 08 8B 47 10 39 47 18 74 06 33 C0 48 89 47",
      0x17F38FDu, 0x17F44FDu },
    { "CursorWorldTrace",
      "48 89 5C 24 20 57 48 81 EC 40 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 90 00 00 00 C6 41 01 00",
      0x17F3950u, 0x17F4550u },
    { "CursorWorldMatch",
      "48 85 D2 75 03 32 C0 C3 48 39 51 70 0F 94 C0 C3",
      0x17F3500u, 0x17F4100u },
    { "MenuPump",
      "40 56 41 57 48 81 EC 18 01 00 00",
      0xF91D00u, 0xF91230u },
    { "AddToSelection",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 8B A9 88 00 00 00",
      0x11FAD50u, 0x11F9F70u },
    { "ClearSelection",
      "45 33 D2 44 39 91 88 00 00 00",
      0x11FB540u, 0x11FA7E0u },
    { "WireConnectCreator1", /* void(tool,world,index): output-node source creator. The detour routes
                              * bare targets to native references instead of CSR edges.
                              * MOVSXD RDI,R8D plus world+0x204C8 separates sibling creators. */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 63 F8 48 8B F2 48 8B D9 83 FF FF "
      "0F 84 ?? ?? ?? ?? 48 8B 8A C8 04 02 00 48 8B 81 A0 06 00 00 48 8B 04 F8 F6 80 64 01 00 00 20",
      0x125D680u, 0x125CC70u },
    { "ConnectOutputCreator", /* void(tool,world,index): base-entity source creator.
                               * MOV R9,[RDX+0x204C8] and MOVSXD R10,[RCX+0x10]
                               * distinguish it from the other creator variants. */
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 "
      "4C 8B 8A C8 04 02 00 48 8B EA 4C 63 51 10",
      0x125D830u, 0x125CE20u },
    { "Toast",
      "40 57 48 83 EC 20 48 8B F9 48 8B 89 F0 08 00 00",
      0x1272760u, 0x1271D10u },
    /* Raise through the shell wrapper: it sets screen+0xA8 for input handling.
     * Calling AddDialog directly can display a dialog that ignores keys. */
    { "AddDialogWrapper",
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 8B DA 48 8B F9 48 8B 0D ?? ?? ?? ?? 48 8B 01 33 D2 FF 50 48 90 48 8B D3 48 8B 4F 08 E8 ?? ?? ?? ?? 48 8B 47 18",
      0xFCC6A0u, 0xFCBBE0u },
    /* Hide the active widget before its descriptor callbacks are released.
     * The shell wrapper holds the native lock and updates input visibility. */
    { "ClearDialogWrapper",
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 8B DA 48 8B F9 48 8B 0D ?? ?? ?? ?? 48 8B 01 33 D2 FF 50 48 90 48 8B D3 48 8B 4F 08 E8 ?? ?? ?? ?? 48 8B 07 48 8B CF FF 90 60 02 00 00",
      0xFCC750u, 0xFCBC90u },
    /* Assign text into an already-constructed idStr; do not use its constructor here. */
    { "IdStrAssignCStr",
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B FA",
      0x33A7F0u, 0x33A440u },
    /* Dialog button callbacks report their action ID here; the descriptor
     * does not contain a result byte to poll. */
    { "DialogAction",
      "40 55 56 57 41 56 41 57 48 8D AC 24 50 79 FF FF B8 B0 87 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 38 FE FF FF FF",
      0x1031CB0u, 0x1030F50u },
    { "IdStrCtor",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 05 ?? ?? ?? ?? 48 8B DA 48 89 01 48 8B F9",
      0x33A0F0u, 0x339D40u },
    { "IdStrDtor",
      "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 8B D9 48 8D 05 ?? ?? ?? ?? 48 89 01 48 8B 51 10",
      0x33A320u, 0x339F70u },
    { "EntityDefCtor",
      "48 89 4C 24 08 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 8B D9 E8 ?? ?? ?? ?? 90 48 8D 8B 68 01 00 00",
      0x1245610u, 0x1244C40u },
    { "EntityDefDtor",
      "48 89 5C 24 08 57 48 83 EC 20 48 8D 05 ?? ?? ?? ?? 48 8B F9 48 89 01 48 81 C1 30 01 00 00",
      0x15634D0u, 0x15647B0u },
    { "DeclSourceRebuild",
      "48 85 D2 0F 84 ?? ?? ?? ?? 55 56 57 41 56 41 57 48 81 EC C0 01 00 00",
      0x1564BC0u, 0x1565E90u },
    { "IdStrAssign",
      "40 53 48 83 EC 20 48 8B D9 45 33 C9 48 8D 0D ?? ?? ?? ??",
      0x32B3D0u, 0x32B040u },
    { "Lexer",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F1 41 0F B6 D9",
      0x279C60u, 0x279EB0u },
    { "StructDeserialize",
      "4C 8B DC 57 48 83 EC 70 49 C7 43 C8 FE FF FF FF 49 89 5B 10 49 89 73 18",
      0x34D660u, 0x34CFF0u },
    { "LexCtxCtor",
      "48 89 4C 24 08 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 8B D9 33 C0 "
      "C7 41 10 00 00 05 00 48 89 01 48 89 41 08 C7 41 28 00 00 05 00 48 89 41 18 "
      "48 89 41 20 48 83 C1 30",
      0x2787F0u, 0x278A40u },
    { "ParseNodeCtor",
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 8B D9 89 51 08",
      0x27B6F0u, 0x27B930u },
    { "ParseNodeDtor",
      "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 8B D9 8B 41 08",
      0x27B930u, 0x27BB70u },
    { "BufferCommandText",
      "83 B9 A8 00 02 00 00 41 B8 40 00 00 00",
      0x2974D0u, 0x297730u },
    { "EntityClone",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 81 50 01 00 00",
      0x1202000u, 0x12013D0u },
    { "StructSerialize",
      "4C 8B DC 57 48 81 EC 80 00 00 00 49 C7 43 B8 FE FF FF FF 49 89 5B 10 49 89 73 18",
      0x351900u, 0x351290u },
    { "TreeRenderJson",
      "40 57 48 81 EC E0 00 00 00 48 C7 44 24 28 FE FF FF FF",
      0x27DBB0u, 0x27DE00u },
    /* Language-string injection. */
    { "StridsSortBody",    /* idLangDict radix-sort body (the wrapper JMPs here); detour target */
      "48 89 5C 24 18 55 56 57 48 8D AC 24 10 F8 FF FF",
      0x281D60u, 0x281F50u },
    { "StridsTableLea",    /* idLangDict::GetIndexForId -- carries LEA RCX,[the strids idList global]; the
                            * build-portable anchor decoded to find the string-table descriptor global */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 48 85 D2 74 ?? 80 3A 00",
      0x2815A0u, 0x281790u },
    { "StridsInsert",      /* idList<StridEntry>::Append (32-byte element). Long sig: a near-twin idList::
                            * Append shares the prologue; uniqueness only at the element-copy body (+74B). */
      "48 89 5C 24 08 57 48 83 EC 20 8B 41 0C 48 8B FA 48 8B D9 39 41 08 75 ?? "
      "E8 ?? ?? ?? ?? 84 C0 75 ?? 83 C8 FF 48 8B 5C 24 30 48 83 C4 20 5F C3 "
      "48 63 43 08 3B 43 0C 7D ?? 48 8B C8 8B 07 48 C1 E1 05 48 03 0B 89 01 48 8B 47 08",
      0x2803D0u, 0x2805C0u },
    { "StridsHash",        /* Lowercasing FNV-1a hash used by language-string keys. */
      "48 89 5C 24 08 57 48 83 EC 20 0F B6 01",
      0x280460u, 0x280650u },
    /* Resource-provider vtable anchor. */
    { "ResProviderCtor",   /* Decode LEA RAX,[rip+vtable] from this constructor. Override-open
                            * replaces slot +0xF8 after provider-layout validation. */
      "48 89 4C 24 08 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 8B D9 48 8D 05 ?? ?? ?? ?? 48 89 01 33 FF C7 41 18 00 00 ?? 00 48 89 79 08 48 89 79 10 48 83 C1 30",
      0x2A28C0u, 0x2A2A90u },
    { "IdFileReadString",   /* Native idFile ReadString at +0xE0.
                              * Install directly to retain its engine idStr ABI. */
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 01 48 8B DA",
      0x299850u, 0x299AB0u },
    { "IdFileCompare",      /* Native idFile/idStr comparison at +0xE8.
                              * Its calling convention must not be replaced by a guessed wrapper. */
      "40 53 55 56 57 48 81 EC 98 00 00 00 48 C7 44 24 20 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 88 00 00 00 41 8B E9",
      0x2996D0u, 0x299930u },
    { "IdFileWriteString",   /* Native WriteString at +0xF0; publish only after all three helpers are clean. */
      "40 57 48 83 EC 70 48 C7 44 24 28 FE FF FF FF 48 89 9C 24 88 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 60 48 8B F9 49 8B D0",
      0x29A0B0u, 0x29A310u },
    /* Console and cvar registration. */
    { "Printf",            /* Engine message dispatch; sh_printf supplies message class 1 and va_list. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 40 BA FF FF",
      0x2831E0u, 0x283400u },
    { "CvarRegister",      /* Outer cvar registration initializes engine globals before forwarding
                            * to idCVarSystem::Register. Product flags include type and NOCHEAT. */
      "48 8B C4 48 89 48 08 57 48 83 EC 60 48 C7 40 E8 FE FF FF FF 48 89 58 10 48 89 68 18 "
      "48 89 70 20 41 8B F9",
      0x293870u, 0x293A90u },
    { "CmdSystemLea",      /* Bot-command registrar loads cmdSystem with MOV RCX,[rip+slot] at +6.
                            * Decode MOV as well as LEA; this is a pointer slot, not the object.
                            * The longer body distinguishes its otherwise generic prologue. */
      "40 53 48 83 EC 30 48 8B 0D ?? ?? ?? ?? 4C 8D 0D ?? ?? ?? ?? 33 DB 4C 8D 05 ?? ?? ?? ?? "
      "89 5C 24 28 48 8D 15 ?? ?? ?? ?? 48 89 5C 24 20 48 8B 01 FF 50 20 48 8B 0D ?? ?? ?? ?? "
      "4C 8D 0D ?? ?? ?? ??",
      0x680190u, 0x67F430u },
    /* Reflection lookups. The decl-manager accessor resolves separately from
     * a signed call site in engine_globals_table.gen.h. */
    { "FindTypeInfoByName", /* record *(reflect,name,scope). A caller consumes the return value even
                             * though the decompiler inferred void. Field-layout details live
                             * in typeinfo.c; the large-frame prologue distinguishes this lookup. */
      "40 55 56 57 48 8D AC 24 50 BE FF FF",
      0x34D7A0u, 0x34D130u },
    { "FindEnumByName",     /* enum record *(reflect,name); sh_type uses it after class lookup misses.
                             * Member-array layout is documented beside the reader in typeinfo.c. */
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B D9 48 8B EA 48 8B CA "
      "E8 ?? ?? ?? ?? 23 43 24",
      0x34DBB0u, 0x34D540u },
    { "MapGetter",          /* MapGetter(gameMgr) returns or constructs the live map object. */
      "40 57 48 83 EC 40 48 C7 44 24 30 FE FF FF FF 48 89 5C 24 58 48 8B D9 48 8B B9 B0 A0 29 00",
      0x392D70u, 0x392640u },
    { "MapWriter",          /* MapWriter(map,path) exports v5 maps. The fixed cmp [rcx+0x38],5
                             * anchors the format gate; entity.c validates the destination. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 50 FE FF FF 48 81 EC B0 02 00 00 "
      "48 C7 44 24 30 FE FF FF FF 48 89 9C 24 00 03 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 "
      "48 89 85 A0 01 00 00 48 8B F2 48 8B F9 83 79 38 05",
      0x157B260u, 0x157C2F0u },
    { "SessionDevModeGetter", /* Bool getter for session+0x34C89. Devmode disable replaces its first
                               * three bytes with xor eax,eax; ret. The fixed field offset
                               * refuses incompatible layouts; unpatch restores the signature. */
      "0F B6 81 BB 49 03 00 C3 CC CC CC CC CC CC CC CC",
      0x1596A40u, 0x15979B0u },
    { "RenderLogStub",        /* Render trace sink: mov [rsp+0x20],r9; ret, followed by padding.
                               * Padding distinguishes it from another short stub and supplies
                               * 16 bytes of room. The replacement never calls a trampoline. */
      "4C 89 4C 24 20 C3 CC CC CC CC CC CC",
      0x18807B0u, 0x187E790u },
    /* Optional math overrides replace complete functions; trampolines are unused. */
    { "AlgoMatMul",        /* void(A[16],B[16],out[16]); row-major product.
                            * sh_algo_matmul accumulates in double and stores float. */
      "48 8B C4 48 81 EC E8 00 00 00 0F 10 01 4C 8D 18",
      0x2C5840u, 0x2C58A0u },
    { "AlgoInverse",       /* bool(M[16],out[16]); singular |det|<1.0000000168623835e-16
                            * returns 0 without touching output. The replacement retains this contract. */
      "48 8B C4 48 81 EC 98 01 00 00 0F 10 19 0F 10 41 10",
      0x2C5220u, 0x2C5280u },
    { "AlgoPackRGBA",      /* RGBA8 packing. The engine truncates; the override rounds half-up
                            * in double. A RIP-relative instruction starts at +10, so the
                            * 14-byte stolen window must never be executed as a trampoline. */
      "F3 0F 10 01 41 BA FF 00 00 00 F3 0F 10 0D ?? ?? ?? ??",
      0x277780u, 0x1A59EF0u },
    { "AlgoCurveEval",     /* float(curve,t,mode); count@+0x20C, times@+0x0C, values@+0x10C.
                            * The replacement supports linear/hold and Catmull-Rom modes.
                            * Only linear interpolation applies the small-value zero flush. */
      "48 89 5C 24 10 56 48 83 EC 40 8B 81 0C 02 00 00",
      0x284410u, 0x284600u },
    /* Model-builder and render-debug dependencies. Revalidate signatures and
     * separate object-layout constants when porting to another build. */
    { "Md6Ctor",           /* idMd6Builder constructor, called first. The distinctive
                            * [self+0x38]=-1 store separates otherwise similar constructors. */
      "48 89 4C 24 08 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 8B D9 "
      "E8 ?? ?? ?? ?? 90 48 8D 05 ?? ?? ?? ?? 48 89 03 48 C7 43 38 FF FF FF FF",
      0x199E3B0u, 0x1992CE0u },
    { "Md6SetOutput",      /* void(md6,output idStr). Copies output after input/options setup.
                            * Function discovery may require inspecting raw prologue bytes. */
      "40 57 48 81 EC D0 01 00 00 48 C7 44 24 20 FE FF FF FF 48 89 9C 24 F0 01 00 00 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 C0 01 00 00 48 8B DA 48 8B F9 48 8D 4C 24 60",
      0x199EF90u, 0x19937E0u },
    { "Md6Build",          /* Final void(md6) operation compiles and releases the builder; do not
                            * treat its destructor-shaped body as a separate post-build cleanup. */
      "40 57 48 83 EC 50 48 C7 44 24 40 FE FF FF FF 48 89 5C 24 60 48 89 6C 24 68 "
      "48 89 74 24 70 48 8B D9 48 8D 05 ?? ?? ?? ?? 48 89 01 33 ED 8B F5",
      0x199E9C0u, 0x19932F0u },
    { "DefaultIdStrCtor",  /* Construct an empty idStr: data=self+0x1C, len=0, capacity=0x80000014.
                            * Distinct from IdStrCtor, which constructs from a C string. */
      "40 53 48 83 EC 20 48 8D 05 ?? ?? ?? ?? 48 8B D9 48 89 01 E8 ?? ?? ?? ?? "
      "48 8D 43 1C C7 43 18 14 00 00 80 48 89 43 10 C7 43 08 00 00 00 00 C6 00 00",
      0x33A240u, 0x339E90u },
    { "BModelBuilder",     /* BModelBuilder(out208,input,output,options idStr). Arg1 is a
                            * 0xD0 result buffer filled with 0x01; arg4 is a constructed idStr.
                            * Recheck the caller and builder argument reads when porting. */
      "40 53 55 56 57 48 81 EC 28 01 00 00 48 C7 44 24 30 FE FF FF FF 48 8B 05 ?? ?? ?? ?? "
      "48 33 C4 48 89 84 24 10 01 00 00 49 8B F1 49 8B E8 48 8B FA 48 8B D9",
      0x18A83C0u, 0x189E880u },
    { "RenderWorldGetter", /* Render-world registration window with LEA RCX,[rip+slot] at +6: decode, then
                            * dereference; not an object accessor. Consumer offsets are in commands.c. */
      "89 B3 A8 02 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? "
      "48 85 C9 74 12 66 C7",
      0x1240438u, 0x123FA68u },
    { "SwfTextOnKeyCall",   /* void*(self,retbuf,thisObject,parms): SWF text-field onKey::Call; TextField+0xC0
                             * gives its instance, parms holds scancode/isDown. Re-find via the RTTI
                             * onKey/onChar classes and differing vtable slot 10. */
      "40 55 56 57 41 56 41 57 48 81 EC D0 00 00 00 48 C7 44 24 28 FE FF FF FF "
      "48 89 9C 24 00 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 C0 00 00 00 "
      "49 8B F9 49 8B E8 4C 8B F2 45 33 FF",
      0x17505E0u, 0x17517C0u },
    { "IdStrAssignFromStr", /* Assign one idStr to another, growing destination as needed.
                             * src length/data are +8/+0x10; zero flags decline buffer stealing.
                             * Do not confuse this with IdStrAssign, the interned-name helper. */
      "48 89 74 24 18 57 48 83 EC 40 48 8B F2 48 8B F9 8B 49 18 8B D1 C1 EA 1F 80 E2 01 74 ?? "
      "44 8B 46 18 41 8B C0",
      0x33A380u, 0x339FD0u },
    { "PrefabCtor",         /* idSnapEntityPrefab *(self): initializes fields without freeing prior contents,
                             * then constructs the tail at +0x120; reinitializing can abandon dangling staging
                             * pointers without double-freeing. */
      "4C 8B DC 49 89 4B 08 53 48 83 EC 30 49 C7 43 E8 FE FF FF FF 48 8B D9",
      0x11AC8D0u, 0x11AB9E0u },
    { "PrefabPopulate",     /* char(prefab,editor,status*). Build from current selection.
                             * Re-find through the "Failed to create prefab" error strings. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 40 F7 FF FF "
      "48 81 EC C0 09 00 00 48 C7 85 10 01 00 00 FE FF FF FF 48 89 9C 24 18 0A 00 00",
      0x11ADB30u, 0x11ACD30u },
    { "PrefabGrabFrame",    /* void(editor,body,frame[12],grabDistance*): PrefabPopulate's grab frame; clips the
                             * view-centre line (editor+0x170) against the hovered body's box (+0x2C4) and
                             * copies the body axis +0x294. */
      "40 55 53 56 57 41 56 48 8D 6C 24 C9 48 81 EC D0 00 00 00 0F 29 B4 24 C0 00 00 00 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 17 F2 0F 10 81 70 01 00 00 48 8B FA "
      "8B 81 78 01 00 00 48 8D 55 AF 48 81 C1 7C 01 00 00",
      0x12164D0u, 0x1215920u },
    { "EventDispatchBase",  /* base event dispatcher every entity class chains into (idEventArg *(this, ret, ev,
                             * args)); switches on ev+0x34 minus 0x18. The first 21 bytes are
                             * position-independent. */
      "40 55 53 56 57 41 56 41 57 48 8D 6C 24 D1 48 81 EC A8 00 00 00 48 C7 45 DF FE FF FF FF "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 17 49 8B F9 4D 8B F0 48 8B DA 48 8B F1 45 33 FF "
      "44 89 7D DB 4C 8B 11 49 8B D0 41 FF 52 40 84 C0 74 18 4C 8B 16 4C 8B CF 4D 8B C6 48 8B D3 "
      "48 8B CE 41 FF 52 38 E9 D1 0D 00 00 41 8B 46 34 83 C0 E8 3D 2D 01 00 00 0F 87 AE 0D 00 00",
      0x14A5950u, 0x14A5AF0u },
    { "MemLocalGet",       /* idMemLocal *(void). Resolve the accessor rather than computing the
                             * singleton address. Many magic-static getters resemble this;
                             * frame size, MOV R8D,4, and GS TLS load distinguish the pattern. */
      "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 8B 0D ?? ?? ?? ?? "
      "65 48 8B 04 25 58 00 00 00 41 B8 04 00 00 00 48 8B 14 C8 48 8D 1D ?? ?? ?? ??",
      0x31D4A0u, 0x31D020u },
    { "MemLocalPushHeap",  /* void(self,heapId): pushes the 32-entry scope stack at +0x44 (depth +0xC4).
                            * Main-thread-only, since heap -1 allocation consults this gate; PushHeap(0) selects
                            * the process heap so clipboard data survives map teardown. */
      "48 89 5C 24 08 57 48 83 EC 20 8B FA 48 8B D9 E8 ?? ?? ?? ?? 84 C0 74 16 "
      "48 63 83 C4 00 00 00 83 F8 20 7D 15 89 7C 83 44",
      0x3217A0u, 0x3213E0u },
    { "MemLocalPopHeap",   /* void(self). Pop the main-thread heap scope; underflow is fatal.
                             * Balance successful pushes with __finally across every exit.
                             * SUB [self+0xC4],1 followed by JS identifies the underflow path. */
      "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 84 C0 74 09 83 AB C4 00 00 00 01 78",
      0x321770u, 0x3213B0u },
    { "PasteInstantiate",   /* void(prefab,editor): instantiates staged entities and remaps references; the
                             * selection must be empty or the paste is miswired. The native idle action 0x5C
                             * calls it, then EnterAddPrefabGrab. */
      "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 A8 F7 FF FF "
      "48 81 EC 20 09 00 00 48 C7 45 E0 FE FF FF FF 48 89 58 18",
      0x11AF070u, 0x11AE270u },
    { "EnterAddPrefabGrab",  /* void(mode): enters add-prefab manipulation: mode+0x2D0 clears Duplicate (0x04)
                              * and sets Add Prefab (0x08), +0x2D1 |= 1 restores selection, +0x1AC=4 enters
                              * manipulation, +0xBB8 requests redraw. */
      "80 A1 D0 02 00 00 FB 80 89 D0 02 00 00 08 80 89 D1 02 00 00 01 "
      "C7 81 AC 01 00 00 04 00 00 00 C6 81 B8 0B 00 00 01 C3",
      0x1254B80u, 0x12541A0u },
    { "SoundWorldLea",      /* Sound-system update reads the sound-world slot with MOV RBX,[rip+disp32].
                             * The shared decoder accepts RAX/RCX only; soundpreview uses its
                             * any-register decoder. Profile color 0xFF00FF00 anchors the body. */
      "40 53 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 48 85 DB 74 1E 48 8D 15 ?? ?? ?? ?? B9 00 FF 00 FF",
      0x16890E0u, 0x168A200u },
    { "SoundPreview",       /* void*(world,outHandle,name), sound-world vtable +0x30: editor audition; stop the
                             * previous handle first. An empty name clears preview state; find-or-create can
                             * fatal on invalid decls, so validate names via the asset index. */
      "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 41 54 41 56 41 57 48 83 EC 50 "
      "4C 8B E1 4D 8B F0 49 8B C8 4C 8B FA E8 ?? ?? ?? ?? 33 F6 8B E8 39 35 ?? ?? ?? ?? 7E 5E",
      0x185EDD0u, 0x18600C0u },
    { "Mega2PageDecode",    /* void(header16,payload,NULL,out): megatexture page decode into five 128x128 RGBA
                             * planes 0x10000 apart (plane 0 albedo). Preclear all 0x50000 output bytes and
                             * zero-fill 0x40000 bytes after payload, which the decoder reads past. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 30 01 00 00 48 8D 6C 24 40 "
      "48 C7 45 10 FE FF FF FF 48 89 9D 40 01 00 00 48 8B 05 ?? ?? ?? ??",
      0x1A4BC80u, 0x1A64C70u },
    /* Mod virtual-texture boards (modvt.c) and the sh_vt diagnostic. */
    { "VtSetSource",        /* idVirtualTexture::SetSource(rec, name, path, flavor, type, direct, reader) -> bool.
                             * Its head calls the VT-system flush with LEA RCX,[sys] and then Release(rec). */
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 ?? BE FF FF B8 ?? 42 00 00 E8 ?? ?? ?? ?? "
      "48 2B E0 48 C7 45 ?? FE FF FF FF 48 8B 05 ?? ?? ?? ??",
      0x185AC30u, 0x185BC90u },
    { "VtForMaterial",      /* idVirtualTextureSystem::VirtualTextureForMaterial(sys, material) -> record.
                             * MOV RAX,[R13+table+8] returns record 1 for "_vmtr". */
      "41 ?? 41 ?? 48 81 EC 88 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 50 01 00 00 "
      "4C 8B ?? E0 00 00 00 4C 8B E9 48 89 54 24 40 4D 85 ??",
      0x17E8230u, 0x17E9100u },
    { "VtMaterialBind",     /* void(parms, record): a material's virtual-texture parameters from its record.
                             * Called by the material parse and VtMaterialRebind; modvt.c detours it. CALL
                             * feedback at +0x4E, CALL vec4 set at +0x66, then the texture setter. */
      "48 89 74 24 20 57 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 40 83 3D ?? ?? ?? ?? 00 "
      "48 8B FA 48 8B F1 0F 85 92 01 00 00 48 83 BA D8 03 00 00 00 0F 84 84 01 00 00 48 89 5C 24 70 "
      "48 8D 54 24 20 48 8B 1D ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ?? 4C 8D 44 24 30 48 8B D3 48 8B CE "
      "0F 10 00 0F 11 44 24 30 E8",
      0x16CCCF0u, 0x16CD9A0u },
    { "VtMaterialRebind",   /* void(material): VirtualTextureForMaterial, then VtMaterialBind (its
                             * successor, CALL +0x16) and the parameter-block copy (tail JMP). */
      "40 53 48 83 EC 20 48 83 B9 E0 00 00 00 00 48 8B D9 74 54 48 8B D1 48 8D 0D ?? ?? ?? ?? "
      "E8 ?? ?? ?? ?? 48 85 C0 74 40 48 83 B8 D0 02 00 00 00 74 36 8B 88 C0 02 00 00 89 8B D8 00 00 00 "
      "8B 08 89 8B DC 00 00 00 83 3D ?? ?? ?? ?? 00 75 19 48 8D 4B 70 48 8B D0 E8 16 00 00 00 "
      "48 8B CB 48 83 C4 20 5B E9",
      0x16CCC80u, 0x16CD930u },
    { "VtViewPageTable",    /* site in the per-view parameter setter: MOV R8,[record 1 + 0x3E8];
                             * MOV RCX,R15; MOV RDX,[vmtrPageTableMap handle]; CALL set texture. */
      "4C 8B 05 ?? ?? ?? ?? 49 8B CF 48 8B 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8B 83 E0 00 00 00 49 8B CF",
      0x17B4578u, 0x17B5808u },
    { "VtViewFeedback",     /* site in the same setter: MOV RBX,[vmtrFeedbackFloat handle];
                             * LEA RCX,[record 1]; CALL the record's feedback word. */
      "48 8B 1D ?? ?? ?? ?? 48 8D 95 E0 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8B C0 48 8B D3 49 8B CF E8",
      0x17B4643u, 0x17B58D3u },
    { "JobsWaitAll",        /* void(jobManager): idParallelJobManagerLocal waits for every job list;
                             * LEA RCX,[jobManager] at +0x2E. The engine calls it before releasing
                             * records at a map unload. */
      "40 53 48 83 EC 20 33 DB 48 89 7C 24 38 48 8B F9 39 99 20 2C 00 00 7E 35 48 89 74 24 30 8B F3 90 "
      "48 8B 87 18 2C 00 00 48 8B 0C 06 0F B7 11 48 8D 0D ?? ?? ?? ?? E8",
      0x31BF50u, 0x31BAE0u },
    { "VtFrameCall",        /* site in idRenderSystemLocal's EndFrame: MOVZX R8D,BPL; CALL [RAX+0x80] (sync the
                             * render thread); LEA RCX,[VT system]; CALL the VT frame update; INC [RBX+0x10].
                             * modvt.c detours the update it calls. */
      "44 0F B6 C5 FF 90 80 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? FF 43 10",
      0x1558A79u, 0x1559E29u },
    { "VtFrameFeedback",    /* The ordinary feedback pass starts its cursor at zero and reads the completed frame. */
      "4C 8D 44 24 60 45 33 C9 89 7C 24 60 48 8B CB 40 88 7C 24 20 48 8B 94 D3 ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 ED",
      0x17E35DDu, 0x17E447Du },
    { "VmtrFindOrCreate",   /* idVirtualMaterialManager::FindOrCreate(mgr, material) -> vmtr row or NULL.
                             * Hashes material->name in stock _vmtr.vmtr; logs "Cannot create new vmtr for %s
                             * on the console, operation unsupported" on miss. 16-byte PI prologue on VK & GL. */
      "40 55 57 48 83 EC 28 48 8B EA 48 8B F9 48 85 D2",
      0x1940040u, 0x1934A00u },
    { "VtCoarseCells",      /* The lock pass's record provider walks occupied cells from the coarsest mip. */
      "4C 8B DC 56 41 54 41 55 41 57 48 81 EC 98 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 78 45 33 ED "
      "89 54 24 40 45 8B E5 41 8B C0 4D 8B F9 89 44 24 48 48 8B F1 4C 39 A1 E8 02 00 00", 0x1859850u, 0x185A8B0u },
    { "PrefabDtor",         /* void(prefab). Destroy temporary storage after selection serialization. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 8B F9 "
      "48 81 C1 20 01 00 00 E8 ?? ?? ?? ?? 90 48 8D 8F F0 00 00 00",
      0x117DC40u, 0x117CCC0u },
    { "EntityDeshare",      /* void*(entitySlot). Make the shared 0x6F8 block unique before editing.
                             * Refcount==1 and the allocation size distinguish this helper. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 8B F9 "
      "48 8B 01 83 38 01 74 3C B9 F8 06 00 00 E8 ?? ?? ?? ?? 48 8B D8",
      0x118C2C0u, 0x118B420u },
    /* Portable function identities checked on both renderers. Generic/short leaves
     * such as decl-manager access, list growth, and visibility resolve through
     * signed call sites in engine_globals_table.gen.h instead. */
    { "MaterialHeight",     /* uint(material [rcx]) -- the declared image height. Byte-identical to
                             * MaterialWidth except the final stack slot (0x60 vs 0x68), which is
                             * exactly what separates them; both are file-wide unique. */
      "40 53 48 83 EC 50 F6 41 68 20 BB 01 00 00 00 89 5C 24 60 74 24 4C 8D 44 24 60",
      0x16C8EA0u, 0x16C9B80u },
    { "MaterialWidth",      /* uint(material [rcx]) -- see MaterialHeight. */
      "40 53 48 83 EC 50 F6 41 68 20 BB 01 00 00 00 89 5C 24 60 74 24 4C 8D 44 24 68",
      0x16C90A0u, 0x16C9D80u },
    { "DeclPureFind",       /* the pure decl lookup the typeinfo probes call -- decl *(ctx [rcx],
                             * name [rdx]). Distinct from DeclFind, which is the registry
                             * form. */
      "40 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 50 48 89 74 24 58 "
      "48 8B DA 48 8B F1",
      0x1572A80u, 0x1573C10u },
    { "SerializedEntityIndexWrite", /* Swap-removal's moved-entity index write; the
                             * following count decrement and state reset identify this site. */
      "89 A8 64 0B 00 00 8B 97 70 A0 49 00 FF CA E8 ?? ?? ?? ?? "
      "33 D2 C7 86 64 0B 00 00 FF FF FF FF 48 8B CE E8 ?? ?? ?? ??",
      0x3C9011u, 0x3C89B1u },
    { "EventLink",          /* Event-link routine guarded by the fault shield. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 89 6C 24 50 "
      "48 89 74 24 58 48 8B F2 48 8B E9",
      0xB44C20u, 0xB44210u },
    { "InteractableSpawn",  /* Interactable Spawn, reached through a vtable. Its frame setup
                             * distinguishes the function. */
      "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D A8 98 FE FF FF 48 81 EC 40 02 00 00 "
      "48 C7 45 80 FE FF FF FF 48 89 58 10 48 89 70 18 48 89 78 20 0F 29 70 C8 "
      "0F 29 78 B8 44 0F 29 40 A8 48 8B 05 ?? ?? ?? ??",
      0x921AC0u, 0x920BD0u },
    { "FxSetAnimatorModel", /* idFXManager tag model binding, after the entity changes its render model. */
      "40 57 48 83 EC 30 48 8B F9 48 89 51 28 48 8B 49 18",
      0x16EBFC0u, 0x16EC940u },
    { "WaveblastSelectActor", /* Switch the manager's cached attacker and save the previous record. */
      "40 53 41 56 48 83 EC 28 4C 8B F2 48 8B D9 48 39 91 50 60 00 00",
      0x5B1090u, 0x5B01B0u },
    { "WaveblastShutdown", /* Drain waves and flares, then free the attacker's records. */
      "48 89 5C 24 18 48 89 7C 24 20 41 56 48 83 EC 20 8B 79 20",
      0x5B15F0u, 0x5B0710u },
    { "StaticModelUpdate",  /* idRenderModelStatic vtable +0x78: refreshes a static render model's copy of its
                             * backing model's surfaces; the counter compare (+0x3E2) and list LEA (+0x3FA) are
                             * checked at install (static_model_guard.c). Same bytes on both renderers. */
      "40 57 48 81 EC 10 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 78 "
      "48 83 B9 90 0E 00 00 00 48 8B F9 75 07 32 C0 E9 14 07 00 00 "
      "48 89 9C 24 28 01 00 00 8B 99 00 0B 00 00 83 EB 01",
      0x15DD990u, 0x15DEA40u },
    { "StaticModelIncRef",  /* idStaticModel IncReferenceCount: a refcounted model with no surfaces and a
                             * declared count reloads them through its vtable +0x40 load, then counts.
                             * Detoured over its 15-byte head (static_model_guard.c). */
      "40 53 48 83 EC 60 48 C7 44 24 20 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 58 "
      "48 8B D9 80 79 68 00 74 4F 83 79 78 00 75 46 83 79 6C 00 7E 40 48 8B 0D ?? ?? ?? ?? "
      "48 8B 01 33 D2 FF 50 48",
      0x17AD640u, 0x17AEA00u },
    { "DeclResourceProbe",  /* Decl existence probe at vtable +0x78; validate the method by signature. */
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 78 FF FF FF "
      "48 81 EC 88 01 00 00 48 C7 44 24 30 FE FF FF FF",
      0x1695FE0u, 0x1696E60u },
    { "ResourceLookup",     /* idResourceList find: resource*(list, name, quiet), the find-only lookup
                             * ResourceMaterialize asks first. VK 0x1571D50, GL 0x1572EE0; detoured over its
                             * 19-byte head to record what a kept mod pass looks up. */
      "40 55 56 57 48 8D AC 24 60 FE FF FF 48 81 EC A0 02 00 00 48 C7 44 24 28 FE FF FF FF "
      "48 89 9C 24 D0 02 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 90 01 00 00 48 8B F2 "
      "48 8B F9 48 89 4C 24 20 48 8D 4D 60 E8 ?? ?? ?? ?? 90 C6 85 90 00 00 00 00",
      0x1571D50u, 0x1572EE0u },
    { "ResourceExcluded", /* Native resource-name blacklist, build 13954591. */
      "40 57 48 83 EC 20 83 3D ?? ?? ?? ?? 00 48 8B F9 75 08 32 C0 48 83 C4 20 5F C3 48 85 FF 74 F3 41 B8 01 00 00 00", 0x395150u, 0x3949C0u },
    { "ImageExcluded",    /* Native image-name blacklist, build 13954591. */
      "40 57 48 83 EC 20 83 3D ?? ?? ?? ?? 00 48 8B F9 75 08 32 C0 48 83 C4 20 5F C3 48 85 FF 74 F3 41 B8 05 00 00 00", 0x394FC0u, 0x394830u },
    { "ResourceMaterialize", /* idResourceList find-or-load: resource*(list, name, makeDefault, quiet); VK
                              * 0x1572660, GL 0x15737F0. Asks ResourceLookup, loads via ResourceGenericLoad
                              * (+0x249); called, not detoured. */
      "41 54 41 56 41 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 58 48 89 74 24 60 "
      "48 89 7C 24 68 45 0F B6 F9 45 0F B6 E0 4C 8B F2 48 8B F1 48 8B 49 08 48 85 C9 75 0D 48 8D 0D",
      0x1572660u, 0x15737F0u },
    /* Native module properties and XYZ inspector; each is unique in both renderer images. */
    { "GridModuleProperties",
      "40 55 56 57 41 56 41 57 48 8D AC 24 70 C0 FF FF B8 90 40 00 00 E8 ?? ?? ?? ?? "
      "48 2B E0 48 C7 44 24 60 FE FF FF FF 48 89 9C 24 C8 40 00 00 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 80 3F 00 00 49 8B F1 4D 8B F0 8B FA 48 8B D9", 0x1283FD0u, 0x1283620u },
    { "GridPropertyChanged",
      "48 85 D2 0F 84 ?? ?? ?? ?? 48 8B C4 55 56 57 48 8D 68 A1 "
      "48 81 EC A0 00 00 00 48 C7 45 F7 FE FF FF FF", 0x1282450u, 0x1281AA0u },
    { "GridAddVec3",
      "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 B8 48 81 EC 10 01 00 00 "
      "48 C7 45 90 FE FF FF FF 48 89 58 20 0F 29 70 B8 0F 29 78 A8", 0x127F6E0u, 0x127EC90u },
    { "GridSetVec3",
      "40 53 B8 80 40 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 30 FE FF FF FF "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 70 40 00 00 48 8B D9 8B 02 89 81 00 01 00 00", 0x12A8610u, 0x12A7CF0u },
    /* Native palette lookup and one-module loader. */
    { "GridFindModule",
      "4C 8B DC 49 89 5B 18 49 89 53 10 57 48 83 EC 40 48 63 41 18 4D 8D 4B 08 "
      "4C 8B 51 10 4D 8D 43 10 48 69 F8 98 00 00 00", 0x1212D20u, 0x1212170u },
    { "GridHasModule", /* separate reload membership probe. */
      "48 89 54 24 10 48 83 EC 48 48 8D 05 ?? ?? ?? ?? 48 89 44 24 30 4C 8D 4C 24 50 48 63 41 18", 0x12128E0u, 0x1211D30u },
    { "GridPortalSnap",
      "40 55 53 57 41 54 41 55 41 57 48 8D 6C 24 D1 48 81 EC B8 00 00 00 45 33 FF 44 0F 29 4C 24 70 45 0F B6 E1", 0x12055B0u, 0x12049B0u },
    { "GridPortalAlign",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 83 EC 60 4C 8B F9 4D 63 E0 48 8B 09 4C 8B EA", 0x11FC6C0u, 0x11FB960u },
    { "GridQuantizeOrigin",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 0F 29 74 24 30 48 8B EA 0F 29 7C 24 20", 0x1175BB0u, 0x1174B40u },
    { "GridConfirmOrigins", /* add/move/duplicate release. */
      "40 55 56 41 57 48 83 EC 40 45 33 FF 0F 29 74 24 30 0F 28 F1 48 8B F1 41 8B EF 44 39 79 70 0F 8E ?? ?? ?? ?? 48 89 5C 24 60", 0x11FD290u, 0x11FC5A0u },
    { "GridPortalBounds",
      "40 53 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 38 48 8B DA 48 8B 11 4C 8B 0A", 0x11B39A0u, 0x11B2D80u },
    { "GridPortalDirection",
      "48 8B 01 4C 8B C9 4C 8B 00 48 63 C2 48 6B D0 1C 49 8B 80 E8 00 00 00", 0x11B3A90u, 0x11B2E70u },
    { "GridLoadModule",
      "40 55 56 57 41 56 41 57 48 81 EC 60 01 00 00 48 C7 44 24 40 FE FF FF FF "
      "48 89 9C 24 98 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 50 01 00 00 "
      "49 8B E9 49 8B F0 48 8B FA 4C 8B F9 48 8B 9C 24 B0 01 00 00", 0x12132F0u, 0x1212700u },
    /* Replace one compiled instance and recompute native portal connections. */
    { "GridReplaceInstance",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 81 68 07 00 00 "
      "48 8B F9 48 63 DA 48 81 C1 E0 05 00 00", 0x11F4F60u, 0x11F4180u },
    { "GridReconnectPortals",
      "4C 8B DC 41 56 48 81 EC 80 00 00 00 49 C7 43 B0 FE FF FF FF 49 89 5B 10 "
      "49 89 73 18 49 89 7B 20 0F 29 74 24 70 0F 29 7C 24 60", 0x11F95D0u, 0x11F87F0u },
    /* Native collision resources cached by a module wrapper. */
    { "GridBuildModuleCollision",
      "40 55 56 57 41 56 41 57 48 83 EC 70 48 C7 44 24 20 FE FF FF FF 48 89 9C 24 B8 00 00 00 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 60 49 63 E8 4C 8B FA", 0x11EE530u, 0x11ED860u },
    /* Native COW edit, local transform setter and bounds transform. */
    { "GridEditEntity",
      "48 8B 01 44 8B D2 44 8B CA 41 83 E2 3F 49 C1 E9 06 4C 8B 80 D0 06 00 00 48 63 D2 4B 8B 04 C8 4C 0F AB D0", 0x11FBDC0u, 0x11FB060u },
    { "GridSetEntityTransform",
      "8B 02 89 81 88 02 00 00 8B 42 04 89 81 8C 02 00 00 8B 42 08 89 81 90 02 00 00 8B 42 0C 89 81 94 02 00 00", 0x11A4910u, 0x11A3B30u },
    { "GridWorldBounds",
      "48 8B C4 48 89 58 18 57 48 81 EC A0 00 00 00 0F 29 70 E8 0F 29 78 D8 48 8B 05 ?? ?? ?? ?? "
      "48 33 C4 48 89 44 24 70 F2 0F 10 41 0C 49 8B F8 8B 41 14 48 8B DA 44 8B 41 18", 0x11B3EC0u, 0x11B32A0u },
    /* Native Blueprint Grid Room properties entry. */
    { "GridBlueprintUpdate",
      "40 53 55 57 48 83 EC 20 F6 41 10 10 49 8B D8 48 8B FA 48 8B E9 75", 0x126D910u, 0x126CF00u },
    { "GridBlueprintHelp",
      "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 48 8D BA 90 09 02 00 48 8B EA 48 8B F1 48 8D 9A A8 11 02 00", 0x126D550u, 0x126CB40u },
    { "GridSetEditorState",
      "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9 8B 91 18 36 02 00 E8 ?? ?? ?? ?? 48 8B D7 48 8B C8 4C 8B 00 41 FF 50 10", 0x1189580u, 0x11886E0u },
    { "GridInputPressed",
      "48 89 5C 24 08 57 48 83 EC 20 48 63 C2 48 8B D9 48 6B F8 38 48 8D 05 ?? ?? ?? ?? 48 03 F8 44 0F B6 4F 02 44 0F B6 47 01 0F B6 17 E8 ?? ?? ?? ?? 84 C0 74 36 48 63 47 04 48 3B 83 80 00 00 00", 0x118CB30u, 0x118BC90u },
    { "GridAddActionHelp",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 80 39 00 48 8D 59 30 41 8B F0 8B FA 74 7B 44 8B 43", 0x11B13B0u, 0x11B0770u },
    { "GridPropertiesBlocked",
      "4C 8B 01 44 8B CA 4D 85 C0 74 3C 48 63 49 08 41 8B 40 70 3B C8 75 1D 85 C0 7E 17 8D 41 FF 48 63 C8 49 8B 40 68 48 6B D1 78 44 85 4C 02 08 0F 94 C0 C3 3B C8 7D 11 49 8B 40 68 48 6B C9 78", 0x120B230u, 0x120A630u },
    { "GridEntityTree",
      "40 53 48 83 EC 30 4C 8B 81 50 01 00 00 48 8B DA", 0x119FDD0u, 0x119F000u },
    /* Every undoable editor action ends here: it stores the action's label in the map object and pushes the
     * undo snapshot. */
    { "EditorCommitEdit",
      "40 53 48 83 EC 20 48 8B D9 48 8B 89 C8 04 02 00 48 83 C1 18 E8 ?? ?? ?? ?? "
      "48 8D 4B 10 48 8B D3 E8 ?? ?? ?? ?? 48 8B 03 BA 01 00 00 00 48 8B CB "
      "48 83 C4 20 5B 48 FF A0 60 01 00 00", 0x1183D60u, 0x1182EC0u },
    /* EntityMode's Selection substate (idSnapEntityMode_Selection), used by editor_delete.c to run the native
     * Delete Selection. The action's hover-clear callee is decoded from its call site because that helper has a
     * byte-identical twin. */
    { "SelectionDeleteAction", /* Prologue through the
                                * capability test movzx eax,[rcx+0x58]; test al,2. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC D0 00 00 00 "
      "48 C7 45 AF FE FF FF FF 48 89 9C 24 28 01 00 00 48 8B 05 ?? ?? ?? ?? "
      "48 33 C4 48 89 45 17 4D 8B E8 48 89 55 9F 48 89 4D A7 0F B6 41 58 A8 02 "
      "0F 84 ?? ?? ?? ??", 0x12657B0u, 0x1264DA0u },
    { "SelectionCapabilities", /* Rebuilds the capability bits over
                                * the selection plus the hovered entity: and byte [rcx+0x59],0xFE;
                                * and byte [rcx+0x58],0x16; movsxd rsi,[rcx+0x2c]. */
      "40 55 53 48 8B EC 48 83 EC 48 80 61 59 FE 48 8B D9 80 61 58 16 "
      "49 8B 88 D0 04 02 00 48 89 74 24 60 48 89 7C 24 68 49 8B F8 "
      "4C 89 74 24 78 45 32 F6 48 63 71 2C 83 FE FF 0F 84 ?? ?? ?? ?? "
      "4C 89 64 24 70 8B D6 4C 89 7C 24 40", 0x1266D60u, 0x1266350u },
    { "GridApplyEntityTree",
      "48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B F9 48 8B F2", 0x11A49F0u, 0x11A3C10u },
    /* Re-applies an entity's type-info tree: GridEntityTree (call +0x17), GridApplyEntityTree (call +0x25),
     * then the tree destructor (call +0x38) and sized delete 0x48 (call +0x45); grid_room_native.c takes the
     * destructor and delete from here. */
    { "GridReapplyEntityTree",
      "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 8B D9 48 8D 54 24 48 E8 ?? ?? ?? ?? 90 "
      "48 8B 54 24 48 48 8B CB E8 ?? ?? ?? ?? 90 48 8B 5C 24 48 48 85 DB 74 15 48 8B CB E8 ?? ?? ?? ?? "
      "BA 48 00 00 00 48 8B CB E8 ?? ?? ?? ?? 48 83 C4 30 5B C3", 0x11A5000u, 0x11A4220u },
    { "GridReadEntityProperties",
      "48 8B C4 55 57 41 56 48 8D A8 48 FF FF FF 48 81 EC A0 01 00 00 48 C7 45 "
      "C8 FE FF FF FF 48 89 58 18 48 89 70 20 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 "
      "89 85 90 00 00 00 48 8B FA 48 8B D9 48 8B 01 F6 80 CD 03 00 00 01", 0x11A0ED0u, 0x11A0100u },
    { "GridTreeSetVec3",
      "40 53 55 56 57 41 54 41 56 41 57 B8 30 80 00 00 E8 ?? ?? ?? ?? 48 2B E0 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 20 80 00 00 40 32 ED 4D 8B E1 "
      "33 DB 4D 8B F8 4C 8B F2 48 8B F1 BF 78 00 00 00 44 8B CF 48 8D 15 ?? ?? "
      "?? ?? 4D 8B C6 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B 16 4C 8B C0 48 8B CE "
      "E8 ?? ?? ?? ?? 48 85 C0 75 ?? 44 8B CF 48 8D 15 ?? ?? ?? ?? 4D 8B C6 48 "
      "8D 8C 24 20 40 00 00 E8 ?? ?? ?? ?? 4D 8B C4 48 8B D0 48 8B CE E8 ?? ?? "
      "?? ?? 48 85 C0 74 ?? F3 41 0F 10 0C 9F 4C 8D 80 90 00 00 00 48 8B CE E8 "
      "?? ?? ?? ?? 40 B5 01 FF C7 48 FF C3 48 83 FB 03 7C ?? 40 0F B6 C5", 0x3580C0u, 0x357A50u },
    { "GridTreeSetFloat",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B FA 0F 29 74 24 20 4C "
      "8B C2 49 8B F1 48 8B 11 0F 28 F2 48 8B D9 E8 ?? ?? ?? ?? 48 85 C0 75 ?? "
      "4C 8B C6 48 8B D7 48 8B CB E8 ?? ?? ?? ?? 48 85 C0 74 ?? 4C 8D 80 90 00 "
      "00 00 0F 28 CE 48 8B CB E8 ?? ?? ?? ?? B0 01 48 8B 5C 24 40 48 8B 74 24 "
      "48", 0x357800u, 0x357190u },
    { "GridTreeSetString",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 "
      "EC 20 49 8B F8 48 8B EA", 0x357E50u, 0x3577E0u },
    { "GridReadRenderModel",
      "40 55 57 41 54 41 56 41 57 48 8D AC 24 E0 BF FF FF B8 20 41 00 00 E8 ?? "
      "?? ?? 00 48 2B E0 48 C7 44 24 48 FE", 0x11A2280u, 0x11A14B0u },
    { "StartMenuBind",
      "48 89 5C 24 20 55 48 83 EC 20 48 8B E9 48 89 7C 24 38 48 8B 89 C8 01 00 00 4C 89 74 24 40 4C 8B F2 48 8B 01 FF 50 18 33 DB 41 39 5E 08 7E 29 33 FF", 0x1290560u, 0x128FBB0u },
    { "StartMenuAction",
      "40 55 56 57 48 8D AC 24 20 FF FF FF 48 81 EC E0 01 00 00 48 C7 44 24 30 FE FF FF FF 48 89 9C 24 10 02 00 00", 0x1194430u, 0x1193660u },
    { "StartMenuThink",
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 80 79 2D 00 48 8B FA 0F B6 B2 ED 00 00 00 48 8B D9 75 05 40 84 F6 74 09 E8 ?? ?? ?? ?? C6 43 2D 00", 0x1194A40u, 0x1193C70u },
    { "StartMenuEnd",
      "40 53 48 83 EC 20 48 8B 82 88 10 02 00 48 8B DA 33 D2 C7 80 2C 0A 00 00 00 00 00 00 48 8B 49 08 E8 ?? ?? ?? ?? 48 8B 83 88 10 02 00", 0x1195250u, 0x1194480u },
    { "StartMenuInit",
      "40 55 41 54 41 55 41 56 41 57 48 8D AC 24 F0 BF FF FF B8 10 41 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 45 90 FE FF FF FF", 0x128E4B0u, 0x128DB00u },
    { "StartMenuRow",
      "48 8B C4 41 56 48 83 EC 60 48 C7 40 D8 FE FF FF FF 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 8B D8", 0x128C890u, 0x128BEE0u },
    { "StartMenuSelect",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B 99 BC 01 00 00 8B F2 48 8B F9", 0x128CAB0u, 0x128C100u },
    { "SwfDuplicateSprite",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 60 48 8B 79 30 49 8B F0 8B EA 48 8B D9 48 85 FF 75 17 48 8B 51 20 48 8D 0D ?? ?? ?? ??", 0x17469E0u, 0x1747BC0u },
    { "SwfDisplayEntry",
      "48 89 5C 24 10 57 44 8B 89 88 00 00 00 45 33 DB 8B FA 48 8B D9 45 8B D3 45 85 C9 7E 3F 48 89 74 24 10 48 8B B1 80 00 00 00 0F 1F 80 00 00 00 00", 0x1746BA0u, 0x1747D80u },
    { "SwfWidgetChild",
      "85 D2 78 17 3B 91 C0 01 00 00 7D 0F 48 8B 81 B8 01 00 00 48 63 D2 48 8B 04 D0 C3 33 C0 C3", 0x1137FE0u, 0x1137210u },
    { "SwfWidgetResolve",
      "40 53 48 83 EC 20 48 8B 41 18 48 8B D9 48 85 C0 75 09 48 8B 49 20 E8 ?? ?? ?? ?? 8B 53 40 48 8B 48 20 E8 ?? ?? ?? ?? 48 85 C0 48 89 43 08 0F 95 C0", 0xFAE870u, 0xFADD80u },
    { "SwfNestedValue",
      "40 53 55 56 57 41 56 48 81 EC 80 00 00 00 48 C7 44 24 38 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 78 49 8B F9 4C 8B F2 48 8B 84 24 D0 00 00 00", 0x1748230u, 0x1749440u },
    { "SwfTextInstance",
      "40 53 48 83 EC 20 83 39 08 75 2B 48 8B 59 08 48 85 DB 74 22 4C 8B 03 48 8B CB 48 8B 15 ?? ?? ?? ?? 41 FF 50 08 84 C0 74 0D 48 8B 83 C0 00 00 00 48 83 C4 20 5B C3 33 C0 48 83 C4 20 5B C3 CC CC 40 53 48 83 EC 20 83 39 08 75 2D", 0x17436D0u, 0x1744490u },
    { "SwfValueDestroy",
      "40 53 48 83 EC 20 8B 01 48 8B D9 83 F8 02 75 20 48 8B 49 08 83 69 30 01 75 0A 48 8B 01 BA 01 00 00 00 FF 10 C7 03 00 00 00 00 48 83 C4 20 5B C3", 0x17435E0u, 0x17443A0u },
    { "SwfSetText",
      "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B D0 48 8D 4B 38 E8 ?? ?? ?? ?? 33 FF C6 83 4C 01 00 00 00 89 BB 50 01 00 00", 0x17548B0u, 0x1755A10u },
    { "EditorBusyShow",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F2 48 8B D9 48 8B 89 88 10 02 00 BA 00 04 00 00 49 8B F8 E8 ?? ?? ?? ?? 48 8B 8B 88 10 02 00", 0x1189F90u, 0x11890F0u },
    { "EditorBusyClear",
      "48 8B 89 88 10 02 00 BA 00 04 00 00 E9 ?? ?? ?? ??", 0x1183D40u, 0x1182EA0u },
    { "SwfFrameLabel",
      "40 57 48 83 EC 70 48 C7 44 24 28 FE FF FF FF 48 89 9C 24 90 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 60 48 8B DA 48 8B F9 48 8B CA E8 ?? ?? ?? ??", 0x1746C20u, 0x1747E00u },
    { "SwfPlayFrame",
      "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9 E8 ?? ?? ?? ?? BA 01 00 00 00 48 8B CF 3B DA 0F 4F D3 E8 ?? ?? ?? ?? 48 8B 47 30 48 85 C0 74 0E 90", 0x174B5B0u, 0x174C7C0u },
    /* Map bounds, Blueprint zoom and the Snapmap+ settings tab. Every pattern is unique on both build
     * 13954591 executables at the recorded RVA. */
    { "CvarSetString", /* idCVar::Set(cvar, text, force); SetFloat formats then calls it. */
      "40 55 56 57 B8 70 40 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 20 FE FF FF FF 48 89 9C 24 A0 40 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 60 40 00 00 41 0F B6 D8 48 8B F2 48 8B F9 48 8B", 0x295780u, 0x2959A0u },
    { "BlueprintZoomClamp", /* Sky-view dolly: height in [1024, environmentModuleBounds * 0.5]. */
      "F3 0F 58 49 38 F3 0F 10 05 ?? ?? ?? ?? 0F 57 D2 F3 0F 10 D1 0F 28 C8 F3 0F 10 05 ?? ?? ?? ?? F3 0F 5F CA F3 0F 59 05 ?? ?? ?? ?? 0F 28 D0 0F 28 C1 F3 0F 5D D1 F3 0F 11 51 38 C3", 0x12B5130u, 0x12B4810u },
    { "OrbitDollyClamp", /* Free orbit view (mode 0) dolly: z within +/-snapEdit_cameraDistanceLimit. */
      "F3 0F 10 1D ?? ?? ?? ?? 0F 57 D2 48 8B 44 24 28 0F 28 C3 0F 57 05 ?? ?? ?? ?? F3 0F 58 48 08 F3 0F 10 D1 0F 57 C9 F3 0F 10 C8 F3 0F 5F CA", 0x12B57A0u, 0x12B4E80u },
    { "OrbitPanClamp", /* Mode 0 pan: MOVSS of snapEdit_environmentModuleBounds before the 3-axis clamp. */
      "F3 0F 10 0D ?? ?? ?? ?? 0F 28 C1 0F 57 CF F3 0F 10 D9 0F 28 D0 0F 1F 84 00 00 00 00 00 F3 0F 10 00 48 8D 40 04", 0x12B5AE3u, 0x12B51C3u },
    { "EditorClockMs", /* timeGetTime() - base; the editor camera update uses it * 0.001. */
      "48 83 EC 28 FF 15 ?? ?? ?? ?? 2B 05 ?? ?? ?? ?? 48 83 C4 28 C3", 0x32AF10u, 0x32AB90u },
    { "SettingsCategoryCycle", /* Settings state LB/RB: state+0xc = (state+0xc + delta) mod 2, repopulate. */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B C2 C7 44 24 48 31 00 00 00 49 8B F0 48 8D 54 24 48 48 8B F9 45 33 C0 48 8B C8 41 8B D9 E8 ?? ?? ?? ?? 44 8B 4F 0C 44 03 CB 79 14 41 8B C1 B9", 0x118F2D0u, 0x118E450u },
    { "SettingsCategorySelect", /* Notch click: index < 2 and different -> state+0xc = index, repopulate. */
      "41 83 F9 02 7D 78 48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 8B D9 49 8B F0 48 8B C2 48 8B F9 39 59 0C 74 49 45 33 C0 C7 44 24 48 31 00 00 00 48 8D 54 24 48 48 8B C8 E8", 0x118F360u, 0x118E4E0u },
    { "SettingsPanelClear", /* Clears the panel's row, title and value lists and rebuilds the 17 notch hitboxes. */
      "40 53 48 83 EC 20 83 79 30 00 48 8B D9 74 7F E8 ?? ?? ?? ?? 84 C0 74 76 48 8B CB E8 ?? ?? ?? ?? 84 C0 74 13 48 8B CB E8 ?? ?? ?? ?? 48 C7 80 A8 01 00 00 00 00 00 00 48 8B 8B 58 02 00 00 E8", 0x1281860u, 0x1280E10u },
    { "SettingsPanelClearCall", /* The clear call at the start of RenderSettingsPopulate (aligned rel32). */
      "E8 ?? ?? ?? ?? 45 33 ED 4C 89 AE D4 01 00 00 45 8D 75 02 45 85 FF 0F 84 ?? ?? ?? ?? 41 83 FF 01 0F 85", 0x1282E23u, 0x1282473u },
    { "SettingsRepopulate", /* GUI manager -> settings panel -> RenderSettingsPopulate(panel, category). */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B F2 48 8B F9 8B 51 08 E8 ?? ?? ?? ?? 8B 57 0C 48 8B CF 48 8B D8 E8 ?? ?? ?? ?? 48 8B CB 48 8B F8 E8 ?? ?? ?? ?? 48 85 C0 75 0D 48 8B CF E8 ?? ?? ?? ?? 48 85 C0 74 ?? 8B D6", 0x1273C10u, 0x12731C0u },
    { "EditorUiEvent", /* Editor UI event/sound by id (category change is 0x31). */
      "48 89 6C 24 20 57 41 56 41 57 48 83 EC 50 48 63 02 41 0F B6 E8 4C 8B F2 48 8B F9 4C 8B BC C1 80 37 02 00 4D 85 FF 75 1D", 0x1187530u, 0x1186690u },
    { "SwfSpriteInstance", /* SWF value -> sprite instance (+0xc0); the text twin follows it. */
      "40 53 48 83 EC 20 83 39 08 75 2B 48 8B 59 08 48 85 DB 74 22 4C 8B 03 48 8B CB 48 8B 15 ?? ?? ?? ?? 41 FF 50 08 84 C0 74 0D 48 8B 83 C0 00 00 00 48 83 C4 20 5B C3 33 C0 48 83 C4 20 5B C3 CC CC 40 53 48 83 EC 20 83 39 08 75 2B", 0x1743690u, 0x1744450u },
    { "SwfSpriteSetVisible", /* (sprite, visible, propagate): Populate shows notch_0..1 and hides notch_2..16. */
      "38 51 41 74 5B 88 51 41 84 D2 74 21 48 8B 41 30 48 85 C0 74 18 66 66 66 0F 1F 84 00 00 00 00 00 C6 40 42 01 48 8B 40 30 48 85 C0 75 F3 C6 81 98 00 00 00 01 45 84 C0 74 27", 0x174E3F0u, 0x174F600u },
    { "BlueprintFarClipA", /* Editor camera update: MOVSS xmm1,[33000.0] then idCVar::SetFloat(r_zfar, xmm1, force). */
      "F3 0F 10 0D ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 41 B0 01 45 88 BE 38 04 00 00 45 88 BE 44 04 00 00 45 88 7E 2C E8", 0x1242FAAu, 0x12425DAu },
    { "BlueprintFarClipB", /* The same r_zfar 33000 write on the in-transition path of that update. */
      "F3 0F 10 0D ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 41 B0 01 E8 ?? ?? ?? ?? 41 8B F7 44 39 BF B8 02 00 00 0F 8E", 0x12430EEu, 0x124271Eu },
    /* Map bounds toggle, editor environment volume and Blueprint ground plane. */
    { "RenderAddToggle", /* Settings panel on/off row (idMenuPropertyToggle, 0xe0 bytes): (panel, id, name, &label, &help, flag, value, on, off). */
      "48 8B C4 57 41 56 41 57 48 83 EC 70 48 C7 40 A8 FE FF FF FF 48 89 58 10 48 89 68 18 48 89 70 20 4D 8B F1 49 8B E8 44 8B FA 48 8B F1 B9 E0 00 00 00 E8 ?? ?? ?? ?? 48 8B F8 48 89 84 24 90 00 00 00 48 85 C0 74 39 8B 9E E0 01 00 00 8D 53 01 89 96 E0 01 00 00 48 8B CE E8 ?? ?? ?? ?? 4C 8B C0 0F B6 84 24 C0 00 00 00 88 44 24 20", 0x12808F0u, 0x127FEA0u },
    /* Native Object Properties panel (idSnapPropertyEditor::Populate/Apply/RevertAll/Cancel).
     * Unique on both build 13954591 executables; prologues are position-independent (steal 17 / 15 / 15 / 15). */
    { "ObjectPropertiesPopulate", /* void(idSnapPropertyEditor*, idMenuScreen_SnapMap_PropertyMenu*): builds native entity property rows. */
      "48 89 5C 24 20 56 57 41 54 41 55 41 57 48 83 EC 20 48 8B 41 40 4C 8B E2 4C 63 41 28 4C 8B E9 48 8B 80 C8 04 02 00",
      0x11A5400u, 0x11A4620u },
    { "ObjectPropertiesApply", /* void(idSnapPropertyEditor*): applies inspector values (vt+0x10) and rebuilds entity decl text via GridApplyEntityTree. */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 63 71 10 33 DB 48 8B F9 48 85 F6 7E 19 0F 1F 00 48 8B 47 08 48 8B 0C D8 48 8B 01 FF 50 10",
      0x11A5780u, 0x11A49A0u },
    { "ObjectPropertiesRevertAll", /* void(idSnapPropertyEditor*): reverts inspectors (vt+0x18) and rebuilds entity decl text via GridApplyEntityTree. */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 63 71 10 33 DB 48 8B F9 48 85 F6 7E 19 0F 1F 00 48 8B 47 08 48 8B 0C D8 48 8B 01 FF 50 18",
      0x11A5C10u, 0x11A4E30u },
    { "ObjectPropertiesCancel", /* void(idSnapPropertyEditor*): cancels active inspectors (vt+0x28). */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 63 71 10 33 DB 48 8B F9 48 85 F6 7E 19 0F 1F 00 48 8B 47 08 48 8B 0C D8 48 8B 01 FF 50 28",
      0x11A5730u, 0x11A4950u },
    { "EditorFogVolume", /* Editor render-world setup: _unitCube scaled 32768 and the +/-snapEdit_environmentFogBounds environment area. */
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 58 48 8B 01 48 8B DA 41 B0 01 48 8D 15 ?? ?? ?? ?? 48 8B F1 FF 90 90 00 00 00 48 8B C8 48 8B F8 C7 80 F8 00 00 00 00 00 00 47 C7 80 FC 00 00 00 00 00 00 47 C7 80 00 01 00 00 00 00 00 47 48 89 98 18 01 00 00 E8 ?? ?? ?? ?? F3 0F 10 0D", 0x12397B0u, 0x1238C50u },
    { "RenderEntityUpdate", /* Marks a render entity changed (queues it for the next render-world update). */
      "40 53 48 83 EC 20 48 8B 91 C0 00 00 00 48 8B D9 C6 41 30 00 48 85 D2 74 16 48 8B 41 28 8B 48 10 48 C1 E9 08 C6 44 11 08 02 48 83 C4 20 5B C3 48 8B 01 BA 16 00 00 00 FF 50 08", 0x15D8020u, 0x15D92A0u },
    /* Blueprint module picking length. */
    { "ModulePickHover", /* Module hover pick: MOVSS xmm2,[snapEdit_modulePickingDistance] for end = origin + dir * value. */
      "F3 0F 10 15 ?? ?? ?? ?? 41 83 CC FF 44 8B B1 58 07 00 00 0F 28 C2 F3 41 0F 59 01", 0x11F45CCu, 0x11F37ECu },
    { "ModulePickFocus", /* Module Mode focus ray: MOVSS xmm0,[snapEdit_modulePickingDistance]. */
      "F3 0F 10 05 ?? ?? ?? ?? 48 8B 86 C8 04 02 00 F3 0F 10 35", 0x1257A58u, 0x1256F58u },
    /* SnapMap world-area cell size: BuildRenderWorld's load of the 512.0 subdivision size, the
     * fifth argument of its one subdivision call. Unique on both build
     * 13954591 executables at the recorded RVAs. */
    { "WorldAreaCellLoad", /* MOVSS xmm0,[rip+disp32 -> 512.0]; MOVSS [rsp+0x20],xmm0; LEA r9; LEA r8; XOR edx,edx. */
      "F3 0F 10 05 ?? ?? ?? ?? F3 0F 11 44 24 20 4C 8D 4C 24 50 4C 8D 85 E0 01 00 00 33 D2 49 8B CF E8", 0x114FF66u, 0x114F166u },
    /* Grid Room Size sub-editor refresh after an outside size change. Unique on both build 13954591 executables at
     * the recorded RVAs. */
    { "GridPropertyDirtyRefresh", /* Property row: context lists +0x58 vs +0x70 (context vt+0x70) set or clear the dirty byte +0xc8 and relabel the row. */
      "40 53 48 83 EC 20 48 8B D9 48 8B 89 D8 00 00 00 48 8B 01 FF 50 70 0F B6 8B C8 00 00 00 84 C9 74 1D 84 C0 74 30 84 C9 74 08 48 8B CB E8 ?? ?? ?? ?? C6 83 C8 00 00 00 00 48 83 C4 20 5B C3 84 C0 75 13 84 C9 75 08 48 8B CB E8 ?? ?? ?? ?? C6 83 C8 00 00 00 01", 0x12A8E30u, 0x12A8510u },
    { "GridMenuOf", /* Widget -> root editor menu (parent chain +0x18/+0xb0); its +0xa10 is idMenuManager_ContextList_Vec. */
      "48 83 EC 28 48 8B C1 48 8B 49 18 48 85 C9 75 0C 48 8B 48 20 E8 ?? ?? ?? ?? 48 8B C8 48 8B 81 B0 00 00 00 48 85 C0 74 17 0F 1F 84 00 00 00 00 00 48 8B C8 48 8B 80 B0 00 00 00 48 85 C0 75 F1 48 83 C4 28 E9", 0x1281B00u, 0x1281150u },
    { "MenuScreenByIndex", /* Menu manager screen lookup: +0x350[index] into the +0x4d0/+0x4d8 list (the Vec screen is index 10). */
      "4C 8B C1 83 FA FF 75 03 33 C0 C3 48 63 C2 48 63 8C 81 50 03 00 00 41 39 88 D8 04 00 00 7E E9 49 8B 80 D0 04 00 00 48 8B 04 C8 C3", 0xF8F9C0u, 0xF8EEF0u },
    { "ContextListRedraw", /* Context-list screen: redraws its six item rows (name, value text, dirty marker) from the bound context +0x1b8. */
      "40 55 41 54 41 55 41 56 41 57 48 8D AC 24 10 7E FF FF B8 F0 82 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 70 FE FF FF FF 48 89 9C 24 28 83 00 00 48 89 B4 24 30 83 00 00 48 89 BC 24 38 83 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 E0 81 00 00 48 8B D9", 0x127B000u, 0x127A5B0u },
    /* Object Mode entry drop: the FPS entry solver's load of its 18364.0 downward trace segment, that constant's only
     * reader. Unique on both build 13954591 executables. */
    { "ObjectEntryDrop", /* MOVSS xmm9,[rip+disp32 -> 18364.0]; XORPS xmm7,xmm7; MOVSS xmm8,[rip+disp32 -> 1.0]; MOVSS [rsp+0x60],xmm2. */
      "F3 44 0F 10 0D ?? ?? ?? ?? 0F 57 FF F3 44 0F 10 05 ?? ?? ?? ?? F3 0F 11 54 24 60", 0x12B3823u, 0x12B2F03u },
    /* Unrestricted placement: the two tests that refuse an element with no accepted surface unless its placementFlags
     * allow air. Unique on both build 13954591 executables. */
    { "PlaceGateCommit", /* Place/commit group test: CMP dword [r12+rdx+8],0; JNZ +0x27 past TEST byte [def+0x1d0],0x30; JZ refuse. */
      "41 83 7C 14 08 00 75 27 49 8B 46 28 49 63 0C 14 48 8B 00 48 8B 80 A0 06 00 00 48 8B 0C C8 48 8B 41 08 F6 80 D0 01 00 00 30 0F 84", 0x121951Cu, 0x121896Cu },
    { "PlaceGateElement", /* Per-element ghost test: blocked +0x30, module +4 == -1, then CMP [r8+8],0; JNZ +0x2e past TEST [def+0x1d0],0x30. */
      "40 55 57 48 81 EC D8 00 00 00 41 80 78 30 00 48 8B EA 48 8B F9 75 30 41 83 78 04 FF 74 29 41 83 78 08 00 75 2E 48 8B 41 28 49 63 08 48 8B 00 48 8B 80 A0 06 00 00 48 8B 0C C8 48 8B 41 08 F6 80 D0 01 00 00 30 75 0C 32 C0", 0x12197B0u, 0x1218C00u },
    /* Boot pacing (boot_pacing.c), resolved first, before the preload starts. */
    { "BootVideoLock", /* Load-screen video draw: LEA RDI,[bink lock]; enter it; CMP [first video handle],0; JZ. */
      "48 8D 3D ?? ?? ?? ?? 48 89 7C 24 58 B2 01 48 8B CF E8 ?? ?? ?? ?? C6 44 24 60 01 48 83 3D ?? ?? ?? ?? 00 0F 84 ?? ?? ?? ?? 48 8B 0B E8", 0x1901E14u, 0x18FAC93u },
    { "BootVideoSleep", /* The same draw: both handles drawn, then MOV ECX,10; CALL Sleep while the lock is held; CMP [second handle],0. */
      "80 3D ?? ?? ?? ?? 00 74 2A 44 8B CE 44 8B C5 48 8D 15 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 44 8B CE 44 8B C5 48 8D 15 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? B9 0A 00 00 00 E8 ?? ?? ?? ?? 48 83 3D ?? ?? ?? ?? 00", 0x1901E63u, 0x18FAD41u },
    { "BootReadPoll", /* UncachedBackgroundRead completion poll: done byte [rsp+0x70], abort [rsi+0x10], MOV ECX,1; CALL Sleep. */
      "0F B6 44 24 70 84 C0 75 1B 0F B6 46 10 84 C0 75 13 B9 01 00 00 00 E8 ?? ?? ?? ?? 0F B6 44 24 70 84 C0 74 E5", 0x1938EA8u, 0x192D818u },
    /* Module prefabs. Every entry is unique on both build 13954591 executables. */
    { "SnapMapCtor", /* idSnapMap in-place ctor (0x778 bytes): writes version 0x6f at +0. VK 1245b60, GL 1245190. */
      "4C 8B DC 49 89 4B 08 56 57 41 56 48 83 EC 40 49 C7 43 C8 FE FF FF FF 49 89 5B 18 49 89 6B 20 48 8B F9 C7 01 6F 00 00 00", 0x1245B60u, 0x1245190u },
    { "SnapMapDtor", /* idSnapMap dtor, paired with SnapMapCtor by EditorMapToJson. VK fcdcf0, GL fcd230. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 89 74 24 48 48 8B F9 0F B6 81 6B 07 00 00 33 F6 84 C0 74", 0xFCDCF0u, 0xFCD230u },
    { "SnapMapValidate", /* int(idSnapMap*, res98, res88): 0 = valid. RepairAndMigrate, duplicate-id and ref checks. VK 12488e0, GL 1247f10. */
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 E0 E1 FF FF B8 20 1F 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 78 FE FF", 0x12488E0u, 0x1247F10u },
    { "SnapMapEditCtor", /* idSnapMapEdit(out 0xdd0, settings 0x550, idSnapMap*, res98, res88); ends in GridReconnectPortals. VK 11f1520, GL 11f0850. */
      "48 8B C4 48 89 48 08 57 41 54 41 55 41 56 41 57 48 83 EC 50 48 C7 40 A8 FE FF FF FF 48 89 58 10 48 89 68 18 48 89 70 20 49", 0x11F1520u, 0x11F0850u },
    { "SnapMapEditDtor", /* idSnapMapEdit dtor (the undo push frees with it). VK 114a9a0, GL 11499f0. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 8B D9 48 81 C1 B8 0D 00 00 E8 ?? ?? ?? ?? 90 0F B6 83 AB", 0x114A9A0u, 0x11499F0u },
    { "ModuleRedoAction", /* Module Mode redo handler: CALL Redo(editor) at +0x13, then event 0x29 and mode+0x1070 = 0x101. VK 126e4b0, GL 126daa0. */
      "48 89 5C 24 08 57 48 83 EC 20 49 8B C8 49 8B F8 48 8B DA E8 ?? ?? ?? ?? 84 C0 74 21 45 33 C0 C7 44 24 48 29 00 00 00 48", 0x126E4B0u, 0x126DAA0u },
    { "ModuleSelect", /* char(selection, module index): the Module Mode select (merge into editData+0x68). VK 11fd980, GL 11fcc90. */
      "4C 8B DC 56 57 41 56 48 83 EC 40 49 C7 43 C8 FE FF FF FF 49 89 5B 10 49 89 6B 18 4C 8B F1 33 FF C7 44 24 38 00 00 05 00", 0x11FD980u, 0x11FCC90u },
    { "EditorCursorPos", /* int2 *(editor+0x20, int2 *out): the editor cursor. VK 118dc70, GL 118cdd0. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B 0D ?? ?? ?? ?? 48 8B FA 48 8B 01 FF 90 D8 01 00 00 48 8B 0D ?? ?? ?? ?? 8B 58 10 48", 0x118DC70u, 0x118CDD0u },
    { "ModuleCursorFloor", /* float3 *(mode, float3 *out, editor, const int2 *cursor): the Blueprint floor point under the cursor. VK 1257640, GL 1256b40. */
      "40 53 48 83 EC 20 44 8B 51 0C 48 8B DA 41 83 EA 01 74 2B 41 83 FA 01 74 11 33 C9 48 8B 01 FF 50 38 48 8B C3 48 83 C4 20", 0x1257640u, 0x1256B40u },
    { "EditorBudgetUpdate", /* void(editor): recompute the editor budget; writes the limits-reached byte editor+0x236d0. VK 118b070, GL 118a1d0. */
      "40 55 B8 50 41 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 F0 40 00 00 83 3D ?? ?? ?? ?? 00", 0x118B070u, 0x118A1D0u },
    /* Live entity refresh, overridden-model selection bounds, and single-module Blueprint placement. */
    { "GridRefreshEntityFromDef", /* void(idSnapEntityEdit *se, void *optional_map): rebuilds render model, bounds, light/FX and properties from defsub. VK 11a3750, GL 11a2980. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 50 48 89 74 24 58 48 8B F2", 0x11A3750u, 0x11A2980u },
    { "GridEntityBounds", /* void(idSnapEntityEdit *se, void *tree): computes local hover/selection box at se+0x2c4..+0x2d8; +0x1b7 loads idRenderModelManager**. Detoured (15 bytes). VK 119ff40, GL 119f170. */
      "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 60 0F 29 74 24 50 48 8B 05", 0x119FF40u, 0x119F170u },
    { "EditorObjectPick", /* void *(map, out {int instance, int entity}, world, const float start[3], const float end[3], float point[3], float normal[3]): the hover's nearest editable entity box along start..end, per module instance in its frame; skips a box holding the start. Detoured (14 bytes: MOV RAX,RSP and seven pushes). Only caller is the hover's pick (VK 11f4280, GL 11f34a0). VK 11f60e0, GL 11f5300. */
      "48 8B C4 55 53 57 41 54 41 55 41 56 41 57 48 8D A8 B8 FE FF FF 48 81 EC 10 02 00 00", 0x11F60E0u, 0x11F5300u },
    { "ModuleAlloc", /* int(editData): allocates a new Blueprint module instance index. VK 11faf90, GL 11fa1b0. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 8B 09 E8", 0x11FAF90u, 0x11FA1B0u },
    { "ModuleSetFromRecord", /* void(editData, int idx, const void *paletteRecord): copies 0x98 template and sizes portal slots. VK 11fcb60, GL 11fbe00. */
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B F1 48 63 FA", 0x11FCB60u, 0x11FBE00u },
    { "ModulePopulateCaps", /* void(editData, int idx): spawns native portal cap entities for module idx. VK 11face0, GL 11f9f00. */
      "48 8B C1 44 8B C2 48 8B 09 48 8B D0 48 81 C1 78 07 00 00", 0x11FACE0u, 0x11F9F00u },
    { "ModulePositionAt", /* void(editor, int idx, float pos[3]): snaps module idx onto grid centered on pos. VK 118a420, GL 1189580. */
      "48 89 5C 24 20 55 56 57 48 83 EC 70 0F 29 74 24 60", 0x118A420u, 0x1189580u },
    /* The editor's entity type-info cache (idSnapTypeInfoCache, global snap_typeinfo_cache): one default
     * property tree per registered entityDef. modtypeinfo.c detours Get and Lookup and builds trees for missing
     * types with the engine's own calls. */
    { "SnapTypeInfoCacheGet", /* tree **(cache [rcx], tree **out [rdx], idSnapEntityEdit *entity [r8]):
                               * idSnapTypeInfoCache::Get; hands out a copy of the cached tree for the entity's
                               * entityDef name, or a tree built from the instance on a miss. Detoured. */
      "40 55 56 57 41 54 41 55 41 56 41 57 B8 90 12 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 50 FE FF FF FF "
      "48 89 9C 24 E8 12 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 80 12 00 00 49 8B E8 4C",
      0x1244DD0u, 0x1244400u },
    { "SnapTypeInfoCacheLookup", /* tree *(cache [rcx], const char **key [rdx]): the lookup-only sibling of Get,
                                  * returning the cached tree or NULL. Detoured (16 bytes, up to the search
                                  * call); VK 0x141245000, GL 0x141244630. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ?? ?? ?? ?? 3B 03 75 1C 48 8B 17 48 8D 0D ?? ?? ?? ?? "
      "E8 ?? ?? ?? ?? 33 C0 48 8B 5C 24 30 48 83 C4 20 5F C3 48 98 48 8D 04 C0 48 8D 80 DD 05",
      0x1245000u, 0x1244630u },
    { "TreeTextCtor",      /* ctx *(ctx [rcx], int): construct the 0x1210-byte text context the game
                             * writes an entity's state into and parses a tree from (state header
                             * +0, memory writer +0x1018, text +0x1020). */
      "48 89 5C 24 08 57 48 83 EC 20 33 C0 C7 41 04 01 00 00 00 89 01 8B DA 88 41 12 48 8B F9 C7 41 08 02 00 00 00 "
      "33 D2 C7 41 0C 01 01 00 00 66 C7 41 10 00 01 48 89 81 18 10 00 00 48 81 C1 20 10 00 00 E8 ?? ?? ?? ?? "
      "89 9F 08 12 00 00 48 8B C7", 0x342BC0u, 0x342810u },
    { "TreeTextDefaultState", /* state *(state [rcx], byte, byte): the 0x14-byte default edit state the
                             * builder passes to the game's entity create and copies over the text
                             * context's header. */
      "C7 01 00 00 00 00 48 8B C1 C7 41 04 01 00 00 00 C7 41 08 02 00 00 00 88 51 0C 44 88 41 0D C7 41 0E 00 00 00 01 "
      "C6 41 12 00 C3", 0x342C90u, 0x3428E0u },
    { "TreeTextOpenWriter", /* bool(ctx [rcx]): open the context's memory writer on its inline buffer
                             * before the game writes an entity's state. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 8B F9 48 8B 89 18 10 00 00 33 DB 48 85 C9 74 0F "
      "48 8B 01 8D 53 01 FF 10 48 89 9F 18 10 00 00 48 8D 8F 20 10 00 00 E8 ?? ?? ?? ?? B9 80 01 00 00 E8 ?? ?? ?? ?? "
      "48 89 44 24 40 48 85 C0 74 0B 48 8B C8 E8 ?? ?? ?? ?? 48 8B D8", 0x346560u, 0x346140u },
    { "TreeTextFinish",    /* bool(ctx [rcx]): close the writer and make what it wrote the context's
                             * text for parsing. */
      "40 55 48 83 EC 20 48 8B E9 48 8B 89 18 10 00 00 48 85 C9 0F 84 93 00 00 00 48 8B 01 FF 50 08 84 C0 "
      "0F 84 85 00 00 00 48 89 5C 24 30 48 8B 9D 18 10 00 00 48 8B CB 48 89 74 24 38 48 89 7C 24 40 E8 ?? ?? ?? ?? "
      "48 8B 03 48 8B CB 48 8B B3 68 01 00 00 FF 50 28", 0x345070u, 0x344C10u },
    { "TreeTextDtor",      /* void(ctx [rcx]): release the writer and the text. */
      "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 8B D9 48 8B 89 18 10 00 00 48 85 C9 74 16 48 8B 01 "
      "BA 01 00 00 00 FF 10 90 48 C7 83 18 10 00 00 00 00 00 00 48 8D 8B 20 10 00 00 E8 ?? ?? ?? ??",
      0x342CC0u, 0x342910u },
    { "GridTreeFromText",  /* void(tree [rcx], ctx [rdx]): free the tree's nodes and parse the context's
                             * text into it; what Build runs on each cache slot. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 48 8B 11 E8 ?? ?? ?? ?? 45 33 C9 48 C7 07 00 00 00 00 "
      "45 33 C0 48 8B D3 48 8B CF E8 ?? ?? ?? ?? 48 8B 5C 24 30 48 89 07 48 83 C4 20 5F C3", 0x356770u, 0x356100u },
    { "GridTreeDestroy",    /* void(tree [rcx]): the property tree destructor for trees Get hands out; frees
                             * node storage (+0x28, state byte +0x3b) and releases the entities on its list
                             * (+0x8, linked at +0x2200); modtypeinfo.c runs it on trees it drops. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 8B D9 E8 ?? ?? ?? ?? 90 "
      "0F B6 43 3B 33 FF 84 C0 74 06 2C 03 3C 01 77 19 48 8B 4B 28", 0x3723A0u, 0x371D80u },
    { "SnapPaletteBuild",   /* void(palette [rcx], progress [rdx]): rebuilds the editor entity palette at
                             * editor+0x20660 from every snapEditorEntityDef decl, once at editor init. The
                             * first 18 bytes are whole and register-only. */
      "48 8B C4 56 57 41 54 41 56 41 57 48 81 EC 70 07 00 00 48 C7 44 24 50 FE FF FF FF "
      "48 89 58 18 48 89 68 20 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 60 07 00 00 "
      "4C 8B F2 4C 8B F9 33 DB 89 59 08 48 8B 41 10 48 89 41 28", 0x11AA710u, 0x11A9820u },
    { "SnapPalettePickerPlaceable", /* The Add Object filter reads the palette row's placeable flag. */
      "48 8B 01 0F B6 80 CC 03 00 00 D0 E8 24 01 C3 CC 48 8B 41 30 4C 63 C2 4E 8B 0C C0",
      0x11AA6C0u, 0x11A97D0u },
    { "SnapPaletteCategoryBound", /* Add Object's equal-caption range reads categoryNameTag at sedef+0x94. */
      "40 53 55 57 48 83 EC 20 48 8B E9 48 8B FA 49 8B 08 48 81 C1 94 00 00 00 E8 ?? ?? ?? ?? "
      "48 89 44 24 40 48 2B FD 48 B8 5D A8 39 09 C4 85 9A 93", 0x11A9650u, 0x11A8770u },
    { "SnapPaletteStablePartition", /* The picker's own stable partition moves complete idSnapEntityEdit rows. */
      "40 55 56 57 41 56 41 57 48 83 EC 60 48 C7 44 24 40 FE FF FF FF 48 89 9C 24 A0 00 00 00 "
      "4D 8B F0 48 8B FA 48 8B D9 48 3B CA 0F 84 54 02 00 00 90 49 8B 46 08 48 8B CB FF D0 "
      "49 8B 0E 3A 01 75 11 48 81 C3 F0 06 00 00", 0x11A6FE0u, 0x11A6100u },
    { "SnapPaletteSortCall", /* inside PasteInstantiate (VK 0x1411af070, GL 0x1411ae270): at offset 37 the E8 to
                              * SnapPaletteSort (VK 0x1411ab0a0, GL 0x1411aa1b0); its wrapper is a template
                              * shared with other lists. */
      "4C 8B F1 48 8B B2 C8 04 02 00 48 8B BA D0 04 02 00 48 8D 8A 60 06 02 00 E8 ?? ?? ?? ?? "
      "49 8D 8C 24 60 06 02 00 E8 ?? ?? ?? ?? 8B 46 50", 0x11AF0F3u, 0x11AE2F3u },
    /* Published-map and offline-play gates (modpublished.c). Unique on both build
     * 13954591 executables; steal windows audited by detour_windows_test. */
    { "PublishedOnSnapPlayDone",   /* idMenuManager_Shell::OnSnapPlay read completion (manager, request,
                                    * metadata, map): clears the dialog, then PublishedMapLobbyLaunch(manager,
                                    * 0). Steal 18: 11 bytes of pushes and sub, then the relocated cookie load. */
      "40 53 56 57 48 81 EC E0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 D0 00 00 00",
      0xFA4A80u, 0xFA3FB0u },
    { "PublishedBrowserPlayDone",  /* browser published-play read completion (browser, request, metadata,
                                    * map); manager at browser+0x10; lobby launch or offline fallback. Steal 20. */
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B D9 49 8B F1 48 8B 49 10 49 8B E8 E8 ?? ?? ?? ??",
      0xFD1E30u, 0xFD1320u },
    { "SnapBrowserActionError",    /* idSnapBrowserHelper::OnActionError(browser, request, status). */
      "48 89 5C 24 10 48 89 7C 24 20 55 48 8D 6C 24 A9 48 81 EC E0 00 00 00",
      0xFD0C30u, 0xFD0120u },
    { "PublishedMapCacheReady",    /* joiner readiness after the host map's read (manager, request, metadata,
                                    * map); never reads request. Steal 15 with the stack-probe call at +7. */
      "40 57 B8 80 17 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 20 FE FF FF FF 48 89 9C 24 98 17 00 00 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 70 17 00 00 49 8B F9 49 8B D8 48 8B 89 38 0A 00 00 "
      "48 85 C9 74 ?? 48 8B 01 33 D2 FF 50 30 48 8B 0D ?? ?? ?? ?? 48 8B 01", 0xFA1D60u, 0xFA1290u },
    { "CacheMapForLobby",          /* char(manager, id idStr*, revision idStr*): 1 when the in-memory cache
                                    * holds the map, else starts the read and returns 0. Steal 20; another
                                    * function's 28-byte head also matches (VK fab300 / GL faa830). */
      "40 55 56 57 48 81 EC 80 00 00 00 48 C7 44 24 38 FE FF FF FF 48 89 9C 24 B8 00 00 00 "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 70 49 8B E8 48 8B F2 48 8B F9 E8 ?? ?? ?? ?? "
      "48 8B 10 48 8B C8 FF 52 38 4C 8B 08 4C 8B C5 48 8B D6 48 8B C8 41 FF 91 B0 01 00 00 "
      "84 C0 74 07 B0 01 E9 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ??", 0xF9A170u, 0xF99620u },
    { "PublishedFeedPlayDone",     /* idMenuWidget_SnapMapFeed published read completion (widget, request,
                                    * metadata, map): the action int at *(request+8) is 1 details, 2 author, 3
                                    * play (history push and lobby launch at +0xE3, or offline launch). Steal 14. */
      "40 53 55 56 57 41 56 48 81 EC 50 01 00 00 48 C7 44 24 20 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 "
      "48 89 84 24 40 01 00 00 4D 8B F1 49 8B E8 48 8B FA 48 8B D9 48 8B 41 18 48 85 C0 75 09 48 8B",
      0x112B440u, 0x112A5F0u },
    { "PublishedMapLobbyLaunch",   /* idMenuManager_Shell::LaunchSnapMapLobbyForPublishedMap (manager, flag): the
                                    * lobby from the newest history record. Steal 18: five pushes and the frame
                                    * LEA; the stack-probe call follows at +23. */
      "40 55 41 54 41 55 41 56 41 57 48 8D AC 24 10 BF FF FF B8 F0 41 00 00 E8 ?? ?? ?? ?? 48 2B E0 "
      "48 C7 44 24 38 FE FF FF FF 48 89 9C 24 28 42 00 00 48 89 B4 24 30 42 00 00 48 89 BC 24 38 42 00 00",
      0xFA0770u, 0xF9FCA0u },
    { "PublishedMapOfflineLaunch", /* idMenuManager_Shell::LaunchPublishedSnapMapForOfflinePlay (manager, metadata,
                                    * map). Steal 17: three pushes, sub rsp and the frame-cookie store. */
      "40 53 56 57 48 83 EC 70 48 C7 44 24 28 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 60 "
      "49 8B D8 48 8B FA 48 8B F1 48 8D 4C 24 20 E8 ?? ?? ?? ?? 90 E8 ?? ?? ?? ?? 4C 8B 08 48 8B C8 41",
      0xFA0400u, 0xF9F930u },
    /* Co-op lobbies for modded maps (modlobby.c). Unique on both build 13954591 executables; steal windows audited
     * by detour_windows_test. */
    { "SnapmapLobbyTryToStartMatch", /* idMenuScreen_Shell_SnapmapLobby::TryToStartMatch (screen): the lobby's Start;
                                    * arms the controller's 5 or 15 s countdown. Steal 16. */
      "48 89 74 24 18 48 89 7C 24 20 55 48 8D 6C 24 A9 48 81 EC F0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 "
      "48 89 45 47 48 8B 41 18 48 8B F9 48 85 C0 75 09 48 8B 49 20 E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? "
      "48 8B F0 48 85 C0", 0x108EB20u, 0x108DC70u },
    { "LobbyControllerStartMatch", /* idLobbyController's start step at the countdown's end (controller): session
                                    * StartMatch (+0x270), then CONNECTING or IN_GAME. Steal 16. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 45 33 C0 48 8B 0D ?? ?? ?? ?? 33 D2 48 8B 01 FF 90 70 02 00 00 "
      "48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 50 58 48 8B 0D ?? ?? ?? ?? 8B F8 48 8B 11 FF 52 78 84 C0",
      0xF8BDA0u, 0xF8B290u },
    { "LobbySetUserReady",         /* idLobby vtable +0x210 (lobby, lobbyUserID, command): 0 toggle, 1 set, 2 unset
                                    * the user's ready byte (+0x66D); any other command changes nothing. Steal 18. */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 8B F8 48 8B D9 45 33 C0 E8 ?? ?? ?? ?? 48 63 F0 85 C0 "
      "0F 88 ?? ?? ?? ?? 48 8B 13 48 8B CB FF 52 30 3B F0 7D 74 48 8B 83 20 4E 00 00 48 8B 14 F0",
      0x180D340u, 0x180E130u },
    { "SessionStateGameLobbyPeer", /* idSessionLocal::State_Game_Lobby_Peer (session): a joiner loads when its acting
                                    * lobby's start byte (+0xF58A) is set. Steal 16. */
      "48 89 5C 24 18 48 89 7C 24 20 55 48 8D 6C 24 A9 48 81 EC E0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 "
      "48 89 45 47 48 8B 01 48 8B D9 FF 90 A0 07 00 00 48 8B 03 48 8B CB 40 32 FF FF 90 70 05 00 00",
      0x19937B0u, 0x1988000u },
    { "SnapmapLobbySendReadyCommand", /* the lobby screen's ready sender (screen, command): game reliable 0xB6 with
                                    * the local lobby user and one byte to the host, or the host's own apply. Called,
                                    * not detoured. */
      "40 55 57 41 56 48 8D AC 24 40 E1 FF FF B8 C0 1F 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 8B 05 ?? ?? ?? ?? "
      "48 33 C4 48 89 85 A0 1E 00 00 48 8B 41 18 44 8B F2 48 85 C0 75 09 48 8B 49 20 E8 ?? ?? ?? ??",
      0x108B940u, 0x108AA90u },
    { "LobbyPeerConfirmsMap",      /* the host's reliable 0x2C handler (lobby, peer): "NET: Peer %d confirms having
                                    * map."; its bytes fix the peer records (+0xB728, stride 0x4B8, verify +4). Read
                                    * only. */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 63 FA 48 8B F1 48 69 DF B8 04 00 00 48 03 99 28 B7 00 00 "
      "83 3B 02 75 49", 0x18032C0u, 0x1803EC0u },
    { "LobbyKickPeer",             /* idLobby's RELIABLE_KICK_PLAYER sender (lobby, peerIndex, reason): one 8-bit
                                    * reason as reliable 0x1B (mov r8b, 0x1b at +0x71) through QueueReliableMessage;
                                    * the peer leaves through HandleKickedFromLobby. Called, not detoured. */
      "40 53 56 57 B8 B0 1F 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 A0 1F 00 00 "
      "66 0F 6F 05 ?? ?? ?? ?? 48 8B F9", 0x1986B70u, 0x197B3C0u },
    { "LobbySetPeerConnectionState", /* idLobby::SetPeerConnectionState (lobby, peerIndex, state, goodbyeMsg,
                                    * skipGoodbye, flag): state 0 on a connected peer says SendGoodbye (+0x10E) and
                                    * disconnects it. Called, not detoured. */
      "48 8B C4 57 41 54 41 55 41 56 41 57 48 83 EC 50 48 C7 40 B8 FE FF FF FF 48 89 58 08 48 89 68 18 48 89 70 20 "
      "4D 8B E1", 0x180D7C0u, 0x180E5B0u },
    { "LobbyBecomeHost",           /* idLobby::BecomeHost (lobby): the migration update's host takeover; does not
                                    * write the in-match flag (+0x4E12, PickNewHost does). Steal 17 (post-hook). */
      "40 55 57 41 54 41 56 41 57 48 8D AC 24 B0 BB FF FF B8 50 45 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 48 FE "
      "FF FF FF 48 89 9C 24 88 45 00 00 48 89 B4 24 90 45 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 40 44 00 00 "
      "48 8B F9", 0x19891D0u, 0x197DA20u },
    { "LobbyHandleConnectionRequest", /* idLobby::HandleConnectionRequest (lobby, msg, address, peer) -> -1 refused;
                                    * SnapMap's join-in-progress refusal at +0xE1, the invite list at +0x144. Steal
                                    * 21 (pre-hook). */
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 88 BC FF FF", 0x1802050u, 0x1802C50u },
    { "LobbySendGoodbye",          /* idLobby::SendGoodbye (lobby, address, message, reason, once): an empty message
                                    * sends nothing. Called, not detoured. */
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 A8 F6 FF FF", 0x180C0F0u, 0x180CEE0u },
    { "SessionHandleKickedFromLobby", /* idSessionLocal's kicked handler (session, reason): dialogs 0xC1..0xC3, then
                                    * session vtable +0x2B0 (1) and +0x2C8 at +0x124. Read only. */
      "48 89 5C 24 10 55 48 8D 6C 24 A9 48 81 EC E0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 47",
      0x1996640u, 0x198AE90u },
    { "LaunchLocalSnapMapForOfflinePlay", /* (manager, localSavedModel*, idSnapMap*): My Maps play, offline
                                    * only; its caller (VK fd2080) parses into a stack map. Steal 22. */
      "40 55 53 56 57 41 56 48 8D AC 24 50 FF FF FF 48 81 EC B0 01 00 00 48 C7 44 24 28 FE FF FF FF",
      0xF9FCF0u, 0xF9F220u },
    { "PublishedMapRead",          /* (ctx, id, revision, ok, fail): offline parses inline at +0x125, so a
                                    * DeserializeFromJson returning to +0x12A is the offline published read.
                                    * Not hooked. */
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 F8 F2 FF FF 48 81 EC 08 0E 00 00 48 C7 45 B0 FE FF FF FF "
      "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 F8 0C 00 00 49 8B D9 4D 8B F0 48 8B F2 4C 8B E1 4C 8B BD 70 0D 00 00 "
      "48 8B 0D ?? ?? ?? ?? 48 8B 01 33 D2 FF 50 48", 0x11C4AA0u, 0x11C3E70u },
    { "PublishedMapSelectionConstruct", /* allocates 0x590 at +0x45 and copy-constructs the metadata at +0x69;
                                    * the gates call that copy constructor. Not hooked. */
      "48 89 4C 24 08 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 89 74 24 50 49 8B F0 48 8B D9 "
      "48 C7 01 00 00 00 00 89 51 08 C7 41 0C 01 00 00 00 48 8D 05 ?? ?? ?? ?? 48 89 41 10 FF 05 ?? ?? ?? ?? "
      "B9 90 05 00 00 E8 ?? ?? ?? ?? 48 8B F8 48 89 44 24 58", 0xFD5FA0u, 0xFD5490u },
    { "PublishedMapMetadataDestroy", /* idPublishedMapModel destructor, paired with the copy above. Not hooked. */
      "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 89 74 24 48 48 8B F9 0F B6 81 83 05 00 00 "
      "33 F6 84 C0 74 ?? 2C 03 3C 01 77 ?? 48 8B 89 70 05 00 00 48 85 C9 74 ?? 8B 97 7C 05 00 00 E8 ?? ?? ?? ?? "
      "90 48 89 B7 70 05 00 00 89 B7 7C 05 00 00 89 B7 78 05 00 00", 0xF969A0u, 0xF95ED0u },
    /* Publish-time mod upload, claims and the copy gate (modpublish.c). Unique on both build 13954591
     * executables; steal windows audited by detour_windows_test. */
    { "CloudSaveChanged", /* (edit, cloud model) returns true for a changed save. A prepared publish must read its pinned copy. */
      "48 89 5C 24 08 57 48 83 EC 20 8B 81 B0 08 00 00", 0x11F43B0u, 0x11F35D0u },
    { "PublishAfterSave", /* the Save state's publish callback (editorLocal): vtbl+0x160(4), then TryCloudSave; nothing is sent before it. Steal 15. */
      "40 57 48 83 EC 60 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 70 48 8B F9 48 8B 01 BA 04 00 00 00 FF 90 60 01 00 00"
      , 0x119A8C0u, 0x1199B20u },
    { "PublishFail", /* (editorLocal): the publish-failed toast on editor+0x21088, then EditorBusyClear. Its twin VK 119a930 (the success toast) differs only after the RET, so the pattern ends on the padding and the next thunk's E9. Not hooked. */
      "40 53 48 81 EC 90 00 00 00 48 C7 44 24 20 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 88 00 00 00 48 8B D9 48 "
      "83 B9 88 10 02 00 00 74 50 48 8D 15 ?? ?? ?? ?? 48 8D 4C 24 58 E8 ?? ?? ?? ?? 90 48 8D 15 ?? ?? ?? ?? 48 8D 4C 24 28 E8 "
      "?? ?? ?? ?? 90 4C 8D 44 24 58 48 8D 54 24 28 48 8B 8B 88 10 02 00 E8 ?? ?? ?? ?? 90 48 8D 4C 24 28 E8 ?? ?? ?? ?? 90 48 "
      "8D 4C 24 58 E8 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 8B 8C 24 88 00 00 00 48 33 CC E8 ?? ?? ?? ?? 48 81 C4 90 00 00 00 "
      "5B C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC E9"
      , 0x119ABE0u, 0x1199E40u },
    { "PublishFeedPost", /* (idSnapMapEdit*, const idPublishedMapModel&): both publish success paths; item id idStr at model+0, revision at +0x30. Steal 15. */
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F9 48 8B F2 B9 18 00 00 00 E8 ?? ?? ?? ?? 48 89 44 24 30 48 8B D8 48 "
      "85 C0 74 1B 48 8D 05 ?? ?? ?? ?? 48 89 7B 08 48 89 03 48 8D 05 ?? ?? ?? ?? 48 89 43 10 EB 02 33 DB B9 18 00 00 00 E8"
      , 0x11F91D0u, 0x11F83F0u },
    { "MapInfoUnpublishDone", /* MapInfo screen unpublish success (screen, ctx, const idStr &itemId), bound by the confirm at VK 1090ea0 / GL 108ffb0. Steal 14. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 18 48 8B D9 48 85 C0 75 09 48 8B 49 20 E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 48 "
      "8B F8 48 85 C0 74 3F"
      , 0x1092790u, 0x10918A0u },
    { "MapInfoCopyToMyMaps", /* MapInfo screen copy (branch) entry (screen): record +0x300 of kind 1, model at record+0x18 -> +8, then CopyRequestWrap. Steal 19. */
      "48 8B C4 57 48 81 EC 90 00 00 00 48 C7 40 B0 FE FF FF FF 48 89 58 10 48 89 70 18 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 "
      "24 80 00 00 00 48 8B D9 48 8B 41 18 48 85 C0 75 09 48 8B 49 20 E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 48 8B F8 48 85 C0 "
      "0F 84 ?? ?? ?? ?? 8B 93 00 03 00 00 48 8B C8 E8 ?? ?? ?? ?? 48 8B F0 48 85 C0 0F 84 ?? ?? ?? ?? 83 78 0C 01"
      , 0x1090A10u, 0x108FB20u },
    { "BrowserCopyToMyMaps", /* browser copy (branch) entry (browser, flag): record kind 5, entry model +0x28 -> +8, then CopyRequestWrap. Called after the wait widget is shown. Steal 16. */
      "48 89 6C 24 20 57 48 83 EC 40 0F B6 EA 48 8B F9 8B 51 08 48 8B 49 10 E8 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 83 78 0C "
      "05"
      , 0xFCE5E0u, 0xFCDAE0u },
    /* Cooked movies and weapon ammo displays (modswf.c, modhud.c). Unique on both build 13954591
     * executables. Neither is a detour: modswf swaps the idFileResource
     * vtable slot that holds FileResourceLoad, modhud swaps one call's rel32. */
    { "FileResourceLoad", /* idFileResource Load (vtable +0x40): state < 2 opens through FS +0x148 (named idFile_Memory,
                           * open-into helper), else the resource manager's +0x68. modswf decodes the state getter,
                           * operator new, named ctor and open-into from this body. No steal. */
      "40 57 48 83 EC 40 48 C7 44 24 30 FE FF FF FF 48 89 5C 24 50 48 89 6C 24 58 48 89 74 24 68 48 8B EA 48 8B D9 "
      "E8 ?? ?? ?? ?? 83 F8 02 7C 7B 48 8B 0D ?? ?? ?? ?? 48 8B 01 48 8B 53 08 FF 50 68 48 8B F8 48 8B 4B 38 48 3B C8 "
      "74 14 48 85 C9 74 0B 4C 8B 01 BA 01 00 00 00 41 FF 10 48 89 7B 38 48 83 7B 38 00 75 3F B9 80 01 00 00 "
      "E8 ?? ?? ?? ?? 48 89 44 24 60 48 85 C0 74 0D 48 8B C8 E8 ?? ?? ?? ?? 48 8B F8 EB 02 33 FF 48 8B 4B 38 48 3B CF "
      "74 13 48 85 C9 74 0A 48 8B 01 BA 01 00 00 00 FF 10 48 89 7B 38 33 C0 EB 5B B9 80 01 00 00 E8 ?? ?? ?? ?? "
      "48 89 44 24 60 48 85 C0 74 11 48 8B 53 08 48 8B C8 E8 ?? ?? ?? ?? 48 8B F8", 0x172B3B0u, 0x172C040u },
    /* Mod sound banks (modsound.c): vtable slots and one direct call, no steal. Re-find through the strings
     * "sound/soundbanks/%s/" (LoadBanks), "force load success id %6d : %s" (the per-bank wrapper) and
     * "s_loadBanks" (its console function), and the resolver vtable after AudioFileResolverInit. */
    { "AudioLoadBanks",     /* void(hardware): idSoundHardware_WWise vtable +0x30. Init.bnk, doom_initial, initial.pck,
                             * then ListFiles("sound/soundbanks/pc/", "bnk") through the per-bank wrapper. */
      "40 55 41 54 41 55 41 56 41 57 48 81 EC F0 02 00 00 48 8D 6C 24 30 48 C7 45 10 FE FF FF FF "
      "48 89 9D F0 02 00 00 48 89 B5 F8 02 00 00 48 89 BD 00 03 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C5 "
      "48 89 85 B0 02 00 00 48 8B F1 48 8D 4D 50 E8", 0x19F6340u, 0x1A123F0u },
    { "AudioBankSubmit",    /* int(hardware, const char *file): name normalised, listed-bank filter (_sp, _snapmaps,
                             * initial), then async LoadBank with the "async load success id %6d : %s" callback. */
      "48 8B C4 55 48 8D A8 38 FF FF FF 48 81 EC C0 01 00 00 48 C7 44 24 38 FE FF FF FF 48 89 58 08 "
      "48 89 70 18 48 89 78 20 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 B0 00 00 00 48 8B F2 48 8B D9 BF 01 00 00 00",
      0x19F6A20u, 0x1A12AD0u },
    { "AudioFileOpenName",  /* AKRESULT(resolver, const wchar_t *name, mode, flags, bool *sync, AkFileDesc *): packages
                             * at resolver+0x648 first, then the default blocking hook (CreateFileW, device +0x630). */
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 4C 8B 74 24 78 49 8B F9 "
      "45 8B F8 48 8B EA 48 8B F1 45 85 C0 0F 85 B0 00 00 00 4D 85 C9 0F 84 A7 00 00 00 41 8B 01 85 C0 75 5F "
      "41 39 41 04 75 59 48 8B 99 48 06 00 00", 0x19F6D60u, 0x1A12E10u },
    { "SoundLoadBanksCmd",  /* s_loadBanks / s_reloadAudioEvents: events registration on soundSystem, then
                             * soundSystem+0x140 (the hardware) vtable +0x30. modsound decodes both addresses. */
      "48 83 EC 28 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 48 8B 01 48 83 C4 28 48 FF 60 30",
      0x1689010u, 0x16895F0u },
    /* Stock banks on demand (modsound.c): the load the per-bank wrapper makes once its listed-bank
     * filter passes, called directly for a stock bank the filter skips in SnapMap
     * (doom_weapon_sp.bnk). Called, never hooked. */
    { "AudioLoadBankAsync", /* AKRESULT AK::SoundEngine::LoadBank(const char *name, AkBankCallbackFunc, void *cookie,
                             * AkMemPoolId, AkBankID *out): GetIDFromString, *out = id, then the bank manager's queue
                             * (+0x18). */
      "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00 00 00 41 8B F9 49 8B F0 48 8B DA E8 ?? ?? ?? ?? 48 8B 8C 24 D0 00 "
      "00 00 48 8D 54 24 60 89 44 24 40 48 89 5C 24 28 48 89 74 24 30 89 01",
      0x1D28A60u, 0x1D42FE0u },
    { "AudioCookieNew",     /* void *operator new(size_t): the engine allocator with its new-handler retry; the
                             * wrapper's cookie (0x130 bytes). */
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F9 EB 20 48 8B 35 ?? ?? ?? ?? 48 85 F6 74 21 48 8B CE E8 ?? ?? "
      "?? ?? 48 8B CF FF D6 85 C0 74 10 48 8B CF",
      0x1B2BD1Cu, 0x1B4623Cu },
    { "AudioBankLoadCallback", /* void(AkBankID, const void *, AKRESULT, AkMemPoolId, void *cookie): prints "async load
                                * success id %6d : %s" (or the failure line) with the cookie's name, then deletes the
                                * cookie through its vtable. */
      "40 53 48 83 EC 20 48 8B 5C 24 50 41 8B C0 41 83 F8 01 4C 8B 43 10 75 0B 8B D1 48 8D 0D ?? ?? ?? ?? EB 09 8B D0 48 "
      "8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 03 BA 01 00 00 00 48 8B CB 48 83 C4 20 5B",
      0x19F5B50u, 0x1A11C00u },
    { "AudioBankCookieSite", /* inside AudioBankSubmit after its filter: CMP force-load flag; operator
                              * new(0x130); the cookie ctor; LEA RDX,callback; CALL LoadBank. The ctor (VK
                              * 0x2AF680 / GL 0x2AF840) has 18 identical twins per image. */
      "83 3D ?? ?? ?? ?? 00 75 4D B9 30 01 00 00 E8 ?? ?? ?? ?? 48 89 44 24 40 48 85 C0 74 0E 48 8B 54 24 60 48 8B C8 E8 "
      "?? ?? ?? ?? 90 48 8D 4C 24 30 48 89 4C 24 20 41 83 C9 FF 4C 8B C0 48 8D 15 ?? ?? ?? ?? 48 8B 4C 24 60 E8",
      0x19F6ADFu, 0x1A12B8Fu },
    { "WeaponHudModeCall", /* WeaponInfo::Update: CALL WeaponHudGameMode; TEST AL,AL; JZ; then the widget's weapon decl
                            * at RBX+0x1F8 and its +0x641 flag. modhud
                            * swaps the call's aligned rel32 (no steal). */
      "E8 ?? ?? ?? ?? 84 C0 74 45 48 8B 83 F8 01 00 00 48 85 C0 74 09 80 B8 41 06 00 00 00 75 30", 0xC73F47u, 0xC739C7u },
    { "WeaponHudGameMode", /* bool(game*): game+0x45338 -> +0x18 == 1; modhud checks the decoded call lands here. */
      "48 8B 81 38 53 04 00 83 78 18 01 0F 94 C0 C3", 0x398C50u, 0x398560u },
    /* Publish search tag and delete-time claim release (modpublish.c). Unique on both build 13954591
     * executables. */
    { "MapInfoDeleteDone", /* MapInfo screen My Maps delete success (screen, ctx, const idStr &localId, const idStr &cloudItemId), bound by the delete confirm at VK 1090fc0 / GL 10900d0. Its twin MapInfoUnpublishDone differs at +0xF (mov rdi vs rbx). Steal 14. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 18 48 8B F9 48 85 C0 75 09 48 8B 49 20 E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? "
      "48 8B D8 48 85 C0 74 3F 8B 97 00 03 00 00 48 8B C8 E8 ?? ?? ?? ?? 48 85 C0 74 13 48 8B 08 48 85 C9 74 0B 48 8B 01 BA "
      "03 00 00 00 FF 50 08"
      , 0x1092810u, 0x1091920u },
    { "PublishStart", /* (editorLocal, overwrite): adds or removes the reserved map:dev / map:dlc1 tags on the edit's tag list (edit+0x998, idList<idStr>), arms PublishAfterSave. Hooked (steal 15) to arm the search tag for the local save that follows; its list grow (+0xB3) and idStr assign (+0xD5) calls are bound to append the tag. */
      "4C 8B DC 57 41 56 41 57 48 81 EC 90 00 00 00 48 C7 44 24 20 FE FF FF FF 49 89 5B 10 49 89 6B 18 49 89 73 20 48 8B 05 "
      "?? ?? ?? ??"
      , 0x119AD00u, 0x1199F60u },
    /* The publish screens' FINISH step (modpublish.c): the MapProperties PUBLISH case calls the gate (editor,
     * 1, 1), the screens' close, then PublishStart(editor, state+0x21). The gate call is repointed at a near
     * relay that holds a map with mods; the dialog's show and EditorFrame's input call are only read. */
    { "PublishFinishGateCall",
      "E8 ?? ?? ?? ?? 84 C0 0F 85 ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ?? 0F B6 56 21 48 8B CF E8 ?? ?? ?? ??"
      , 0x1190362u, 0x118F4E2u },
    { "EditorGdmShow", /* (dialog [editor+0x21088]+0x8E8, descriptor 0xD0): title, text, labels, kind +0xC0 */
      "40 55 56 57 48 81 EC C0 00 00 00 48 C7 44 24 50 FE FF FF FF 48 89 9C 24 F0 00 00 00 48 8B 05 ?? ?? ?? ?? "
      "48 33 C4 48 89 84 24 B8 00 00 00 48 8B F2 48 8B F9 E8 ?? ?? ?? ?? 84 C0 0F 84"
      , 0x128F0E0u, 0x128E730u },
    { "CloudSaveSlotReadCall", /* the cloud-save request's ReadLocalSavedMapText(model->localId, ...): the read the
                                * published copy is made at (modpublish.c eng_cloud_read). Read, never hooked. */
      "E8 ?? ?? ?? ?? 44 8B F8 85 C0 0F 84 EF 00 00 00"
      , 0x11BE407u, 0x11BD7D7u },
    { "CloudSaveMetaReadCall", /* the cloud-save request's ReadLocalSaveMeta(model->localId, &model, ...): the slot's
                                * metadata into the model it uploads; relayed so the published copy's declChecksum is
                                * its own text's (modpublish.c eng_cloud_meta_detour). */
      "E8 ?? ?? ?? ?? 44 8B E0 85 C0 0F 84 C9 00 00 00"
      , 0x11BE673u, 0x11BDA43u },
    { "NewSavedMapDeclChecksumCall", /* CreateLocalSavedMapInternal: model.declChecksum (+0xB8) = id's hash of the
                                      * map text; read for that hash function and the field, never hooked. */
      "E8 ?? ?? ?? ?? 89 87 B8 00 00 00 E8"
      , 0x11BEF65u, 0x11BE335u },
    { "LocalSaveDeclChecksumCall", /* the local save: the same hash over the saved JSON into the slot's declChecksum */
      "E8 ?? ?? ?? ?? 89 06 B0 01 EB 02 32 C0"
      , 0x11C539Cu, 0x11C476Cu },
    { "EditorGdmAnswerCall", /* EditorFrame: the dialog's input, then +0xA2C bit 0 cleared once it is answered */
      "E8 ?? ?? ?? ?? 44 38 BB D8 01 00 00 0F 84 ?? ?? ?? ?? 48 8B 86 88 10 02 00 83 A0 2C 0A 00 00 FE"
      , 0x118301Bu, 0x118217Bu },
    { "PublishedPrevQuery", /* (ctx, const char *parentItemId, const char *cursor, ok, fail): the maps_pub_prev_pub search for the items the player published from one cloud-saved item; ok gets idList<idPublishedMapModel> (stride 0x588, id idStr at +0). Not hooked: called by the delete check. */
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 C8 FE FF FF 48 81 EC 38 02 00 00 48 C7 45 E0 FE FF FF FF 48 8B 05 "
      "?? ?? ?? ?? 48 33 C4 48 89 85 20 01 00 00 4D 8B E1 49 8B F0 4C 8B EA 48 8B D9 48 89 4D D0 4C 8B B5 A0 01 00 00"
      , 0x11C4160u, 0x11C3530u },
    { "RibbonNodeBirth",
      "48 8B C4 55 53 56 41 54 41 56 48 8D 68 B8 48 81 EC 20 01 00 00 48 83 79 48 00 "
      "4D 8B E1 49 8B F0 44 8B F2 48 8B D9", 0x18144f0u, 0x18152c0u },
    { "RibbonDrawBeam",
      "4C 8B DC 4D 89 4B 20 89 54 24 10 55 57 41 54 41 56 49 8D AB 28 FF FF FF 48 81 EC B8 01 00 00 83 79 1C 02",
      0x1815930u, 0x1816700u },
    { "SnapEncounterSpawnMembers",
      "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D A8 48 FE FF FF 48 81 EC 90 02 00 00 "
      "48 C7 45 D0 FE FF FF FF 48 89 58 10 48 89 70 18 48 89 78 20", 0x73c670u, 0x73bed0u },
    { "SnapEncounterChooseActor",
      "48 8B C4 41 54 41 56 41 57 48 83 EC 40 48 C7 40 C8 FE FF FF FF "
      "48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 44 8B E2 4C 8B F9 33 ED", 0x736ce0u, 0x736530u },
    /* Scene nodes play at the player (modscene_place.c).
     * Unique on both build 13954591 executables. */
    { "SceneInteractionDoAction", /* idSnapMapAction_Interaction::DoAction(this, activator), vtable +0x8E8 (VK vtable 0x142186FD0 / GL 0x1421A0D20): for each target (+0x3F0, count +0x3F8, 0x20-byte references) posts the interaction-action event with the action int at +0xCA8 and the activator, or the target itself when it is NULL. Steal 17. */
      "4C 8B DC 55 57 41 56 48 83 EC 60 8B 81 F8 03 00 00 33 FF 4C 8B F2 48 8B E9 85 C0 0F 8E B5 00 00 00 49 89 5B 10 49 89 73 18 33 F6 3B F8 7D 3D "
      "48 8B 9D F0 03 00 00 48 03 DE 8B 03 48 8D 53 04 3B 02 75 1B 3D FE FF FF 01 74 1C 48 83 7B 08 00 75 15 48 83 3D ?? ?? ?? ?? 00 74 0B 48 8B D3 "
      "48 8B CB E8 ?? ?? ?? ?? 48 8B 5B 08 EB 02 33 DB 48 85 DB 74 3F 4D 85 F6 48 8D 4C 24 48 49 8B D6 48 0F 44 D3 E8 ?? ?? ?? ?? 8B 95 A8 0C 00 00 "
      "4C 8D 4C 24 30 89 54 24 38 45 33 C0 48 8D 15 ?? ?? ?? ?? C6 44 24 30 69"
      , 0x9DCCC0u, 0x9DBFB0u },
    { "InteractableUsedOutput", /* idInteractable vtable +0xAA0 (this): FireOutput(this, SNAP_EVENT_INTERACTABLE_USED = 0x33, the user entity at +0x5208 after refreshing its reference at +0x5200), tail-jumped. Reached from the interactable's event dispatcher; the only FireOutput call site that loads 0x33 into EDX. Steal 17. */
      "48 89 5C 24 08 57 48 83 EC 20 48 8D 99 00 52 00 00 48 8B F9 8B 03 48 8D 53 04 3B 02 75 1B 3D FE FF FF 01 74 1C 48 83 7B 08 00 75 15 "
      "48 83 3D ?? ?? ?? ?? 00 74 0B 48 8B D3 48 8B CB E8 ?? ?? ?? ?? 4C 8B 43 08 BA 33 00 00 00 48 8B CF 48 8B 5C 24 30 48 83 C4 20 5F E9"
      , 0x91EA30u, 0x91DB40u },
    { "InteractionOnActionRequest", /* idInteractionComponent::OnActionRequest(this, owner, const idInteractionAction_t *, requester) -> bool: false when +0x70 is NULL, else loads requester+0x388 (its name) for the debug line before any check, so a NULL requester faults (the interactable's sync-end reset, idInteractable vtable +0xA38, sends action 3 with its stored user). Steal 14. */
      "48 89 6C 24 18 56 41 56 41 57 48 83 EC 30 48 83 79 70 00 4D 8B F1 4D 8B F8 48 8B EA 48 8B F1 75 11 32 C0 48 8B 6C 24 60 48 83 C4 30 41 5F "
      "41 5E 5E C3 0F B6 89 71 09 00 00 4C 8D 05 ?? ?? ?? ?? 48 89 5C 24 50 48 8D 15 ?? ?? ?? ?? 48 89 7C 24 58 E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? "
      "49 8B BE 88 03 00 00 48 8B 9D 88 03 00 00"
      , 0x6BEE80u, 0x6BE150u },
    /* Load-time fault recovery (fault_shield/load_screen_stop.c): idCommonLocal::CancelMapChange(common, arg),
     * common vtable +0x28, reached from Frame's idException catch; its 16 KB stack buffer, then the MOV R8B,1 /
     * MOVZX EBP,DL / MOV RDI,RCX setup. The first 15 bytes are the stolen window. */
    { "CancelMapChange",
      "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 B8 30 40 00 00 E8 ?? ?? ?? ?? "
      "48 2B E0 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 20 40 00 00 41 B0 01 0F B6 EA "
      "48 8B F9 41 0F B6 D0 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? "
      "48 8B 01 FF 50 38 0F B6 F0"
      , 0x1586720u, 0x15877B0u },
    /* idLoadScreen::LevelLoadCompleted(idLoadScreen *): sets the loading-screen thread's
     * stop byte (+0x4B1), waits for the thread, then renderer vtable +0xF0 and +0xB8. */
    { "LevelLoadCompleted",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? "
      "83 3D ?? ?? ?? ?? 00 7E 12 48 8B 03 C6 80 B1 04 00 00 01 48 8B 0B E8 ?? ?? ?? ?? "
      "48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 F0 00 00 00 48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 B8 00 00 00"
      , 0x1676770u, 0x16774B0u },
    /* Fault shield (fault_shield/shield_sigs.c). */
    /* Recoverable Error(6) wrapper, not the shared dispatcher; the level
     * immediate distinguishes it from FatalError7. Class-B recovery supplies fmt in RCX. */
    { "Error6",
      "48 89 4C 24 08 48 89 54 24 10 4C 89 44 24 18 4C 89 4C 24 20 48 83 EC 28 "
      "E8 ?? ?? ?? ?? 48 8B 54 24 30 4C 8D 44 24 38 B9 06 00 00 00",
      0x282B50u, 0x282D40u },
    /* FatalError7 differs from Error6 at MOV ECX,7 (+0x27); recovery.c patches that
     * immediate to request the recoverable exception class. */
    { "FatalError7",
      "48 89 4C 24 08 48 89 54 24 10 4C 89 44 24 18 4C 89 4C 24 20 48 83 EC 28 "
      "E8 ?? ?? ?? ?? 48 8B 54 24 30 4C 8D 44 24 38 B9 07 00 00 00",
      0x282B90u, 0x282D80u },
    /* idParmState::AllocParmState(state, idDeclRenderParm *) -> slot: takes the kind's range from decl+0x6C,
     * then the slot a holder of the same name has or the first empty one, else Error6 "failed to allocate %s
     * parm state". parmslots.c detours its first 15 bytes so a parm past a full range shares a slot. */
    { "ParmStateAlloc",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 63 42 6C 48 8D 35 "
      "?? ?? ?? ?? 45 33 F6 48 8B EA 4C 8B D9 45 8B D6 45 8B CE 83 F8 12 0F 87 B4 00 00 00 48 8D 0D",
      0x199D000u, 0x19918D0u },
    /* idCommonLocal::Frame, the recovery frame-hook target; recovery.c steals its
     * first 15 bytes (five pushes and MOV EAX,0x11DC0), compared exactly before the detour. */
    { "Frame",
      "40 57 41 54 41 55 41 56 41 57 B8 C0 ?? 01 00 E8 ?? ?? ?? ?? 48 2B E0",
      0x159D930u, 0x159E9A0u },
    /* Connection resolver entry; start of the Class-A repair range. */
    { "Resolver",
      "44 89 4C 24 20 4C 89 44 24 18 48 89 54 24 10 48 89 4C 24 08 55 53 56 57 "
      "41 54 41 55 41 56 41 57 48 8D 6C 24 E9 48 81 EC 88 00 00 00",
      0x123C660u, 0x123BB00u },
    /* GetProfileUsername(idStr *out): the signed-in Bethesda.net account's name, the one the main menu's "Signed in
     * as" shows; 1 with it assigned, 0 (string untouched) with no account. Takes the lock of its account object, so
     * main thread only. */
    { "GetProfileUsername",
      "40 56 57 41 56 48 83 EC 50 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 70 48 89 AC 24 80 00 00 00 4C 8B F1 "
      "33 DB 89 5C 24 78 48 8B 0D ?? ?? ?? ?? 48 8B 01 33 D2 FF 50 48 90 E8 ?? ?? ?? ?? 48 8B E8 48 85 C0 74 1D",
      0x1209920u, 0x1208C50u },
    /* Built-in vanilla fixes (vanilla_fixes.c): idImageAtlas constructor and Clear (16-byte PI prologue
     * steals), idList<uint8_t>::Resize for growing the decal atlas tile grid, and idDeclGameMode
     * challenge-table builder. */
    { "ImageAtlasCtor",
      "48 8B C4 48 89 48 08 55 41 56 41 57 48 8D 68 B9",
      0x18AAF00u, 0x18A1230u },
    { "ImageAtlasClear",
      "48 8B C4 41 54 41 56 41 57 48 81 EC F0 00 00 00 48 C7 44 24 70 FE FF FF FF 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 48 8B F9 45 33 E4",
      0x18ABA20u, 0x18A1D10u },
    { "IdListByteResize",
      "48 89 5C 24 08 48 89 74 24 18 57 48 83 EC 40 48 63 F2 48 8B D9 85 D2 7F 46 "
      "0F B6 41 13 33 FF 84 C0 74 06 2C 03 3C 01 77 21 48 8B 11 48 85 D2 74 13 "
      "48 8B 0D ?? ?? ?? ?? 41 B8 10 00 00 00 48 8B 01 FF 50 10 "
      "48 89 3B 89 7B 0C 89 7B 08 B0 01 48 8B 5C 24 50 48 8B 74 24 60 48 83 C4 40 5F C3 "
      "8B 41 0C 3B F0 0F 84 EC 00 00 00",
      0x349D20u, 0x15E3460u },
    { "GameModeBuildChallengeTable",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 63 35",
      0xFDC080u, 0xFDB600u },
    { NULL, NULL, 0 }   /* terminator */
};
