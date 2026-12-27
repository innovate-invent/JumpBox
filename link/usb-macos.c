/* usb-macos.c - USB bulk channel on Apple Silicon Macs, through IOKit
 *
 * Copyright 2026 The JumpBox authors
 *
 * Uses IOKit's IOUSBLib, described in Apple's USB Device Interface Guide:
 * https://developer.apple.com/library/archive/documentation/DeviceDrivers/Conceptual/USBBook/
 * Transfers are started with a callback, which is called while this thread
 * runs its CFRunLoop, as reap() does.
 *
 * Cosmopolitan keeps its thread-local storage in register x28 (cosmocc's
 * -ffixed-x28), which Apple's code uses as it likes and puts back before it
 * returns. So while Apple's code runs, no signal handler may, as
 * foreign_tramp.S in Cosmopolitan's libc/dlopen has it too, and a function
 * that it calls must not use errno or anything else thread-local.
 *
 * Not on Intel Macs: cosmo_dlopen() can't load a library there.
 */
#ifdef __aarch64__
#include <cosmo.h>
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libc/dlopen/dlfcn.h"

#include "usb.h"
#include "usb-macos.h"

#define FRAMEWORK(name) "/System/Library/Frameworks/" name ".framework/" name
// The kernel's class for each interface of a configured device.
#define INTERFACE_CLASS "IOUSBHostInterface"
// CFStringEncoding, CFNumberType and IORegistryEntrySearchCFProperty()
// options: kCFStringEncodingASCII, kCFNumberSInt32Type, and
// kIORegistryIterateRecursively | kIORegistryIterateParents.
#define ENCODING_ASCII 0x0600
#define NUMBER_SINT32 3
#define SEARCH_PARENTS 3
// CFRunLoopRunInMode(): a source was handled, or none was ready.
#define RUN_HANDLED_SOURCE 4
#define RUN_TIMED_OUT 3
// The largest bulk packet, on a SuperSpeed device.
#define PACKET_MAX 1024 /* bytes */
// How long closing waits for cancelled transfers.
#define CANCEL_WAIT 1000 /* ms */

// kIOUSBInterfaceUserClientTypeID and kIOUSBInterfaceInterfaceID, from
// IOKit/usb/IOUSBLib.h, and kIOCFPlugInInterfaceID, from IOKit/IOCFPlugIn.h.
static const struct macos_uuid client_type = {{
  0x2d, 0x97, 0x86, 0xc6, 0x9e, 0xf3, 0x11, 0xd4,
  0xad, 0x51, 0x00, 0x0a, 0x27, 0x05, 0x28, 0x61,
}}, interface_id = {{
  0x73, 0xc9, 0x7a, 0xe8, 0x9e, 0xf3, 0x11, 0xd4,
  0xb1, 0xd0, 0x00, 0x0a, 0x27, 0x05, 0x28, 0x61,
}}, plugin_id = {{
  0xc2, 0x44, 0xe8, 0x58, 0x10, 0x9c, 0x11, 0xd4,
  0x91, 0xd4, 0x00, 0x50, 0xe4, 0xc6, 0x42, 0x6f,
}};

static struct {
  void (*Release)(const void *object);
  void *(*StringCreateWithCString)(void *allocator, const char *s, uint32_t encoding);
  uint8_t (*NumberGetValue)(void *number, long type, void *value);
  void *(*UUIDCreateFromUUIDBytes)(void *allocator, struct macos_uuid bytes);
  void *(*RunLoopGetCurrent)(void);
  void (*RunLoopAddSource)(void *loop, void *source, void *mode);
  void (*RunLoopRemoveSource)(void *loop, void *source, void *mode);
  int32_t (*RunLoopRunInMode)(void *mode, double seconds, uint32_t one_source);
  void **DefaultMode;
} cf;
static struct {
  void *(*ServiceMatching)(const char *name);
  int32_t (*ServiceGetMatchingServices)(uint32_t port, void *matching, uint32_t *iterator);
  uint32_t (*IteratorNext)(uint32_t iterator);
  int32_t (*ObjectRelease)(uint32_t object);
  void *(*RegistryEntrySearchCFProperty)(uint32_t entry, const char *plane,
    void *key, void *allocator, uint32_t options);
  int32_t (*CreatePlugInInterfaceForService)(uint32_t service, void *type,
    void *interface, struct macos_plugin ***plugin, int32_t *score);
  int32_t (*DestroyPlugInInterface)(struct macos_plugin **plugin);
} iokit;

struct usb_macos {
  struct macos_interface **interface;
  // Where finished transfers are announced, and the run loop it is on.
  void *source, *loop;
  // The process that opened it, the only one that can use it.
  int pid;
};

static void block_signals(sigset_t *old)
{
  sigset_t all;

  sigfillset(&all);
  sigprocmask(SIG_BLOCK, &all, old);
}

static void restore_signals(const sigset_t *old)
{
  int saved = errno;

  sigprocmask(SIG_SETMASK, old, 0);
  errno = saved;
}

