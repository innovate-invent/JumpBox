/* device-id.c - A USB device's vendor and product IDs
 *
 * Copyright 2026 The JumpBox authors
 */
#include <errno.h>
#include <stdlib.h>

#include "channel.h"

int channel_usb_id(const char *id, int *vendor, int *product)
{
  int *parts[] = {vendor, product}, i, digits;
  char digit[2] = {0}, *end;

  for (i = 0; i < 2; i++) {
    *parts[i] = 0;
    for (digits = 0; (digit[0] = *id); digits++, id++) {
      long v = strtol(digit, &end, 16);

      if (end == digit) break;
      *parts[i] = *parts[i] << 4 | v;
    }
    if (digits < 1 || digits > 4 || *id++ != (i ? 0 : ':')) {
      errno = EINVAL;
      return -1;
    }
  }

  return 0;
}
