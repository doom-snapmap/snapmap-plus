/* The cache's end-to-end loopback test. Replay exactly the packed bodies and offsets
 * offered by the client, with one transient failure on the final multipart slice. */
typedef struct fast_part {
    char *entries, *bytes;
    char sha[65];
    size_t size, offset, total;
    int put, get;
} fast_part;

static struct {
    char url[64], sha[4][65], hash[2][65];
    char *manifest[2];
    fast_part parts[3];
    int nparts, offers, plans, commits, corrupt, framed;
} fast;

static void fast_offer(SOCKET s, const mpj *objects)
{
    sh_text_buf b = {0};
    int seen = 0;
    CHECK(objects && objects->type == MPJ_ARR && objects->n == 2);
    sh_text_append_str(&b, "{\"plan\":\"abcdef1234567890abcdef1234567890\",\"puts\":[");
    for (int i = 0; objects && i < objects->n; i++) {
        const mpj *o = objects->items[i], *entries = mpj_get(o, "entries"), *parts = mpj_get(o, "parts");
        size_t offset = 0;
        for (int j = 0; entries && j < entries->n; j++) {
            const mpj *e = entries->items[j], *sha = mpj_get(e, "raw_sha256");
            int large = fast.framed && mpj_str_is(sha, fast.sha[3]);
            int compress = mpj_str_is(sha, fast.sha[0]) || large;
            CHECK(mpj_str_is(mpj_get(e, "codec"), compress ? "zstd" : "raw"));
            if (large) {
                const mpj *frames = mpj_get(e, "frames");
                CHECK(frames && frames->n == 3 && mpj_int(mpj_get(e, "stored_size")) < 8192);
            } else if (compress) CHECK(mpj_int(mpj_get(e, "stored_size")) < 512);
            else CHECK(mpj_str_is(mpj_get(e, "stored_sha256"), sha->text));
            seen++;
        }
        for (int j = 0; parts && j < parts->n; j++) {
            if (fast.nparts >= 3) { CHECK(0); break; }
            int k = fast.nparts++;
            fast_part *part = &fast.parts[k];
            const mpj *p = parts->items[j];
            size_t len = 0;
            part->entries = mpj_dump_canonical(entries, &len, NULL, 0);
            part->offset = offset;
            part->total = (size_t)mpj_int(mpj_get(o, "size"));
            part->size = (size_t)mpj_int(mpj_get(p, "size"));
            strcpy_s(part->sha, sizeof part->sha, mpj_get(p, "sha256")->text);
            store_appendf(&b, "%s{\"url\":\"%s/data/%d\",\"size\":%zu,\"sha256\":\"%s\"}",
                          k ? "," : "", fast.url, k, part->size, part->sha);
            offset += part->size;
        }
        CHECK(offset == (size_t)mpj_int(mpj_get(o, "size")));
    }
    CHECK(seen == 4 && fast.nparts == (fast.framed ? 2 : 3));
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
    for (int i = 0; i < fast.nparts; i++) {
        fast_part *p = &fast.parts[i];
        if (fast.framed && i == 1) {
            mpj *entries = mpj_parse(p->entries, strlen(p->entries));
            const mpj *e = entries->items[0], *frames = mpj_get(e, "frames");
            size_t stored = 0, raw = 0;
            for (int j = 0; frames && j < frames->n; j++) {
                const mpj *f = frames->items[j];
                size_t len = (size_t)mpj_int(mpj_get(f, "stored_size"));
                size_t decoded = (size_t)mpj_int(mpj_get(f, "raw_size"));
                const char *sha = mpj_get(f, "stored_sha256")->text;
                store_appendf(&b, ",{\"url\":\"%s/data/%d\",\"object\":\"frames\",\"offset\":%zu,\"size\":%zu,"
                              "\"sha256\":\"%s\",\"entries\":[{\"offset\":%zu,\"stored_size\":%zu,"
                              "\"stored_sha256\":\"%s\",\"codec\":\"zstd\",\"raw_size\":33554439,"
                              "\"raw_sha256\":\"%s\",\"raw_offset\":%zu,\"frame_size\":%zu}]}",
                              fast.url, i, stored, len, sha, stored, len, sha, fast.sha[3], raw, decoded);
                raw += decoded;
                stored += len;
            }
            CHECK(raw == 33554439 && stored == p->size);
            mpj_free(entries);
            continue;
        }
        store_appendf(&b, "%s{\"url\":\"%s/data/%d\",\"object\":\"pack/%zu\",\"offset\":%zu,"
                      "\"size\":%zu,\"entries\":%s}", i ? "," : "", fast.url, i, p->total, p->offset, p->size, p->entries);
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
        if (fast.framed && index == 1) {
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
        if (fast.corrupt && p->offset) p->bytes[0] ^= 1;
        send(s, p->bytes + (start - p->offset), (int)take, 0);
        if (fast.corrupt && p->offset) p->bytes[0] ^= 1;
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

static void test_fast_batch(const char *top, int framed)
{
    memset(&fast, 0, sizeof fast);
    fast.framed = framed;
    printf("-- a shared Zstd pack and a striped file: exact PUTs, one slice retried, cancellation, corruption\n");
    const char *hashes[] = {fast.hash[0], fast.hash[1]};
    const size_t sizes[] = {65536, 8192, 82, (32u << 20) + 7};
    const char *paths[] = {"common.bimage", "small.mega2", "tiny.decl", framed ? "big.bimage" : "big.mega2"};
    sh_key *key = NULL;
    char *why = NULL;
    sh_cache_upload_stats st = {0};
    sh_cache_fetch_stats fs = {0};
    CHECK(stub_start() > 0);
    g_stub.route = fast_route;
    g_stub.large_body = 32u << 20;
    stub_url(fast.url, sizeof fast.url);
    CHECK(modnet_set_base_url(fast.url));
    fast_cache(top, framed ? "frame-author" : "author");
    for (int i = 0; i < 4; i++) {
        char *bytes = malloc(sizes[i]), *src = sh_textf("%s\\blob%d", top, i);
        memset(bytes, "xyBa"[i], sizes[i]);
        sh_mb_sha256_hex(bytes, sizes[i], fast.sha[i]);
        mt_put_file(src, bytes, sizes[i]);
        CHECK(sh_cache_put_blob(src, fast.sha[i], sizes[i]));
        free(src);
        free(bytes);
    }
    for (int i = 0; i < 2; i++) {
        sh_text_buf b = {0};
        sh_text_append_str(&b, "{\"files\":[");
        for (int j = 0; j < 4; j++) if (j == 0 || (j <= 2 ? !i : i))
            store_appendf(&b, "%s{\"path\":\"%s\",\"sha256\":\"%s\",\"size\":%zu}",
                          j ? "," : "", paths[j], fast.sha[j], sizes[j]);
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
    fast_cache(top, framed ? "frame-player" : "player");
    CHECK(!sh_cache_fetch_units(hashes, 2, NULL, &fs));
    CHECK(fast.plans == 1 && fs.ranges && !fs.archive && fs.fetched == 4);
    for (int i = 0; i < fast.nparts; i++) {
        CHECK(fast.parts[i].put == (fast.parts[i].offset ? 2 : 1));
        CHECK(fast.parts[i].get == (framed && i == 1 ? 3 : fast.parts[i].put));
    }
    CHECK(!sh_cache_fetch_units(hashes, 2, NULL, &fs) && !fs.fetched && fast.plans == 1);
    for (int i = 0; i < 4; i++) {
        char *file = sh_cache_blob_path(fast.sha[i]), digest[65];
        unsigned long long size;
        CHECK(file && sh_mb_sha256_file(file, &size, digest) && size == sizes[i] && !strcmp(fast.sha[i], digest));
        free(file);
    }
    if (framed) goto done;
    fast_cache(top, "corrupt");
    fast.corrupt = 1;
    CHECK(sh_cache_fetch_units(hashes, 2, NULL, &fs) > 0 && !sh_cache_blob_path(fast.sha[3]));
    fast.corrupt = 0;
    fast_cache(top, "cancel");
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
