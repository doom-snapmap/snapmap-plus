/* Replay the client's packed bodies and offsets, including partial replies and corrupted frames. */
#include <stdint.h>

typedef enum fast_mode { FAST_RAW, FAST_ZSTD, FAST_SPK1, FAST_SAVINGS_FALLBACK } fast_mode;
typedef enum fast_fault { FAST_GOOD, FAST_CORRUPT, FAST_BAD_HEADER, FAST_GAP, FAST_OVERSIZE, FAST_SECOND_HASH } fast_fault;

typedef struct fast_part {
    char *entries, *bytes;
    char sha[65];
    size_t size, offset, total;
    int put, get, frames;
} fast_part;

static struct {
    char url[64], sha[4][65], hash[2][65];
    char *manifest[2];
    size_t sizes[4];
    fast_part parts[4];
    int nparts, offers, plans, commits;
    fast_fault fault;
    fast_mode mode;
} fast;

static void fast_le(unsigned char *dst, uint64_t value, unsigned n)
{
    for (unsigned i = 0; i < n; i++, value >>= 8) dst[i] = (unsigned char)value;
}

static unsigned char *fast_bank(size_t *size)
{
    enum { frames = 1800, payload = frames * 36, wem = 64 + payload, prefix = 52 };
    *size = prefix + wem;
    unsigned char *bank = calloc(1, *size);
    if (!bank) return NULL;
    memcpy(bank, "BKHD", 4);
    fast_le(bank + 4, 16, 4);
    fast_le(bank + 8, 113, 4);
    fast_le(bank + 12, 1, 4);
    memcpy(bank + 24, "DIDX", 4);
    fast_le(bank + 28, 12, 4);
    fast_le(bank + 32, 1, 4);
    fast_le(bank + 40, wem, 4);
    memcpy(bank + 44, "DATA", 4);
    fast_le(bank + 48, wem, 4);
    unsigned char *wave = bank + prefix;
    memcpy(wave, "RIFF", 4);
    fast_le(wave + 4, wem - 8, 4);
    memcpy(wave + 8, "WAVEfmt ", 8);
    fast_le(wave + 16, 24, 4);
    fast_le(wave + 20, 2, 2);
    fast_le(wave + 22, 1, 2);
    fast_le(wave + 24, 48000, 4);
    fast_le(wave + 28, 27000, 4);
    fast_le(wave + 32, 36, 2);
    fast_le(wave + 34, 4, 2);
    fast_le(wave + 36, 6, 2);
    fast_le(wave + 40, 4, 4);
    memcpy(wave + 44, "JUNK", 4);
    fast_le(wave + 48, 4, 4);
    memcpy(wave + 56, "data", 4);
    fast_le(wave + 60, payload, 4);
    for (unsigned i = 0; i < frames; i++) {
        unsigned char *block = wave + 64 + 36 * i;
        fast_le(block, i % 128, 2);
        block[2] = 48;
        memset(block + 4, 0x88, 31);
        block[35] = 0x08;
    }
    return bank;
}

static unsigned fast_page_size(unsigned page)
{
    return 16 + 6000 + (page % 31) * 17;
}

/* Version-2 header, sequential page table, and a full square's cell index.
 * The synthetic plane bytes exercise the codec's verbatim mode. */
