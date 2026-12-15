#ifndef SH_SNAPPACK_PYRAMID_H
#define SH_SNAPPACK_PYRAMID_H
#include "snappack_hdp.h"
#include "snappack.h"
#define SPK_HEADER_BYTES 368u
#define SPK_CELLS 349527u
#define SPK_PAGE_CAP (16+3*65535+2048)

typedef struct spk_directory {
    size_t table, index;
    unsigned count;
} spk_directory;
int spk_locate(spk_directory *d, const uint8_t *file, size_t n);

typedef struct spk_board {
    const uint8_t *data, *index, *table;
    unsigned start[13], x, y;
} spk_board;

/* Validates the geometry, a bijection of cells to level-ordered pages
 * and the entire page table before any worker can use it. */
int spk_board_open(spk_board *b, const uint8_t *file, size_t n);
typedef uint8_t spk_pixels[3][128][128][4];
int spk_page_decode(spk_hdp *h, const uint8_t *src, size_t len, spk_pixels pixels);
size_t spk_page_encode(spk_hdp *h, const spk_pixels pixels, uint8_t *dst);

/* A baker appends pages in cell order and can remap the completed
 * output for the next level. No worker reads a level still being built. */
typedef struct spk_baker {
    void *context;
    int (*append)(void *, unsigned, unsigned, const uint8_t *, size_t);
    int (*advance)(void *, spk_board *);
} spk_baker;
int spk_pyramid_bake(spk_board *board, spk_baker *writer);
int spk_pyramid_match(spk_board *board, uint8_t *matches);
int spk_pyramid_restore(spk_board *board, uint8_t *file, const uint8_t *matches, spk_wait_fn wait, void *context);
#endif
