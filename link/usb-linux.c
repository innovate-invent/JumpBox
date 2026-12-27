/* usb-linux.c - USB bulk channel on Linux, through usbfs
 *
 * Copyright 2026 The JumpBox authors
 *
 * The kernel's interface is described in its
 * Documentation/driver-api/usb/usb.rst, "The USB character device nodes".
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "usb.h"

// From the kernel's include/uapi/linux/usbdevice_fs.h, which Cosmopolitan
// doesn't have. The numbers are the same on x86-64 and arm64.
struct usbfs_urb {
  uint8_t type, endpoint;
  int32_t status; // a negative Linux errno
  uint32_t flags;
  void *buffer;
  int32_t buffer_length, actual_length, start_frame, number_of_packets, error_count;
  uint32_t signr;
  void *usercontext;
};
_Static_assert(sizeof(struct usbfs_urb) == 56, "usbdevfs_urb is 56 bytes");
_Static_assert(sizeof(struct usbfs_urb) <= sizeof(((struct usb_transfer *)0)->request), "it fits");
#define USBFS_SUBMITURB 0x8038550au
#define USBFS_REAPURBNDELAY 0x4008550du
#define USBFS_CLAIMINTERFACE 0x8004550fu
#define USBFS_URB_TYPE_BULK 3
#define USBFS_URB_ZERO_PACKET 0x40u

// Descriptor types, and an endpoint's type and size bits, from the USB 2.0
// specification, chapter 9.
#define DESCRIPTOR_CONFIG 2
#define DESCRIPTOR_INTERFACE 4
#define DESCRIPTOR_ENDPOINT 5
#define ENDPOINT_TYPE_MASK 3
#define ENDPOINT_SIZE_MASK 0x7ff /* bytes */
// Room for a device's descriptors, which rarely pass 1 kB.
#define DESCRIPTORS_MAX 16384 /* bytes */

static int submit(struct usb *u, struct usb_transfer *t, size_t len)
{
  struct usbfs_urb *urb = (void *)&t->request;

  *urb = (struct usbfs_urb){
    .type = USBFS_URB_TYPE_BULK,
    .endpoint = t->endpoint,
    .flags = t->endpoint & USB_ENDPOINT_IN ? 0 : USBFS_URB_ZERO_PACKET,
    .buffer = t->data,
    .buffer_length = len,
    .usercontext = t,
  };
  if (ioctl(u->fd, USBFS_SUBMITURB, urb)) return -1;
  t->pending = 1;

  return 0;
}

// Take one, leaving others for the next call.
static int reap(struct usb *u)
{
  struct usbfs_urb *urb;
  struct usb_transfer *t;

  if (ioctl(u->fd, USBFS_REAPURBNDELAY, &urb))
    return errno == EAGAIN || errno == EINTR ? 0 : -1;
  t = urb->usercontext;
  t->pending = 0;
  t->length = urb->actual_length;
  // Unplugged, or an endpoint the device has stopped.
  if (urb->status) {
    errno = EIO;
    return -1;
  }

  return 1;
}

// Find the interface to use among a device's descriptors, in the
// configuration it is using. Returns 0, or -1 if it has none.
static int find_interface(const unsigned char *d, size_t len, int config,
  struct usb *found, int *number)
{
  const unsigned char *end = d + len;
  int in_config = 0, usable = 0;

  for (; end - d >= 2 && d[0] >= 2 && d[0] <= end - d; d += d[0]) {
    if (d[1] == DESCRIPTOR_CONFIG && d[0] >= 9) {
      in_config = d[5] == config;
      usable = 0;
    } else if (d[1] == DESCRIPTOR_INTERFACE && d[0] >= 9) {
      // Claiming an interface leaves it at alternate setting 0.
      usable = in_config && !d[3] && d[5] == USB_CLASS_VENDOR;
      *number = d[2];
      found->in = found->out = found->in_size = 0;
    } else if (d[1] == DESCRIPTOR_ENDPOINT && d[0] >= 7 && usable
        && (d[3] & ENDPOINT_TYPE_MASK) == USB_ENDPOINT_BULK) {
      if (!(d[2] & USB_ENDPOINT_IN)) found->out = found->out ? : d[2];
      else if (!found->in) {
        found->in = d[2];
        found->in_size = (d[4] | d[5] << 8) & ENDPOINT_SIZE_MASK;
      }
      if (found->in && found->out && found->in_size) return 0;
    }
  }

  return -1;
}

// Read a number from the file name in a device's directory in /sys, or -1.
static int read_number(const char *dir, const char *name, int base)
{
  char path[256], text[16];
  ssize_t n;
  int fd;

  if (snprintf(path, sizeof(path), "%s/%s", dir, name) >= sizeof(path)) return -1;
  if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return -1;
  n = read(fd, text, sizeof(text) - 1);
  close(fd);
  if (n <= 0) return -1;
  text[n] = 0;

  return strtol(text, 0, base);
}

// Open the device that has the directory dir in /sys.
static int open_device(struct usb *u, const char *dir)
{
  int bus = read_number(dir, "busnum", 10), device = read_number(dir, "devnum", 10),
    config = read_number(dir, "bConfigurationValue", 10), number, saved;
  unsigned char *descriptors = 0;
  char path[64];
  ssize_t n;

  // Unplugged since its directory was listed, or not set up yet.
  if (bus < 0 || device < 0 || config < 0) {
    errno = ENODEV;
    return -1;
  }
  snprintf(path, sizeof(path), "/dev/bus/usb/%03d/%03d", bus, device);
  if ((u->fd = open(path, O_RDWR | O_CLOEXEC)) < 0) return -1;
  // usbfs says that a transfer has finished with POLLOUT, for reads too
  // (usbdev_poll() in drivers/usb/core/devio.c, Linux 6.12).
  u->events = POLLOUT;
  if (!(descriptors = malloc(DESCRIPTORS_MAX))
      || (n = read(u->fd, descriptors, DESCRIPTORS_MAX)) < 0) goto fail;
  if (find_interface(descriptors, n, config, u, &number)) {
    errno = ENODEV;
    goto fail;
  }
  // Fails with EBUSY while a driver or another program has it.
  if (ioctl(u->fd, USBFS_CLAIMINTERFACE, &number)) goto fail;
  free(descriptors);

  return 0;

fail:
  saved = errno;
  free(descriptors);
  close(u->fd);
  errno = saved;

  return -1;
}

static int find_and_open(struct usb *u, int vendor, int product)
{
  int rc = -1, error = ENODEV;
  size_t i;
  glob_t g;

  if (!glob("/sys/bus/usb/devices/*", 0, 0, &g)) {
    for (i = 0; rc && i < g.gl_pathc; i++) {
      // Interfaces are listed too, without these files.
      if (read_number(g.gl_pathv[i], "idVendor", 16) != vendor
          || read_number(g.gl_pathv[i], "idProduct", 16) != product) continue;
      // Of several such devices, one may be in use or lack the interface.
      if ((rc = open_device(u, g.gl_pathv[i])) && errno != ENODEV) error = errno;
    }
    globfree(&g);
  }
  if (rc) errno = error;

  return rc;
}

static int close_device(struct usb *u)
{
  // This cancels what is on its way.
  close(u->fd);

  return 0;
}

const struct usb_backend usb_backend_linux = {
  .open = find_and_open,
  .submit = submit,
  .reap = reap,
  .close = close_device,
};
