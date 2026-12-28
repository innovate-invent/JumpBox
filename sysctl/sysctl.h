// sysctl() on macOS and the BSDs, for every backend that needs it. Each
// subsystem's object has a copy of its own.
#ifndef JUMPBOX_SYSCTL_H
#define JUMPBOX_SYSCTL_H

#include <stddef.h>

// Read the whole value of a sysctl() name with count parts, which may grow
// meanwhile. Returns it, to be freed, with its bytes in *size, or 0 with
// errno set.
void *sysctl_read(int *name, unsigned count, size_t *size);

#endif
