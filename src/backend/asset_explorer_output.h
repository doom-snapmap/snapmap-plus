/* The worker snapshots the pinned source faces before building or writing anything. */
#ifndef SH_ASSET_EXPLORER_OUTPUT_H
#define SH_ASSET_EXPLORER_OUTPUT_H

#include "asset_inspect.h"

int sh_explorer_output(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap);

#endif
