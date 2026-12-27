/* channel.h - Channels that carry a session between operator and machine
 *
 * Copyright 2026 The JumpBox authors
 *
 * A channel moves bytes, or whole messages, between the two sides. Channels
 * that may lose or corrupt data, or that carry fixed-size messages, run the
 * link layer (linklayer.h) over them. TCP and standard input and output are
 * reliable byte streams already and are used as plain descriptors.
 */
#ifndef JUMPBOX_CHANNEL_H
#define JUMPBOX_CHANNEL_H

#include <stddef.h>
#include <sys/types.h>

// Serial speed when none is given.
#define CHANNEL_SERIAL_BAUD 115200 /* bit/s */

struct channel;

struct channel_ops {
  // Read what is waiting, without waiting for more: up to len bytes of a
  // stream, or one whole message. Returns 0 when nothing is waiting and -1
  // on error.
  ssize_t (*read)(struct channel *ch, void *buf, size_t len);
  // Write without waiting: as many bytes of a stream as fit, maybe 0, or one
  // whole message, which a message channel drops when it has no room, as
  // the link layer sends it again. Returns the bytes taken, or -1 on error.
  ssize_t (*write)(struct channel *ch, const void *buf, size_t len);
  void (*close)(struct channel *ch);
};

struct channel {
  const struct channel_ops *ops;
  // A descriptor that polls ready when data is waiting, or -1 when the
  // channel must be read every poll_interval instead.
  int fd;
  // The poll() event that says data is waiting: POLLIN, except on a
  // descriptor that says it another way.
  int events;
  int poll_interval; /* ms */
  // Set when read and write carry whole messages, of at most message_size
  // bytes, rather than a byte stream.
  int messages;
  size_t message_size; /* bytes */
  // Set when a file pair goes through this system's cache. It is flushed and
  // dropped around each access, but a system may keep it, so changes that
  // another device makes to the storage may not be seen.
  int cached;
  void *priv;
};

// Open a serial device in raw mode at baud bit/s: /dev/ttyACM0,
// /dev/cu.usbmodem1 or COM3, say. A Windows COM port is read every poll ms.
// Returns 0, or -1 with errno set.
int channel_serial_open(struct channel *ch, const char *path, int baud, int poll);

// Read VID:PID, a USB device's vendor and product IDs in hexadecimal. Returns
// 0, or -1 with errno EINVAL.
int channel_usb_id(const char *id, int *vendor, int *product);

// Open the first vendor-specific interface with a bulk endpoint each way on
// the USB device id, VID:PID. Returns 0, or -1 with errno set: ENODEV when
// there is none, EBUSY when a driver or another program has it, ENOSYS on a
// system without a backend. On Windows and macOS it is read every poll ms. Not
// there in a build with CHANNEL_USB=0.
int channel_usb_open(struct channel *ch, const char *id, int poll);

// Open the first HID interface on the USB device id, VID:PID, that has a
// vendor-defined usage page, input and output reports, and no report numbers.
// Returns 0, or -1 with errno set: ENODEV when there is none, EBUSY when
// another program has it, ENOSYS on a system without a backend. On Windows it
// is read every poll ms. Not there in a build with CHANNEL_HID=0.
int channel_hid_open(struct channel *ch, const char *id, int poll);

// Open a file pair: read_path is written by the other side, and write_path,
// created when missing, by this one. Each holds a header and a ring of slots
// slots of slot_size bytes, a multiple of 512, read every poll ms. The files
// are read and written past the system's cache where it can be. write_path is
// locked while open; if another program has it open, waits up to lock_wait s.
// Returns 0, or -1 with errno set: EBUSY when the file is still in use then.
int channel_files_open(struct channel *ch, const char *read_path,
  const char *write_path, int slots, int slot_size, int poll, int lock_wait);

// Open a pair of byte streams that exist already: read_path, which the other
// side writes, and write_path, which it reads, such as a USB gadget's endpoint
// files or named pipes. They need not be pollable. read_path is locked while
// open; if another program has it, waits up to lock_wait s. A read that keeps
// finding a file's end is tried again every poll ms. Returns 0, or -1 with
// errno set: EBUSY when the file is still in use then, ENOSYS on Windows.
int channel_streams_open(struct channel *ch, const char *read_path,
  const char *write_path, int poll, int lock_wait);

// Call found(path, arg) for each serial port on a USB device, and leave out
// built-in ones. Returns 0, or -1 with errno set.
int channel_serial_find(void (*found)(const char *path, void *arg), void *arg);

// The files channel_files_find() looks for, named from the agent's side: it
// reads the first and writes the second.
#define CHANNEL_FILES_TO_AGENT "jumpbox.to-agent"
#define CHANNEL_FILES_FROM_AGENT "jumpbox.from-agent"

// Call found(read_path, write_path, arg) for each directory holding both
// files: dir, then the root of each mounted volume that isn't on a network.
void channel_files_find(const char *dir, void (*found)(const char *read_path,
  const char *write_path, void *arg), void *arg);

#endif
