/* webview_queue_test.cpp -- unit tests for UiCommandQueue (src/ui/webview/webview_queue.h):
 * verifies FIFO preservation for user actions, intentional latest-wins coalescing with
 * selection/sound/timeline barriers, distinct-eid resolution preservation, and thread safety. */
#include <cassert>
#include <cstdio>
#include <deque>
#include <thread>
#include <vector>

#include "webview_queue.h"

static void test_user_actions_never_drop_or_overwrite()
{
    UiCommandQueue q;

    UiPendingCommand s1;
    s1.kind = UiCmdKind::SaveEntity;
    s1.eid = 10;
    s1.displayname = "Alpha";
    q.push(std::move(s1));

    UiPendingCommand s2;
    s2.kind = UiCmdKind::SaveEntity;
    s2.eid = 20;
    s2.displayname = "Beta";
    q.push(std::move(s2));

    UiPendingCommand d1;
    d1.kind = UiCmdKind::DeleteEntities;
    d1.eids = {1, 2};
    q.push(std::move(d1));

    UiPendingCommand d2;
    d2.kind = UiCmdKind::DeleteEntities;
    d2.eids = {3};
    q.push(std::move(d2));

    UiPendingCommand r1;
    r1.kind = UiCmdKind::RenamePrefab;
    r1.old_name = "A";
    r1.new_name = "B";
    q.push(std::move(r1));

    UiPendingCommand r2;
    r2.kind = UiCmdKind::RenamePrefab;
    r2.old_name = "C";
    r2.new_name = "D";
    q.push(std::move(r2));

    std::deque<UiPendingCommand> out;
    q.drain(out);
    assert(q.empty());
    assert(out.size() == 6);
    assert(out[0].kind == UiCmdKind::SaveEntity && out[0].eid == 10 && out[0].displayname == "Alpha");
    assert(out[1].kind == UiCmdKind::SaveEntity && out[1].eid == 20 && out[1].displayname == "Beta");
    assert(out[2].kind == UiCmdKind::DeleteEntities && out[2].eids.size() == 2);
    assert(out[3].kind == UiCmdKind::DeleteEntities && out[3].eids.size() == 1 && out[3].eids[0] == 3);
    assert(out[4].kind == UiCmdKind::RenamePrefab && out[4].old_name == "A" && out[4].new_name == "B");
    assert(out[5].kind == UiCmdKind::RenamePrefab && out[5].old_name == "C" && out[5].new_name == "D");
}

static void test_selection_coalescing_respects_barriers()
{
    UiCommandQueue q;

    UiPendingCommand sel1;
    sel1.kind = UiCmdKind::SelectInEditor;
    sel1.eids = {1, 2};
    q.push(std::move(sel1));

    UiPendingCommand sel2;
    sel2.kind = UiCmdKind::SelectInEditor;
    sel2.eids = {5};
    q.push(std::move(sel2));

    /* CreatePrefab reads editor selection, so it acts as a barrier. */
    UiPendingCommand cp;
    cp.kind = UiCmdKind::CreatePrefab;
    cp.name = "MyPrefab";
    q.push(std::move(cp));

    UiPendingCommand sel3;
    sel3.kind = UiCmdKind::SelectInEditor;
    sel3.eids = {9};
    q.push(std::move(sel3));

    /* Deselect after the barrier replaces sel3, not sel2. */
    UiPendingCommand desel;
    desel.kind = UiCmdKind::Deselect;
    q.push(std::move(desel));

    std::deque<UiPendingCommand> out;
    q.drain(out);
    assert(out.size() == 3);
    assert(out[0].kind == UiCmdKind::SelectInEditor && out[0].eids.size() == 1 && out[0].eids[0] == 5);
    assert(out[1].kind == UiCmdKind::CreatePrefab && out[1].name == "MyPrefab");
    assert(out[2].kind == UiCmdKind::Deselect);
}

