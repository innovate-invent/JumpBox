/* linklayer.c - A reliable byte stream over a lossy channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * See linklayer.h for the packet format.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cobs.h"
#include "ikcp.h"
#include "linklayer.h"

#ifdef __COSMOPOLITAN__
#include "third_party/zlib/zlib.h"
#else
#include <zlib.h>
#endif

enum packet_type {
  PACKET_KCP = 0,
  PACKET_CLOSE = 1,
};

// Type byte and CRC32 around each packet's body.
#define PACKET_OVERHEAD 5 /* bytes */
// Smallest KCP segment: its header (IKCP_OVERHEAD in ikcp.c).
#define KCP_HEADER 24 /* bytes */
// Close packets sent on leaving: they are not acknowledged, so several.
#define CLOSE_REPEAT 3
// Bytes read from a stream channel at a time.
#define STREAM_READ 4096 /* bytes */
// How long, at the end, the last frames get to leave on a stream channel and
// the last data to be written to out.
#define CLOSE_FLUSH_WAIT 1000 /* ms */
// Most segments one ikcp_send() may queue: it refuses as many as its receive
// window constant IKCP_WND_RCV (128, ikcp.c).
#define SEND_SEGMENTS 100

struct link {
  struct channel *ch;
  const struct linklayer_options *o;
  ikcpcb *kcp;
  unsigned char *packet, *frame, *rx, *data, *tx, *out_buf;
  size_t packet_size, frame_size, rx_len, data_size, read_size, tx_len, tx_size;
  // Data from KCP waiting for out, which takes it as it can: out_buf holds
  // out_len bytes, of which out_off have been written.
  size_t out_size, out_len, out_off;
  int rx_overflow, closed, out_closed;
  // When this session's other side was last heard from, and when sent data
  // last started waiting for an acknowledgement.
  uint32_t heard, waiting;
};

void linklayer_options_init(struct linklayer_options *o)
{
  *o = (struct linklayer_options){
    .mtu = LINKLAYER_MTU,
    .window = LINKLAYER_WINDOW,
    .interval = LINKLAYER_INTERVAL,
    .slots = LINKLAYER_SLOTS,
    .slot_size = LINKLAYER_SLOT_SIZE,
    .poll = LINKLAYER_POLL,
    .timeout = LINKLAYER_TIMEOUT,
    .lock_wait = LINKLAYER_LOCK_WAIT,
  };
}

int linklayer_options_set(struct linklayer_options *o, const char *key_value)
{
  static const struct {
    const char *key;
    size_t offset;
    // The smallest value, and what it must be a multiple of if not 0.
    int min, multiple;
  } keys[] = {
    // KCP refuses an MTU below 50 bytes (ikcp_setmtu()).
    {"mtu", offsetof(struct linklayer_options, mtu), 50},
    {"window", offsetof(struct linklayer_options, window), 1},
    {"interval", offsetof(struct linklayer_options, interval), 1},
    {"slots", offsetof(struct linklayer_options, slots), 1},
    // Whole sectors: file pairs are read and written past the cache.
    {"slot-size", offsetof(struct linklayer_options, slot_size), 512, 512},
    {"poll", offsetof(struct linklayer_options, poll), 1},
    {"timeout", offsetof(struct linklayer_options, timeout), 0},
    {"lock-wait", offsetof(struct linklayer_options, lock_wait), 0},
  };
  const char *eq = strchr(key_value, '=');
  char *end;
  long v;
  size_t i;

  if (eq && eq[1]) {
    v = strtol(eq + 1, &end, 10);
    for (i = 0; i < sizeof(keys) / sizeof(*keys); i++) {
      if (strlen(keys[i].key) != (size_t)(eq - key_value)
          || strncmp(keys[i].key, key_value, eq - key_value)) continue;
      if (*end || v < keys[i].min || v > 1 << 24
          || (keys[i].multiple && v % keys[i].multiple)) break;
      *(int *)((char *)o + keys[i].offset) = v;

      return 0;
    }
  }
  errno = EINVAL;

  return -1;
}

static uint32_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);

  return ts.tv_sec * 1000u + ts.tv_nsec / 1000000;
}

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

