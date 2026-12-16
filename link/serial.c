/* serial.c - Serial line channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * A byte stream that may lose or corrupt bytes, so the link layer frames it.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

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

int channel_serial_open(struct channel *ch, const char *path, int baud)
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
  };

  return 0;

fail:
  i = errno;
  close(fd);
  errno = i;

  return -1;
}