static unsigned char *fast_mega2(unsigned pages, int random, size_t *size)
{
    enum { header = 0x170, cells = 349527 };
    static const unsigned fields[] = {0xa63fbb21, 2, 16, 12, 245760, 245760, 2048, 2048,
                                      61440, 61440, 512, 512, 2, 12};
    size_t index = header, at = header;
    uint32_t seed = 0x84321u;
    for (unsigned p = 0; p < pages; p++) index += fast_page_size(p);
    size_t table = index + 4 * cells;
    *size = table + (size_t)pages * 16;
    unsigned char *data = calloc(1, *size);
    if (!data) return NULL;
    for (unsigned i = 0; i < _countof(fields); i++) fast_le(data + 4 * i, fields[i], 4);
    fast_le(data + 0x38, table, 8);
    fast_le(data + 0x40, index, 8);
    fast_le(data + 0x48, pages, 4);
    fast_le(data + 0x4c, cells, 4);
    for (unsigned level = 0, first = 0; level < 12; level++) {
        unsigned side = max(512u >> level, 1u);
        unsigned char *row = data + 0x50 + 24 * level;
        fast_le(row + 8, side, 4);
        fast_le(row + 12, side, 4);
        fast_le(row + 16, first, 4);
        fast_le(row + 20, side * side, 4);
        first += side * side;
    }
    memset(data + index, 0xff, 4 * cells);
    for (unsigned p = 0; p < pages; p++) {
        unsigned len = fast_page_size(p);
        unsigned char *page = data + at;
        page[0] = page[1] = page[2] = 0x1e;
        page[3] = 4;
        page[4] = (unsigned char)((len - 16) >> 8);
        page[5] = (unsigned char)(len - 16);
        page[14] = 0x66;
        page[15] = 0xff;
        if (random) {
            for (unsigned i = 16; i < len; i++) {
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                page[i] = (unsigned char)seed;
            }
        } else {
            memset(page + 16, (int)('a' + p % 19), len - 16);
        }
        fast_le(data + index + 4 * p, p, 4);
        fast_le(data + table + 16 * p, at, 8);
        fast_le(data + table + 16 * p + 8, len, 8);
        at += len;
    }
    return data;
}

static void fast_offer(SOCKET s, const mpj *objects)
{
    sh_text_buf b = {0};
    int seen = 0;
    CHECK(objects && objects->type == MPJ_ARR && objects->n >= 2 && objects->n <= 3);
    sh_text_append_str(&b, "{\"plan\":\"abcdef1234567890abcdef1234567890\",\"puts\":[");
    for (int i = 0; objects && i < objects->n; i++) {
        const mpj *o = objects->items[i], *entries = mpj_get(o, "entries"), *parts = mpj_get(o, "parts");
        size_t offset = 0;
        int nframes = 0;
        for (int j = 0; entries && j < entries->n; j++) {
            const mpj *e = entries->items[j], *sha = mpj_get(e, "raw_sha256");
            int file = 0;
            while (file < 4 && !mpj_str_is(sha, fast.sha[file])) file++;
            CHECK(file < 4);
            /* Plain Zstandard beats SnapPack on the four-page directory.
             * The larger directory benefits from the index transform. */
            const char *codec = file == 0 ? "spk1" : file == 1 && fast.mode == FAST_SPK1 ? "zstd" :
                                file == 3 && fast.mode == FAST_ZSTD ? "zstd" :
                                file == 3 && fast.mode == FAST_SPK1 ? "spk1" : "raw";
            CHECK(mpj_str_is(mpj_get(e, "codec"), codec));
            const mpj *frames = mpj_get(e, "frames");
            if (file == 3 && strcmp(codec, "raw")) {
                nframes = frames ? frames->n : 0;
                CHECK(entries->n == 1 && nframes >= 2 && mpj_int(mpj_get(e, "stored_size")) < (1 << 20));
                if (fast.mode == FAST_ZSTD) CHECK(nframes == 3 && mpj_int(mpj_get(e, "stored_size")) < 8192);
                if (fast.mode == FAST_SPK1 && nframes >= 2) {
                    CHECK(mpj_int(mpj_get(frames->items[0], "raw_size")) % (16 << 20));
                    CHECK(mpj_int(mpj_get(frames->items[0], "raw_size")) !=
                          mpj_int(mpj_get(frames->items[nframes - 1], "raw_size")));
                }
            } else if (strcmp(codec, "raw")) {
                CHECK(!frames && mpj_int(mpj_get(e, "stored_size")) < 8192);
            } else CHECK(!frames && sha && mpj_str_is(mpj_get(e, "stored_sha256"), sha->text));
            seen++;
        }
        for (int j = 0; parts && j < parts->n; j++) {
            if (fast.nparts >= (int)_countof(fast.parts)) { CHECK(0); break; }
            int k = fast.nparts++;
            fast_part *part = &fast.parts[k];
            const mpj *p = parts->items[j];
            size_t len = 0;
            part->entries = mpj_dump_canonical(entries, &len, NULL, 0);
            part->offset = offset;
            part->total = (size_t)mpj_int(mpj_get(o, "size"));
            part->size = (size_t)mpj_int(mpj_get(p, "size"));
            part->frames = nframes;
            strcpy_s(part->sha, sizeof part->sha, mpj_get(p, "sha256")->text);
            store_appendf(&b, "%s{\"url\":\"%s/data/%d\",\"size\":%zu,\"sha256\":\"%s\"}",
                          k ? "," : "", fast.url, k, part->size, part->sha);
            offset += part->size;
        }
        CHECK(offset == (size_t)mpj_int(mpj_get(o, "size")) && (!nframes || parts->n == 1));
    }
    CHECK(seen == 4);
    fast.offers++;
    sh_text_append_str(&b, "]}");
    stub_json(s, 200, b.p);
    free(b.p);
}

