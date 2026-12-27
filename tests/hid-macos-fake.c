/* hid-macos-fake.c - Run the macOS HID channel against a stand-in for IOKit
 *
 * Copyright 2026 The JumpBox authors
 *
 * Linked with iokit-fake.c, link/hid.c, link/iokit.c and link/hid-macos.c, and
 * run on arm64 Linux, where the linker makes the macOS backend take the Linux
 * one's place. The device sends back each report written to it.
 *
 * It shows that the channel keeps to what this file says of IOKit, not that
 * this file is right about IOKit.
 */
#include <cosmo.h>
#include <signal.h>
#include <string.h>

#include "channel.h"
#include "hid.h"
#include "hid-macos.h"
#include "iokit-fake.h"

#define QUEUE 1024
#define NOT_PRIVILEGED ((int32_t)0xe00002c1) /* kIOReturnNotPrivileged */

// What the tests set.
static int size = 64, unplugged, stalled;
static int32_t open_result;
static const unsigned char *descriptor;
static long descriptor_len;
// The state of the device, and how many reports macOS keeps.
static int opened, open_tried, on_loop, kept, removal_told, lost;
static uint8_t *input_buf;
static macos_hid_report_callback input;
static macos_hid_callback removal;
static void *input_context, *removal_context;
// Writes not yet announced, and reports not yet given to the callback.
static struct { macos_hid_report_callback callback; void *context; } writes[QUEUE];
static int write_count;
static unsigned char *reports;
static int report_lens[QUEUE], report_count;

static void report_in(const void *data, int len)
{
  // As few as macOS may keep unless told.
  if (report_count == kept) { lost++; return; }
  memcpy(reports + report_count * HID_REPORT_MAX, data, len);
  report_lens[report_count++] = len;
}

static void *device_create(void *a, uint32_t service)
{
  entered(); CHECK(!a && service == 3); objects++; return "device";
}
static int32_t device_open(void *device, uint32_t options)
{
  entered(); CHECK(!opened && options == 1);
  open_tried++;
  if (!open_result) opened = 1;
  return open_result;
}
static int32_t device_close(void *device, uint32_t options)
{
  entered(); CHECK(opened && options == 1); opened = 0; return 0;
}
static uint8_t set_property(void *device, void *key, void *value)
{
  // Only between opening and the first callback does it have an effect.
  entered(); CHECK(opened && !input && !strcmp(key, "MaxReportBufferCount"));
  kept = *(int32_t *)value;
  CHECK(kept > 0 && kept <= QUEUE && kept * size <= 131072);
  return 1;
}
static void schedule(void *device, void *loop, void *mode)
{
  entered(); CHECK(opened && !on_loop && !strcmp(loop, "loop") && !strcmp(mode, "mode"));
  on_loop = 1;
}
static void unschedule(void *device, void *loop, void *mode)
{
  entered(); CHECK(on_loop && !strcmp(loop, "loop") && !strcmp(mode, "mode"));
  on_loop = 0;
  // As IOKitUser's __IOHIDDeviceAbortReportCallback() does.
  while (write_count--)
    fake_call(writes[write_count].callback, (long[7]){(long)writes[write_count].context, ABORTED});
  write_count = 0;
}
static void register_removal(void *device, macos_hid_callback callback, void *context)
{
  entered(); removal = callback; removal_context = context;
}
static void register_input(void *device, uint8_t *report, long len,
  macos_hid_report_callback callback, void *context)
{
  entered(); CHECK(opened && len == size);
  input_buf = report; input = callback; input_context = context;
}
static int32_t set_report(void *device, uint32_t type, long id, const uint8_t *report,
  long len, double timeout, macos_hid_report_callback callback, void *context)
{
  entered(); CHECK(opened && on_loop && type == 1 && !id && len == size);
  CHECK(timeout == 5000 && callback && write_count < QUEUE);
  if (unplugged) return ABORTED;
  writes[write_count].callback = callback;
  writes[write_count++].context = context;
  report_in(report, len);
  return 0;
}
int32_t fake_loop_run(void)
{
  int i;

  if (!on_loop) return 1; // finished: nothing on it
  if (unplugged && !removal_told) {
    removal_told = 1;
    fake_call(removal, (long[7]){(long)removal_context});
    return 4;
  }
  // One callback brings all the reports there are, each in the same place.
  if (report_count) {
    for (i = 0; i < report_count; i++) {
      memcpy(input_buf, reports + i * HID_REPORT_MAX, report_lens[i]);
      fake_call(input, (long[7]){(long)input_context, 0, 0, 0, 0, (long)input_buf,
        report_lens[i]});
    }
    report_count = 0;
    return 4;
  }
  if (!write_count || stalled) return 3;
  // Every other report fails, which the channel leaves to the link layer.
  write_count--;
  fake_call(writes[write_count].callback, (long[7]){(long)writes[write_count].context,
    write_count & 1 ? ABORTED : 0});
  return 4;
}

