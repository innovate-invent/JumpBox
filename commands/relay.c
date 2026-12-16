/* relay.c - Carry standard input and output over a serial line or file pair
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_RELAY(NEWTOY(relay, "<0>0t:b#r:w:o*[!tr][!tw]", TOYFLAG_USR|TOYFLAG_BIN))

config RELAY
  bool "relay"
  default y
  help
    usage: relay -t TTY [-b BAUD] | -r FILE -w FILE [-o KEY=VALUE]...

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
    -o	Link layer setting, as for agent: mtu, window, interval, timeout,
    	slots, slot-size or poll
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

// Open the serial device tty, or the file pair read_file and write_file,
// with the link-layer settings in opts. Shared with the agent command.
void relay_channel_open(struct channel *ch, struct linklayer_options *o,
  char *tty, long baud, char *read_file, char *write_file,
  struct arg_list *opts)
{
  linklayer_options_init(o);
  for (; opts; opts = opts->next)
    if (linklayer_options_set(o, opts->arg)) error_exit("bad -o '%s'", opts->arg);
  if (tty) {
    if (channel_serial_open(ch, tty, baud ? baud : CHANNEL_SERIAL_BAUD, o->poll))
      perror_exit("%s", tty);
  } else if (!read_file || !write_file) error_exit("-r and -w go together");
  else if (channel_files_open(ch, read_file, write_file, o->slots,
    o->slot_size, o->poll)) perror_exit("%s", write_file);
}

void relay_main(void)
{
  struct linklayer_options o;
  struct channel ch;
  uint32_t conv;

  if (!TT.t && !TT.r && !TT.w) help_exit("needs -t, or -r and -w");
  relay_channel_open(&ch, &o, TT.t, TT.b, TT.r, TT.w, TT.o);
  // ssh sends its ProxyCommand SIGHUP as it exits (kill_proxy_command() in
  // OpenSSH's sshconnect.c). Carry on instead, to see standard input close
  // and tell the agent the session is over, so it exits too.
  signal(SIGHUP, SIG_IGN);
  signal(SIGPIPE, SIG_IGN);
  // This side starts the session, so it picks the conversation.
  do {
    if (getrandom(&conv, sizeof(conv), 0) != sizeof(conv)) perror_exit("getrandom");
  } while (!conv);
  if (linklayer_relay(&ch, &o, conv, 0, 1)) perror_exit("link");
  ch.ops->close(&ch);
}
#else
void relay_main(void)
{
  error_exit("built without the link layer (DROPBEAR=0)");
}
#endif