static void fast_download_plan(SOCKET s)
{
    sh_text_buf b = {0};
    sh_text_append_str(&b, "{\"units\":[");
    for (int i = 0; i < 2; i++) {
        store_appendf(&b, "%s{\"state\":\"held\",\"hash\":\"%s\",\"manifest\":", i ? "," : "", fast.hash[i]);
        store_append_json_str(&b, fast.manifest[i], strlen(fast.manifest[i]));
        sh_text_append_str(&b, "}");
    }
    sh_text_append_str(&b, "],\"ranges\":[");
    int ranges = 0;
    for (int i = 0; i < fast.nparts; i++) {
        fast_part *p = &fast.parts[i];
        if (p->frames) {
            mpj *entries = mpj_parse(p->entries, strlen(p->entries));
            const mpj *e = entries->items[0], *frames = mpj_get(e, "frames");
            const char *codec = mpj_get(e, "codec")->text;
            size_t stored = 0, raw = 0;
            store_appendf(&b, "%s{\"url\":\"%s/data/%d\",\"object\":\"frames\",\"offset\":0,\"size\":%zu,\"entries\":[",
                          ranges++ ? "," : "", fast.url, i, p->size);
            for (int j = 0; frames && j < frames->n; j++) {
                const mpj *f = frames->items[j];
                size_t len = (size_t)mpj_int(mpj_get(f, "stored_size"));
                size_t decoded = (size_t)mpj_int(mpj_get(f, "raw_size"));
                const char *sha = mpj_get(f, "stored_sha256")->text;
                char bad_sha[65];
                if (!j && fast.fault == FAST_BAD_HEADER) {
                    p->bytes[0] ^= 1;
                    sh_mb_sha256_hex(p->bytes, len, bad_sha);
                    p->bytes[0] ^= 1;
                    sha = bad_sha;
                }
                if (j == 1 && fast.fault == FAST_SECOND_HASH) sha = fast.sha[0];
                size_t dst = raw + (j == 1 && fast.fault == FAST_GAP);
                size_t frame = !j && fast.fault == FAST_OVERSIZE ? (32u << 20) + 1 : decoded;
                store_appendf(&b, "%s{\"offset\":%zu,\"stored_size\":%zu,"
                              "\"stored_sha256\":\"%s\",\"codec\":\"%s\",\"raw_size\":%zu,"
                              "\"raw_sha256\":\"%s\",\"raw_offset\":%zu,\"frame_size\":%zu}",
                              j ? "," : "", stored, len,
                              sha, codec, fast.sizes[3], fast.sha[3], dst, frame);
                raw += decoded;
                stored += len;
            }
            sh_text_append_str(&b, "]}");
            CHECK(raw == fast.sizes[3] && stored == p->size);
            mpj_free(entries);
            continue;
        }
        store_appendf(&b, "%s{\"url\":\"%s/data/%d\",\"object\":\"pack/%zu\",\"offset\":%zu,"
                      "\"size\":%zu,\"entries\":%s}", ranges++ ? "," : "", fast.url, i,
                      p->total, p->offset, p->size, p->entries);
    }
    sh_text_append_str(&b, "]}");
    fast.plans++;
    stub_json(s, 200, b.p);
    free(b.p);
}

