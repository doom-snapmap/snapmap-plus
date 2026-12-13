#ifndef SNAPMAP_PLUS_ACTOR_CLEANUP_H
#define SNAPMAP_PLUS_ACTOR_CLEANUP_H

#include "signatures.h"

/* Stock actors can lose a model or attacker in a map without any mod rows. */
int sh_actor_cleanup_install(const sig_result *results, size_t count, const uint8_t *base);

#endif
