// Reading values whose size isn't known beforehand.
#include <cosmo.h>
#include <errno.h>
#include <stdlib.h>

#include "sysctl.h"

void *sysctl_read(int *name, unsigned count, size_t *size)
{
  void *value = 0, *new;

  for (;;) {
    if (sysctl(name, count, 0, size, 0, 0)) break;

    // Leave room for what is added after the size was read.
    *size += *size/4;
    if (!(new = realloc(value, *size))) break;
    value = new;
    if (!sysctl(name, count, value, size, 0, 0)) return value;

    // ENOMEM: even more was added, so ask for the size again.
    if (errno != ENOMEM) break;
  }
  free(value);

  return 0;
}
