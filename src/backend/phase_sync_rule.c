/* phase_sync_rule.c -- pure bounds rule for idAnimStack::syncData indexing (phase_sync.h). */
#include "phase_sync.h"

int sh_ps_leaf_valid(const void *sync_list, int sync_num, int leaf_index)
{
    if (!sync_list || sync_num <= 0) return 0;
    return leaf_index >= 0 && leaf_index < sync_num;
}
