/* iokit-fake.h - What the stand-ins for IOKit's USB and HID parts share
 *
 * Copyright 2026 The JumpBox authors
 */
#ifndef JUMPBOX_IOKIT_FAKE_H
#define JUMPBOX_IOKIT_FAKE_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { \
  printf("FAIL %s:%d: %s (errno %d)\n", __FILE_NAME__, __LINE__, #x, errno); \
  exit(1); } } while (0)

#define VENDOR 0x1209
#define PRODUCT 0x0001
#define ABORTED ((int32_t)0xe00002eb) /* kIOReturnAborted */
#define EXCLUSIVE ((int32_t)0xe00002c5) /* kIOReturnExclusiveAccess */

// Objects that the channel has yet to release.
extern int objects;

struct fake_symbol {
  const char *name;
  void *f;
};
// What each stand-in supplies: the class it has services of, its own
// functions up to one without a name, what the kernel lists under a key for
// services 1 to 3, and a run of the loop that returns what
// CFRunLoopRunInMode() does.
extern const char fake_class[];
extern const struct fake_symbol fake_symbols[];
void *fake_property(uint32_t service, const char *key);
int32_t fake_loop_run(void);

// Stop unless signals are blocked, as they must be in each of Apple's
// functions.
void entered(void);
void cf_release(const void *object);

// Call f as Apple's code may, with something else in register x28.
void fake_call(void *f, const long args[7]);

#endif
