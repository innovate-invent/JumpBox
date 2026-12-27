/* streams.c - Channel over a pair of files that are byte streams
 *
 * Copyright 2026 The JumpBox authors
 *
 * For files that are read and written like a serial line but may not be
 * pollable, such as a USB gadget's endpoint files on Linux, and named pipes.
 *
 * FunctionFS endpoint files (ffs_epfile_io() and ffs_epfile_operations in
 * drivers/usb/gadget/function/f_fs.c, Linux 6.12) have no poll(), and a read
 * or write waits for the host whatever O_NONBLOCK says: that only makes one
 * fail while the endpoint is disabled. So a thread each way copies between
 * its file and a socket pair, whose other end the channel polls. Threads, not
 * processes: one left behind by a killed relay would take the next session's
 * bytes.
 *
 * A HID gadget's file, /dev/hidgN (f_hidg_write() in f_hid.c there), takes at
 * most one report a write, returning its size, sends less as a short report,
 * which Linux (hid_report_raw_event() in drivers/hid/hid-core.c, 6.12.122) and
 * Windows drop. Writes, and in later kernels reads, fail with ESHUTDOWN until
 * the host has set the device up.
 */
#include <cosmo.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "streams.h"

// Bytes copied at a time: a multiple of every USB bulk packet size, up to
// 1,024 bytes, as a device controller may need.
#define STREAMS_COPY 16384 /* bytes */
// Zeros offered after the data when filling a report, of which the file takes
// what it needs: the longest report that can be filled.
#define STREAMS_FILL 4096 /* bytes */
// How long closing waits for the last writes, which hold the link layer's
// last packets.
#define STREAMS_CLOSE_WAIT 1000 /* ms */
// How often a lock that another program holds is tried again.
#define STREAMS_LOCK_RETRY 50 /* ms */

struct streams {
  // The process that opened it, the only one with the threads.
  pid_t pid;
  // The threads' end of the socket pair.
  int peer;
  int read_fd, write_fd;
  struct streams_options options;
  pthread_t reader, writer;
  // The errno that stopped either thread, or 0.
  atomic_int error;
  // Set once the writer has written everything it was given.
  atomic_int written;
  // Set once a write has gone, so the host is there. A read says nothing: a
  // HID gadget keeps what came before it was last unplugged.
  atomic_int connected;
  unsigned char read_buf[STREAMS_COPY], write_buf[STREAMS_COPY + STREAMS_FILL];
};

// Record why a thread stops, and end both directions, which wakes the channel.
static void streams_fail(struct streams *s, int error)
{
  int none = 0;

  atomic_compare_exchange_strong(&s->error, &none, error);
  shutdown(s->peer, SHUT_RDWR);
}

