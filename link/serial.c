/* serial.c - Serial line channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * A byte stream that may lose or corrupt bytes, so the link layer frames it.
 */
// Cosmopolitan's own functions, such as tprecode8to16(), need this before
// its headers.
#define _COSMO_SOURCE
#include <cosmo.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "libc/nt/comms.h"
#include "libc/nt/createfile.h"
#include "libc/nt/dll.h"
#include "libc/nt/enum/accessmask.h"
#include "libc/nt/enum/creationdisposition.h"
#include "libc/nt/errors.h"
#include "libc/nt/runtime.h"

#include "channel.h"

// Cosmopolitan's B* speeds are variables set for each system at start
// (libc/sysv/consts/baud.internal.h), so the table holds their addresses. It
// has no B460800 or B921600.
static const struct {
  int baud;
  const speed_t *speed;
} speeds[] = {
  {9600, &B9600}, {19200, &B19200}, {38400, &B38400}, {57600, &B57600},
  {115200, &B115200}, {230400, &B230400}, {500000, &B500000},
  {576000, &B576000}, {1000000, &B1000000}, {1152000, &B1152000},
  {1500000, &B1500000}, {2000000, &B2000000}, {2500000, &B2500000},
  {3000000, &B3000000}, {3500000, &B3500000}, {4000000, &B4000000},
};

static ssize_t serial_read(struct channel *ch, void *buf, size_t len)
{
  ssize_t n = read(ch->fd, buf, len);

  // With VMIN and VTIME 0, a read returns 0 at once when nothing waits.
  if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;

  return n;
}

static ssize_t serial_write(struct channel *ch, const void *buf, size_t len)
{
  ssize_t n = write(ch->fd, buf, len);

  // The line's output queue is full.
  if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;

  return n;
}

static void serial_close(struct channel *ch)
{
  close(ch->fd);
  ch->fd = -1;
}

static const struct channel_ops serial_ops = {
  .read = serial_read,
  .write = serial_write,
  .close = serial_close,
};

#ifdef __x86_64__
// Windows COM ports. Cosmopolitan's open() doesn't reach them and its
// tcsetattr() handles only the console (tcsetattr_nt() in
// libc/calls/tcsetattr-nt.c returns ENOTTY for anything else), so the port is
// opened and set up through the Win32 comm API. Cosmopolitan imports neither
// GetCommState() nor SetCommState() nor SetCommTimeouts(), so they are looked
// up in kernel32 and called with the Windows calling convention.

// DCB and COMMTIMEOUTS, as in the Windows SDK's winbase.h.
struct serial_dcb {
  uint32_t DCBlength, BaudRate, flags;
  uint16_t wReserved, XonLim, XoffLim;
  uint8_t ByteSize, Parity, StopBits;
  char XonChar, XoffChar, ErrorChar, EofChar, EvtChar;
  uint16_t wReserved1;
};
struct serial_timeouts {
  uint32_t ReadIntervalTimeout, ReadTotalTimeoutMultiplier,
    ReadTotalTimeoutConstant, WriteTotalTimeoutMultiplier,
    WriteTotalTimeoutConstant;
};
// DCB flags bits: fBinary, fDtrControl = DTR_CONTROL_ENABLE and fRtsControl
// = RTS_CONTROL_ENABLE, so DTR and RTS are raised and nothing else is set:
// no parity check, flow control, character replacement or abort on error.
#define SERIAL_DCB_FLAGS (1u | 1u << 4 | 1u << 12)
// PurgeComm(): PURGE_TXCLEAR | PURGE_RXCLEAR.
#define SERIAL_PURGE (0x4u | 0x8u)

typedef int32_t __attribute__((__ms_abi__)) (*serial_dcb_fn)(int64_t, struct serial_dcb *);
typedef int32_t __attribute__((__ms_abi__)) (*serial_timeouts_fn)(int64_t, struct serial_timeouts *);

static int64_t serial_handle(struct channel *ch)
{
  return (int64_t)(intptr_t)ch->priv;
}

static ssize_t serial_read_windows(struct channel *ch, void *buf, size_t len)
{
  uint32_t got = 0;

  // The read timeouts make ReadFile() return at once with what is waiting.
  if (!ReadFile(serial_handle(ch), buf, len > 1u << 30 ? 1u << 30 : len, &got, 0)) {
    errno = EIO;
    return -1;
  }

  return got;
}