static int fast_route(SOCKET s, const char *method, const char *path, const char *body, size_t n)
{
    if (!strcmp(method, "POST")) {
        mpj *doc = mpj_parse_decoded(body, n, 0);
        const mpj *units = mpj_get(doc, "units");
        if (units) CHECK(units->type == MPJ_ARR && units->n == 2);
        if (!strcmp(path, "/mods/download-plan")) fast_download_plan(s);
        else {
            CHECK(strstr(g_stub.head, "X-Publisher-Signature:") != NULL);
            if (!strcmp(path, "/mods/upload-commit")) {
                const mpj *r = mpj_get(doc, "receipts");
                CHECK(r && r->n == fast.nparts);
                for (int i = 0; r && i < r->n; i++) {
                    CHECK(mpj_str_is(mpj_get(r->items[i], "etag"), "checked"));
                    CHECK(mpj_str_is(mpj_get(r->items[i], "receipt"), "bound"));
                }
                fast.commits++;
                stub_json(s, 200, "{\"held\":true}");
            } else if (!strcmp(path, "/mods/upload-plan")) {
                if (units) {
                    char *json = sh_textf("{\"plan\":\"00000000000000000000000000000001\",\"held\":[],"
                                          "\"missing\":[\"%s\",\"%s\",\"%s\",\"%s\"]}",
                                          fast.sha[0], fast.sha[1], fast.sha[2], fast.sha[3]);
                    stub_json(s, 200, json);
                    free(json);
                } else fast_offer(s, mpj_get(doc, "objects"));
            } else { CHECK(0); stub_json(s, 404, "{}"); }
        }
        mpj_free(doc);
        return 1;
    }
    int index = -1;
    if (sscanf_s(path, "/data/%d", &index) != 1 || index < 0 || index >= fast.nparts) return 0;
    fast_part *p = &fast.parts[index];
    CHECK(!strstr(g_stub.head, "X-Publisher-Signature:"));
    if (!strcmp(method, "PUT")) {
        const char response[] = "HTTP/1.1 200 OK\r\nETag: \"checked\"\r\nX-Transfer-Receipt: bound\r\n"
                                "Content-Length: 0\r\nConnection: close\r\n\r\n";
        char digest[65];
        sh_mb_sha256_hex(body, n, digest);
        CHECK(!strcmp(digest, p->sha) && n == p->size);
        CHECK(strstr(g_stub.head, "x-amz-checksum-sha256:") != NULL);
        if (++p->put == 1 && p->offset) { stub_json(s, 503, "{}"); return 1; }
        p->bytes = malloc(n);
        memcpy(p->bytes, body, n);
        send(s, response, (int)sizeof response - 1, 0);
    } else {
        size_t start = p->offset, end = p->offset + p->size - 1;
        const char *range = strstr(g_stub.head, "bytes=");
        if (p->frames) {
            size_t from, to;
            if (!range || sscanf_s(range, "bytes=%zu-%zu", &from, &to) != 2 || from > to || to >= p->size) {
                CHECK(0);
                stub_json(s, 416, "{}");
                return 1;
            }
            start = from;
            end = to;
        } else {
            char *want = sh_textf("bytes=%zu-%zu", start, end);
            CHECK(range && strstr(range, want) == range);
            free(want);
        }
        size_t take = end - start + 1;
        if (++p->get == 1 && p->offset) { stub_json(s, 503, "{}"); return 1; }
        char *header = sh_textf("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %zu-%zu/%zu\r\n"
                                "Content-Length: %zu\r\nConnection: close\r\n\r\n", start, end, p->total, take);
        send(s, header, (int)strlen(header), 0);
        free(header);
        if (fast.mode == FAST_SPK1 && p->frames && p->get == 1) take /= 2;
        int corrupt = (fast.fault == FAST_CORRUPT && (p->offset || (p->frames && !start))) ||
                      (fast.fault == FAST_BAD_HEADER && p->frames && !start);
        if (corrupt) p->bytes[0] ^= 1;
        send(s, p->bytes + (start - p->offset), (int)take, 0);
        if (corrupt) p->bytes[0] ^= 1;
    }
    return 1;
}

static void fast_cancel(void *context, unsigned long long done, unsigned long long total)
{
    if (done && total) InterlockedExchange((volatile LONG *)context, 1);
}

