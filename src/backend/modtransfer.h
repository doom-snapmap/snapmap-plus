/* Per-batch transfer state. Only canonical manifests supply the allowed file hashes and lengths. */
#ifndef SNAPMAP_PLUS_MODTRANSFER_H
#define SNAPMAP_PLUS_MODTRANSFER_H
#include "modcache.h"
#include "mp_json.h"
#ifdef SH_TRANSFER_BENCH
extern volatile long sh_transfer_recipe_hits, sh_transfer_recipe_checks, sh_transfer_early_bands;
#endif

typedef int (*sh_transfer_action)(void *context, size_t index, const modnet_io *io);
int sh_transfer_parallel(size_t n, sh_transfer_action run, void *context, const modnet_io *io);
typedef struct sh_transfer_plan sh_transfer_plan;
void sh_transfer_free(sh_transfer_plan *plan);
int sh_transfer_begin(const modnet_begin_item *items, size_t n, const modnet_signer *signer, const modnet_io *io,
                      sh_transfer_plan **out, int *held, unsigned long long *missing_bytes, char **why);
int sh_transfer_send(const sh_transfer_plan *plan, const modnet_signer *signer, const modnet_io *io,
                     sh_cache_upload_stats *stats, char **why);

typedef struct sh_transfer_file {
    const char *sha;
    unsigned long long size;
    char *stage;
    int ready;
} sh_transfer_file;
/* An unavailable plan route returns MODNET_E_NOT_FOUND. Once a plan is accepted, transfer errors
 * never redirect the batch to a legacy endpoint. The caller owns plan and all staging files. */
int sh_transfer_query(const char *const *units, size_t n, const char *const *exclude, size_t nexclude,
                      const modnet_io *io, mpj **plan, int *offline);
int sh_transfer_get(const mpj *plan, sh_transfer_file *files, size_t n, const modnet_io *io);
#endif