static void test_cam_and_sound_coalescing()
{
    UiCommandQueue q;

    /* Partial axis updates merge into one CamSet. */
    UiPendingCommand c1;
    c1.kind = UiCmdKind::CamSet;
    c1.has_cam_x = true;
    c1.cam_xyz[0] = 100.0f;
    q.push(std::move(c1));

    UiPendingCommand c2;
    c2.kind = UiCmdKind::CamSet;
    c2.has_cam_y = true;
    c2.cam_xyz[1] = 200.0f;
    q.push(std::move(c2));

    /* SoundSession before SoundPreview preserves order; repeated SoundPreviews coalesce. */
    UiPendingCommand ss;
    ss.kind = UiCmdKind::SoundSession;
    ss.context = 1;
    q.push(std::move(ss));

    UiPendingCommand sp1;
    sp1.kind = UiCmdKind::SoundPreview;
    sp1.name = "sound/a";
    sp1.context = 1;
    q.push(std::move(sp1));

    UiPendingCommand sp2;
    sp2.kind = UiCmdKind::SoundPreview;
    sp2.name = "sound/b";
    sp2.context = 2;
    sp2.has_volume = true;
    sp2.volume = 0.5f;
    q.push(std::move(sp2));

    std::deque<UiPendingCommand> out;
    q.drain(out);
    assert(out.size() == 3);
    assert(out[0].kind == UiCmdKind::CamSet && out[0].has_cam_x && out[0].has_cam_y && !out[0].has_cam_z);
    assert(out[0].cam_xyz[0] == 100.0f && out[0].cam_xyz[1] == 200.0f);
    assert(out[1].kind == UiCmdKind::SoundSession && out[1].context == 1);
    assert(out[2].kind == UiCmdKind::SoundPreview && out[2].name == "sound/b" && out[2].context == 2 &&
           out[2].has_volume && out[2].volume == 0.5f);
}

static void test_timeline_and_resolve_inherit()
{
    UiCommandQueue q;

    /* Distinct ResolveEntityInherit targets must all survive; exact duplicates coalesce. */
    for (int eid : {11, 22, 11, 33}) {
        UiPendingCommand r;
        r.kind = UiCmdKind::ResolveEntityInherit;
        r.eid = eid;
        q.push(std::move(r));
    }

    /* OpenTimeline coalesces unless separated by SaveTimeline. */
    UiPendingCommand o1;
    o1.kind = UiCmdKind::OpenTimeline;
    o1.eid = 4;
    q.push(std::move(o1));

    UiPendingCommand o2;
    o2.kind = UiCmdKind::OpenTimeline;
    o2.eid = 7;
    q.push(std::move(o2));

    UiPendingCommand st;
    st.kind = UiCmdKind::SaveTimeline;
    st.eid = 7;
    st.json = "{}";
    q.push(std::move(st));

    UiPendingCommand o3;
    o3.kind = UiCmdKind::OpenTimeline;
    o3.eid = 8;
    q.push(std::move(o3));

    /* Save readback (for_save = true) must never coalesce with browse opens before or after it. */
    UiPendingCommand osave;
    osave.kind = UiCmdKind::OpenTimeline;
    osave.eid = 8;
    osave.for_save = true;
    q.push(std::move(osave));

    UiPendingCommand o4;
    o4.kind = UiCmdKind::OpenTimeline;
    o4.eid = 9;
    q.push(std::move(o4));

    std::deque<UiPendingCommand> out;
    q.drain(out);
    assert(out.size() == 8);
    assert(out[0].kind == UiCmdKind::ResolveEntityInherit && out[0].eid == 11);
    assert(out[1].kind == UiCmdKind::ResolveEntityInherit && out[1].eid == 22);
    assert(out[2].kind == UiCmdKind::ResolveEntityInherit && out[2].eid == 33);
    assert(out[3].kind == UiCmdKind::OpenTimeline && out[3].eid == 7 && !out[3].for_save);
    assert(out[4].kind == UiCmdKind::SaveTimeline && out[4].eid == 7);
    assert(out[5].kind == UiCmdKind::OpenTimeline && out[5].eid == 8 && !out[5].for_save);
    assert(out[6].kind == UiCmdKind::OpenTimeline && out[6].eid == 8 && out[6].for_save);
    assert(out[7].kind == UiCmdKind::OpenTimeline && out[7].eid == 9 && !out[7].for_save);
}

static void test_concurrent_push_and_drain()
{
    UiCommandQueue q;
    static constexpr int kPerThread = 500;
    static constexpr int kThreads = 4;
    std::vector<std::thread> producers;
    for (int t = 0; t < kThreads; ++t) {
        producers.emplace_back([&q, t]() {
            for (int i = 0; i < kPerThread; ++i) {
                UiPendingCommand cmd;
                cmd.kind = UiCmdKind::CreateFolder;
                cmd.eid = t * kPerThread + i;
                q.push(std::move(cmd));
            }
        });
    }

    int drained_total = 0;
    for (int round = 0; round < 50; ++round) {
        std::deque<UiPendingCommand> batch;
        q.drain(batch);
        drained_total += (int)batch.size();
        std::this_thread::yield();
    }
    for (auto &th : producers) th.join();
    {
        std::deque<UiPendingCommand> rest;
        q.drain(rest);
        drained_total += (int)rest.size();
    }
    assert(drained_total == kPerThread * kThreads);
    assert(q.empty());
}

int main()
{
    test_user_actions_never_drop_or_overwrite();
    test_selection_coalescing_respects_barriers();
    test_cam_and_sound_coalescing();
    test_timeline_and_resolve_inherit();
    test_concurrent_push_and_drain();
    std::printf("webview_queue_test: all checks passed\n");
    return 0;
}