// Write all of buf to a blocking descriptor, offering it the fill bytes that
// follow too. Returns 0, or -1 with errno set.
static int streams_write_all(int fd, const unsigned char *buf, size_t len, size_t fill)
{
  ssize_t n;

  while (len) {
    if ((n = write(fd, buf, len + fill)) < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if ((size_t)n >= len) break;
    buf += n;
    len -= n;
  }

  return 0;
}

// Whether a read or write failed only because a HID gadget isn't plugged in
// yet, rather than not any more, having waited a little if so. The link
// layer's timeout ends the wait.
static int streams_await_host(struct streams *s)
{
  if (errno != ESHUTDOWN || s->connected) return 0;
  poll(0, 0, s->options.poll_interval);

  return 1;
}

// Write len bytes of write_buf to the file. Returns 0, or -1 with errno set.
static int streams_write_file(struct streams *s, size_t len)
{
  size_t fill = 0;

  // Only after a frame, which ends in a zero: in the middle of one they would
  // spoil it.
  if (s->options.fill_reports && !s->write_buf[len - 1]) {
    memset(s->write_buf + len, 0, STREAMS_FILL);
    fill = STREAMS_FILL;
  }
  while (streams_write_all(s->write_fd, s->write_buf, len, fill)) {
    if (s->options.write_timeouts && errno == ETIMEDOUT) return 0;
    if (!streams_await_host(s)) return -1;
  }
  s->connected = 1;

  return 0;
}

static void *streams_reader(void *arg)
{
  struct streams *s = arg;
  int empty = 0;
  ssize_t n;

  for (;;) {
    n = read(s->read_fd, s->read_buf, sizeof(s->read_buf));
    if (n < 0 && (errno == EINTR || streams_await_host(s))) continue;
    if (n < 0 || streams_write_all(s->peer, s->read_buf, n, 0)) break;
    // An endpoint returns 0 for an empty packet, which ends a transfer, not
    // the stream. Two in a row look like a file at its end: don't spin on it.
    if (n) empty = 0;
    else if (empty++) poll(0, 0, s->options.poll_interval);
  }
  streams_fail(s, errno);

  return 0;
}

static void *streams_writer(void *arg)
{
  struct streams *s = arg;
  ssize_t n;

  for (;;) {
    n = read(s->peer, s->write_buf, STREAMS_COPY);
    if (n < 0 && errno == EINTR) continue;
    // The channel is closing.
    if (!n) {
      s->written = 1;
      return 0;
    }
    if (n < 0 || streams_write_file(s, n)) break;
  }
  streams_fail(s, errno);

  return 0;
}

static ssize_t streams_read(struct channel *ch, void *buf, size_t len)
{
  struct streams *s = ch->priv;
  ssize_t n = read(ch->fd, buf, len);

  if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
  // A thread has stopped.
  if (!n) {
    errno = s->error;
    return -1;
  }

  return n;
}

static ssize_t streams_write(struct channel *ch, const void *buf, size_t len)
{
  struct streams *s = ch->priv;
  ssize_t n = write(ch->fd, buf, len);

  if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
  // A thread has stopped.
  if (n < 0 && errno == EPIPE) errno = s->error;

  return n;
}

static void streams_free(struct streams *s)
{
  close(s->peer);
  close(s->write_fd);
  // This gives up the lock, so it comes last.
  close(s->read_fd);
  free(s);
}

static void streams_close(struct channel *ch)
{
  struct streams *s = ch->priv;
  int waited;

  // A forked child only lets go of the descriptors: shutting the socket down
  // would end the channel for its parent too.
  if (s->pid != getpid()) goto release;
  shutdown(ch->fd, SHUT_WR);
  for (waited = 0; !s->written && !s->error && waited < STREAMS_CLOSE_WAIT; waited++)
    poll(0, 0, 1);
  // Either may be waiting for the host, for ever.
  pthread_cancel(s->reader);
  pthread_cancel(s->writer);
  pthread_join(s->reader, 0);
  pthread_join(s->writer, 0);

release:
  close(ch->fd);
  streams_free(s);
  ch->fd = -1;
  ch->priv = 0;
}

static const struct channel_ops streams_ops = {
  .read = streams_read,
  .write = streams_write,
  .close = streams_close,
};

// Open a stream, which must exist. A named pipe is opened both ways, so that
// opening doesn't wait for the other side, which may also leave and come back.
static int streams_open_file(const char *path, int flags)
{
  struct stat st;

  if (stat(path, &st)) return -1;

  return open(path, (S_ISFIFO(st.st_mode) ? O_RDWR : flags) | O_CLOEXEC);
}

// Lock the stream this side reads, waiting up to lock_wait s for a program
// that has it: two would take each other's bytes. The one it writes isn't
// locked, as a named pipe is the same file on the other side, which reads and
// locks it.
static int streams_lock(int fd, int lock_wait)
{
  long tries = lock_wait * 1000L / STREAMS_LOCK_RETRY;

  while (flock(fd, LOCK_EX | LOCK_NB)) {
    if (errno == EINTR) continue;
    // A file without locks is used all the same.
    if (errno != EWOULDBLOCK) return 0;
    if (!tries--) {
      errno = EBUSY;
      return -1;
    }
    poll(0, 0, STREAMS_LOCK_RETRY);
  }

  return 0;
}

int streams_start(struct channel *ch, int read_fd, int write_fd,
  const struct streams_options *o)
{
  int pair[2] = {-1, -1}, error;
  struct streams *s;

  if (!(s = calloc(1, sizeof(*s)))) return -1;
  s->pid = getpid();
  s->read_fd = read_fd;
  s->write_fd = write_fd;
  s->options = *o;
  if (socketpair(AF_UNIX, (o->messages ? SOCK_SEQPACKET : SOCK_STREAM) | SOCK_CLOEXEC,
      0, pair)) goto fail;
  s->peer = pair[1];
  // Only the channel's end: the threads wait on theirs.
  if (fcntl(pair[0], F_SETFL, fcntl(pair[0], F_GETFL) | O_NONBLOCK)) goto fail;
  // pthread_create() returns its error.
  if ((errno = pthread_create(&s->reader, 0, streams_reader, s))) goto fail;
  if ((errno = pthread_create(&s->writer, 0, streams_writer, s))) {
    error = errno;
    pthread_cancel(s->reader);
    pthread_join(s->reader, 0);
    errno = error;
    goto fail;
  }
  *ch = (struct channel){
    .ops = &streams_ops,
    .fd = pair[0],
    .events = POLLIN,
    .priv = s,
  };

  return 0;

fail:
  error = errno;
  if (pair[0] >= 0) {
    close(pair[0]);
    close(pair[1]);
  }
  free(s);
  errno = error;

  return -1;
}

int channel_streams_open(struct channel *ch, const char *read_path,
  const char *write_path, int poll, int lock_wait)
{
  struct streams_options options = {.poll_interval = poll};
  int read_fd, write_fd = -1, error;
  struct stat st;

  // Windows has neither gadgets nor named pipes among its files.
  if (IsWindows()) {
    errno = ENOSYS;
    return -1;
  }
  if ((read_fd = streams_open_file(read_path, O_RDONLY)) >= 0
      && (write_fd = streams_open_file(write_path, O_WRONLY)) >= 0
      && !streams_lock(read_fd, lock_wait) && !fstat(write_fd, &st)) {
    // A HID gadget's file is a character device, and the others aren't.
    options.fill_reports = S_ISCHR(st.st_mode);
    if (!streams_start(ch, read_fd, write_fd, &options)) return 0;
  }

  error = errno;
  if (write_fd >= 0) close(write_fd);
  if (read_fd >= 0) close(read_fd);
  errno = error;

  return -1;
}
