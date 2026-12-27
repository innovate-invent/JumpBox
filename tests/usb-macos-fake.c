/* usb-macos-fake.c - Run the macOS USB channel against a stand-in for IOKit
 *
 * Copyright 2026 The JumpBox authors
 *
 * Linked with iokit-fake.c, link/usb.c, link/iokit.c and link/usb-macos.c, and
 * run on arm64 Linux, where the linker makes the macOS backend take the Linux
 * one's place. The device sends back what is written to it.
 *
 * It shows that the channel keeps to what this file says of IOKit, not that
 * this file is right about IOKit.
 */
#include <cosmo.h>
#include <signal.h>
#include <string.h>

#include "channel.h"
#include "iokit-fake.h"
#include "usb-macos.h"

#define QUEUE 64

// What the tests set, and the state of the device.
static int packet = 512, reported = 512, busy, unplugged, vendor_class = 0xff;
static int opened, on_loop, short_ends, long_writes;
struct request {
  unsigned char *buf;
  uint32_t len;
  macos_callback callback;
  void *context;
};
struct queue {
  struct request r[QUEUE];
  int first, count;
};
// Reads waiting, and what has finished but not been announced.
static struct queue reads;
static struct { struct request r; int32_t result; uint32_t carried; } done[2 * QUEUE];
static int done_first, done_count;
// Bytes that the device is still to send back.
static unsigned char echo[1 << 20];
static size_t echo_len;

static void finish(struct request r, int32_t result, uint32_t carried)
{
  int i = (done_first + done_count++) % (2 * QUEUE);

  CHECK(done_count <= 2 * QUEUE);
  done[i].r = r;
  done[i].result = result;
  done[i].carried = carried;
}

// Give waiting reads a packet each of what was written.
static void send_back(void)
{
  while (reads.count && echo_len) {
    struct request r = reads.r[reads.first];
    size_t n = echo_len < packet ? echo_len : packet;

    // A longer read would wait for a short packet.
    CHECK(r.len == packet);
    memcpy(r.buf, echo, n);
    memmove(echo, echo + n, echo_len -= n);
    reads.first = (reads.first + 1) % QUEUE;
    reads.count--;
    finish(r, 0, n);
  }
}

static int32_t query(void *self, struct macos_uuid id, void **object);
static uint32_t release(void *self) { entered(); objects--; CHECK(objects >= 0); return 0; }
static int32_t create_source(void *self, void **source)
{
  entered(); CHECK(opened); objects++; *source = "source"; return 0;
}
static int32_t interface_open(void *self)
{
  entered(); CHECK(!opened);
  if (busy) return EXCLUSIVE;
  opened = 1;
  return 0;
}
static int32_t interface_close(void *self)
{
  entered(); CHECK(opened && !reads.count); opened = 0; return 0;
}
static int32_t get_class(void *self, uint8_t *class) { entered(); *class = vendor_class; return 0; }
static int32_t get_count(void *self, uint8_t *count) { entered(); CHECK(opened); *count = 3; return 0; }
static int32_t get_properties(void *self, uint32_t pipe, uint8_t *direction,
  uint8_t *number, uint8_t *type, uint16_t *size, uint8_t *interval)
{
  entered(); CHECK(pipe >= 1 && pipe <= 3);
  // An interrupt endpoint, then one each way.
  *type = pipe == 1 ? 3 : 2;
  *direction = pipe != 3;
  *number = pipe;
  *size = pipe == 1 ? 8 : reported;
  *interval = 0;
  return 0;
}
static int32_t abort_pipe(void *self, uint32_t pipe)
{
  entered(); CHECK(opened && (pipe == 2 || pipe == 3));
  while (pipe == 2 && reads.count) {
    finish(reads.r[reads.first], ABORTED, 0);
    reads.first = (reads.first + 1) % QUEUE;
    reads.count--;
  }
  return 0;
}
static int32_t read_async(void *self, uint32_t pipe, void *buf, uint32_t len,
  macos_callback callback, void *context)
{
  entered(); CHECK(opened && on_loop && pipe == 2 && reads.count < QUEUE);
  if (unplugged) return ABORTED;
  reads.r[(reads.first + reads.count++) % QUEUE] = (struct request){buf, len, callback, context};
  send_back();
  return 0;
}
static int32_t write_async(void *self, uint32_t pipe, void *buf, uint32_t len,
  macos_callback callback, void *context)
{
  entered(); CHECK(opened && on_loop && pipe == 3);
  if (unplugged) return ABORTED;
  // A transfer of whole packets goes on in the next, until a short one.
  if (len % packet || !len) short_ends++;
  if (len) long_writes++;
  CHECK(echo_len + len <= sizeof(echo));
  memcpy(echo + echo_len, buf, len);
  echo_len += len;
  finish((struct request){buf, len, callback, context}, 0, len);
  send_back();
  return 0;
}

static struct macos_interface table = {
  .plugin = {.QueryInterface = query, .Release = release},
  .CreateInterfaceAsyncEventSource = create_source,
  .USBInterfaceOpen = interface_open, .USBInterfaceClose = interface_close,
  .GetInterfaceClass = get_class, .GetNumEndpoints = get_count,
  .GetPipeProperties = get_properties, .AbortPipe = abort_pipe,
  .ReadPipeAsync = read_async, .WritePipeAsync = write_async,
}, *object = &table;

