/* Thread-safe deferred command queue for the WebView2 UI host.
 * Replaces individual g_pending_* flag/payload globals with a mutex-guarded
 * std::deque<UiPendingCommand> so queued user actions never collide or drop
 * each other while intentional latest-wins updates coalesce cleanly. */
#pragma once

#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

enum class UiCmdKind {
    /* Main-thread editor edits */
    SaveEntity,
    DeleteEntities,
    SelectInEditor,
    Deselect,
    SetDisplayNames,
    CamSet,

    /* Prefab and folder operations */
    CreatePrefab,
    CreateModulePrefab,
    DeletePrefab,
    DeletePrefabs,
    RenamePrefab,
    LoadPrefab,
    CreateFolder,
    RenameFolder,
    DeleteFolder,
    MovePrefab,
    MovePrefabs,

    /* Entity and module asset placement */
    NewEntity,
    PlaceModuleAsset,

    /* Sound preview */
    SoundSession,
    SoundPreviewParams,
    SoundPreview,

    /* Timeline and entity serialization */
    OpenTimeline,
    ResolveEntityInherit,
    SaveTimeline
};

struct UiPendingCommand {
    UiCmdKind kind = UiCmdKind::Deselect;

    int eid = -1;
    int context = 0;        /* LoadPrefab editor context, SoundSession on/off, SoundPreview seq */
    int resume_seq = 0;     /* LoadPrefab carried-mods resume sequence */

    std::string name;
    std::string folder;
    std::string target_folder;
    std::string old_name;
    std::string new_name;
    std::string decl;
    std::string classname;
    std::string inherit;
    std::string displayname;
    std::string json;
    std::string label;

    std::vector<int> eids;
    std::vector<std::string> names;
    std::vector<std::string> folders;

    float cam_xyz[3] = {0.0f, 0.0f, 0.0f};
    bool has_cam_x = false;
    bool has_cam_y = false;
    bool has_cam_z = false;

    bool has_volume = false;
    bool has_speed = false;
    bool for_save = false;  /* OpenTimeline readback for Save must not coalesce */
    float volume = 1.0f;
    float speed = 1.0f;
};

class UiCommandQueue {
public:
    void push(UiPendingCommand cmd)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (try_coalesce_locked(cmd)) return;
        queue_.push_back(std::move(cmd));
    }

    void drain(std::deque<UiPendingCommand> &out)
    {
        std::lock_guard<std::mutex> lock(mu_);
        out.swap(queue_);
    }

    bool empty() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return queue_.empty();
    }

    size_t size() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return queue_.size();
    }

private:
    static bool is_selection_barrier(UiCmdKind k)
    {
        return k == UiCmdKind::CreatePrefab ||
               k == UiCmdKind::CreateModulePrefab ||
               k == UiCmdKind::NewEntity ||
               k == UiCmdKind::LoadPrefab;
    }

    bool try_coalesce_locked(UiPendingCommand &cmd)
    {
        switch (cmd.kind) {
        case UiCmdKind::SelectInEditor:
        case UiCmdKind::Deselect:
            /* Latest selection wins, without reordering across commands that inspect selection. */
            for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
                if (is_selection_barrier(it->kind)) break;
                if (it->kind == UiCmdKind::SelectInEditor || it->kind == UiCmdKind::Deselect) {
                    *it = std::move(cmd);
                    return true;
                }
            }
            return false;

        case UiCmdKind::CamSet:
            /* Latest camera coordinates win; merge partial axis updates. */
            for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
                if (it->kind == UiCmdKind::CamSet) {
                    if (cmd.has_cam_x) { it->cam_xyz[0] = cmd.cam_xyz[0]; it->has_cam_x = true; }
                    if (cmd.has_cam_y) { it->cam_xyz[1] = cmd.cam_xyz[1]; it->has_cam_y = true; }
                    if (cmd.has_cam_z) { it->cam_xyz[2] = cmd.cam_xyz[2]; it->has_cam_z = true; }
                    return true;
                }
            }
            return false;

        case UiCmdKind::SoundSession:
            /* Coalesce redundant toggles unless a playback request sits between them. */
            for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
                if (it->kind == UiCmdKind::SoundPreview) break;
                if (it->kind == UiCmdKind::SoundSession) {
                    it->context = cmd.context;
                    return true;
                }
            }
            return false;

        case UiCmdKind::SoundPreviewParams:
            /* Coalesce live volume/speed slider scrubs without crossing a queued playback request. */
            for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
                if (it->kind == UiCmdKind::SoundPreview) break;
                if (it->kind == UiCmdKind::SoundPreviewParams) {
                    if (cmd.has_volume) { it->volume = cmd.volume; it->has_volume = true; }
                    if (cmd.has_speed)  { it->speed  = cmd.speed;  it->has_speed  = true; }
                    return true;
                }
            }
            return false;

        case UiCmdKind::SoundPreview:
            /* Keep the latest sound preview request before drain, preserving session boundaries. */
            for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
                if (it->kind == UiCmdKind::SoundSession) break;
                if (it->kind == UiCmdKind::SoundPreview) {
                    it->name = std::move(cmd.name);
                    it->context = cmd.context;
                    if (cmd.has_volume) { it->volume = cmd.volume; it->has_volume = true; }
                    if (cmd.has_speed)  { it->speed  = cmd.speed;  it->has_speed  = true; }
                    return true;
                }
            }
            return false;

        case UiCmdKind::OpenTimeline:
            /* Save readbacks never coalesce; latest timeline browse open wins unless a save or save readback is ahead. */
            if (cmd.for_save) return false;
            for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
                if (it->kind == UiCmdKind::SaveTimeline || (it->kind == UiCmdKind::OpenTimeline && it->for_save)) break;
                if (it->kind == UiCmdKind::OpenTimeline) {
                    it->eid = cmd.eid;
                    return true;
                }
            }
            return false;

        case UiCmdKind::ResolveEntityInherit:
            /* Deduplicate identical entity target queries while preserving distinct entity IDs. */
            for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
                if (it->kind == UiCmdKind::ResolveEntityInherit && it->eid == cmd.eid) {
                    return true;
                }
            }
            return false;

        default:
            /* User actions (save, delete, prefab/folder mutations, placements, etc.) never coalesce. */
            return false;
        }
    }

    mutable std::mutex mu_;
    std::deque<UiPendingCommand> queue_;
};
