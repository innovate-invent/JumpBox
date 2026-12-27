/* usb.h - What the USB bulk channel asks of each system's backend
 *
 * Copyright 2026 The JumpBox authors
 */
#ifndef JUMPBOX_USB_H
#define JUMPBOX_USB_H

#include <stddef.h>
#include <stdint.h>

// Reads kept waiting on the device, so that it always has somewhere to send
// to. Each takes one packet of the endpoint's size: a longer read would wait
// for a short packet to end it, which a device whose data happens to fill
// its last packet may never send.
#define USB_READS 32
// Writes that may be on their way to the device at once, and the most each
// carries.
#define USB_WRITES 8
#define USB_WRITE_SIZE 4096 /* bytes */

// An interface's class, and an endpoint's type and direction, from the USB
// 2.0 specification, chapter 9.
#define USB_CLASS_VENDOR 0xff
#define USB_ENDPOINT_BULK 2
#define USB_ENDPOINT_IN 0x80

struct usb_transfer {
  int endpoint, pending;
  size_t length; /* bytes, once finished: those carried */
  unsigned char *data;
  // The system's own record of a transfer on its way.
  union {
    uint64_t align;
    unsigned char bytes[64];
  } request;
};

struct usb {
  const struct usb_backend *backend;
  // Set by the backend's open: the endpoints, how much a read's packet
  // holds, and for struct channel the descriptor and its event, or -1.
  int in, out, in_size, fd, events;
  // The backend's own.
  void *priv;
  // Reads finish in the order they were sent; next is the oldest.
  struct usb_transfer reads[USB_READS], writes[USB_WRITES];
  int next;
  unsigned char *buffers;
};

struct usb_backend {
  // Find a device by its IDs and open its first vendor-specific interface
  // with a bulk endpoint each way. Returns 0, or -1 with errno set: ENODEV
  // when there is none, EBUSY when something else has it.
  int (*open)(struct usb *u, int vendor, int product);
  // Start a transfer of len bytes of t->data and set t->pending. One to the
  // device ends in a short or empty packet, for a device that reads in larger
  // pieces than a packet. Returns 0, or -1 with errno set.
  int (*submit)(struct usb *u, struct usb_transfer *t, size_t len);
  // Take what has finished, or some of it, clearing pending and setting
  // length. Returns 1, 0 when nothing has finished, or -1 with errno set
  // when a transfer failed, as when the device has gone.
  int (*reap)(struct usb *u);
  // Cancel what is on its way and close the device. Returns 0 once the
  // system no longer uses the transfers' memory, or -1 if it still may.
  int (*close)(struct usb *u);
};

extern const struct usb_backend usb_backend_linux, usb_backend_windows,
  usb_backend_macos;

#endif