// Fill a table of functions from the library at path, with one name for each.
static int load_table(const char *path, const char *const *names, int count,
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
    "CFUUIDCreateFromUUIDBytes", "CFRunLoopGetCurrent", "CFRunLoopAddSource",
    "CFRunLoopRemoveSource", "CFRunLoopRunInMode", "kCFRunLoopDefaultMode",
  }, *const iokit_names[] = {
    "IOServiceMatching", "IOServiceGetMatchingServices", "IOIteratorNext",
    "IOObjectRelease", "IORegistryEntrySearchCFProperty",
    "IOCreatePlugInInterfaceForService", "IODestroyPlugInInterface",
  };
  _Static_assert(sizeof(cf_names) == sizeof(cf), "one name for each member");
  _Static_assert(sizeof(iokit_names) == sizeof(iokit), "one name for each member");
  static int loaded;

  if (loaded) return 0;
  if (load_table(FRAMEWORK("CoreFoundation"), cf_names,
        sizeof(cf_names) / sizeof(*cf_names), &cf)
      || load_table(FRAMEWORK("IOKit"), iokit_names,
        sizeof(iokit_names) / sizeof(*iokit_names), &iokit)) return -1;
  loaded = 1;

  return 0;
}

// IOKit calls this, so it uses nothing thread-local. A write that ends in an
// empty packet is two transfers, and pending counts them.
static void transfer_finished(void *context, int32_t result, void *carried)
{
  struct usb_transfer *t = context;

  t->pending--;
  t->length = (uintptr_t)carried;
  if (result) *(int32_t *)&t->request = result;
}

static int submit(struct usb *u, struct usb_transfer *t, size_t len)
{
  struct macos_interface **interface = ((struct usb_macos *)u->priv)->interface;
  int in = t->endpoint & USB_ENDPOINT_IN, pipe = t->endpoint & ~USB_ENDPOINT_IN;
  int32_t rc;
  sigset_t old;

  *(int32_t *)&t->request = 0;
  block_signals(&old);
  rc = (in ? (*interface)->ReadPipeAsync : (*interface)->WritePipeAsync)(
    interface, pipe, t->data, len, transfer_finished, t);
  if (!rc) t->pending = 1;
  // IOKit has no flag for the empty packet that ends a transfer of whole ones.
  if (!rc && !in && !(len % u->in_size)) {
    rc = (*interface)->WritePipeAsync(interface, pipe, t->data, 0,
      transfer_finished, t);
    if (!rc) t->pending = 2;
  }
  restore_signals(&old);
  if (rc) {
    errno = EIO;
    return -1;
  }

  return 0;
}

// Whether any transfer failed.
static int transfers_failed(struct usb *u)
{
  int i;

  for (i = 0; i < USB_READS; i++)
    if (*(int32_t *)&u->reads[i].request) return 1;
  for (i = 0; i < USB_WRITES; i++)
    if (*(int32_t *)&u->writes[i].request) return 1;

  return 0;
}

static int transfers_pending(struct usb *u)
{
  int i, n = 0;

  for (i = 0; i < USB_READS; i++) n += u->reads[i].pending;
  for (i = 0; i < USB_WRITES; i++) n += u->writes[i].pending;

  return n;
}

// Let the callbacks of what has finished run, waiting up to seconds for one.
// Returns 1 if any may have, 0 if none was ready, or -1 with errno set.
static int run_callbacks(double seconds)
{
  sigset_t old;
  int32_t rc;

  block_signals(&old);
  rc = cf.RunLoopRunInMode(*cf.DefaultMode, seconds, 1);
  restore_signals(&old);
  if (rc == RUN_HANDLED_SOURCE) return 1;
  if (rc == RUN_TIMED_OUT) return 0;
  // The device's source has gone from the run loop.
  errno = EIO;

  return -1;
}

static int reap(struct usb *u)
{
  int rc = run_callbacks(0);

  // Unplugged, or an endpoint the device has stopped.
  if (rc >= 0 && transfers_failed(u)) {
    errno = EIO;
    return -1;
  }

  return rc;
}

// Undo open_interface(), from wherever it got to.
static void close_interface(struct usb_macos *m)
{
  if (m->source) {
    cf.RunLoopRemoveSource(m->loop, m->source, *cf.DefaultMode);
    cf.Release(m->source);
  }
  (*m->interface)->USBInterfaceClose(m->interface);
  (*m->interface)->plugin.Release(m->interface);
}

static int close_device(struct usb *u)
{
  struct usb_macos *m = u->priv;
  int waited, pending;
  sigset_t old;

  // A forked child has neither the device nor a CoreFoundation it may use.
  if (m->pid != getpid()) return -1;
  block_signals(&old);
  (*m->interface)->AbortPipe(m->interface, u->in & ~USB_ENDPOINT_IN);
  (*m->interface)->AbortPipe(m->interface, u->out);
  for (waited = 0; (pending = transfers_pending(u)) && waited < CANCEL_WAIT; ) {
    int rc = run_callbacks(0.001 /* s */);

    if (rc < 0) break;
    waited += !rc;
  }
  close_interface(m);
  restore_signals(&old);
  if (pending) return -1;
  free(m);

  return 0;
}

