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
 * read: it waits for the other side's header to report it read. A message that
 * finds no room is dropped, and the link layer sends it again.
 *
 * The other side may change the storage without this system knowing, so files
 * are read and written past the system's cache. That needs whole, aligned
 * sectors, so the header and every slot are read and written slot_size bytes
 * at a time. A slot may be seen half written; the link layer's checksum
 * catches that. Where the cache can't be passed by, each write is flushed and
 * the cached copy dropped before each read.
 *
 * Each side locks the file it writes for as long as it is open. A side that is
 * finishing may still have a header to write, which would otherwise replace
 * that of the next session's side.
 */
#include <cosmo.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include "channel.h"

#define FILES_MAGIC "JBLF"
#define FILES_VERSION 1
// Bytes before a slot's message.
#define SLOT_HEADER 12 /* bytes */
// Uncached reads and writes come in whole sectors, at least this long, from
// memory aligned to a page of the largest usual size.
#define SECTOR 512 /* bytes */
#define PAGE_ALIGN 16384 /* bytes */
// macOS's fcntl() to leave a file out of the cache (bsd/sys/fcntl.h).
#define XNU_F_NOCACHE 48
// The byte that is locked: past any data, as Windows keeps other programs from
// reading what is locked, and the same whatever the slots and slot size.
#define LOCK_OFFSET ((off_t)1 << 40) /* bytes */
// How often a lock that another program holds is tried again.
#define LOCK_RETRY 20 /* ms */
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
  // The last sequence number written, and the last that the other side is
  // known to have read.
  uint32_t written, peer_read;
  // Slots read since the header last reported it.
  uint32_t unreported;
  // Set once the other side has seen this side's session.
  int seen;
  // Set when a file could only be opened through the system's cache.
  int cached;
  // One slot each, aligned: this side's header as last written, and what is
  // being read or written.
  unsigned char *header, *buf;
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

// Drop what the system has cached of a file, or of len bytes at off if len
// isn't 0, so the next read comes from the storage. The system may keep pages
// that something else holds.
static int drop_cached(int fd, off_t off, size_t len)
{
  struct stat st;
  void *map;
  int rc;

  // macOS and OpenBSD have no posix_fadvise(); msync() drops pages there.
  if (!IsXnu() && !IsOpenbsd()) {
    // Pages only partly in the range are kept, so widen it to whole ones.
    if (len) len = (off % PAGE_ALIGN + len + PAGE_ALIGN - 1) / PAGE_ALIGN * PAGE_ALIGN;
    off -= off % PAGE_ALIGN;
    return (errno = posix_fadvise(fd, off, len, POSIX_FADV_DONTNEED)) ? -1 : 0;
  }
  if (fstat(fd, &st)) return -1;
  // msync() wants whole pages, so take everything up to the end of the range.
  if (!len || off + (off_t)len > st.st_size) len = st.st_size;
  else len += off;
  if (!len) return 0;
  if ((map = mmap(0, len, PROT_READ, MAP_SHARED, fd, 0)) == MAP_FAILED) return -1;
  rc = msync(map, len, MS_SYNC | MS_INVALIDATE);
  munmap(map, len);

  return rc;
}