static int32_t query(void *self, struct macos_uuid id, void **out)
{
  entered(); CHECK(id.bytes[0] == 0x73 && id.bytes[15] == 0x61);
  objects++;
  *out = &object;
  return 0;
}

static void *uuid_create(void *a, struct macos_uuid bytes) { entered(); objects++; return "uuid"; }
static void loop_add(void *loop, void *source, void *mode)
{
  entered(); CHECK(!strcmp(loop, "loop") && !strcmp(source, "source") && !strcmp(mode, "mode"));
  on_loop++;
}
static void loop_remove(void *loop, void *source, void *mode) { entered(); CHECK(on_loop); on_loop--; }
int32_t fake_loop_run(void)
{
  if (!on_loop) return 1; // finished: nothing on it
  if (unplugged) abort_pipe(0, 2);
  if (!done_count) return 3;
  int i = done_first;
  done_first = (done_first + 1) % (2 * QUEUE);
  done_count--;
  fake_call(done[i].r.callback,
    (long[7]){(long)done[i].r.context, done[i].result, done[i].carried});
  return 4;
}

const char fake_class[] = "IOUSBHostInterface";
// Another device's interface, then two of this one.
void *fake_property(uint32_t service, const char *key)
{
  static int32_t vendor, product = PRODUCT;

  vendor = service == 1 ? 0x05ac : VENDOR;
  if (!strcmp(key, "idVendor")) return &vendor;
  return strcmp(key, "idProduct") ? 0 : &product;
}
static int32_t create_plugin(uint32_t service, void *type, void *interface,
  struct macos_plugin ***plugin, int32_t *score)
{
  entered(); CHECK(service > 1);
  objects++;
  *plugin = (struct macos_plugin **)&object;
  return 0;
}
static int32_t destroy_plugin(struct macos_plugin **plugin) { return release(plugin); }

const struct fake_symbol fake_symbols[] = {
  {"CFUUIDCreateFromUUIDBytes", uuid_create}, {"CFRunLoopAddSource", loop_add},
  {"CFRunLoopRemoveSource", loop_remove},
  {"IOCreatePlugInInterfaceForService", create_plugin},
  {"IODestroyPlugInInterface", destroy_plugin}, {0},
};

// Nothing is left open or unreleased.
static void released(void)
{
  CHECK(!objects && !opened && !on_loop && !reads.count);
}

// Write len bytes in pieces of up to step, and read them back.
static void carry(struct channel *ch, size_t len, size_t step)
{
  unsigned char *out = malloc(len), *in = malloc(len + 4096);
  size_t put = 0, got = 0, i;
  ssize_t n;
  int idle = 0;

  for (i = 0; i < len; i++) out[i] = rand();
  short_ends = long_writes = 0;
  while (got < len) {
    n = len - put < step ? len - put : step;
    if (n) { CHECK((n = ch->ops->write(ch, out + put, n)) >= 0); put += n; }
    CHECK((n = ch->ops->read(ch, in + got, 4096)) >= 0);
    got += n;
    idle = n ? 0 : idle + 1;
    CHECK(idle < 1000);
  }
  CHECK(got == len && !memcmp(in, out, len));
  // Every transfer ended in a short or an empty packet.
  CHECK(short_ends == long_writes);
  free(out);
  free(in);
}

int main(void)
{
  struct channel ch;
  unsigned char buf[4096];
  int i;

  signal(SIGPIPE, SIG_IGN);
  CHECK(channel_usb_open(&ch, "1209:0002", 10) == -1 && errno == ENODEV); released();
  puts("ok usb-macos-missing");
  vendor_class = 3;
  CHECK(channel_usb_open(&ch, "1209:0001", 10) == -1 && errno == ENODEV); released();
  vendor_class = 0xff;
  puts("ok usb-macos-other-class");
  busy = 1;
  CHECK(channel_usb_open(&ch, "1209:0001", 10) == -1 && errno == EBUSY); released();
  busy = 0;
  puts("ok usb-macos-in-use");
  for (i = 0; i < 3; i++) {
    static const int sizes[][2] = {{64, 64}, {512, 512}, {1024, 16384}};

    packet = sizes[i][0];
    reported = sizes[i][1];
    CHECK(!channel_usb_open(&ch, "1209:0001", 10) && ch.fd == -1);
    CHECK(ch.ops->read(&ch, buf, sizeof(buf)) == 0);
    carry(&ch, 300000, 4096); carry(&ch, 5000, 1); carry(&ch, 100000, packet);
    carry(&ch, 300000, 20000); carry(&ch, 70001, 517);
    CHECK(ch.ops->write(&ch, buf, 100) == 100);
    ch.ops->close(&ch); released();
    // What was written went out, and is dropped with the device closed.
    CHECK(echo_len + done_count == 0 || echo_len <= 100);
    echo_len = 0; done_count = 0;
    printf("ok usb-macos-carries-%d\n", packet);
  }
  CHECK(!channel_usb_open(&ch, "1209:0001", 10));
  unplugged = 1;
  CHECK(ch.ops->read(&ch, buf, sizeof(buf)) == -1 && errno == EIO);
  ch.ops->close(&ch); released();
  puts("ok usb-macos-unplugged");
  return 0;
}