static const uint8_t *data_bytes(void *data) { entered(); return descriptor; }
static long data_len(void *data) { entered(); return descriptor_len; }
static void *number_create(void *a, long type, const void *value)
{
  static int32_t number;

  entered(); CHECK(type == 3); objects++; number = *(int32_t *)value; return &number;
}

const char fake_class[] = "IOHIDDevice";
// Another device, a keyboard on this one, then the interface to use.
void *fake_property(uint32_t service, const char *key)
{
  static const unsigned char keyboard[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x75, 0x08, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x91, 0x02, 0xc0,
  };
  static unsigned char vendor_defined[] = {
    0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01, 0x75, 0x08, 0x96, 0, 0,
    0x09, 0x01, 0x81, 0x02, 0x09, 0x02, 0x91, 0x02, 0xc0,
  };
  static int32_t vendor, product = PRODUCT;

  vendor = service == 1 ? 0x05ac : VENDOR;
  if (!strcmp(key, "VendorID")) return &vendor;
  if (!strcmp(key, "ProductID")) return &product;
  CHECK(!strcmp(key, "ReportDescriptor") && service != 1);
  vendor_defined[10] = size;
  vendor_defined[11] = size >> 8;
  descriptor = service == 2 ? keyboard : vendor_defined;
  descriptor_len = service == 2 ? sizeof(keyboard) : sizeof(vendor_defined);
  return "descriptor";
}

const struct fake_symbol fake_symbols[] = {
  {"CFDataGetBytePtr", data_bytes}, {"CFDataGetLength", data_len},
  {"CFNumberCreate", number_create}, {"IOHIDDeviceCreate", device_create},
  {"IOHIDDeviceOpen", device_open}, {"IOHIDDeviceClose", device_close},
  {"IOHIDDeviceSetProperty", set_property},
  {"IOHIDDeviceScheduleWithRunLoop", schedule},
  {"IOHIDDeviceUnscheduleFromRunLoop", unschedule},
  {"IOHIDDeviceRegisterRemovalCallback", register_removal},
  {"IOHIDDeviceRegisterInputReportCallback", register_input},
  {"IOHIDDeviceSetReportWithCallback", set_report}, {0},
};

// Nothing is left open or unreleased. Also forget the last session.
static void released(void)
{
  CHECK(!objects && !opened && !on_loop && !write_count);
  input = 0; removal = 0; kept = 2; report_count = removal_told = 0;
}

static void open_channel(struct channel *ch)
{
  CHECK(!channel_hid_open(ch, "1209:0001", 10) && ch->fd == -1 && ch->poll_interval == 10);
}

// Write len bytes in pieces of up to step, each filled up with zeros to whole
// reports, and read them back.
static void carry(struct channel *ch, size_t len, size_t step)
{
  static unsigned char in[16384];
  unsigned char *out = malloc(len);
  size_t put, got, n, whole, i;
  ssize_t rc;

  for (i = 0; i < len; i++) out[i] = rand();
  lost = 0;
  for (put = 0; put < len; put += n) {
    n = len - put < step ? len - put : step;
    whole = (n + size - 1) / size * size;
    CHECK(whole <= sizeof(in) && ch->ops->write(ch, out + put, n) == n);
    // A read takes whole reports only.
    CHECK(size == 1 || !ch->ops->read(ch, in, size - 1));
    for (got = 0; got < whole; got += rc)
      CHECK((rc = ch->ops->read(ch, in + got, sizeof(in) - got)) > 0);
    CHECK(got == whole && !memcmp(in, out + put, n));
    for (i = n; i < whole; i++) CHECK(!in[i]);
  }
  CHECK(!lost && !ch->ops->read(ch, in, sizeof(in)));
  free(out);
}

