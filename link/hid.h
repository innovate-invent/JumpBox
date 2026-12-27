/* hid.h - What the HID channel asks of each system's backend
 *
 * Copyright 2026 The JumpBox authors
 */
#ifndef JUMPBOX_HID_H
#define JUMPBOX_HID_H

#include <stddef.h>
#include <sys/types.h>

// The first usage page that is a vendor's own, from the HID Usage Tables.
// Keyboards, mice and the like are on lower ones.
#define HID_USAGE_PAGE_VENDOR 0xff00
// Longest report used. The link layer reads this much at a time, and a report
// must fit whole. USB's own packets end at 1,024 bytes.
#define HID_REPORT_MAX 4096 /* bytes */

struct hid {
  const struct hid_backend *backend;
  // Set by the backend's open: bytes of data in each report, and for struct
  // channel the descriptor, or -1.
  int in_size, out_size, fd;
  // The backend's own.
  void *priv;
  // The report being written.
  unsigned char report[1 + HID_REPORT_MAX];
};

struct hid_backend {
  // Find a device by its IDs and open its first HID interface as
  // channel_hid_open() describes. Returns 0, or -1 with errno set.
  int (*open)(struct hid *h, int vendor, int product);
  // Take one report that has arrived, without its number, into buf, which
  // has room for in_size bytes. Returns its length, 0 when none has, or -1
  // with errno set, as when the device has gone.
  ssize_t (*read)(struct hid *h, void *buf);
  // Send h->report, which is a report number of 0, meaning none, and
  // out_size bytes of data, without waiting. Returns 1, 0 when there is no
  // room for it, or -1 with errno set.
  int (*write)(struct hid *h);
  // Give reports on their way a moment to leave, and close the device.
  void (*close)(struct hid *h);
};

extern const struct hid_backend hid_backend_linux, hid_backend_windows,
  hid_backend_macos;

// Take the reports' sizes from an interface's report descriptor. Returns 0,
// or -1 if it isn't one to use.
int hid_descriptor_parse(struct hid *h, const unsigned char *d, size_t len);

#endif