static ssize_t serial_write_windows(struct channel *ch, const void *buf, size_t len)
{
  uint32_t put = 0;

  // A write gives up after the write timeout, having taken what fitted.
  if (!WriteFile(serial_handle(ch), buf, len > 1u << 30 ? 1u << 30 : len, &put, 0)) {
    uint32_t e = GetLastError();

    if (e != kNtErrorSemTimeout && e != kNtErrorTimeout) {
      errno = EIO;
      return -1;
    }
  }

  return put;
}

static void serial_close_windows(struct channel *ch)
{
  CloseHandle(serial_handle(ch));
  ch->priv = 0;
}

static const struct channel_ops serial_ops_windows = {
  .read = serial_read_windows,
  .write = serial_write_windows,
  .close = serial_close_windows,
};

// COM3 becomes \\.\COM3, the form that reaches every port, COM10 and up
// included; a path already in that form is used as it is.
static int serial_open_windows(struct channel *ch, const char *path, int baud,
  int poll)
{
  intptr_t kernel32 = GetModuleHandle("kernel32.dll");
  serial_dcb_fn get_state = GetProcAddress(kernel32, "GetCommState"),
    set_state = GetProcAddress(kernel32, "SetCommState");
  serial_timeouts_fn set_timeouts = GetProcAddress(kernel32, "SetCommTimeouts");
  struct serial_dcb dcb = {.DCBlength = sizeof(dcb)};
  // Reads return at once; writes give up after one poll interval.
  struct serial_timeouts timeouts = {
    .ReadIntervalTimeout = 0xffffffffu,
    .WriteTotalTimeoutConstant = poll,
  };
  char name[64];
  char16_t name16[64];
  int64_t h;

  if (!get_state || !set_state || !set_timeouts) {
    errno = ENOSYS;
    return -1;
  }
  if (!strncmp(path, "\\\\.\\", 4)) snprintf(name, sizeof(name), "%s", path);
  else snprintf(name, sizeof(name), "\\\\.\\%s", path);
  tprecode8to16(name16, sizeof(name16) / sizeof(*name16), name);
  h = CreateFile(name16, kNtGenericRead | kNtGenericWrite, 0, 0, kNtOpenExisting, 0, 0);
  if (h == -1) {
    errno = ENOENT;
    return -1;
  }
  if (!get_state(h, &dcb)) goto fail;
  dcb.BaudRate = baud;
  dcb.flags = SERIAL_DCB_FLAGS;
  dcb.ByteSize = 8;
  dcb.Parity = 0;   // NOPARITY
  dcb.StopBits = 0; // ONESTOPBIT
  if (!set_state(h, &dcb) || !set_timeouts(h, &timeouts)) goto fail;
  // Drop whatever an earlier session left on the line.
  PurgeComm(h, SERIAL_PURGE);
  *ch = (struct channel){
    .ops = &serial_ops_windows,
    .fd = -1,
    .poll_interval = poll,
    .priv = (void *)(intptr_t)h,
  };

  return 0;

fail:
  // The port's driver refuses a speed its UART can't do.
  errno = GetLastError() == kNtErrorInvalidParameter ? EINVAL : EIO;
  CloseHandle(h);

  return -1;
}
#endif

int channel_serial_open(struct channel *ch, const char *path, int baud, int poll)
{
  struct termios t;
  size_t i;
  int fd;

  for (i = 0; i < sizeof(speeds) / sizeof(*speeds); i++)
    if (speeds[i].baud == baud) break;
  if (i == sizeof(speeds) / sizeof(*speeds)) {
    errno = EINVAL;
    return -1;
  }
#ifdef __x86_64__
  if (IsWindows()) return serial_open_windows(ch, path, baud, poll);
#endif // __x86_64__: Cosmopolitan runs on Windows only on x86-64
  if ((fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC)) < 0) return -1;
  // Raw mode, so the terminal layer neither echoes nor translates bytes, at
  // the given speed, ignoring modem lines. Reads and writes never wait: the
  // link layer polls the descriptor.
  if (tcgetattr(fd, &t)) goto fail;
  cfmakeraw(&t);
  t.c_cflag |= CLOCAL | CREAD;
  t.c_cc[VMIN] = 0;
  t.c_cc[VTIME] = 0;
  if (cfsetispeed(&t, *speeds[i].speed) || cfsetospeed(&t, *speeds[i].speed)
      || tcsetattr(fd, TCSANOW, &t)) goto fail;
  // Drop whatever an earlier session left on the line.
  tcflush(fd, TCIOFLUSH);
  *ch = (struct channel){
    .ops = &serial_ops,
    .fd = fd,
    .events = POLLIN,
  };

  return 0;

fail:
  i = errno;
  close(fd);
  errno = i;

  return -1;
}
