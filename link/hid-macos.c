/* hid-macos.c - USB HID channel on Apple Silicon Macs, through IOKit
 *
 * Copyright 2026 The JumpBox authors
 *
 * Uses IOKit's IOHIDDevice functions:
 * https://developer.apple.com/documentation/iokit/iohiddevice_h
 * What their documentation leaves out was read in Apple's IOKitUser
 * 100231.120.3 and IOHIDFamily 2238.120.5, named below, whose sources are at
 * https://github.com/apple-oss-distributions. Callbacks are called while this
 * thread runs its CFRunLoop. iokit.h has the rules for calling Apple's code.
 */
#ifdef __aarch64__
#include <cosmo.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "hid.h"
#include "hid-macos.h"
#include "iokit.h"

// The kernel's class for each HID interface.
#define DEVICE_CLASS "IOHIDDevice"
// Reports kept between reads, by macOS and then here: as many as Windows
// keeps, or as fit in the most bytes that macOS allows
// (HID_QUEUE_CAPACITY_MAX in IOHIDLibUserClient.cpp).
#define HID_INPUT_REPORTS 512
#define HID_INPUT_BYTES 131072 /* bytes */
// Writes that may be on their way to the device at once.
#define HID_WRITES 32
// How long the device may take over a report, as on Linux.
#define HID_WRITE_TIMEOUT 5000 /* ms */
// How long closing waits for writes on their way, which hold the link
// layer's last packets.
#define HID_CLOSE_WAIT 1000 /* ms */

static struct macos_hid_functions hid;
static struct {
  const uint8_t *(*DataGetBytePtr)(void *data);
  long (*DataGetLength)(void *data);
  void *(*NumberCreate)(void *allocator, long type, const void *value);
} cf_hid;

struct output {
  int pending;
  unsigned char data[HID_REPORT_MAX];
};

struct hid_macos {
  void *device, *loop;
  // The process that opened it, the only one that can use it.
  int pid;
  // Whether it has been unplugged.
  int gone;
  struct output out[HID_WRITES];
  // Where macOS puts each report, for input_arrived().
  unsigned char arrived[HID_REPORT_MAX];
  // Reports not yet read: a ring of capacity places of in_size bytes each,
  // with their lengths, count of them in use from first on.
  int capacity, first, count, in_size, lengths[HID_INPUT_REPORTS];
  unsigned char inputs[];
};

static int load_functions(void)
{
  static const char *const cf_names[] = {
    "CFDataGetBytePtr", "CFDataGetLength", "CFNumberCreate",
  }, *const hid_names[] = {
    "IOHIDDeviceCreate", "IOHIDDeviceOpen", "IOHIDDeviceClose",
    "IOHIDDeviceSetProperty", "IOHIDDeviceScheduleWithRunLoop",
    "IOHIDDeviceUnscheduleFromRunLoop", "IOHIDDeviceRegisterRemovalCallback",
    "IOHIDDeviceRegisterInputReportCallback",
    "IOHIDDeviceSetReportWithCallback",
  };
  _Static_assert(sizeof(cf_names) == sizeof(cf_hid), "one name for each member");
  _Static_assert(sizeof(hid_names) == sizeof(hid), "one name for each member");
  static int loaded;

  if (loaded) return 0;
  if (iokit_table_load(IOKIT_FRAMEWORK("CoreFoundation"), cf_names,
        sizeof(cf_names) / sizeof(*cf_names), &cf_hid)
      || iokit_table_load(IOKIT_FRAMEWORK("IOKit"), hid_names,
        sizeof(hid_names) / sizeof(*hid_names), &hid)) return -1;
  loaded = 1;

  return 0;
}

// The three callbacks. IOKit calls them, so they use nothing thread-local.
static void input_arrived(void *context, int32_t result, void *sender,
  uint32_t type, uint32_t id, uint8_t *report, long len)
{
  struct hid_macos *m = context;
  int i;

  // With no place left it is lost, and sent again by the link layer.
  if (result || len <= 0 || len > m->in_size || m->count == m->capacity) return;
  i = (m->first + m->count++) % m->capacity;
  memcpy(m->inputs + (size_t)i * m->in_size, report, len);
  m->lengths[i] = len;
}

// A report the device was too slow to take is lost, and sent again by the
// link layer, so the result doesn't matter.
static void output_finished(void *context, int32_t result, void *sender,
  uint32_t type, uint32_t id, uint8_t *report, long len)
{
  ((struct output *)context)->pending = 0;
}

static void device_removed(void *context, int32_t result, void *sender)
{
  ((struct hid_macos *)context)->gone = 1;
}

static ssize_t read_report(struct hid *h, void *buf)
{
  struct hid_macos *m = h->priv;
  int rc = 1, len;

  // One callback may bring several reports, or none.
  while (!m->count && !m->gone && rc)
    if ((rc = iokit_callbacks_run(0)) < 0) return -1;
  if (m->count) {
    len = m->lengths[m->first];
    memcpy(buf, m->inputs + (size_t)m->first * m->in_size, len);
    m->first = (m->first + 1) % m->capacity;
    m->count--;
    return len;
  }
  if (!m->gone) return 0;
  errno = EIO;

  return -1;
}

// A place for a report to be written from, or 0.
static struct output *find_output(struct hid_macos *m)
{
  int i;

  for (i = 0; i < HID_WRITES; i++)
    if (!m->out[i].pending) return &m->out[i];

  return 0;
}

