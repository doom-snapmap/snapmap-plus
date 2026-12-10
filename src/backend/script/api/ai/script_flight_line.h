/* A straight segment through the current, species-compatible DOOM flight cells. */
#ifndef SH_SCRIPT_FLIGHT_LINE_H
#define SH_SCRIPT_FLIGHT_LINE_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    void *vtable;
    float center[3], half[3];
    uint8_t links[80];
    uint32_t monster, padding;
} sh_flight_cell;

typedef struct {
    sh_flight_cell cell;
    const sh_flight_cell *children;
    int count, capacity;
    uint8_t unused[32];
} sh_flight_parent;

typedef struct { double start, end; } sh_flight_interval;

static int sh_flight_intersection(const sh_flight_cell *cell, const float from[3], const float to[3],
                                  sh_flight_interval *span)
{
    span->start = 0;
    span->end = 1;
    for (int axis = 0; axis < 3; ++axis) {
        double lo = (double)cell->center[axis] - cell->half[axis];
        double hi = (double)cell->center[axis] + cell->half[axis];
        double delta = (double)to[axis] - from[axis];
        if (!isfinite(lo) || !isfinite(hi) || hi < lo || !isfinite(delta)) return 0;
        if (delta == 0) {
            if (from[axis] < lo || from[axis] > hi) return 0;
        } else {
            double a = (lo - from[axis]) / delta, b = (hi - from[axis]) / delta;
            if (a > b) { double tmp = a; a = b; b = tmp; }
            if (a > span->start) span->start = a;
            if (b < span->end) span->end = b;
            if (span->start > span->end) return 0;
        }
    }
    return 1;
}

static int sh_flight_interval_order(const void *a, const void *b)
{
    double x = ((const sh_flight_interval *)a)->start, y = ((const sh_flight_interval *)b)->start;
    return (x > y) - (x < y);
}

static int sh_flight_line(const sh_flight_parent *parents, int count, uint32_t monster,
                          const float from[3], const float to[3])
{
    sh_flight_interval local[32], *spans = local;
    size_t used = 0, capacity = sizeof local / sizeof *local;
    int covered = 0;
    double reach = 0;
    for (int i = 0; parents && i < count; ++i) {
        const sh_flight_parent *p = parents + i;
        if (p->cell.monster != 1 && !(monster & p->cell.monster)) continue;
        if (p->count < 0 || p->count > p->capacity || (p->count && !p->children)) goto done;
        const sh_flight_cell *cells = p->count ? p->children : &p->cell;
        for (int j = 0; j < (p->count ? p->count : 1); ++j) {
            sh_flight_interval interval;
            if (!sh_flight_intersection(cells + j, from, to, &interval)) continue;
            if (interval.start == 0 && interval.end == 1) { covered = 1; goto done; }
            if (used == capacity) {
                if (capacity > SIZE_MAX / (2 * sizeof *spans)) goto done;
                sh_flight_interval *next = malloc(2 * capacity * sizeof *spans);
                if (!next) goto done;
                memcpy(next, spans, used * sizeof *next);
                if (spans != local) free(spans);
                spans = next;
                capacity *= 2;
            }
            spans[used++] = interval;
        }
    }
    qsort(spans, used, sizeof *spans, sh_flight_interval_order);
    for (size_t i = 0; i < used && spans[i].start <= reach; ++i) {
        if (spans[i].end > reach) reach = spans[i].end;
    }
    covered = reach == 1;
done:
    if (spans != local) free(spans);
    return covered;
}
#endif
