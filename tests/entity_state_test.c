/* One Entity State edit (entity_state.h) against a recording engine: the order the steps reach the engine in,
 * the single redraw, the refusal of an inherit no editor row serves, and the pair a rebuilt body replaced. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/backend/entity_state.h"

typedef struct fake {
    char cls[64], inh[64], body[256], name[64];
    char log[1024];
    const void *bound;
    int rebuilds, refreshes, commits, activations, toasts;
    int refuse_pair, refuse_activation, refuse_rebuild, rebuild_faults, write_fault_on;
    int writes;
    const char *rowless;          /* an inherit no row serves */
    const char *body_sets_inherit; /* the reparse takes this inherit from the rebuilt text */
} fake;

static const int ROW_A = 1, ROW_B = 2, ROW_PLAIN = 3;

static void note(fake *f, const char *what)
{
    strcat_s(f->log, sizeof f->log, what);
    strcat_s(f->log, sizeof f->log, ";");
}

static int read_pair(void *ctx, int id, char *cls, char *inh, size_t cap)
{
    fake *f = (fake *)ctx;
    if (id != 7) return 0;
    strcpy_s(cls, cap, f->cls);
    strcpy_s(inh, cap, f->inh);
    return 1;
}
static int pair_ok(void *ctx, int id, const char *cls, const char *inh)
{
    fake *f = (fake *)ctx;
    (void)id; (void)cls; (void)inh;
    note(f, "check");
    return !f->refuse_pair;
}
static int write_pair(void *ctx, int id, const char *cls, const char *inh)
{
    fake *f = (fake *)ctx;
    (void)id;
    if (f->write_fault_on && ++f->writes == f->write_fault_on) { note(f, "pair-fault"); return SH_EDIT_PAIR_PARTIAL; }
    if (cls) strcpy_s(f->cls, sizeof f->cls, cls);
    if (inh) strcpy_s(f->inh, sizeof f->inh, inh);
    note(f, "pair");
    return SH_EDIT_PAIR_APPLIED;
}
static int activate(void *ctx, int id, const char *cls, const char *inh)
{
    fake *f = (fake *)ctx;
    (void)id; (void)cls;
    /* Activation reads the map, so the pair must already be the one the map will hold. */
    f->activations++;
    note(f, "activate");
    return !inh || !f->refuse_activation;
}
static const void *row_for(void *ctx, int id, const char *cls, const char *inh)
{
    fake *f = (fake *)ctx;
    (void)id; (void)cls;
    note(f, "row");
    if (f->rowless && !strcmp(inh, f->rowless)) return NULL;
    if (!strcmp(inh, "demon/a")) return &ROW_A;
    if (!strcmp(inh, "demon/b")) return &ROW_B;
    return &ROW_PLAIN;
}
static void no_row(void *ctx, int id, const char *inh)
{
    fake *f = (fake *)ctx;
    (void)id; (void)inh;
    f->toasts++;
    note(f, "no-row");
}
static char *current_text(void *ctx, int id)
{
    fake *f = (fake *)ctx;
    (void)id;
    note(f, "read-body");
    return _strdup(f->body);
}
static char *own_text(void *ctx, int id, const char *text, const char *old_inh, const char *new_inh)
{
    fake *f = (fake *)ctx;
    char *out = (char *)malloc(512);
    (void)id;
    assert(out);
    _snprintf_s(out, 512, _TRUNCATE, "own(%s|%s>%s)", text, old_inh ? old_inh : "-", new_inh);
    note(f, "own");
    return out;
}
static void release(void *ctx, char *text) { (void)ctx; free(text); }
static int rebuild(void *ctx, int id, const char *own)
{
    fake *f = (fake *)ctx;
    (void)id;
    /* The body parses under the pair the edit chose, with its content already active. */
    if (f->refuse_rebuild) return SH_EDIT_PAIR_REFUSED;
    strcpy_s(f->body, sizeof f->body, own);
    f->rebuilds++;
    note(f, "rebuild");
    if (f->body_sets_inherit) strcpy_s(f->inh, sizeof f->inh, f->body_sets_inherit);
    return f->rebuild_faults ? SH_EDIT_PAIR_PARTIAL : SH_EDIT_PAIR_APPLIED;
}
static void bind_row(void *ctx, int id, const void *row)
{
    fake *f = (fake *)ctx;
    (void)id;
    /* The row is bound to the rebuilt definition, never to the one the entity is leaving. */
    assert(f->rebuilds == 1 && f->refreshes == 0);
    f->bound = row;
    note(f, "bind");
}
static void set_displayname(void *ctx, int id, const char *name)
{
    fake *f = (fake *)ctx;
    (void)id;
    strcpy_s(f->name, sizeof f->name, name);
    note(f, "name");
}
static void commit(void *ctx, int id)
{
    fake *f = (fake *)ctx;
    (void)id;
    f->commits++;
    note(f, "commit");
}
static void refresh(void *ctx, int id)
{
    fake *f = (fake *)ctx;
    (void)id;
    /* The one redraw sees the finished state: committed, and bound when the inherit moved. */
    assert(f->commits == 1);
    f->refreshes++;
    note(f, "refresh");
}