int main(void)
{
  static const int sizes[] = {1, 8, 64, 1024, 4096};
  static unsigned char buf[65536], want[65536];
  struct channel ch;
  ssize_t n;
  int i;

  CHECK(reports = malloc(QUEUE * HID_REPORT_MAX));
  released();
  CHECK(channel_hid_open(&ch, "1209:0002", 10) == -1 && errno == ENODEV && !open_tried);
  released();
  puts("ok hid-macos-missing");
  size = HID_REPORT_MAX + 1;
  CHECK(channel_hid_open(&ch, "1209:0001", 10) == -1 && errno == ENODEV && !open_tried);
  released(); size = 64;
  puts("ok hid-macos-too-long");
  open_result = EXCLUSIVE;
  CHECK(channel_hid_open(&ch, "1209:0001", 10) == -1 && errno == EBUSY); released();
  puts("ok hid-macos-in-use");
  open_result = NOT_PRIVILEGED;
  CHECK(channel_hid_open(&ch, "1209:0001", 10) == -1 && errno == EACCES); released();
  open_result = 0;
  puts("ok hid-macos-not-permitted");

  for (i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
    size = sizes[i];
    open_channel(&ch);
    CHECK(!ch.ops->read(&ch, buf, sizeof(buf)));
    carry(&ch, 2000, 1); carry(&ch, 50000, 32 * size < 517 ? 32 * size : 517);
    carry(&ch, 100000, 4 * size); carry(&ch, 20 * size, size);
    ch.ops->close(&ch); released();
    printf("ok hid-macos-carries-%d\n", size);
  }

  // More reports than there are places for: the oldest are kept, in order.
  size = 64;
  open_channel(&ch);
  for (i = 0; i < 600; i++) {
    memset(buf, i, size); memset(want + i * size, i, size);
    report_in(buf, size);
  }
  CHECK(lost == 600 - 512);
  for (n = i = 0; i < 100; i++) CHECK(ch.ops->read(&ch, buf + i * size, size) == size);
  n = 100 * size;
  // Going round the end of the ring.
  for (i = 0; i < 50; i++) { memset(want + (512 + i) * size, 200 + i, size); report_in(want + (512 + i) * size, size); }
  CHECK(ch.ops->read(&ch, buf + n, 562 * size - n) == 562 * size - n);
  CHECK(!memcmp(buf, want, 562 * size) && !ch.ops->read(&ch, buf, sizeof(buf)));
  // A short report counts for its own length.
  report_in("abc", 3);
  CHECK(ch.ops->read(&ch, buf, sizeof(buf)) == 3 && !memcmp(buf, "abc", 3));
  puts("ok hid-macos-keeps-reports");

  // A device that takes nothing: only so many are on their way, and closing
  // gives up on them.
  stalled = 1;
  CHECK((n = ch.ops->write(&ch, want, 100 * size)) == 32 * size);
  CHECK(!ch.ops->write(&ch, want, size));
  ch.ops->close(&ch); released(); stalled = 0;
  puts("ok hid-macos-stalled");

  // What arrived before the device was unplugged is still read.
  open_channel(&ch);
  report_in(want, size);
  CHECK(ch.ops->read(&ch, buf, size) == size);
  unplugged = 1;
  CHECK(ch.ops->write(&ch, want, size) == -1 && errno == EIO);
  CHECK(ch.ops->read(&ch, buf, sizeof(buf)) == -1 && errno == EIO);
  CHECK(ch.ops->read(&ch, buf, sizeof(buf)) == -1 && errno == EIO);
  CHECK(ch.ops->write(&ch, want, size) == -1 && errno == EIO);
  ch.ops->close(&ch); released();
  puts("ok hid-macos-unplugged");
  return 0;
}
