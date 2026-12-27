/* streams.h - Descriptors that can't be polled, as a channel
 *
 * Copyright 2026 The JumpBox authors
 */
#ifndef JUMPBOX_STREAMS_H
#define JUMPBOX_STREAMS_H

#include "channel.h"

// How the two descriptors behave.
struct streams_options {
  // Each read and write carries one whole message, and so does each of the
  // channel's.
  int messages;
  // A write that times out has lost its data, which the link layer sends
  // again, rather than ended the stream.
  int write_timeouts;
  // Writes make reports of a fixed size, so a write is filled up with zeros,
  // which the link layer ignores between frames.
  int fill_reports;
  // How long to wait between reads that keep finding a file's end, or writes
  // that find no host yet.
  int poll_interval; /* ms */
};

// Make ch a channel that reads from read_fd and writes to write_fd, whose
// reads and writes may wait: a thread for each does so. Closing ch closes
// both, read_fd last. Returns 0, or -1 with errno set and both still open.
int streams_start(struct channel *ch, int read_fd, int write_fd,
  const struct streams_options *o);

#endif