static void fast_cache(const char *top, const char *tag)
{
    char *mods = sh_textf("%s\\fast\\%s\\mods", top, tag);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_set_local(NULL, NULL);
    free(mods);
}

static int fast_gets(void)
{
    int get = 0;
    for (int i = 0; i < fast.nparts; i++) get += fast.parts[i].get;
    return get;
}

static void test_fast_batch(const char *top, fast_mode mode)
{
    static const char *const modes[] = {"raw", "zstd", "spk1", "raw-gate"};
    memset(&fast, 0, sizeof fast);
    fast.mode = mode;
    printf("-- SnapPack sound bank and %s texture transfer: exact PUTs and canonical cached bytes\n", modes[mode]);
    const char *hashes[] = {fast.hash[0], fast.hash[1]};
    const char *paths[] = {"common.bnk", "small.mega2", "tiny.decl", mode == FAST_ZSTD ? "big.bimage" : "big.mega2"};
    sh_key *key = NULL;
    char *why = NULL;
    sh_cache_upload_stats st = {0};
    sh_cache_fetch_stats fs = {0};
    CHECK(stub_start() > 0);
    g_stub.route = fast_route;
    g_stub.large_body = 32u << 20;
    stub_url(fast.url, sizeof fast.url);
    CHECK(modnet_set_base_url(fast.url));
    char tag[64];
    sprintf_s(tag, sizeof tag, "%s-author", modes[mode]);
    fast_cache(top, tag);
    fast.sizes[1] = 8192;
    fast.sizes[2] = 82;
    fast.sizes[3] = (32u << 20) + 7;
    for (int i = 0; i < 4; i++) {
        unsigned char *bytes;
        if (i == 0) bytes = fast_bank(&fast.sizes[i]);
        else if (mode == FAST_SPK1 && (i == 1 || i == 3))
            bytes = fast_mega2(i == 1 ? 4 : 6000, 0, &fast.sizes[i]);
        else if (mode == FAST_SAVINGS_FALLBACK && i == 3)
            bytes = fast_mega2(5000, 1, &fast.sizes[i]);
        else {
            bytes = malloc(fast.sizes[i]);
            if (bytes) memset(bytes, "xyBa"[i], fast.sizes[i]);
        }
        CHECK(bytes);
        if (!bytes) goto done;
        char *src = sh_textf("%s\\blob%d", top, i);
        sh_mb_sha256_hex(bytes, fast.sizes[i], fast.sha[i]);
        mt_put_file(src, (const char *)bytes, fast.sizes[i]);
        CHECK(sh_cache_put_blob(src, fast.sha[i], fast.sizes[i]));
        free(src);
        free(bytes);
    }
    for (int i = 0; i < 2; i++) {
        sh_text_buf b = {0};
        sh_text_append_str(&b, "{\"files\":[");
        for (int j = 0; j < 4; j++) if (j == 0 || (j <= 2 ? !i : i))
            store_appendf(&b, "%s{\"path\":\"%s\",\"sha256\":\"%s\",\"size\":%zu}",
                          j ? "," : "", paths[j], fast.sha[j], fast.sizes[j]);
        store_appendf(&b, "],\"format\":2,\"root\":{\"kind\":\"entity\",\"name\":\"object%d\"}}", i);
        fast.manifest[i] = b.p;
        sh_mb_sha256_hex(b.p, b.n, fast.hash[i]);
        CHECK(sh_cache_put_manifest(fast.hash[i], b.p, b.n));
    }
    CHECK(sh_key_create(&key, &why));
    modnet_signer signer = sh_key_signer(key);
    CHECK(sh_cache_publish_units(hashes, 2, &signer, NULL, &st, &why) == MODNET_OK);
    if (why) fprintf(stderr, "transfer: %s\n", why);
    CHECK(st.held && fast.commits == 1 && fast.offers == 1);
    if (!st.held) goto done;
    sprintf_s(tag, sizeof tag, "%s-player", modes[mode]);
    fast_cache(top, tag);
    CHECK(!sh_cache_fetch_units(hashes, 2, NULL, &fs));
    CHECK(fast.plans == 1 && fs.ranges && !fs.archive && fs.fetched == 4);
    for (int i = 0; i < fast.nparts; i++) {
        fast_part *p = &fast.parts[i];
        CHECK(p->put == (p->offset ? 2 : 1));
        CHECK(p->get == (p->frames ? 1 + (mode == FAST_SPK1) : p->put));
    }
    CHECK(!sh_cache_fetch_units(hashes, 2, NULL, &fs) && !fs.fetched && fast.plans == 1);
    for (int i = 0; i < 4; i++) {
        char *file = sh_cache_blob_path(fast.sha[i]), digest[65];
        unsigned long long size;
        CHECK(file && sh_mb_sha256_file(file, &size, digest) && size == fast.sizes[i] && !strcmp(fast.sha[i], digest));
        free(file);
    }
    if (mode == FAST_SPK1 || mode == FAST_ZSTD) {
        fast_cache(top, mode == FAST_ZSTD ? "zstd-second-hash" : "spk1-second-hash");
        fast.fault = FAST_SECOND_HASH;
        CHECK(sh_cache_fetch_units(hashes, 2, NULL, &fs) > 0 && !sh_cache_blob_path(fast.sha[3]));
    }
    if (mode == FAST_SPK1) {
        fast_cache(top, "spk1-corrupt");
        fast.fault = FAST_CORRUPT;
        CHECK(sh_cache_fetch_units(hashes, 2, NULL, &fs) > 0 && !sh_cache_blob_path(fast.sha[3]));
        fast_cache(top, "spk1-bad-header");
        fast.fault = FAST_BAD_HEADER;
        CHECK(sh_cache_fetch_units(hashes, 2, NULL, &fs) > 0 && !sh_cache_blob_path(fast.sha[3]));
        int gets = fast_gets();
        fast_cache(top, "spk1-gap");
        fast.fault = FAST_GAP;
        CHECK(sh_cache_fetch_units(hashes, 2, NULL, &fs) > 0 && !sh_cache_blob_path(fast.sha[3]));
        CHECK(fast_gets() == gets);
        fast_cache(top, "spk1-oversize");
        fast.fault = FAST_OVERSIZE;
        CHECK(sh_cache_fetch_units(hashes, 2, NULL, &fs) > 0 && !sh_cache_blob_path(fast.sha[3]));
        CHECK(fast_gets() == gets);
        goto done;
    }
    if (mode != FAST_RAW) goto done;
    fast_cache(top, "raw-corrupt");
    fast.fault = FAST_CORRUPT;
    CHECK(sh_cache_fetch_units(hashes, 2, NULL, &fs) > 0 && !sh_cache_blob_path(fast.sha[3]));
    fast.fault = FAST_GOOD;
    fast_cache(top, "raw-cancel");
    volatile LONG cancel = 0;
    modnet_io io = {&cancel, fast_cancel, (void *)&cancel};
    CHECK(sh_cache_fetch_units(hashes, 2, &io, &fs) == -1 && cancel && !sh_cache_blob_path(fast.sha[3]));
    {
        char *root = sh_cache_root(), *glob = sh_textf("%s\\partial\\*.*", root);
        WIN32_FIND_DATAA f;
        HANDLE h = FindFirstFileA(glob, &f);
        if (h != INVALID_HANDLE_VALUE) {
            do { CHECK(!strstr(f.cFileName, ".zip.part") && !strstr(f.cFileName, ".range")); } while (FindNextFileA(h, &f));
            FindClose(h);
        }
        free(glob);
        free(root);
    }
done:
    CHECK(modnet_set_base_url(NULL));
    stub_stop();
    for (int i = 0; i < fast.nparts; i++) { free(fast.parts[i].entries); free(fast.parts[i].bytes); }
    free(fast.manifest[0]);
    free(fast.manifest[1]);
    free(why);
    sh_key_free(key);
    sh_cache_set_mods_root(NULL);
}

