/* files.c - File pair channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * Each side writes one file and reads the other's, for storage both can
 * reach, such as a volume a device presents. A file holds a header and a ring
 * of slots, each of slot_size bytes, all little endian:
 *
 *   header  0  magic "JBLF"
 *           4  version, 1
 *           8  slots
 *          12  slot_size
 *          16  session: random, new each time a side opens its file
 *          20  the other file's session, as last read
 *          24  the sequence number last read from the other file
 *   slot i, at (1 + i) * slot_size:
 *           0  session
 *           4  sequence number, from 1; slot i holds the ones that are i
 *              modulo slots
 *           8  length of the message
 *          12  the message
 *
 * A side reads the other's slots only once the other's header shows it has
 * seen this side's session, so a file left by an earlier run is never taken
 * for a new one. A writer never overwrites a slot the other side has not
 * read: it waits for the other side's header to report it read. A message that finds no room is
 * dropped, and the link layer sends it again.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include "channel.h"

#define FILES_MAGIC "JBLF"
#define FILES_VERSION 1
// Bytes before a slot's message.
#define SLOT_HEADER 12 /* bytes */
// Header fields, as byte offsets.
enum {
  HEADER_MAGIC = 0,
  HEADER_VERSION = 4,
  HEADER_SLOTS = 8,
  HEADER_SLOT_SIZE = 12,
  HEADER_SESSION = 16,
  HEADER_PEER_SESSION = 20,
  HEADER_PEER_READ = 24,
  HEADER_SIZE = 28,
};

struct files {
  char *read_path;
  int read_fd, write_fd;
  uint32_t slots, slot_size, session;
  // The other side's session, and the next sequence number to read from it.
  uint32_t peer_session, next_read;
  // The last sequence number written.
  uint32_t written;
  unsigned char *buf;
};

static void put32(unsigned char *p, uint32_t v)
{
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}

