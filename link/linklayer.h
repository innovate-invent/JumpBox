/* linklayer.h - A reliable byte stream over a lossy channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * KCP (github.com/skywind3000/kcp) in stream mode supplies ordering,
 * acknowledgement and retransmission. Below it, every packet is one type
 * byte, its body and a CRC32 (IEEE 802.3, as zlib's crc32()) of both, little
 * endian. On a byte stream, such as a serial line, each packet is COBS-encoded
 * and followed by a zero byte, so a receiver finds the next packet after
 * noise; on a message channel each packet is one message. A packet whose CRC
 * fails is dropped, and KCP sends its data again.
 *
 * Packet types:
 *   0  a KCP segment
 *   1  close: the sender has delivered all its data and is leaving. The body
 *      is the KCP conversation ID, little endian.
 */
#ifndef JUMPBOX_LINKLAYER_H
#define JUMPBOX_LINKLAYER_H

#include <stdint.h>

#include "channel.h"

// Defaults for the options below, each settable at build time.
#ifndef LINKLAYER_MTU
#define LINKLAYER_MTU 512 /* bytes */
#endif
#ifndef LINKLAYER_WINDOW
#define LINKLAYER_WINDOW 32 /* KCP segments */
#endif
#ifndef LINKLAYER_INTERVAL
#define LINKLAYER_INTERVAL 10 /* ms */
#endif
#ifndef LINKLAYER_SLOTS
#define LINKLAYER_SLOTS 64 /* slots in each file of a pair */
#endif
#ifndef LINKLAYER_SLOT_SIZE
#define LINKLAYER_SLOT_SIZE 4096 /* bytes */
#endif
#ifndef LINKLAYER_POLL
#define LINKLAYER_POLL 10 /* ms */
#endif
#ifndef LINKLAYER_TIMEOUT
#define LINKLAYER_TIMEOUT 60 /* s */
#endif
#ifndef LINKLAYER_LOCK_WAIT
#define LINKLAYER_LOCK_WAIT 5 /* s */
#endif

struct linklayer_options {
  int mtu;       // largest KCP segment, with its 24-byte header
  int window;    // segments in flight in each direction
  int interval;  // KCP's internal update interval
  int slots;     // file pair: slots in each file
  int slot_size; // file pair: bytes in each slot, and in the header
  int poll;      // file pair: interval between reads
  int timeout;   // s: end the link when something sent has waited this long
                 // for an acknowledgement with nothing heard; 0 is never
  int lock_wait; // s: file pair and streams: how long to wait for another
                 // program that is using this side's file to finish
};

// Fill o with the defaults above.
void linklayer_options_init(struct linklayer_options *o);

// Set one option from "KEY=VALUE", KEY being a member name above, with '-'
// for '_' (slot-size). Returns 0, or -1 with errno EINVAL.
int linklayer_options_set(struct linklayer_options *o, const char *key_value);

// The link layer on one channel. ch and o must outlive it.
struct link;

// Returns 0 with errno set on failure: EMSGSIZE when o's mtu is too large for
// the channel's messages.
struct link *linklayer_open(struct channel *ch, const struct linklayer_options *o);
void linklayer_free(struct link *l);

// Read what is waiting, and return whether the side starting the session has
// been heard: 1 once a valid packet has come, which linklayer_relay() then
// starts from, 0 before that, and -1 with errno set on error. Sends nothing.
int linklayer_answered(struct link *l);

// Carry a session between in and out, which may be the same descriptor, and
// the channel. conv is the KCP conversation ID: the side starting the
// session picks a random one, and the other passes 0 to take the ID of the
// first valid packet it receives, ignoring packets with any other. Writes
// to out need SIGPIPE ignored, so a closed out ends the session. Returns 0
// when either side has closed, having first sent everything read from in, or
// -1 with errno set: ETIMEDOUT when the other side stops answering, after
// the timeout, or when KCP gives up on a segment.
int linklayer_relay(struct link *l, uint32_t conv, int in, int out);

#endif
