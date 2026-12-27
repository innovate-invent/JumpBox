/* iokit.h - What the macOS USB and HID channels share of IOKit
 *
 * Copyright 2026 The JumpBox authors
 *
 * Apple's functions are declared from its headers, as an APE is compiled
 * without Apple's SDK. tests/usb-macos-layout.c and tests/hid-macos-layout.c
 * compare the declarations where there is one.
 *
 * Arguments narrower than 32 bits are declared as uint32_t: Apple's arm64
 * calling convention has the caller widen them, which the standard one, that
 * Cosmopolitan is compiled for, doesn't.
 *
 * Cosmopolitan keeps its thread-local storage in register x28 (cosmocc's
 * -ffixed-x28), which Apple's code uses as it likes and puts back before it
 * returns. So while Apple's code runs, no signal handler may, as
 * foreign_tramp.S in Cosmopolitan's libc/dlopen has it too, and a function
 * that it calls must not use errno or anything else thread-local.
 */
#ifndef JUMPBOX_IOKIT_H
#define JUMPBOX_IOKIT_H

#include <signal.h>
#include <stdint.h>

#define IOKIT_FRAMEWORK(name) "/System/Library/Frameworks/" name ".framework/" name

// IOReturn values, from IOKit/IOReturn.h.
#define MACOS_NOT_PRIVILEGED ((int32_t)0xe00002c1)
#define MACOS_EXCLUSIVE_ACCESS ((int32_t)0xe00002c5)
#define MACOS_NOT_PERMITTED ((int32_t)0xe00002e2)
// kCFNumberSInt32Type, a CFNumberType.
#define CF_NUMBER_SINT32 3

extern struct core_foundation {
  void (*Release)(const void *object);
  void *(*StringCreateWithCString)(void *allocator, const char *s, uint32_t encoding);
  uint8_t (*NumberGetValue)(void *number, long type, void *value);
  void *(*RunLoopGetCurrent)(void);
  int32_t (*RunLoopRunInMode)(void *mode, double seconds, uint32_t one_source);
  void **DefaultMode;
} cf;

// Block signals around calls to Apple's code, and restore them, keeping errno.
void iokit_signals_block(sigset_t *old);
void iokit_signals_restore(const sigset_t *old);

// Fill a table of functions from the library at path, with one name for each.
// Returns 0, or -1 with errno set.
int iokit_table_load(const char *path, const char *const *names, int count,
  void *table);

// Find a device by its IDs, which the kernel lists under these names, among
// its objects of a class, or their parents. Offers each to open, which
// returns 0, or -1 with errno set: ENODEV if it isn't one to use. Returns 0
// once one has been opened, or -1 with errno set.
struct iokit_search {
  const char *class, *vendor_key, *product_key;
  int vendor, product;
  int (*open)(void *context, uint32_t service);
  void *context;
};
int iokit_device_open(const struct iokit_search *search);

// A CFStringRef to release, or 0.
void *iokit_string(const char *s);

// What the kernel lists under name for service or a parent, to release, or 0.
void *iokit_property(uint32_t service, const char *name);

// Let one callback that is due run, waiting up to seconds for it. Returns 1
// if any may have, 0 if none was due, or -1 with errno set.
int iokit_callbacks_run(double seconds);

// The errno for the IOReturn of an attempt to open a device.
int iokit_open_error(int32_t result);

#endif