#include "pyramid_fixture.h"
#include "modtransfer.h"

#include "snappack_recipe.h"

static void test_recipe_record(const char *top, const char *hash, size_t size, const uint8_t *mask)
{
    wchar_t *root = sh_mb_wpath(top);
    uint8_t flags[6] = {0};
    CHECK(root && spk_recipe_record(root,hash,size,3,6,(uint8_t *)mask,1));
    CHECK(spk_recipe_record(root,hash,size,3,6,flags,0) && flags[3] && !flags[4] && flags[5]);
    CHECK(!spk_recipe_record(root,hash,size+1,3,6,flags,0));
    CHECK(!spk_recipe_record(root,hash,size,2,6,flags,0));
    char digest[65];
    memcpy(digest,hash,65);
    digest[0] = digest[0]=='0' ? '1' : '0';
    CHECK(!spk_recipe_record(root,digest,size,3,6,flags,0));
    char *record = sh_textf("%s\\pyramid\\%s.cache",top,hash);
    size_t n = 0;
    unsigned char *data = sh_mb_read_file(record,8192,&n);
    CHECK(data && n > 84);
    if (data && n > 84) {
        data[n-1] ^= 1;
        mt_put_file(record,(const char *)data,n);
        CHECK(!spk_recipe_record(root,hash,size,3,6,flags,0));
        CHECK(spk_recipe_record(root,hash,size,3,6,NULL,1));
        CHECK(spk_recipe_record(root,hash,size,3,6,flags,0) && flags[3] && flags[4] && flags[5]);
    }
    free(data); free(record); free(root);
}

