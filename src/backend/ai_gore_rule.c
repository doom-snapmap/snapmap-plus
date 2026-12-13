/* ai_gore_rule.c -- pure predicates for null-goreGraph guarding and generic-demon gore init. */
#include "ai_gore.h"

int sh_ai_gore_has_graph(const void *gore_graph)
{
    return gore_graph != NULL;
}

int sh_ai_gore_subgraph_fallback(void)
{
    return -1;
}

int sh_ai_gore_should_init(const void *behavior_decl, int monster_type,
                           const void *gore_graph, const void *gore_owner, int gore_cvar)
{
    if (!behavior_decl || monster_type != SH_AG_MONSTER_GENERIC) return 0;
    if (!gore_graph || gore_owner != NULL) return 0;
    return gore_cvar != 0;
}
