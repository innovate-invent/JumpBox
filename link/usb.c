/* usb.c - USB bulk channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * Bulk transfers are reliable and in order, but nothing on them says that a
 * session has started, ended or gone silent, so the link layer runs over
 * them too. They are used as a byte stream, as a program reading a gadget's
 * endpoint doesn't see where each transfer ended.
 */
#include <cosmo.h>
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

#include "channel.h"
#include "usb.h"

// How long closing waits for writes on their way, which hold the link layer's
// last packets.
#define USB_CLOSE_WAIT 1000 /* ms */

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

static ssize_t usb_read(struct channel *ch, void *buf, size_t len)
{
  struct usb *u = ch->priv;
  struct usb_transfer *t;
  size_t got = 0;
  int rc;

  // Stop while a whole packet still fits. What has finished then stays with
  // the system, so that a descriptor polls ready.
  while (len - got >= (size_t)u->in_size) {
    t = &u->reads[u->next];
    if (t->pending) {
      if ((rc = u->backend->reap(u)) < 0) return -1;
      if (!rc) break;
      continue; // it may have been a write
    }
    memcpy((char *)buf + got, t->data, t->length);
    got += t->length;
    if (u->backend->submit(u, t, u->in_size)) return -1;
    u->next = (u->next + 1) % USB_READS;
  }

  return got;
}

static ssize_t usb_write(struct channel *ch, const void *buf, size_t len)
{
  struct usb *u = ch->priv;
  size_t put = 0, n;
  int i, rc;

  while (put < len) {
    for (i = 0; i < USB_WRITES && u->writes[i].pending; i++);
    if (i == USB_WRITES) {
      // A read taken here no longer makes a descriptor poll ready, but the
      // link layer reads at its next update, within its interval.
      if ((rc = u->backend->reap(u)) < 0) return -1;
      if (!rc) break;
      continue;
    }
    n = len - put < USB_WRITE_SIZE ? len - put : USB_WRITE_SIZE;
    memcpy(u->writes[i].data, (const char *)buf + put, n);
    if (u->backend->submit(u, &u->writes[i], n)) return -1;
    put += n;
  }

  return put;
}

static int writes_pending(struct usb *u)
{
  int i;

  for (i = 0; i < USB_WRITES; i++)
    if (u->writes[i].pending) return 1;

  return 0;
}

static void usb_free(struct usb *u)
{
  free(u->buffers);
  free(u);
}

static void usb_close(struct channel *ch)
{
  struct usb *u = ch->priv;
  int waited, rc;

  for (waited = 0; writes_pending(u) && waited < USB_CLOSE_WAIT; waited++) {
    if ((rc = u->backend->reap(u)) < 0) break;
    if (!rc) poll(0, 0, 1);
  }
  if (!u->backend->close(u)) usb_free(u);
  ch->fd = -1;
  ch->priv = 0;
}

static const struct channel_ops usb_ops = {
  .read = usb_read,
  .write = usb_write,
  .close = usb_close,
};

int channel_usb_open(struct channel *ch, const char *id, int poll)
{
  int vendor, product, i, saved;
  struct usb *u;

  if (channel_usb_id(id, &vendor, &product)) return -1;
  if (!(u = calloc(1, sizeof(*u)))) return -1;
  if (IsLinux()) u->backend = &usb_backend_linux;
#ifdef __x86_64__
  else if (IsWindows()) u->backend = &usb_backend_windows;
#endif // __x86_64__: Cosmopolitan runs on Windows only on x86-64
#if CHANNEL_USB_MACOS && defined(__aarch64__)
  else if (IsXnuSilicon()) u->backend = &usb_backend_macos;
#endif // CHANNEL_USB_MACOS, on Apple Silicon only
  else {
    free(u);
    errno = ENOSYS;
    return -1;
  }
  if (u->backend->open(u, vendor, product)) {
    saved = errno;
    free(u);
    errno = saved;
    return -1;
  }
  *ch = (struct channel){
    .ops = &usb_ops,
    .fd = u->fd,
    .events = u->events,
    .poll_interval = poll,
    .priv = u,
  };

  u->buffers = malloc((size_t)USB_WRITES * USB_WRITE_SIZE + (size_t)USB_READS * u->in_size);
  if (!u->buffers) goto fail;
  for (i = 0; i < USB_WRITES; i++) {
    u->writes[i].endpoint = u->out;
    u->writes[i].data = u->buffers + i * USB_WRITE_SIZE;
  }
  for (i = 0; i < USB_READS; i++) {
    u->reads[i].endpoint = u->in;
    u->reads[i].data = u->buffers + USB_WRITES * USB_WRITE_SIZE + i * u->in_size;
    if (u->backend->submit(u, &u->reads[i], u->in_size)) goto fail;
  }

  return 0;

fail:
  saved = errno;
  usb_close(ch);
  errno = saved;

  return -1;
}
