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
 */
#include <cosmo.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "channel.h"

// Bytes copied at a time: a multiple of every USB bulk packet size, up to
// 1,024 bytes, as a device controller may need.
#define STREAMS_COPY 16384 /* bytes */
// How long closing waits for the last writes, which hold the link layer's
// last packets.
#define STREAMS_CLOSE_WAIT 1000 /* ms */
// How often a lock that another program holds is tried again.
#define STREAMS_LOCK_RETRY 50 /* ms */

struct streams {
  // The threads' end of the socket pair.
  int peer;
  int read_fd, write_fd;
  int poll_interval; /* ms */
  pthread_t reader, writer;
  // The errno that stopped either thread, or 0.
  atomic_int error;
  // Set once the writer has written everything it was given.
  atomic_int written;
  unsigned char read_buf[STREAMS_COPY], write_buf[STREAMS_COPY];
};

// Record why a thread stops, and end both directions, which wakes the channel.
static void streams_fail(struct streams *s, int error)
{
  int none = 0;

  atomic_compare_exchange_strong(&s->error, &none, error);
  shutdown(s->peer, SHUT_RDWR);
}

// Write all of buf to a blocking descriptor. Returns 0, or -1 with errno set.
static int streams_write_all(int fd, const unsigned char *buf, size_t len)
{
  ssize_t n;

  while (len) {
    if ((n = write(fd, buf, len)) < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    buf += n;
    len -= n;
  }

  return 0;
}

static void *streams_reader(void *arg)
{
  struct streams *s = arg;
  int empty = 0;
  ssize_t n;

  for (;;) {
    n = read(s->read_fd, s->read_buf, sizeof(s->read_buf));
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 || streams_write_all(s->peer, s->read_buf, n)) break;
    // An endpoint returns 0 for an empty packet, which ends a transfer, not
    // the stream. Two in a row look like a file at its end: don't spin on it.
    if (n) empty = 0;
    else if (empty++) poll(0, 0, s->poll_interval);
  }
  streams_fail(s, errno);

  return 0;
}

static void *streams_writer(void *arg)
{
  struct streams *s = arg;
  ssize_t n;

  for (;;) {
    n = read(s->peer, s->write_buf, sizeof(s->write_buf));
    if (n < 0 && errno == EINTR) continue;
    // The channel is closing.
    if (!n) {
      s->written = 1;
      return 0;
    }
    if (n < 0 || streams_write_all(s->write_fd, s->write_buf, n)) break;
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
  if (s->peer >= 0) close(s->peer);
  if (s->write_fd >= 0) close(s->write_fd);
  // This gives up the lock, so it comes last.
  if (s->read_fd >= 0) close(s->read_fd);
  free(s);
}

static void streams_close(struct channel *ch)
{
  struct streams *s = ch->priv;
  int waited;

  shutdown(ch->fd, SHUT_WR);
  for (waited = 0; !s->written && !s->error && waited < STREAMS_CLOSE_WAIT; waited++)
    poll(0, 0, 1);
  // Either may be waiting for the host, for ever.
  pthread_cancel(s->reader);
  pthread_cancel(s->writer);
  pthread_join(s->reader, 0);
  pthread_join(s->writer, 0);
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

int channel_streams_open(struct channel *ch, const char *read_path,
  const char *write_path, int poll, int lock_wait)
{
  struct streams *s;
  int pair[2] = {-1, -1}, error;

  // Windows has neither gadgets nor named pipes among its files.
  if (IsWindows()) {
    errno = ENOSYS;
    return -1;
  }
  if (!(s = calloc(1, sizeof(*s)))) return -1;
  s->peer = s->write_fd = -1;
  s->poll_interval = poll;
  if ((s->read_fd = streams_open_file(read_path, O_RDONLY)) < 0
      || (s->write_fd = streams_open_file(write_path, O_WRONLY)) < 0
      || streams_lock(s->read_fd, lock_wait)
      || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) goto fail;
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
  if (pair[0] >= 0) close(pair[0]);
  streams_free(s);
  errno = error;

  return -1;
}
