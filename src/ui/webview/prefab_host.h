/* prefab_host.h -- decisions the WebView host makes for the Prefabs tab, free of window and engine state
 * (tests/prefab_host_test.cpp): Create's precheck (PrefabPopulate refuses a hovered entity outside the selection
 * like an empty selection, so the host tells them apart), a move that keeps a prefab with its details file, and
 * the live Limits gate. A prefab's kind is its top-level
 * "~type" (idSnapMap = module, idSnapEntityPrefab = object); the list reads a file's tail, where the engine writes
 * "~type" second to last, so the last one before the snapmap-plus block is the top-level one. */
#ifndef SNAPMAP_PLUS_PREFAB_HOST_H
#define SNAPMAP_PLUS_PREFAB_HOST_H

#include <string.h>
#include <string>
#include "prefab_block.h"

namespace sh_prefab_host {

enum {
    CREATE_GO = -1,
    CREATE_EMPTY = 0,              /* nothing selected */
    CREATE_NO_HOVER = 2,           /* nothing hovered: the copy check needs a hovered, selected entity */
    CREATE_HOVER_UNSELECTED = 4    /* the hovered entity is not selected */
};

/* hovered is the editor's hovered entity id, -1 for none; have_hover false
 * when this backend cannot say (the copy check then decides alone). */
inline int create_precheck(const int *selected, int count, int hovered, bool have_hover)
{
    if (count <= 0) return CREATE_EMPTY;
    if (!have_hover) return CREATE_GO;
    if (hovered < 0) return CREATE_NO_HOVER;
    for (int i = 0; i < count; i++)
        if (selected[i] == hovered) return CREATE_GO;
    return CREATE_HOVER_UNSELECTED;
}

/* The top-level "~type" of a prefab file from its whole text or its tail;
 * "" when the text names none. */
inline std::string top_type_of_tail(const char *text, size_t len)
{
    if (!text || !len) return std::string();
    size_t end = len;
    sh_prefab_block_span span;
    if (sh_prefab_block_find_tail(text, len, &span) == 1 && span.cut_at <= len) end = span.cut_at;
    std::string region(text, end);
    size_t t = region.rfind("\"~type\"");
    if (t == std::string::npos) return std::string();
    size_t c = region.find(':', t + 7);
    if (c == std::string::npos) return std::string();
    size_t q1 = region.find('"', c + 1);
    if (q1 == std::string::npos) return std::string();
    for (size_t p = c + 1; p < q1; p++)
        if (region[p] != ' ' && region[p] != '\t' && region[p] != '\r' && region[p] != '\n') return std::string();
    size_t q2 = region.find('"', q1 + 1);
    if (q2 == std::string::npos) return std::string();
    return region.substr(q1 + 1, q2 - q1 - 1);
}

/* "modules", "objects", or "" when the type is neither (the caller falls back
 * to the view's "kind"). */
inline const char *kind_of_type(const std::string &type)
{
    if (type == "idSnapMap") return "modules";
    if (type == "idSnapEntityPrefab") return "objects";
    return "";
}

/* A prefab or folder name (UTF-8): the one rule the backend uses too
 * (prefab_block.h, sh_prefab_block_valid_name). */
inline bool valid_name(const std::string &n)
{
    return n.find('\0') == std::string::npos && sh_prefab_block_valid_name(n.c_str()) == 1;
}

/* The details file older releases kept beside a prefab (<name>.meta.json; only the installer reads it): its
 * path for a prefab's, "" when the path is not a .json file. */
inline std::string sidecar_path(const std::string &prefab_path)
{
    const size_t n = prefab_path.size();
    if (n <= 5 || prefab_path.compare(n - 5, 5, ".json") != 0) return std::string();
    return prefab_path.substr(0, n - 5) + ".meta.json";
}

enum {
    MOVE_OK = 1,
    MOVE_FAILED = 0,          /* the file system refused; nothing moved */
    MOVE_SIDECAR_TAKEN = -1   /* a details file of that name is already at the destination; nothing moved */
};

/* Move or rename a prefab file together with the details file beside it, so a prefab an earlier release saved
 * keeps what the installer will convert: both arrive or neither moves. A destination that already holds a
 * details file of that name is refused, because the prefab would take another prefab's details. exists(path)
 * and move(from, to) are the file system. */
template <class Exists, class Move>
inline int move_with_sidecar(const std::string &from, const std::string &to, Exists exists, Move move)
{
    const std::string side_from = sidecar_path(from), side_to = sidecar_path(to);
    if (side_from.empty() || side_to.empty()) return MOVE_FAILED;
    if (exists(side_to)) return MOVE_SIDECAR_TAKEN;
    const bool carried = exists(side_from);
    if (!move(from, to)) return MOVE_FAILED;
    if (carried && !move(side_from, side_to)) {
        move(to, from);
        return MOVE_FAILED;
    }
    return MOVE_OK;
}

/* The live usage gate. */
struct usage_gate {
    std::string last;
    bool primed = false;
    /* True when (usage, held) differs from what was last posted; records it. */
    bool changed(const std::string &usage, const std::string &held)
    {
        std::string key = usage + '\n' + held;
        if (primed && key == last) return false;
        last = key;
        primed = true;
        return true;
    }
};

}  // namespace sh_prefab_host

#endif
