/* hid-linux.c - USB HID channel on Linux, through hidraw
 *
 * Copyright 2026 The JumpBox authors
 *
 * The kernel's interface is described in its Documentation/hid/hidraw.rst. A
 * write waits until the device has taken the report, or 5 s, whatever
 * O_NONBLOCK says, and the device always polls writable (hidraw_send_report()
 * and hidraw_poll() in drivers/hid/hidraw.c, usbhid_output_report() in
 * drivers/hid/usbhid/hid-core.c, Linux 6.12). So threads read and write it.
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "hid.h"
#include "streams.h"

// The bus in a device's HID_ID, from the kernel's include/uapi/linux/input.h.
#define BUS_USB 3
// Longest report descriptor: HID_MAX_DESCRIPTOR_SIZE in the kernel's
// include/uapi/linux/hid.h.
#define DESCRIPTOR_MAX 4096 /* bytes */

// Read up to len bytes of the file name in a device's directory in /sys.
static ssize_t read_file(const char *dir, const char *name, void *buf, size_t len)
{
  char path[256];
  ssize_t n;
  int fd;

  if (snprintf(path, sizeof(path), "%s/device/%s", dir, name) >= sizeof(path)
      || (fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return -1;
  n = read(fd, buf, len);
  close(fd);

  return n;
}

// Whether the interface that has the directory dir in /sys is on a USB device
// with these IDs. Its uevent has a line such as HID_ID=0003:00001209:00000001.
static int is_device(const char *dir, int vendor, int product)
{
  char text[1024], want[40];
  ssize_t n;

  if ((n = read_file(dir, "uevent", text, sizeof(text) - 1)) <= 0) return 0;
  text[n] = 0;
  snprintf(want, sizeof(want), "HID_ID=%04X:%08X:%08X\n", BUS_USB, vendor, product);

  return !!strstr(text, want);
}

// Open the interface that has the directory dir in /sys.
static int open_interface(struct hid *h, const char *dir)
{
  static const struct streams_options options = {.messages = 1, .write_timeouts = 1};
  unsigned char descriptor[DESCRIPTOR_MAX];
  int read_fd, write_fd = -1, saved;
  struct channel *reports = 0;
  char path[64];
  ssize_t n;

  if ((n = read_file(dir, "report_descriptor", descriptor, sizeof(descriptor))) <= 0
      || hid_descriptor_parse(h, descriptor, n)) {
    errno = ENODEV;
    return -1;
  }
  snprintf(path, sizeof(path), "/dev/%s", strrchr(dir, '/') + 1);
  if ((read_fd = open(path, O_RDWR | O_CLOEXEC)) < 0) return -1;
  // Every program that has it open gets each report, so two agents would both
  // answer. The kernel has no way to claim it.
  if (flock(read_fd, LOCK_EX | LOCK_NB)) {
    if (errno == EWOULDBLOCK) errno = EBUSY;
    goto fail;
  }
  if ((write_fd = fcntl(read_fd, F_DUPFD_CLOEXEC, 0)) < 0
      || !(reports = malloc(sizeof(*reports)))
      || streams_start(reports, read_fd, write_fd, &options)) goto fail;
  h->priv = reports;
  h->fd = reports->fd;

  return 0;

fail:
  saved = errno;
  free(reports);
  if (write_fd >= 0) close(write_fd);
  close(read_fd);
  errno = saved;

  return -1;
}

static int find_and_open(struct hid *h, int vendor, int product)
{
  int rc = -1, error = ENODEV;
  size_t i;
  glob_t g;

  if (!glob("/sys/class/hidraw/*", 0, 0, &g)) {
    for (i = 0; rc && i < g.gl_pathc; i++) {
      if (!is_device(g.gl_pathv[i], vendor, product)) continue;
      // Of several interfaces, one may be in use or a keyboard's.
      if ((rc = open_interface(h, g.gl_pathv[i])) && errno != ENODEV) error = errno;
    }
    globfree(&g);
  }
  if (rc) errno = error;

  return rc;
}

static ssize_t read_report(struct hid *h, void *buf)
{
  struct channel *reports = h->priv;

  return reports->ops->read(reports, buf, h->in_size);
}

static int write_report(struct hid *h)
{
  struct channel *reports = h->priv;
  ssize_t n = reports->ops->write(reports, h->report, 1 + h->out_size);

  return n < 0 ? -1 : !!n;
}

static void close_device(struct hid *h)
{
  struct channel *reports = h->priv;

  reports->ops->close(reports);
  free(reports);
}

const struct hid_backend hid_backend_linux = {
  .open = find_and_open,
  .read = read_report,
  .write = write_report,
  .close = close_device,
};
