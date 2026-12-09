#ifndef SNAPMAP_PLUS_UNIT_SLICER_H
#define SNAPMAP_PLUS_UNIT_SLICER_H

#include <stdint.h>

/* Build, verify or slice with the native backend. work is the absolute UTF-8
 * directory for relative paths. argv includes an ignored program name. The
 * caller drains writer (a borrowed Windows pipe handle) while the call runs,
 * then closes it. The standalone CLI passes NULL work and zero writer to use
 * its own cwd and streams. */
int sh_unit_run(const char *work, int argc, char **argv, uintptr_t writer);

#endif