// Read a number that the kernel lists for service or a parent, or -1.
static int read_number(uint32_t service, const char *name)
{
  void *key = cf.StringCreateWithCString(0, name, ENCODING_ASCII), *number;
  int32_t value = -1;

  if (!key) return -1;
  number = iokit.RegistryEntrySearchCFProperty(service, "IOService", key, 0,
    SEARCH_PARENTS);
  cf.Release(key);
  if (!number) return -1;
  if (!cf.NumberGetValue(number, NUMBER_SINT32, &value)) value = -1;
  cf.Release(number);

  return value;
}

// The object with an interface's functions, or 0.
static struct macos_interface **get_interface(uint32_t service)
{
  void *type = cf.UUIDCreateFromUUIDBytes(0, client_type),
    *id = cf.UUIDCreateFromUUIDBytes(0, plugin_id), *interface = 0;
  struct macos_plugin **plugin = 0;
  int32_t score;

  if (type && id && !iokit.CreatePlugInInterfaceForService(service, type, id,
      &plugin, &score) && plugin) {
    if ((*plugin)->QueryInterface(plugin, interface_id, &interface)) interface = 0;
    iokit.DestroyPlugInInterface(plugin);
  }
  if (type) cf.Release(type);
  if (id) cf.Release(id);

  return interface;
}

// Take an open interface's endpoints, if it has them. Returns 0 or -1.
static int query_endpoints(struct usb *u, struct macos_interface **interface)
{
  uint8_t count = 0, direction, number, type, interval;
  uint16_t size;
  int i;

  u->in = u->out = u->in_size = 0;
  if ((*interface)->GetNumEndpoints(interface, &count)) return -1;
  for (i = 1; i <= count; i++) {
    if ((*interface)->GetPipeProperties(interface, i, &direction, &number, &type,
        &size, &interval) || type != USB_ENDPOINT_BULK) continue;
    if (!direction) u->out = u->out ? : i;
    else if (!u->in) {
      u->in = i | USB_ENDPOINT_IN;
      // On a SuperSpeed device this is multiplied by the endpoint's burst
      // (libusb 1.0.29, darwin_get_pipe_properties() in darwin_usb.c), where
      // packets are always of 1,024 bytes; slower ones are smaller.
      u->in_size = size < PACKET_MAX ? size : PACKET_MAX;
    }
  }

  return u->in && u->out && u->in_size ? 0 : -1;
}

// Open an interface if it is one to use, and take over the reference to it.
static int open_interface(struct usb *u, struct macos_interface **interface)
{
  struct usb_macos *m;
  uint8_t class = 0;
  int32_t rc;

  if ((*interface)->GetInterfaceClass(interface, &class) || class != USB_CLASS_VENDOR
      || !(m = calloc(1, sizeof(*m)))) {
    errno = ENODEV;
    goto fail;
  }
  *m = (struct usb_macos){.interface = interface, .pid = getpid()};
  // Endpoints are listed only once it is open.
  if ((rc = (*interface)->USBInterfaceOpen(interface))) {
    free(m);
    errno = rc == MACOS_EXCLUSIVE_ACCESS ? EBUSY
      : rc == MACOS_NOT_PERMITTED || rc == MACOS_NOT_PRIVILEGED ? EACCES : ENODEV;
    goto fail;
  }
  if (query_endpoints(u, interface)
      || (*interface)->CreateInterfaceAsyncEventSource(interface, &m->source)) {
    m->source = 0;
    close_interface(m);
    free(m);
    errno = ENODEV;
    return -1;
  }
  m->loop = cf.RunLoopGetCurrent();
  cf.RunLoopAddSource(m->loop, m->source, *cf.DefaultMode);
  u->priv = m;
  u->fd = -1;

  return 0;

fail:
  (*interface)->plugin.Release(interface);

  return -1;
}

static int find_and_open(struct usb *u, int vendor, int product)
{
  struct macos_interface **interface;
  uint32_t iterator = 0, service;
  int rc = -1, error = ENODEV;
  void *matching;
  sigset_t old;

  block_signals(&old);
  if (load_functions()) error = errno;
  // This releases matching.
  else if ((matching = iokit.ServiceMatching(INTERFACE_CLASS))
      && !iokit.ServiceGetMatchingServices(0, matching, &iterator) && iterator) {
    while (rc && (service = iokit.IteratorNext(iterator))) {
      if (read_number(service, "idVendor") == vendor
          && read_number(service, "idProduct") == product
          && (interface = get_interface(service))
          // Of several such interfaces, one may be in use or of no use here.
          && (rc = open_interface(u, interface)) && errno != ENODEV) error = errno;
      iokit.ObjectRelease(service);
    }
    iokit.ObjectRelease(iterator);
  }
  restore_signals(&old);
  if (rc) errno = error;

  return rc;
}

const struct usb_backend usb_backend_macos = {
  .open = find_and_open,
  .submit = submit,
  .reap = reap,
  .close = close_device,
};
#endif // __aarch64__: Apple Silicon only
