// Process listing: what the systems with sysctl() share.
#include <cosmo.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "backend.h"

void *process_sysctl_read(int *name, unsigned count, size_t *size)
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

void process_name_complete(struct process_info *info, const char *path)
{
  const char *base = strrchr(path, '/');

  base = base ? base+1 : path;

  // A file renamed since it was started no longer matches the name.
  if (!strncmp(base, info->name, strlen(info->name)))
    strlcpy(info->name, base, sizeof(info->name));
}