static int send_packet(struct link *l, int type, const void *body, size_t len)
{
  unsigned char *p = l->packet;
  cobs_encode_result r;

  p[0] = type;
  memcpy(p + 1, body, len);
  put32(p + 1 + len, crc32_z(0, p, 1 + len));
  len += PACKET_OVERHEAD;
  if (l->ch->messages) return l->ch->ops->write(l->ch, p, len) < 0 ? -1 : 0;

  // A byte stream: COBS leaves no zero byte in the frame, so the zero after
  // it marks where the next one starts.
  r = cobs_encode(l->frame, l->frame_size - 1, p, len);
  if (r.status != COBS_ENCODE_OK) {
    errno = EMSGSIZE;
    return -1;
  }
  l->frame[r.out_len] = 0;
  // Frames wait in tx until the channel takes them, so a channel that stops
  // taking bytes never stops this side reading. A frame finding the queue
  // full is dropped, as on a noisy line, and KCP sends it again.
  if (l->tx_len + r.out_len + 1 > l->tx_size) return 0;
  memcpy(l->tx + l->tx_len, l->frame, r.out_len + 1);
  l->tx_len += r.out_len + 1;

  return 0;
}

// Write what the stream channel takes of the queued frames.
static int flush_tx(struct link *l)
{
  ssize_t n;

  while (l->tx_len) {
    if ((n = l->ch->ops->write(l->ch, l->tx, l->tx_len)) < 0) return -1;
    if (!n) break;
    memmove(l->tx, l->tx + n, l->tx_len - n);
    l->tx_len -= n;
  }

  return 0;
}

static int kcp_output(const char *buf, int len, ikcpcb *kcp, void *user)
{
  // A segment that fails to go is lost like one dropped on the line, and
  // KCP sends it again.
  send_packet(user, PACKET_KCP, buf, len);

  return 0;
}

static void link_start(struct link *l, uint32_t conv)
{
  l->kcp = ikcp_create(conv, l);
  l->kcp->output = kcp_output;
  l->kcp->stream = 1;
  ikcp_setmtu(l->kcp, l->o->mtu);
  ikcp_wndsize(l->kcp, l->o->window, l->o->window);
  // No delay, resend after 2 later segments are acknowledged, and no
  // congestion control, which is tuned for shared networks, not a dedicated
  // line.
  ikcp_nodelay(l->kcp, 1, l->o->interval, 2, 1);
}

static void receive_packet(struct link *l, unsigned char *p, size_t len)
{
  if (len < PACKET_OVERHEAD) return;
  len -= 4;
  if (get32(p + len) != crc32_z(0, p, len)) return;
  p++;
  len--;
  switch (p[-1]) {
  case PACKET_CLOSE: // only from this session's other side
    if (l->kcp && len == 4 && get32(p) == l->kcp->conv) l->closed = 1;
    break;
  case PACKET_KCP:
    if (len < KCP_HEADER) break;
    // The side that passed conv 0 takes the first segment's conversation;
    // KCP then drops segments of any other (ikcp_input()).
    if (!l->kcp) link_start(l, ikcp_getconv(p));
    if (!ikcp_input(l->kcp, (char *)p, len)) l->heard = now_ms();
    break;
  }
}

static int read_channel(struct link *l)
{
  unsigned char buf[STREAM_READ];
  cobs_decode_result r;
  ssize_t n, i;

  if (l->ch->messages) {
    while ((n = l->ch->ops->read(l->ch, l->packet, l->packet_size)) > 0)
      receive_packet(l, l->packet, n);
    return n < 0 ? -1 : 0;
  }

  do {
    if ((n = l->ch->ops->read(l->ch, buf, sizeof(buf))) < 0) return -1;
    for (i = 0; i < n; i++) {
      if (buf[i]) {
        // A frame too long for any packet is noise: skip to the next zero.
        if (l->rx_len < l->frame_size) l->rx[l->rx_len++] = buf[i];
        else l->rx_overflow = 1;
        continue;
      }
      if (l->rx_len && !l->rx_overflow) {
        r = cobs_decode(l->packet, l->packet_size, l->rx, l->rx_len);
        if (r.status == COBS_DECODE_OK) receive_packet(l, l->packet, r.out_len);
      }
      l->rx_len = l->rx_overflow = 0;
    }
    // A descriptor polls ready again at once if there is more. Without one,
    // the next read would be a poll interval away.
  } while (n && l->ch->fd < 0);

  return 0;
}

