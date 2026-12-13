/* ai_gore_test.c -- offline unit tests for null-goreGraph guarding and generic-demon spawn
 * gore initialization predicates (ai_gore_rule.c). */
#include <stdio.h>
#include "ai_gore.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

int main(void)
{
    int beh = 0, graph = 0, owner = 0;

    /* Null vs live goreGraph and GetSubGraphIndex fallback contract (-1). */
    CHECK(!sh_ai_gore_has_graph(NULL));
    CHECK(sh_ai_gore_has_graph(&graph));
    CHECK(sh_ai_gore_subgraph_fallback() == -1);

    /* Generic demon (AI_MONSTER_GENERIC == 1) with goreGraph, uninitialized owner, cvar enabled. */
    CHECK(sh_ai_gore_should_init(&beh, SH_AG_MONSTER_GENERIC, &graph, NULL, 1));
    CHECK(sh_ai_gore_should_init(&beh, SH_AG_MONSTER_GENERIC, &graph, NULL, -1));

    /* Stock generic placeholders (ai/default, decoy_base, un-reemitted Cosmic Lost Soul) have NULL goreGraph. */
    CHECK(!sh_ai_gore_should_init(&beh, SH_AG_MONSTER_GENERIC, NULL, NULL, 1));

    /* Missing behavior decl, non-generic stock monster types (already initialized by stock Spawn),
     * already-initialized goreComponent (idempotent against script_ai_hooks e_gore_init), or gore disabled. */
    CHECK(!sh_ai_gore_should_init(NULL, SH_AG_MONSTER_GENERIC, &graph, NULL, 1));
    CHECK(!sh_ai_gore_should_init(&beh, 0, &graph, NULL, 1));
    CHECK(!sh_ai_gore_should_init(&beh, 2, &graph, NULL, 1));
    CHECK(!sh_ai_gore_should_init(&beh, 0x8000, &graph, NULL, 1));
    CHECK(!sh_ai_gore_should_init(&beh, SH_AG_MONSTER_GENERIC, &graph, &owner, 1));
    CHECK(!sh_ai_gore_should_init(&beh, SH_AG_MONSTER_GENERIC, &graph, NULL, 0));

    if (!g_fail) printf("ai_gore_test: PASS\n");
    return g_fail ? 1 : 0;
}
