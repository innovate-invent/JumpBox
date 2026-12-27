/* relay.c - Carry standard input and output over a serial line, file pair or
 * byte streams
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_RELAY(NEWTOY(relay, "<0>0t:b#r:w:o*s[!tr][!tw][!ts]", TOYFLAG_USR|TOYFLAG_BIN))

config RELAY
  bool "relay"
  default y
  help
    usage: relay -t TTY [-b BAUD] | [-s] -r FILE -w FILE [-o KEY=VALUE]...

    Carry standard input and output to an agent over a serial line or a pair
    of files, with the agent's link layer, until either side closes. Use it
    as ssh's ProxyCommand, giving the agent the same options with the files
    swapped:

      ssh -o ProxyCommand='relay -t /dev/ttyUSB0' user@machine

    Add -o ServerAliveInterval=30 to ssh so that a vanished agent ends the
    session: the link times out only while something waits to be answered.

    -t	Serial device TTY (/dev/ttyUSB0, COM3), at -b BAUD (default 115200)
    -r	With -w, read FILE, written by the agent, and write -w FILE, created
    	if missing
    -s	The -r and -w files are byte streams that exist already, not a file
    	pair: a USB gadget's endpoint files, or named pipes. For an agent's
    	-u, read the endpoint the host writes (OUT) and write the other (IN)
    	and for its -H give a HID gadget's file, /dev/hidg0, for both
    -o	Link layer setting, as for agent: mtu, window, interval, timeout,
    	slots, slot-size, poll or lock-wait
*/

#define FOR_relay
#include "toys.h"

GLOBALS(
  struct arg_list *o;
  char *w, *r;
  long b;
  char *t;
)

#if JUMPBOX_LINK
#include <sys/random.h>

#include "channel.h"
#include "linklayer.h"

// Fill o with the link-layer settings in opts, or exit. This and
// relay_channel_open() are shared with the agent command.
void relay_options(struct linklayer_options *o, struct arg_list *opts)
{
  linklayer_options_init(o);
  for (; opts; opts = opts->next)
    if (linklayer_options_set(o, opts->arg)) error_exit("bad -o '%s'", opts->arg);
}

// Open the serial device tty, or if 0 the file pair read_file and write_file.
// Returns 0, or -1 with errno set.
int relay_channel_open(struct channel *ch, struct linklayer_options *o,
  char *tty, long baud, char *read_file, char *write_file)
{
  if (tty) return channel_serial_open(ch, tty, baud ? baud : CHANNEL_SERIAL_BAUD,
    o->poll);
  if (channel_files_open(ch, read_file, write_file, o->slots, o->slot_size,
    o->poll, o->lock_wait)) return -1;
  if (ch->cached)
    error_msg("%s: file pair is cached: changes made by another device may not be seen",
      write_file);

  return 0;
}

void relay_main(void)
{
  struct linklayer_options o;
  struct channel ch;
  struct link *l;
  uint32_t conv;

  if (!TT.t && !TT.r && !TT.w) help_exit("needs -t, or -r and -w");
  if (!TT.t && (!TT.r || !TT.w)) error_exit("-r and -w go together");
  relay_options(&o, TT.o);
  if (FLAG(s)) {
    if (channel_streams_open(&ch, TT.r, TT.w, o.poll, o.lock_wait))
      perror_exit("%s, %s", TT.r, TT.w);
  } else if (relay_channel_open(&ch, &o, TT.t, TT.b, TT.r, TT.w))
    perror_exit("%s", TT.t ? : TT.w);
  if (!(l = linklayer_open(&ch, &o))) perror_exit("link");
  // ssh sends its ProxyCommand SIGHUP as it exits (kill_proxy_command() in
  // OpenSSH's sshconnect.c). Carry on instead, to see standard input close
  // and tell the agent the session is over, so it exits too.
  signal(SIGHUP, SIG_IGN);
  signal(SIGPIPE, SIG_IGN);
  // This side starts the session, so it picks the conversation.
  do {
    if (getrandom(&conv, sizeof(conv), 0) != sizeof(conv)) perror_exit("getrandom");
  } while (!conv);
  if (linklayer_relay(l, conv, 0, 1)) perror_exit("link");
  ch.ops->close(&ch);
}
#else
void relay_main(void)
{
  error_exit("built without the link layer (DROPBEAR=0)");
}
#endif