// Write what out takes of the data KCP has delivered, taking more from KCP
// whenever out has taken it all. What KCP keeps shrinks the window it
// advertises, so a slow reader of out slows the other side's sender.
static int link_deliver(struct link *l, int out)
{
  ssize_t n;
  int size;

  for (;;) {
    while (l->out_off < l->out_len) {
      // Once out is closed, as when the program reading it has left, what
      // arrives is dropped, and the session ends as when in closes.
      if (l->out_closed) {
        l->out_off = l->out_len;
        break;
      }
      if ((n = write(out, l->out_buf + l->out_off, l->out_len - l->out_off)) < 0) {
        if (errno == EAGAIN || errno == EINTR) return 0;
        if (errno != EPIPE) return -1;
        l->out_closed = 1;
        continue;
      }
      l->out_off += n;
    }
    if ((size = ikcp_peeksize(l->kcp)) <= 0) return 0;
    if ((size_t)size > l->out_size) {
      unsigned char *b = realloc(l->out_buf, size);

      if (!b) return -1;
      l->out_buf = b;
      l->out_size = size;
    }
    size = ikcp_recv(l->kcp, (char *)l->out_buf, l->out_size);
    l->out_len = size > 0 ? size : 0;
    l->out_off = 0;
  }
}

// Whether the other side has said nothing for the timeout while something
// sent waited for its acknowledgement. Silence while nothing is waiting is an
// idle session, not a lost one: the wait is timed from whichever is later,
// the last packet heard or the start of the wait.
static int link_timed_out(struct link *l, uint32_t t)
{
  uint32_t since;

  if (!ikcp_waitsnd(l->kcp)) {
    l->waiting = 0;
    return 0;
  }
  if (!l->waiting) l->waiting = t;
  since = (int32_t)(l->heard - l->waiting) > 0 ? l->heard : l->waiting;

  return l->o->timeout && t - since >= (uint32_t)l->o->timeout * 1000;
}

static int link_relay(struct link *l, uint32_t conv, int in, int out)
{
  struct pollfd pfd[3];
  int local_eof = 0, i, n, timeout, ready, in_i;
  uint32_t t, wake, closing[1];
  ssize_t got;

  if (conv) link_start(l, conv);
  for (;;) {
    t = now_ms();
    if (l->kcp) {
      ikcp_update(l->kcp, t);
      if (link_deliver(l, out)) return -1;
      // Leaving, with what is left for out given a little while to go.
      if (l->closed) {
        for (i = 0; l->out_off < l->out_len && i < CLOSE_FLUSH_WAIT / l->o->interval; i++) {
          poll(&(struct pollfd){.fd = out, .events = POLLOUT}, 1, l->o->interval);
          if (link_deliver(l, out)) return -1;
        }
        return 0;
      }
      if (l->kcp->state == (IUINT32)-1 || link_timed_out(l, t)) {
        errno = ETIMEDOUT;
        return -1;
      }
      // Everything read from in has been acknowledged: say goodbye.
      // When in and out are one socket, its other end has gone, and what that
      // left behind is still there to read, up to the end.
      if (l->out_closed && in != out) local_eof = 1;
      if (local_eof && !ikcp_waitsnd(l->kcp)) {
        put32((unsigned char *)closing, l->kcp->conv);
        for (i = 0; i < CLOSE_REPEAT; i++)
          send_packet(l, PACKET_CLOSE, closing, sizeof(closing));
        for (i = 0; l->tx_len && i < CLOSE_FLUSH_WAIT / l->o->interval; i++) {
          if (flush_tx(l)) return -1;
          if (l->tx_len) poll(0, 0, l->o->interval);
        }
        return 0;
      }
    }

    n = 0;
    in_i = -1;
    // Read in only once there is a conversation to send it on, and only
    // while KCP's queue is short, so a slow channel holds the writer back.
    if (l->kcp && !local_eof && ikcp_waitsnd(l->kcp) < 2 * l->o->window) {
      in_i = n;
      pfd[n++] = (struct pollfd){.fd = in, .events = POLLIN};
    }
    if (l->out_off < l->out_len) pfd[n++] = (struct pollfd){.fd = out, .events = POLLOUT};
    if (l->ch->fd >= 0)
      pfd[n++] = (struct pollfd){.fd = l->ch->fd, .events = l->ch->events | (l->tx_len ? POLLOUT : 0)};
    timeout = -1;
    if (l->kcp) {
      wake = ikcp_check(l->kcp, t);
      timeout = wake - t;
    }
    if (l->ch->fd < 0 && (timeout < 0 || timeout > l->ch->poll_interval))
      timeout = l->ch->poll_interval;
    if ((ready = poll(pfd, n, timeout)) < 0) {
      if (errno == EINTR) continue;
      return -1;
    }

    if (in_i >= 0 && pfd[in_i].revents) {
      got = read(in, l->data, l->read_size);
      if (got > 0 && ikcp_send(l->kcp, (char *)l->data, got) < 0) {
        errno = EMSGSIZE;
        return -1;
      }
      if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) local_eof = 1;
    }
    if (read_channel(l) || flush_tx(l)) return -1;
  }
}

