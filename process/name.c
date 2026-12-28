// Process names, where the kernel cuts them short.
#include <cosmo.h>
#include <string.h>

#include "backend.h"

void process_name_complete(struct process_info *info, const char *path)
{
  const char *base = strrchr(path, '/');

  base = base ? base+1 : path;

  // A file renamed since it was started no longer matches the name.
  if (!strncmp(base, info->name, strlen(info->name)))
    strlcpy(info->name, base, sizeof(info->name));
}