// Write a slot or header at off, through to the storage.
static int write_block(struct files *f, const unsigned char *buf, off_t off)
{
  size_t len = f->slot_size;
  ssize_t n;

  while (len) {
    if ((n = pwrite(f->write_fd, buf, len, off)) < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    buf += n;
    len -= n;
    off += n;
  }

  // A cached write has only reached the cache.
  return f->cached ? fdatasync(f->write_fd) : 0;
}

// Read a slot or header at off into f->buf, from the storage.
static ssize_t read_block(struct files *f, off_t off)
{
  // The best a cached file can do; failure leaves what the caller was warned
  // of.
  if (f->cached) drop_cached(f->read_fd, off, f->slot_size);

  return pread(f->read_fd, f->buf, f->slot_size, off);
}

// Open a file past the system's cache, or through it, noting so, where the
// system or filesystem can't do that.
static int open_uncached(struct files *f, const char *path, int flags)
{
  int fd;

  // macOS has no O_DIRECT; it takes the request once the file is open. That
  // keeps new reads out of the cache, but still answers from pages an earlier
  // reader left there (cluster_read_direct() in XNU's bsd/vfs/vfs_cluster.c),
  // so drop those.
  if (IsXnu()) {
    if ((fd = open(path, flags, 0600)) >= 0
        && (fcntl(fd, XNU_F_NOCACHE, 1) || drop_cached(fd, 0, 0))) f->cached = 1;
    return fd;
  }
  if ((fd = open(path, flags | O_DIRECT, 0600)) < 0 && errno == EINVAL
      && (fd = open(path, flags, 0600)) >= 0) f->cached = 1;

  return fd;
}

// Lock the file this side writes, waiting up to lock_wait s for a program that
// has it. The lock goes when the file is closed or the process ends. Returns
// 0, or -1 with errno EBUSY.
static int lock_written(struct files *f, int lock_wait)
{
  long tries = lock_wait * 1000L / LOCK_RETRY;

  for (;;) {
    // Written by fcntl() on some systems, so filled in for each try.
    struct flock lock = {
      .l_type = F_WRLCK,
      .l_whence = SEEK_SET,
      .l_start = LOCK_OFFSET,
      .l_len = 1,
    };

    if (!fcntl(f->write_fd, F_SETLK, &lock)) return 0;
    if (errno == EINTR) continue;
    // Storage without locks is used all the same.
    if (errno != EAGAIN && errno != EACCES) return 0;
    if (tries-- <= 0) {
      errno = EBUSY;
      return -1;
    }
    usleep(LOCK_RETRY * 1000);
  }
}

// Write this side's header, a whole slot.
static int write_header(struct files *f)
{
  f->unreported = 0;

  return write_block(f, f->header, 0);
}

// Read the other side's header into f->buf. Returns 1 when it is valid and laid out as
// this side's, 0 when the file is missing or not yet written, -1 on error.
static int read_peer_header(struct files *f)
{
  unsigned char *h = f->buf;
  ssize_t n;

  // The other side creates its file, maybe after this side starts.
  if (f->read_fd < 0 && (f->read_fd = open_uncached(f, f->read_path, O_RDONLY | O_CLOEXEC)) < 0)
    return errno == ENOENT ? 0 : -1;
  if ((n = read_block(f, 0)) < 0) return -1;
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

// Read the next slot into buf. Returns the message's length, 0 when it hasn't
// been written, or is left from an earlier session or turn of the ring, and
// -1 on error.
static ssize_t read_slot(struct files *f, void *buf, size_t len)
{
  unsigned char *s = f->buf;
  uint32_t n;
  ssize_t got = read_block(f, (off_t)(1 + f->next_read % f->slots) * f->slot_size);

  if (got < 0) return -1;
  if (got < SLOT_HEADER || get32(s) != f->peer_session || get32(s + 4) != f->next_read)
    return 0;
  n = get32(s + 8);
  if (n > f->slot_size - SLOT_HEADER || n > len || n > (size_t)got - SLOT_HEADER) {
    errno = EPROTO;
    return -1;
  }
  memcpy(buf, s + SLOT_HEADER, n);
  put32(f->header + HEADER_PEER_READ, f->next_read++);
  // Report slots read once no more are waiting, or half the ring is, so the
  // other side may write over them.
  if (++f->unreported >= (f->slots + 1) / 2 && write_header(f)) return -1;

  return n;
}

static ssize_t files_read(struct channel *ch, void *buf, size_t len)
{
  struct files *f = ch->priv;
  uint32_t session;
  ssize_t n;
  int rc;

  // While slots keep coming there is no need for the header.
  if (f->seen && (n = read_slot(f, buf, len))) return n;
  if (f->unreported && write_header(f)) return -1;
  if ((rc = read_peer_header(f)) <= 0) return rc;
  // The other side has started again: read its slots from the beginning, and
  // tell it this side has seen its session.
  if ((session = get32(f->buf + HEADER_SESSION)) != f->peer_session) {
    // Having read from one session, this side belongs to it: a new one is
    // for whoever starts next, not for this side, which may only be
    // finishing.
    if (f->next_read > 1) {
      errno = ECONNRESET;
      return -1;
    }
    f->seen = get32(f->buf + HEADER_PEER_SESSION) == f->session;
    f->peer_session = session;
    f->next_read = 1;
    put32(f->header + HEADER_PEER_SESSION, session);
    put32(f->header + HEADER_PEER_READ, 0);
    if (write_header(f)) return -1;
  } else if (get32(f->buf + HEADER_PEER_SESSION) == f->session) f->seen = 1;

  // Read only from a side that has seen this side's session, so a file left
  // by an earlier run is never taken for the one starting now.
  return f->seen ? read_slot(f, buf, len) : 0;
}

static ssize_t files_write(struct channel *ch, const void *buf, size_t len)
{
  struct files *f = ch->priv;
  unsigned char *s = f->buf;
  uint32_t seq = f->written + 1;
  int rc;

  if (len > f->slot_size - SLOT_HEADER) {
    errno = EMSGSIZE;
    return -1;
  }
  // When the ring looks full, see what the other side has read of this
  // session's slots since: none, until it has read this session's header.
  if (seq - f->peer_read > f->slots) {
    if ((rc = read_peer_header(f)) < 0) return -1;
    if (rc && get32(s + HEADER_PEER_SESSION) == f->session)
      f->peer_read = get32(s + HEADER_PEER_READ);
    // No room: drop it.
    if (seq - f->peer_read > f->slots) return len;
  }
  put32(s, f->session);
  put32(s + 4, seq);
  put32(s + 8, len);
  memcpy(s + SLOT_HEADER, buf, len);
  memset(s + SLOT_HEADER + len, 0, f->slot_size - SLOT_HEADER - len);
  if (write_block(f, s, (off_t)(1 + seq % f->slots) * f->slot_size)) return -1;
  f->written = seq;

  return len;
}

static void files_close(struct channel *ch)
{
  struct files *f = ch->priv;

  if (f->read_fd >= 0) close(f->read_fd);
  close(f->write_fd);
  free(f->read_path);
  free(f->header);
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
  const char *write_path, int slots, int slot_size, int poll,
  int lock_wait)
{
  struct files *f;
  off_t size = (off_t)(1 + slots) * slot_size;
  struct stat st;
  int saved;

  if (slots < 1 || slot_size < SECTOR || slot_size % SECTOR) {
    errno = EINVAL;
    return -1;
  }
  if (!(f = calloc(1, sizeof(*f)))) return -1;
  f->read_fd = -1;
  f->slots = slots;
  f->slot_size = slot_size;
  if (!(f->read_path = strdup(read_path))
      || !(f->header = memalign(PAGE_ALIGN, slot_size))
      || !(f->buf = memalign(PAGE_ALIGN, slot_size))) goto fail;
  memset(f->header, 0, slot_size);
  do {
    if (getrandom(&f->session, sizeof(f->session), 0) != sizeof(f->session)) goto fail;
  } while (!f->session);
  // A file that already has room is used as it is: it may be preallocated on
  // storage the other side reads.
  if ((f->write_fd = open_uncached(f, write_path, O_RDWR | O_CREAT | O_CLOEXEC)) < 0) goto fail;
  // Before anything is written: another session may still be using it.
  if (lock_written(f, lock_wait)) goto fail_fd;
  if (fstat(f->write_fd, &st) || (st.st_size < size && ftruncate(f->write_fd, size)))
    goto fail_fd;
  memcpy(f->header + HEADER_MAGIC, FILES_MAGIC, 4);
  put32(f->header + HEADER_VERSION, FILES_VERSION);
  put32(f->header + HEADER_SLOTS, slots);
  put32(f->header + HEADER_SLOT_SIZE, slot_size);
  put32(f->header + HEADER_SESSION, f->session);
  if (write_header(f)) goto fail_fd;
  // Open the other side's file now if it exists, to know whether it is
  // cached; if not, reading looks for it again.
  if (read_peer_header(f) < 0 && errno != EPROTO) goto fail_fd;
  *ch = (struct channel){
    .ops = &files_ops,
    .fd = -1,
    .poll_interval = poll,
    .messages = 1,
    .message_size = slot_size - SLOT_HEADER,
    .cached = f->cached,
    .priv = f,
  };

  return 0;

fail_fd:
  saved = errno;
  if (f->read_fd >= 0) close(f->read_fd);
  close(f->write_fd);
  errno = saved;
fail:
  saved = errno;
  free(f->read_path);
  free(f->header);
  free(f->buf);
  free(f);
  errno = saved;

  return -1;
}