enum mip_order { TAIL_FIRST, PREFIX_FIRST, CUT_PREFIX, CANCEL_PREFIX, ANY_ORDER };
static int mip_tail_served, mip_prefix_served, mip_cut;
static enum mip_order mip_order;
static volatile LONG mip_cancel;
static int mip_route(SOCKET s, const char *method, const char *path, const char *body, size_t n)
{
    int prefix = !strcmp(path,"/data/0");
    /* Defer one request on this single-threaded stub without depending
     * on thread scheduling or the client's choice of initial request. */
    if ((prefix && !mip_tail_served && mip_order != PREFIX_FIRST && mip_order != ANY_ORDER) ||
        (!prefix && !mip_prefix_served && mip_order == PREFIX_FIRST)) {
        stub_json(s,503,"{}");
        return 1;
    }
    if (prefix && !mip_cut && (mip_order == CUT_PREFIX || mip_order == CANCEL_PREFIX)) {
        fast_part *p = fast.parts;
        char *header = sh_textf("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-%zu/%zu\r\n"
                                "Content-Length: %zu\r\nConnection: close\r\n\r\n",p->size-1,p->total,p->size);
        send(s,header,(int)strlen(header),0);
        free(header);
        /* The first two complete frames are already in the staging view.
         * None may become ready before the retry replaces the range. */
        send(s,p->bytes,(int)p->size-1,0);
        mip_cut = 1;
        if (mip_order == CANCEL_PREFIX) InterlockedExchange(&mip_cancel,1);
        return 1;
    }
    int result = fast_route(s,method,path,body,n);
    if (prefix) mip_prefix_served = 1;
    else mip_tail_served = 1;
    return result;
}