static int write_report(struct hid *h)
{
  struct hid_macos *m = h->priv;
  struct output *o;
  sigset_t old;
  int32_t rc;

  while (!(o = find_output(m)))
    if ((rc = iokit_callbacks_run(0)) <= 0) return rc;
  if (m->gone) {
    errno = EIO;
    return -1;
  }
  // The number is an argument of its own here.
  memcpy(o->data, h->report + 1, h->out_size);
  iokit_signals_block(&old);
  o->pending = 1;
  rc = hid.SetReportWithCallback(m->device, MACOS_HID_OUTPUT, 0, o->data,
    h->out_size, HID_WRITE_TIMEOUT, output_finished, o);
  iokit_signals_restore(&old);
  if (rc) {
    o->pending = 0;
    errno = EIO;
    return -1;
  }

  return 1;
}

static int writes_pending(struct hid_macos *m)
{
  int i;

  for (i = 0; i < HID_WRITES; i++)
    if (m->out[i].pending) return 1;

  return 0;
}

static long long now_ms(void)
{
  struct timespec t;

  clock_gettime(CLOCK_MONOTONIC, &t);

  return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void close_device(struct hid *h)
{
  struct hid_macos *m = h->priv;
  long long end = now_ms() + HID_CLOSE_WAIT;
  sigset_t old;

  // A forked child has neither the device nor a CoreFoundation it may use.
  if (m->pid != getpid()) return;
  // By the clock, as reports that arrive end each wait early.
  while (!m->gone && writes_pending(m) && now_ms() < end)
    if (iokit_callbacks_run(0.001 /* s */) < 0) break;
  iokit_signals_block(&old);
  // After an unplug too: hidapi 0.15.0's hid_close() (mac/hid.c) found that
  // leaving it out can crash since macOS 10.15.
  hid.Close(m->device, MACOS_HID_SEIZE);
  // Nothing calls back once it is off the run loop. Newer versions call back
  // for the writes that are left first, during this call.
  hid.UnscheduleFromRunLoop(m->device, m->loop, *cf.DefaultMode);
  cf.Release(m->device);
  iokit_signals_restore(&old);
  // The kernel has copied what is still being written: IOKit passes up to
  // 4,096 bytes by value (io_struct_inband_t in the kernel's device_types.h).
  _Static_assert(HID_REPORT_MAX <= 4096, "reports are passed by value");
  free(m);
}

// Take the reports' sizes from what the kernel lists for service. Returns 0,
// or -1 if it isn't an interface to use.
static int query_interface(struct hid *h, uint32_t service)
{
  void *descriptor = iokit_property(service, MACOS_HID_REPORT_DESCRIPTOR);
  int rc;

  if (!descriptor) return -1;
  rc = hid_descriptor_parse(h, cf_hid.DataGetBytePtr(descriptor),
    cf_hid.DataGetLength(descriptor));
  cf.Release(descriptor);

  return rc;
}

// Have macOS keep count reports between reads. It takes this only from an
// open device, and before a callback for reports is registered, which makes
// the queue. Without it macOS keeps few; that only means more sent again.
static void set_input_reports(void *device, int32_t count)
{
  void *key = iokit_string(MACOS_HID_BUFFER_COUNT),
    *number = cf_hid.NumberCreate(0, CF_NUMBER_SINT32, &count);

  if (key && number) hid.SetProperty(device, key, number);
  if (key) cf.Release(key);
  if (number) cf.Release(number);
}

// Open the interface that the kernel has as service, if it is one to use.
static int open_service(void *context, uint32_t service)
{
  struct hid *h = context;
  struct hid_macos *m;
  void *device;
  int capacity;
  int32_t rc;

  if (load_functions()) return -1;
  if (query_interface(h, service) || !(device = hid.Create(0, service))) {
    errno = ENODEV;
    return -1;
  }
  // Seized: every program that has it open gets each report, so two agents
  // would both answer. For a second one this fails, but leaves it open until
  // it is released (IOHIDDevice::handleOpen() in IOHIDDevice.cpp).
  if ((rc = hid.Open(device, MACOS_HID_SEIZE))) {
    cf.Release(device);
    errno = iokit_open_error(rc);
    return -1;
  }
  capacity = HID_INPUT_BYTES / h->in_size;
  if (capacity > HID_INPUT_REPORTS) capacity = HID_INPUT_REPORTS;
  if (!(m = calloc(1, sizeof(*m) + (size_t)capacity * h->in_size))) {
    hid.Close(device, MACOS_HID_SEIZE);
    cf.Release(device);
    errno = ENOMEM;
    return -1;
  }
  m->device = device;
  m->loop = cf.RunLoopGetCurrent();
  m->pid = getpid();
  m->capacity = capacity;
  m->in_size = h->in_size;
  set_input_reports(device, capacity);
  hid.RegisterInputReportCallback(device, m->arrived, h->in_size, input_arrived, m);
  hid.RegisterRemovalCallback(device, device_removed, m);
  hid.ScheduleWithRunLoop(device, m->loop, *cf.DefaultMode);
  h->priv = m;
  h->fd = -1;

  return 0;
}

static int find_and_open(struct hid *h, int vendor, int product)
{
  return iokit_device_open(&(struct iokit_search){
    .class = DEVICE_CLASS,
    .vendor_key = MACOS_HID_VENDOR_ID,
    .product_key = MACOS_HID_PRODUCT_ID,
    .vendor = vendor,
    .product = product,
    .open = open_service,
    .context = h,
  });
}

const struct hid_backend hid_backend_macos = {
  .open = find_and_open,
  .read = read_report,
  .write = write_report,
  .close = close_device,
};
#endif // __aarch64__: Apple Silicon only
