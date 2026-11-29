/* phase_sync_test.c -- offline unit tests for the phase-sync bounds rule (phase_sync_rule.c). */
#include <stdio.h>
#include "phase_sync.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

int main(void)
{
    int dummy = 0;

    /* Empty table or NULL backing (companion idAnimated with syncDataIndex == -1). */
    CHECK(!sh_ps_leaf_valid(NULL, 0, -1));
    CHECK(!sh_ps_leaf_valid(NULL, 0, 0));
    CHECK(!sh_ps_leaf_valid(NULL, 4, 0));
    CHECK(!sh_ps_leaf_valid(&dummy, 0, 0));
    CHECK(!sh_ps_leaf_valid(&dummy, -1, 0));

    /* Non-empty table with unregistered or out-of-range leaf index. */
    CHECK(!sh_ps_leaf_valid(&dummy, 3, -1));
    CHECK(!sh_ps_leaf_valid(&dummy, 3, -100));
    CHECK(!sh_ps_leaf_valid(&dummy, 3, 3));
    CHECK(!sh_ps_leaf_valid(&dummy, 3, 99));

    /* In-range entries pass through unchanged. */
    CHECK(sh_ps_leaf_valid(&dummy, 1, 0));
    CHECK(sh_ps_leaf_valid(&dummy, 3, 0));
    CHECK(sh_ps_leaf_valid(&dummy, 3, 2));

    if (!g_fail) printf("phase_sync_test: PASS\n");
    return g_fail ? 1 : 0;
}
