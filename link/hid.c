/* hid.c - USB HID channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * Every report has the same size, and a system may drop one when a program
 * is slow to read. The channel is a byte stream all the same: the link
 * layer's frames end in a zero byte, and zeros between frames are empty
 * frames that it ignores, so a report is filled up with them. A lost report
 * spoils a frame, which is sent again.
 */
#include <cosmo.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "channel.h"
#include "hid.h"

// Report descriptor items, without their size bits, from the HID
// specification 1.11, section 6.2.2.
enum {
  ITEM_INPUT = 0x80,
  ITEM_OUTPUT = 0x90,
  ITEM_COLLECTION = 0xa0,
  ITEM_END_COLLECTION = 0xc0,
  ITEM_USAGE_PAGE = 0x04,
  ITEM_REPORT_SIZE = 0x74,
  ITEM_REPORT_ID = 0x84,
  ITEM_REPORT_COUNT = 0x94,
  ITEM_PUSH = 0xa4,
  ITEM_POP = 0xb4,
  ITEM_LONG = 0xfc,
};
#define ITEM_SIZE_MASK 3

int hid_descriptor_parse(struct hid *h, const unsigned char *d, size_t len)
{
  const unsigned char *end = d + len;
  uint64_t in = 0, out = 0; /* bits */
  uint32_t page = 0, size = 0, count = 0, value;
  int depth = 0, item, bytes, i;

  while (d < end) {
    item = *d & ~ITEM_SIZE_MASK;
    // The size bits stand for 0, 1, 2 and 4 bytes.
    if ((bytes = *d++ & ITEM_SIZE_MASK) == 3) bytes = 4;
    if (bytes > end - d) return -1;
    for (value = i = 0; i < bytes; i++) value |= (uint32_t)*d++ << 8 * i;
    switch (item) {
    case ITEM_USAGE_PAGE: page = value; break;
    case ITEM_REPORT_SIZE: size = value; break;
    case ITEM_REPORT_COUNT: count = value; break;
    case ITEM_INPUT: in += (uint64_t)size * count; break;
    case ITEM_OUTPUT: out += (uint64_t)size * count; break;
    case ITEM_COLLECTION:
      if (!depth++ && page < HID_USAGE_PAGE_VENDOR) return -1;
      break;
    case ITEM_END_COLLECTION: depth--; break;
    case ITEM_REPORT_ID: // several kinds of report, with a number before each
    case ITEM_PUSH: case ITEM_POP: case ITEM_LONG: // not in a plain descriptor
      return -1;
    }
    if (in > HID_REPORT_MAX * 8 || out > HID_REPORT_MAX * 8) return -1;
  }
  h->in_size = (in + 7) / 8;
  h->out_size = (out + 7) / 8;

  return in && out ? 0 : -1;
}

static ssize_t hid_read(struct channel *ch, void *buf, size_t len)
{
  struct hid *h = ch->priv;
  size_t got = 0;
  ssize_t n;

  // Stop while a whole report still fits.
  while (len - got >= (size_t)h->in_size) {
    if ((n = h->backend->read(h, (char *)buf + got)) < 0) return -1;
    if (!n) break;
    got += n;
  }

  return got;
}

static ssize_t hid_write(struct channel *ch, const void *buf, size_t len)
{
  struct hid *h = ch->priv;
  size_t put = 0, n;
  int rc;

  while (put < len) {
    // The link layer always offers whole frames to the end, so a report that
    // isn't full ends with one, and zeros may follow.
    n = len - put < (size_t)h->out_size ? len - put : (size_t)h->out_size;
    memcpy(h->report + 1, (const char *)buf + put, n);
    memset(h->report + 1 + n, 0, h->out_size - n);
    if ((rc = h->backend->write(h)) < 0) return -1;
    if (!rc) break;
    put += n;
  }

  return put;
}

static void hid_close(struct channel *ch)
{
  struct hid *h = ch->priv;

  h->backend->close(h);
  free(h);
  ch->fd = -1;
  ch->priv = 0;
}

static const struct channel_ops hid_ops = {
  .read = hid_read,
  .write = hid_write,
  .close = hid_close,
};

int channel_hid_open(struct channel *ch, const char *id, int poll)
{
  int vendor, product, saved;
  struct hid *h;

  if (channel_usb_id(id, &vendor, &product)) return -1;
  if (!(h = calloc(1, sizeof(*h)))) return -1;
  if (IsLinux()) h->backend = &hid_backend_linux;
#ifdef __x86_64__
  else if (IsWindows()) h->backend = &hid_backend_windows;
#endif // __x86_64__: Cosmopolitan runs on Windows only on x86-64
#if CHANNEL_HID_MACOS && defined(__aarch64__)
  else if (IsXnuSilicon()) h->backend = &hid_backend_macos;
#endif // CHANNEL_HID_MACOS, on Apple Silicon only
  else {
    free(h);
    errno = ENOSYS;
    return -1;
  }
  if (h->backend->open(h, vendor, product)) {
    saved = errno;
    free(h);
    errno = saved;
    return -1;
  }
  *ch = (struct channel){
    .ops = &hid_ops,
    .fd = h->fd,
    .events = POLLIN,
    .poll_interval = poll,
    .priv = h,
  };

  return 0;
}