struct link *linklayer_open(struct channel *ch, const struct linklayer_options *o)
{
  struct link *l;
  int n, saved;

  // Each packet holds one KCP output, of at most mtu bytes.
  if (ch->messages && o->mtu + PACKET_OVERHEAD > ch->message_size) {
    errno = EMSGSIZE;
    return 0;
  }
  if (!(l = calloc(1, sizeof(*l)))) return 0;
  l->ch = ch;
  l->o = o;
  l->packet_size = o->mtu + PACKET_OVERHEAD;
  l->frame_size = COBS_ENCODE_DST_BUF_LEN_MAX(l->packet_size) + 1;
  // Read a window's worth from in at a time, as segments of mtu less KCP's
  // header.
  n = o->window < SEND_SEGMENTS ? o->window : SEND_SEGMENTS;
  l->read_size = l->data_size = (size_t)(o->mtu - KCP_HEADER) * n;
  l->packet = malloc(l->packet_size);
  l->frame = malloc(l->frame_size);
  // A window of frames, on stream channels.
  l->tx_size = ch->messages ? 0 : l->frame_size * o->window;
  l->tx = malloc(l->tx_size ? l->tx_size : 1);
  l->rx = malloc(l->frame_size);
  l->data = malloc(l->data_size);
  if (l->packet && l->frame && l->tx && l->rx && l->data) return l;

  saved = errno;
  linklayer_free(l);
  errno = saved;

  return 0;
}

void linklayer_free(struct link *l)
{
  if (l->kcp) ikcp_release(l->kcp);
  free(l->packet);
  free(l->frame);
  free(l->tx);
  free(l->out_buf);
  free(l->rx);
  free(l->data);
  free(l);
}

int linklayer_answered(struct link *l)
{
  if (!l->kcp && read_channel(l)) return -1;

  return !!l->kcp;
}

int linklayer_relay(struct link *l, uint32_t conv, int in, int out)
{
  int rc, saved, in_flags, out_flags;

  // Neither in nor out may block: the program at the other end of either,
  // such as Dropbear, may stop reading while it waits to write.
  in_flags = fcntl(in, F_GETFL);
  out_flags = fcntl(out, F_GETFL);
  if (in_flags < 0 || out_flags < 0 || fcntl(in, F_SETFL, in_flags | O_NONBLOCK)
      || fcntl(out, F_SETFL, fcntl(out, F_GETFL) | O_NONBLOCK)) return -1;
  rc = link_relay(l, conv, in, out);
  saved = errno;
  fcntl(in, F_SETFL, in_flags);
  fcntl(out, F_SETFL, out_flags);
  errno = saved;

  return rc;
}
