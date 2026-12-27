/* iokit-fake.c - What the stand-ins for IOKit's USB and HID parts share
 *
 * Copyright 2026 The JumpBox authors
 *
 * Supplies cosmo_dlopen(), cosmo_dlsym() and the functions that link/iokit.c
 * uses. Everything here stops at a broken rule of the real ones that would go
 * unnoticed on Linux: signals not blocked, a callback that needs register
 * x28, or an object released too often or, as released() in each stand-in
 * finds, never.
 */
#include <cosmo.h>
#include <signal.h>
#include <string.h>

#include "iokit-fake.h"

int objects;
static int next_service;

void entered(void)
{
  sigset_t now;

  sigprocmask(SIG_BLOCK, 0, &now);
  CHECK(sigismember(&now, SIGTERM) && sigismember(&now, SIGCHLD));
}

void fake_call(void *f, const long args[7])
{
  register long x0 asm("x0") = args[0];
  register long x1 asm("x1") = args[1];
  register long x2 asm("x2") = args[2];
  register long x3 asm("x3") = args[3];
  register long x4 asm("x4") = args[4];
  register long x5 asm("x5") = args[5];
  register long x6 asm("x6") = args[6];
  register void *x9 asm("x9") = f;

  asm volatile("mov x19,x28\n\tmov x28,#8\n\tblr x9\n\tmov x28,x19"
    : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6),
      "+r"(x9) :
    : "x7", "x8", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
      "x19", "x30", "cc", "memory");
}

void cf_release(const void *o) { entered(); CHECK(o); objects--; CHECK(objects >= 0); }
static void *string_create(void *a, const char *s, uint32_t encoding)
{
  entered(); CHECK(encoding == 0x600); objects++; return (void *)s;
}
static uint8_t number_get(void *number, long type, void *value)
{
  entered(); CHECK(type == 3); *(int32_t *)value = *(int32_t *)number; return 1;
}
static void *loop_current(void) { entered(); return "loop"; }
static int32_t loop_run(void *mode, double seconds, uint32_t one)
{
  entered(); CHECK(!strcmp(mode, "mode") && seconds >= 0 && seconds < 1 && one == 1);
  return fake_loop_run();
}
static void *default_mode = "mode";

static void *service_matching(const char *name)
{
  entered(); CHECK(!strcmp(name, fake_class)); objects++; return "matching";
}
static int32_t get_matching(uint32_t port, void *matching, uint32_t *iterator)
{
  entered(); CHECK(!port && matching);
  // One object fewer, as this releases matching, and one more, the iterator.
  *iterator = 100;
  next_service = 1;
  return 0;
}
static uint32_t iterator_next(uint32_t iterator)
{
  entered(); CHECK(iterator == 100);
  if (next_service > 3) return 0;
  objects++;
  return next_service++;
}
static int32_t object_release(uint32_t o) { entered(); objects--; CHECK(objects >= 0); return 0; }
static void *search_property(uint32_t service, const char *plane, void *key,
  void *a, uint32_t options)
{
  void *value;

  entered(); CHECK(!strcmp(plane, "IOService") && options == 3);
  if ((value = fake_property(service, key))) objects++;
  return value;
}

void *cosmo_dlopen(const char *path, int mode)
{
  return strstr(path, "/IOKit") || strstr(path, "/CoreFoundation") ? "library" : 0;
}
char *cosmo_dlerror(void) { return ""; }
int cosmo_dlclose(void *handle) { return 0; }
void *cosmo_dlsym(void *handle, const char *name)
{
  static const struct fake_symbol symbols[] = {
    {"CFRelease", cf_release}, {"CFStringCreateWithCString", string_create},
    {"CFNumberGetValue", number_get}, {"CFRunLoopGetCurrent", loop_current},
    {"CFRunLoopRunInMode", loop_run}, {"kCFRunLoopDefaultMode", &default_mode},
    {"IOServiceMatching", service_matching},
    {"IOServiceGetMatchingServices", get_matching}, {"IOIteratorNext", iterator_next},
    {"IOObjectRelease", object_release},
    {"IORegistryEntrySearchCFProperty", search_property}, {0},
  }, *s;

  for (s = symbols; s->name; s++) if (!strcmp(s->name, name)) return s->f;
  for (s = fake_symbols; s->name; s++) if (!strcmp(s->name, name)) return s->f;
  return 0;
}
