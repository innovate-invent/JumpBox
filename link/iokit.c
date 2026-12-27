/* iokit.c - What the macOS USB and HID channels share of IOKit
 *
 * Copyright 2026 The JumpBox authors
 *
 * Not on Intel Macs: cosmo_dlopen() can't load a library there.
 */
#ifdef __aarch64__
#include <cosmo.h>
#include <errno.h>
#include <string.h>

#include "libc/dlopen/dlfcn.h"

#include "iokit.h"

// CFStringEncoding and IORegistryEntrySearchCFProperty() options:
// kCFStringEncodingASCII, and
// kIORegistryIterateRecursively | kIORegistryIterateParents.
#define ENCODING_ASCII 0x0600
#define SEARCH_PARENTS 3
// CFRunLoopRunInMode(): a source was handled, or none was ready.
#define RUN_HANDLED_SOURCE 4
#define RUN_TIMED_OUT 3

struct core_foundation cf;
static struct {
  void *(*ServiceMatching)(const char *name);
  int32_t (*ServiceGetMatchingServices)(uint32_t port, void *matching, uint32_t *iterator);
  uint32_t (*IteratorNext)(uint32_t iterator);
  int32_t (*ObjectRelease)(uint32_t object);
  void *(*RegistryEntrySearchCFProperty)(uint32_t entry, const char *plane,
    void *key, void *allocator, uint32_t options);
} iokit;

void iokit_signals_block(sigset_t *old)
{
  sigset_t all;

  sigfillset(&all);
  sigprocmask(SIG_BLOCK, &all, old);
}

void iokit_signals_restore(const sigset_t *old)
{
  int saved = errno;

  sigprocmask(SIG_SETMASK, old, 0);
  errno = saved;
}

int iokit_table_load(const char *path, const char *const *names, int count,
  void *table)
{
  void *library = cosmo_dlopen(path, RTLD_NOW), *f;
  int i;

  for (i = 0; library && i < count; i++) {
    if (!(f = cosmo_dlsym(library, names[i]))) break;
    memcpy((char *)table + i * sizeof(f), &f, sizeof(f));
  }
  if (library && i == count) return 0;
  errno = ENOSYS;

  return -1;
}

static int load_functions(void)
{
  static const char *const cf_names[] = {
    "CFRelease", "CFStringCreateWithCString", "CFNumberGetValue",
    "CFRunLoopGetCurrent", "CFRunLoopRunInMode", "kCFRunLoopDefaultMode",
  }, *const iokit_names[] = {
    "IOServiceMatching", "IOServiceGetMatchingServices", "IOIteratorNext",
    "IOObjectRelease", "IORegistryEntrySearchCFProperty",
  };
  _Static_assert(sizeof(cf_names) == sizeof(cf), "one name for each member");
  _Static_assert(sizeof(iokit_names) == sizeof(iokit), "one name for each member");
  static int loaded;

  if (loaded) return 0;
  if (iokit_table_load(IOKIT_FRAMEWORK("CoreFoundation"), cf_names,
        sizeof(cf_names) / sizeof(*cf_names), &cf)
      || iokit_table_load(IOKIT_FRAMEWORK("IOKit"), iokit_names,
        sizeof(iokit_names) / sizeof(*iokit_names), &iokit)) return -1;
  loaded = 1;

  return 0;
}

void *iokit_string(const char *s)
{
  return cf.StringCreateWithCString(0, s, ENCODING_ASCII);
}

void *iokit_property(uint32_t service, const char *name)
{
  void *key = iokit_string(name), *value;

  if (!key) return 0;
  value = iokit.RegistryEntrySearchCFProperty(service, "IOService", key, 0,
    SEARCH_PARENTS);
  cf.Release(key);

  return value;
}

// Read a number that the kernel lists for service or a parent, or -1.
static int read_number(uint32_t service, const char *name)
{
  void *number = iokit_property(service, name);
  int32_t value = -1;

  if (!number) return -1;
  if (!cf.NumberGetValue(number, CF_NUMBER_SINT32, &value)) value = -1;
  cf.Release(number);

  return value;
}

int iokit_device_open(const struct iokit_search *search)
{
  uint32_t iterator = 0, service;
  int rc = -1, error = ENODEV;
  void *matching;
  sigset_t old;

  iokit_signals_block(&old);
  if (load_functions()) error = errno;
  // This releases matching.
  else if ((matching = iokit.ServiceMatching(search->class))
      && !iokit.ServiceGetMatchingServices(0, matching, &iterator) && iterator) {
    while (rc && (service = iokit.IteratorNext(iterator))) {
      if (read_number(service, search->vendor_key) == search->vendor
          && read_number(service, search->product_key) == search->product
          // Of several such interfaces, one may be in use or of no use here.
          && (rc = search->open(search->context, service))
          && errno != ENODEV) error = errno;
      iokit.ObjectRelease(service);
    }
    iokit.ObjectRelease(iterator);
  }
  iokit_signals_restore(&old);
  if (rc) errno = error;

  return rc;
}

int iokit_callbacks_run(double seconds)
{
  sigset_t old;
  int32_t rc;

  iokit_signals_block(&old);
  rc = cf.RunLoopRunInMode(*cf.DefaultMode, seconds, 1);
  iokit_signals_restore(&old);
  if (rc == RUN_HANDLED_SOURCE) return 1;
  if (rc == RUN_TIMED_OUT) return 0;
  // The device's source has gone from the run loop.
  errno = EIO;

  return -1;
}

int iokit_open_error(int32_t result)
{
  if (result == MACOS_EXCLUSIVE_ACCESS) return EBUSY;
  if (result == MACOS_NOT_PERMITTED || result == MACOS_NOT_PRIVILEGED) return EACCES;

  return ENODEV;
}
#endif // __aarch64__: Apple Silicon only