static const sh_entity_state_ops OPS = {
    read_pair, pair_ok, write_pair, activate, row_for, no_row, current_text, own_text, release,
    rebuild, bind_row, set_displayname, commit, refresh
};

static void start(fake *f, const char *cls, const char *inh, const char *body)
{
    memset(f, 0, sizeof *f);
    strcpy_s(f->cls, sizeof f->cls, cls);
    strcpy_s(f->inh, sizeof f->inh, inh);
    strcpy_s(f->body, sizeof f->body, body);
    strcpy_s(f->name, sizeof f->name, "old name");
}

static void expect_log(const fake *f, const char *want)
{
    if (strcmp(f->log, want)) {
        printf("FAIL\n--- got\n%s\n--- want\n%s\n", f->log, want);
        assert(0);
    }
}

int main(void)
{
    fake f;

    /* Class, inherit, body and name in one edit: the pair, its content, its row, the body, the row binding,
     * the name, one undo step, one redraw. Nothing draws the entity before the body is rebuilt. */
    start(&f, "idEntity", "plain", "old");
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", "typed", "new name") == SH_EDIT_PAIR_APPLIED);
    expect_log(&f, "check;pair;activate;row;own;rebuild;bind;name;commit;refresh;");
    assert(!strcmp(f.cls, "idAI2") && !strcmp(f.inh, "demon/a") && f.bound == &ROW_A);
    assert(!strcmp(f.body, "own(typed|plain>demon/a)") && !strcmp(f.name, "new name"));
    assert(f.rebuilds == 1 && f.refreshes == 1 && f.commits == 1 && f.activations == 1);

    /* The pair alone (SnapStack, the one-field calls): the entity's effective body is rebased, not lost. */
    start(&f, "idAI2", "demon/a", "effective");
    assert(sh_entity_state_apply(&OPS, &f, 7, NULL, "demon/b", NULL, NULL) == SH_EDIT_PAIR_APPLIED);
    expect_log(&f, "check;pair;activate;row;read-body;own;rebuild;bind;commit;refresh;");
    assert(!strcmp(f.body, "own(effective|demon/a>demon/b)") && f.bound == &ROW_B && f.refreshes == 1);

    /* A class change keeps the inherit: no activation, no row change, the body is not rebased. */
    start(&f, "idEntity", "plain", "effective");
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "", NULL, NULL) == SH_EDIT_PAIR_APPLIED);
    expect_log(&f, "check;pair;row;read-body;own;rebuild;commit;refresh;");
    assert(!strcmp(f.body, "own(effective|->plain)") && !f.bound && !f.activations && f.refreshes == 1);

    /* The body alone, and the pair spelled unchanged: no pair write, no activation before the rebuild. */
    start(&f, "idAI2", "demon/a", "old");
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", "typed", NULL) == SH_EDIT_PAIR_APPLIED);
    expect_log(&f, "own;rebuild;commit;refresh;");
    assert(!strcmp(f.body, "own(typed|->demon/a)") && f.refreshes == 1);

    /* The name alone: no rebuild at all. */
    start(&f, "idAI2", "demon/a", "old");
    assert(sh_entity_state_apply(&OPS, &f, 7, NULL, NULL, NULL, "renamed") == SH_EDIT_PAIR_APPLIED);
    expect_log(&f, "name;commit;refresh;");
    assert(!f.rebuilds && !strcmp(f.body, "old"));

    /* Nothing to change is settled without touching the entity; nothing asked is refused. */
    start(&f, "idAI2", "demon/a", "old");
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", NULL, NULL) == SH_EDIT_PAIR_APPLIED);
    expect_log(&f, "");
    assert(sh_entity_state_apply(&OPS, &f, 7, NULL, "", NULL, NULL) == SH_EDIT_PAIR_REFUSED);
    assert(sh_entity_state_apply(&OPS, &f, 8, "idAI2", NULL, NULL, NULL) == SH_EDIT_PAIR_REFUSED);
    expect_log(&f, "");

    /* A pair the class rules refuse changes nothing and draws nothing. */
    start(&f, "idEntity", "plain", "old");
    f.refuse_pair = 1;
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", "typed", "n") == SH_EDIT_PAIR_REFUSED);
    expect_log(&f, "check;");
    assert(!strcmp(f.cls, "idEntity") && !strcmp(f.inh, "plain") && !strcmp(f.body, "old") &&
           !strcmp(f.name, "old name") && !f.refreshes && !f.commits);

    /* An inherit no editor row serves: the old pair and its content are put back, the player is told, and
     * the body, the name, the undo history and the 3D view are left alone. */
    start(&f, "idEntity", "plain", "old");
    f.rowless = "demon/none";
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/none", "typed", "n") == SH_EDIT_PAIR_REFUSED);
    expect_log(&f, "check;pair;activate;row;pair;activate;no-row;");
    assert(!strcmp(f.cls, "idEntity") && !strcmp(f.inh, "plain") && !strcmp(f.body, "old") &&
           !strcmp(f.name, "old name") && f.toasts == 1 && !f.rebuilds && !f.refreshes && !f.commits && !f.bound);

    start(&f, "idEntity", "plain", "old");
    f.refuse_activation = 1;
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "mods/testpack/actor", "typed", "n") == SH_EDIT_PAIR_REFUSED);
    expect_log(&f, "check;pair;activate;pair;activate;");
    assert(!strcmp(f.cls, "idEntity") && !strcmp(f.inh, "plain") && !strcmp(f.body, "old") && !f.commits);

    /* A mod may have been removed while its entity was selected. */
    start(&f, "idAI2", "mods/testpack/actor", "old");
    f.refuse_activation = 1;
    assert(sh_entity_state_apply(&OPS, &f, 7, NULL, NULL, "typed", NULL) == SH_EDIT_PAIR_REFUSED);
    expect_log(&f, "activate;");
    assert(!strcmp(f.body, "old") && !f.rebuilds && !f.refreshes);

    /* A row is only required for the inherit an edit moves to: a class change on a rowless inherit stands. */
    start(&f, "idEntity", "demon/none", "old");
    f.rowless = "demon/none";
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", NULL, NULL, NULL) == SH_EDIT_PAIR_APPLIED);
    assert(!strcmp(f.cls, "idAI2") && f.refreshes == 1 && !f.toasts);

    /* A body that spells its own inherit: the reparse takes it, and the edit's pair is written back before
     * the row is bound and the entity drawn. */
    start(&f, "idEntity", "plain", "old");
    f.body_sets_inherit = "plain";
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", "typed", NULL) == SH_EDIT_PAIR_APPLIED);
    expect_log(&f, "check;pair;activate;row;own;rebuild;pair;bind;commit;refresh;");
    assert(!strcmp(f.inh, "demon/a") && f.bound == &ROW_A);

    /* A refused rebuild restores the pair. A partial rebuild cannot safely bind or draw the entity. */
    start(&f, "idEntity", "plain", "old");
    f.refuse_rebuild = 1;
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", "typed", NULL) == SH_EDIT_PAIR_REFUSED);
    assert(!strcmp(f.cls, "idEntity") && !strcmp(f.inh, "plain") && !strcmp(f.body, "old"));
    assert(!f.refreshes && !f.commits && !f.bound);
    start(&f, "idEntity", "plain", "old");
    f.rebuild_faults = 1;
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", "typed", NULL) == SH_EDIT_PAIR_PARTIAL);
    assert(!f.bound && !f.refreshes && !f.commits);

    /* A fault while writing the pair stops the edit before anything is rebuilt or drawn. */
    start(&f, "idEntity", "plain", "old");
    f.write_fault_on = 1;
    assert(sh_entity_state_apply(&OPS, &f, 7, "idAI2", "demon/a", "typed", NULL) == SH_EDIT_PAIR_PARTIAL);
    expect_log(&f, "check;pair-fault;");
    assert(!f.rebuilds && !f.refreshes);

    /* The two halves, for a caller that rebuilds the body itself (the entity-text commit): begin writes the
     * pair and finds the row, settle binds it, abort puts the old pair back. */
    {
        sh_entity_state_tx tx;
        start(&f, "idEntity", "plain", "old");
        assert(sh_entity_state_begin(&OPS, &f, 7, "idAI2", "demon/a", &tx) == SH_EDIT_PAIR_APPLIED);
        assert(tx.cls_changed && tx.inh_changed && tx.row == &ROW_A && !strcmp(tx.old_inh, "plain"));
        expect_log(&f, "check;pair;activate;row;");
        f.rebuilds = 1;
        assert(sh_entity_state_settle(&OPS, &f, 7, &tx) == SH_EDIT_PAIR_APPLIED && f.bound == &ROW_A);

        start(&f, "idEntity", "plain", "old");
        assert(sh_entity_state_begin(&OPS, &f, 7, "idAI2", "demon/a", &tx) == SH_EDIT_PAIR_APPLIED);
        sh_entity_state_abort(&OPS, &f, 7, &tx);
        expect_log(&f, "check;pair;activate;row;pair;activate;");
        assert(!strcmp(f.cls, "idEntity") && !strcmp(f.inh, "plain") && !f.bound);

        start(&f, "idEntity", "plain", "old");
        f.rowless = "demon/none";
        assert(sh_entity_state_begin(&OPS, &f, 7, NULL, "demon/none", &tx) == SH_EDIT_PAIR_REFUSED);
        assert(!strcmp(f.inh, "plain") && f.toasts == 1);

        /* An unchanged pair begins and aborts without a write. */
        start(&f, "idEntity", "plain", "old");
        assert(sh_entity_state_begin(&OPS, &f, 7, "idEntity", NULL, &tx) == SH_EDIT_PAIR_APPLIED);
        sh_entity_state_abort(&OPS, &f, 7, &tx);
        expect_log(&f, "");
    }

    printf("entity_state_test: OK\n");
    return 0;
}
