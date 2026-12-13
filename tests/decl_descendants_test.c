#include "../src/backend/decl_descendants.h"
#include <assert.h>
#include <stdio.h>

typedef struct check_order {
    size_t count, *when;
} check_order;

static void record(void *ctx, size_t row)
{
    check_order *order = (check_order *)ctx;
    assert(order->when[row] == 0);
    order->when[row] = ++order->count;
}

static void check_ancestry(void)
{
    int key[16];
    const sh_decl_parent_row rows[] = {
        { key + 0, key + 3 },    /* grandchild */
        { key + 1, key + 2 },    /* child of external root */
        { key + 3, key + 4 },    /* changed child of changed root */
        { key + 5, key + 4 },    /* sibling */
        { key + 6, key + 7 },    /* unrelated */
        { key + 8, key + 9 },    /* cycle and its subtree */
        { key + 9, key + 8 },
        { key + 10, key + 8 },
        { key + 11, key + 11 },  /* self-cycle */
        { key + 4, NULL },       /* changed root, already rebound */
        { key + 12, key + 1 },   /* child on an already settled branch */
        { NULL, key + 4 },
        { key + 13, key + 10 }   /* dependent of a settled cycle */
    };
    const void *roots[] = { key + 3, key + 8, key + 11, key + 2, NULL, key + 4, key + 3 };
    size_t when[sizeof rows / sizeof *rows] = {0};
    check_order order = {0, when};
    assert(sh_decl_reload_descendants(rows, sizeof rows / sizeof *rows, roots, sizeof roots / sizeof *roots,
                                      record, &order));
    assert(order.count == 5);
    assert(when[2] && when[0] > when[2]);
    assert(when[3] && when[1] && when[10] > when[1]);
    const sh_decl_parent_row duplicates[] = { rows[3], rows[0], rows[3] };
    assert(!sh_decl_reload_descendants(duplicates, sizeof duplicates / sizeof *duplicates, roots, sizeof roots / sizeof *roots, record, &order));
    assert(order.count == 5);
    assert(sh_decl_reload_descendants(rows, sizeof rows / sizeof *rows, NULL, 0, record, &order));
    assert(sh_decl_reload_descendants(NULL, 0, roots, sizeof roots / sizeof *roots, record, &order));
}

static void check_deep_chain(void)
{
    const size_t count = 100001;
    sh_decl_parent_row *rows = (sh_decl_parent_row *)calloc(count, sizeof *rows);
    size_t *when = (size_t *)calloc(count, sizeof *when);
    assert(rows && when);
    for (size_t i = 0; i < count; ++i) {
        rows[i].resource = &rows[i];
        if (i + 1 < count) rows[i].parent = &rows[i + 1];
    }
    const void *roots[] = { &rows[count - 1], &rows[count / 2] };
    check_order order = {0, when};
    assert(sh_decl_reload_descendants(rows, count, roots, 2, record, &order));
    assert(order.count == count - 1);
    for (size_t i = 0; i < count; ++i) assert(when[i] == count - i - 1);
    free(when);
    free(rows);
}

int main(void)
{
    check_ancestry();
    check_deep_chain();
    puts("Parent-first descendant reload tests passed.");
    return 0;
}