static void test_mip_arrival(const char *top)
{
    puts("-- MEGA2 mixed recipe, both orders, interrupted coalesced L0, cancellation and corrupt frames");
    mip_fixture f = mip_board(0);
    f.file[spk_u64(f.table+16*4)+15] ^= 1;
    spk_span *plan = NULL;
    CHECK(spk_plan(f.file,f.size,&plan)==1 && plan->synth);
    spk_span spans[2] = {{0,f.prefix,0,f.base,SPK_MOD_MEGA2}, *plan};
    spans[1].offset = f.prefix;
    spans[1].size -= f.prefix;
    memset(&fast,0,sizeof fast);
    fast.nparts = 2;
    CHECK(stub_start()>0);
    g_stub.route = mip_route;
    stub_url(fast.url,sizeof fast.url);
    CHECK(modnet_set_base_url(fast.url));
    char hash[65];
    sh_mb_sha256_hex(f.file,f.size,hash);
    test_recipe_record(top,hash,f.size,plan->synth);
    sh_transfer_file target = {hash,f.size,sh_textf("%s\\pyramid.tmp",top)};
    sh_text_buf b = {0};
    sh_text_append_str(&b,"{\"ranges\":[");
    size_t offset = 0;
    for (int i=0; i<2; i++) {
        fast_part *p = fast.parts+i;
        p->bytes = malloc(f.size);
        p->offset = offset;
        p->get = 1; /* disable fast_route's extra retry */
        sh_text_buf entries = {0};
        for (unsigned j = 0; j < (i ? 1 : f.base); j++) {
            spk_span span = spans[i];
            if (!i) {
                span.first = j;
                span.pages = 1;
                span.offset = j ? spk_u64(f.table+16*j) : 0;
                span.size = spk_u64(f.table+16*(j+1))-span.offset;
            }
            unsigned char *dst = (unsigned char *)p->bytes+p->size;
            size_t len = spk_encode(f.file,f.size,&span,dst,f.size-p->size);
            CHECK(len);
            sh_mb_sha256_hex(dst,len,p->sha);
            store_appendf(&entries,"%s{\"offset\":%zu,\"stored_size\":%zu,\"stored_sha256\":\"%s\",\"codec\":\"spk1\","
                          "\"raw_size\":%zu,\"raw_sha256\":\"%s\",\"raw_offset\":%zu,\"frame_size\":%zu}",
                          j ? "," : "",offset+p->size,len,p->sha,f.size,hash,span.offset,span.size);
            p->size += len;
        }
        store_appendf(&b,"%s{\"url\":\"%s/data/%d\",\"offset\":%zu,\"size\":%zu,\"entries\":[%s]}",
                      i ? "," : "",fast.url,i,offset,p->size,entries.p);
        free(entries.p);
        offset += p->size;
    }
    fast.parts[0].total = fast.parts[1].total = offset;
    sh_text_append_str(&b,"]}");
    mpj *doc = mpj_parse(b.p,strlen(b.p));
    CHECK(doc);
    modnet_io io = {&mip_cancel};
    for (int pass = 0; pass < 12; pass++) {
        mip_order = (enum mip_order)(pass%5);
        mip_tail_served = mip_prefix_served = mip_cut = 0;
        target.ready = 0;
        InterlockedExchange(&mip_cancel,0);
        int code = sh_transfer_get(doc,&target,1,&io);
        if (mip_order == CANCEL_PREFIX) CHECK(mip_cut && code==MODNET_E_CANCELLED && !target.ready);
        else {
            CHECK(!code && target.ready && mip_tail_served && mip_prefix_served);
            if (mip_order == CUT_PREFIX) CHECK(mip_cut);
            size_t len = 0;
            unsigned char *file = sh_mb_read_file(target.stage,f.size+1,&len);
            CHECK(file && len == f.size && !memcmp(file,f.file,len));
            free(file);
        }
        CHECK(DeleteFileA(target.stage));
    }
    target.ready = 0;
    mip_order = ANY_ORDER;
    fast.parts[1].bytes[64] ^= 1;
    CHECK(sh_transfer_get(doc,&target,1,NULL)==MODNET_E_HASH && !target.ready);
    CHECK(DeleteFileA(target.stage));
    fast.parts[1].bytes[64] ^= 1;
    /* Repair the transport digest only. Each bad payload CRC still fails. */
    for (int i=0; i<2; i++) {
        mpj *range = mpj_get(doc,"ranges")->items[i];
        mpj *entry = mpj_get(range,"entries")->items[0];
        size_t len = (size_t)mpj_int(mpj_get(entry,"stored_size"));
        char sha[65];
        fast.parts[i].bytes[32] ^= 1;
        sh_mb_sha256_hex(fast.parts[i].bytes,len,sha);
        CHECK(mpj_set(entry,"stored_sha256",mpj_new_str(sha)));
        CHECK(sh_transfer_get(doc,&target,1,NULL)==MODNET_E_HASH && !target.ready);
        CHECK(DeleteFileA(target.stage));
        fast.parts[i].bytes[32] ^= 1;
        sh_mb_sha256_hex(fast.parts[i].bytes,len,sha);
        CHECK(mpj_set(entry,"stored_sha256",mpj_new_str(sha)));
    }
    stub_stop();
    CHECK(modnet_set_base_url(NULL));
    mpj_free(doc);
    free(b.p); free(fast.parts[0].bytes); free(fast.parts[1].bytes);
    free(target.stage); free(plan); free(f.file);
}