static uint32_t get32(const unsigned char *p)
{
  return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static int pwrite_all(int fd, const void *buf, size_t len, off_t off)
{
  ssize_t n;

  while (len) {
    if ((n = pwrite(fd, buf, len, off)) < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    buf = (const char *)buf + n;
    len -= n;
    off += n;
  }

  return 0;
}

// Read the other side's header. Returns 1 when it is valid and laid out as
// this side's, 0 when the file is missing or not yet written, -1 on error.
static int read_peer_header(struct files *f, unsigned char *h)
{
  ssize_t n;

  // The other side creates its file, maybe after this side starts.
  if (f->read_fd < 0 && (f->read_fd = open(f->read_path, O_RDONLY | O_CLOEXEC)) < 0)
    return errno == ENOENT ? 0 : -1;
  if ((n = pread(f->read_fd, h, HEADER_SIZE, 0)) < 0) return -1;
  if (n < HEADER_SIZE || memcmp(h + HEADER_MAGIC, FILES_MAGIC, 4)) return 0;
  // A file laid out differently can't be read; both sides must be given the
  // same slots and slot size.
  if (get32(h + HEADER_VERSION) != FILES_VERSION || get32(h + HEADER_SLOTS) != f->slots
      || get32(h + HEADER_SLOT_SIZE) != f->slot_size) {
    errno = EPROTO;
    return -1;
  }

  return 1;
}

static ssize_t files_read(struct channel *ch, void *buf, size_t len)
{
  struct files *f = ch->priv;
  unsigned char h[HEADER_SIZE], *s = f->buf, ack[8];
  uint32_t session, n;
  ssize_t got;
  int rc;

  if ((rc = read_peer_header(f, h)) <= 0) return rc;
  // The other side has started again: read its slots from the beginning, and
  // tell it this side has seen its session.
  if ((session = get32(h + HEADER_SESSION)) != f->peer_session) {
    // Having read from one session, this side belongs to it: a new one is
    // for whoever starts next, not for this side, which may only be
    // finishing.
    if (f->next_read > 1) {
      errno = ECONNRESET;
      return -1;
    }
    f->peer_session = session;
    f->next_read = 1;
    put32(ack, session);
    put32(ack + 4, 0);
    if (pwrite_all(f->write_fd, ack, sizeof(ack), HEADER_PEER_SESSION)) return -1;
  }
  // Read only from a side that has seen this side's session, so a file left
  // by an earlier run is never taken for the one starting now.
  if (get32(h + HEADER_PEER_SESSION) != f->session) return 0;
  got = pread(f->read_fd, s, f->slot_size,
    (off_t)(1 + f->next_read % f->slots) * f->slot_size);
  if (got < 0) return -1;
  // Not written yet, or left from an earlier session or turn of the ring.
  if (got < SLOT_HEADER || get32(s) != session || get32(s + 4) != f->next_read)
    return 0;
  n = get32(s + 8);
  if (n > f->slot_size - SLOT_HEADER || n > len || n > (size_t)got - SLOT_HEADER) {
    errno = EPROTO;
    return -1;
  }
  memcpy(buf, s + SLOT_HEADER, n);
  // Report the slot read, so the other side may write over it.
  put32(ack, session);
  put32(ack + 4, f->next_read++);
  if (pwrite_all(f->write_fd, ack, sizeof(ack), HEADER_PEER_SESSION)) return -1;

  return n;
}

static ssize_t files_write(struct channel *ch, const void *buf, size_t len)
{
  struct files *f = ch->priv;
  unsigned char h[HEADER_SIZE], *s = f->buf;
  uint32_t read = 0, seq = f->written + 1;
  int rc;

  if (len > f->slot_size - SLOT_HEADER) {
    errno = EMSGSIZE;
    return -1;
  }
  if ((rc = read_peer_header(f, h)) < 0) return -1;
  // What the other side has read of this session's slots: none, until it
  // has read this session's header.
  if (rc && get32(h + HEADER_PEER_SESSION) == f->session) read = get32(h + HEADER_PEER_READ);
  // No room: drop it.
  if (seq - read > f->slots) return len;
  put32(s, f->session);
  put32(s + 4, seq);
  put32(s + 8, len);
  memcpy(s + SLOT_HEADER, buf, len);
  if (pwrite_all(f->write_fd, s, SLOT_HEADER + len, (off_t)(1 + seq % f->slots) * f->slot_size))
    return -1;
  f->written = seq;

  return len;
}

static void files_close(struct channel *ch)
{
  struct files *f = ch->priv;

  if (f->read_fd >= 0) close(f->read_fd);
  close(f->write_fd);
  free(f->read_path);
  free(f->buf);
  free(f);
  ch->priv = 0;
}

static const struct channel_ops files_ops = {
  .read = files_read,
  .write = files_write,
  .close = files_close,
};

int channel_files_open(struct channel *ch, const char *read_path,
  const char *write_path, int slots, int slot_size, int poll)
{
  struct files *f;
  unsigned char h[HEADER_SIZE] = {0};
  off_t size = (off_t)(1 + slots) * slot_size;
  struct stat st;
  int saved;

  if (slots < 1 || slot_size < HEADER_SIZE || slot_size <= SLOT_HEADER) {
    errno = EINVAL;
    return -1;
  }
  if (!(f = calloc(1, sizeof(*f)))) return -1;
  f->read_fd = -1;
  f->slots = slots;
  f->slot_size = slot_size;
  if (!(f->read_path = strdup(read_path)) || !(f->buf = malloc(slot_size))) goto fail;
  do {
    if (getrandom(&f->session, sizeof(f->session), 0) != sizeof(f->session)) goto fail;
  } while (!f->session);
  // A file that already has room is used as it is: it may be preallocated on
  // storage the other side reads.
  if ((f->write_fd = open(write_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600)) < 0) goto fail;
  if (fstat(f->write_fd, &st) || (st.st_size < size && ftruncate(f->write_fd, size)))
    goto fail_fd;
  memcpy(h + HEADER_MAGIC, FILES_MAGIC, 4);
  put32(h + HEADER_VERSION, FILES_VERSION);
  put32(h + HEADER_SLOTS, slots);
  put32(h + HEADER_SLOT_SIZE, slot_size);
  put32(h + HEADER_SESSION, f->session);
  if (pwrite_all(f->write_fd, h, sizeof(h), 0)) goto fail_fd;
  *ch = (struct channel){
    .ops = &files_ops,
    .fd = -1,
    .poll_interval = poll,
    .messages = 1,
    .message_size = slot_size - SLOT_HEADER,
    .priv = f,
  };

  return 0;

fail_fd:
  saved = errno;
  close(f->write_fd);
  errno = saved;
fail:
  saved = errno;
  free(f->read_path);
  free(f->buf);
  free(f);
  errno = saved;

  return -1;
}
