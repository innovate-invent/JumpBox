/* agent.c - Serve one SSH session on a channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_AGENT(NEWTOY(agent, ">0l:c:k:s:t:b#r:w:o*K#<0[!lctr][!lctw]", TOYFLAG_USR|TOYFLAG_BIN))

config AGENT
  bool "agent"
  default y
  # Serial lines and file pairs open through relay_channel_open() in relay.c.
  depends on RELAY
  help
    usage: agent [-l [ADDR:]PORT | -c HOST:PORT | -t TTY [-b BAUD] | -r FILE -w FILE] [-o KEY=VALUE]... [-k DIR] [-s SHELL] [-K SECONDS]

    Serve one SSH session, then exit. The session runs as the user who
    started the agent, whatever login name the client gives, and only
    public-key login is accepted. Sessions get the agent's environment, with
    the directory holding this program first in PATH, and "scp" commands run
    this program's scp.

    The channel is standard input and output unless one of these is given:
    -l	Listen on a TCP port, on loopback unless ADDR is given, for one connection
    -c	Connect out to HOST:PORT and serve the session over that connection
    -t	Serve over the serial device TTY (/dev/ttyACM0, COM3), at -b BAUD
    	(default 115200)
    -r	With -w, serve over a pair of files: read FILE, written by the
    	other side, and write -w FILE, created if missing

    Serial and file pairs carry the session with a link layer, tuned with
    -o KEY=VALUE: mtu (bytes, default 512), window (segments, 32), interval
    (ms, 10), timeout (s, 60: end the session when the other side has not
    answered for that long; 0 is never), poll (ms, 10: how often file pairs
    and Windows COM ports are read), and for file pairs slots (64) and
    slot-size (bytes, 4096). Both sides must use the same slots and
    slot-size.

    -k	Directory holding authorized_keys (default /zip/jumpbox, inside this file)
    -s	Shell for sessions (default: the login shell; on Windows PowerShell,
    	or this program, whose "-c" runs a command line with %ComSpec%)
    -K	Ask a quiet client for a reply every SECONDS, ending the session after
    	3 go unanswered (default 30, 0 is never)

    On Windows, sessions that ask for a terminal get one through this
    program's pty command.
*/

#define FOR_agent
#include "toys.h"
#include <cosmo.h>

// How long Dropbear gets to finish once standard input has closed, after
// which its socket pair is closed.
#ifndef AGENT_STDIN_CLOSED_WAIT
#define AGENT_STDIN_CLOSED_WAIT 2000 /* ms */
#endif

// How often Dropbear asks a quiet client for a reply, so a client that has
// vanished ends the session rather than leaving it waiting.
#ifndef AGENT_KEEPALIVE
#define AGENT_KEEPALIVE 30 /* s */
#endif

GLOBALS(
  long K;
  struct arg_list *o;
  char *w, *r;
  long b;
  char *t, *s, *k, *c, *l;
)

#if JUMPBOX_DROPBEAR
// Dropbear's server, linked in from scripts/build-dropbear.sh. In inetd mode
// it serves one session on descriptor 0, which must be a socket or, with
// DROPBEAR_INETD_ANY_STREAM, a socket pair, and exits when it ends.
int dropbear_main(int argc, char **argv, const char *multipath);

#if JUMPBOX_LINK
#include "channel.h"
#include "linklayer.h"

static void serve(int fd);

// In relay.c.
void relay_channel_open(struct channel *ch, struct linklayer_options *o,
  char *tty, long baud, char *read_file, char *write_file,
  struct arg_list *opts);

// Serve the session over a serial line or file pair, through the link layer
// and a socket pair to Dropbear. Doesn't return.
static void serve_link(void)
{
  struct linklayer_options o;
  struct channel ch;
  int sv[2], rc;
  pid_t pid;

  relay_channel_open(&ch, &o, TT.t, TT.b, TT.r, TT.w, TT.o);
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) perror_exit("socketpair");
  if (!(pid = xfork())) {
    ch.ops->close(&ch);
    close(sv[0]);
    serve(sv[1]);
  }
  close(sv[1]);
  signal(SIGPIPE, SIG_IGN);
  // The client starts the session, so take its conversation.
  rc = linklayer_relay(&ch, &o, 0, sv[0], sv[0]);
  if (rc) perror_msg("link");
  close(sv[0]);
  ch.ops->close(&ch);
  toys.exitval = xwaitpid(pid);
  if (rc && !toys.exitval) toys.exitval = 1;
  xexit();
}
#endif

// Split [ADDR:]PORT at its last colon, removing brackets from an IPv6 ADDR.
// ADDR is left alone when there is none.
static char *split_port(char *spec, char **addr)
{
  char *port = strrchr(spec, ':');

  if (!port) return spec;
  *port++ = 0;
  if (*spec == '[' && spec[strlen(spec)-1] == ']') {
    spec[strlen(spec)-1] = 0;
    spec++;
  }
  *addr = spec;

  return port;
}

// Run Dropbear on fd as descriptor 0. Doesn't return. Its -e passes the
// agent's environment on to sessions, and with DROPBEAR_SVR_PASS_ON_PATH
// that includes PATH. With DROPBEAR_SVR_EXIT_WITH_LAST_CHANNEL, -X ends it
// once the session's channel has closed, without waiting for a client who
// may be gone: Windows' ssh.exe kills its ProxyCommand on exit, before
// relay can pass the disconnect on.
static void serve(int fd)
{
  char keepalive[24], *argv[16] = {"dropbear", "-i", "-R", "-E", "-e", "-X",
    "-D", TT.k, "-K", keepalive};
  int argc = 10;

  sprintf(keepalive, "%ld", FLAG(K) ? TT.K : AGENT_KEEPALIVE);
  if (TT.s) {
    argv[argc++] = "-S";
    argv[argc++] = TT.s;
  }
  // Windows' pseudoconsole can't be opened as a device, so this program's
  // pty command, where built, gives terminal sessions theirs.
  if (IsWindows() && CFG_PTY) {
    argv[argc++] = "-Y";
    argv[argc++] = GetProgramExecutableName();
  }
  argv[argc] = 0;
  if (fd) {
    dup2(fd, 0);
    close(fd);
  }
  dropbear_main(argc, argv, 0);
  xexit();
}

// Put the directory holding this program first in PATH, so sessions can run
// it by name. Cosmopolitan gives PATH with ':' and '/' on every system,
// converting Windows' form at start (libc/runtime/getdosenviron.c), and
// converts it back for a native program only when the value starts with a
// drive, as /c/ (InsertString() in libc/calls/mkntenvblock.c). Its paths on
// the system drive have none (/dir for C:\dir, __mkunixpath() in
// libc/runtime/winmain.greg.c), so the drive is added from the variables
// Cosmopolitan takes it from (__getcosmosdrive() in
// libc/intrin/getcosmosdrive.c), whose names it gives in upper case.
static void path_prepend_program_dir(void)
{
  char *dir = xstrdup(GetProgramExecutableName()), *s = strrchr(dir, '/'),
    *path = getenv("PATH"), *drive = "";

  if (s) {
    *s = 0;
    if (IsWindows() && *dir == '/' && !(isalpha(dir[1]) && dir[2] == '/')) {
      if (!(s = getenv("COSMOSDRIVE")) || !isalpha(*s)) s = getenv("SYSTEMDRIVE");
      drive = xmprintf("/%c", s && isalpha(*s) ? *s : 'C');
    }
    s = xmprintf("%s%s%s%s", drive, *dir || *drive ? dir : "/",
      path && *path ? ":" : "", path && *path ? path : "");
    xsetenv("PATH", s);
    free(s);
    if (*drive) free(drive);
  }
  free(dir);
}

// The session shell on Windows, which has no login shell: PowerShell where
// it is installed, else this program, which runs "-c LINE" with %ComSpec%
// (the run command). Cosmopolitan gives environment names in upper case.
static char *windows_session_shell(void)
{
  char *root = getenv("SYSTEMROOT"), *ps;

  if (root) {
    ps = xmprintf("%s/System32/WindowsPowerShell/v1.0/powershell.exe", root);
    if (!access(ps, X_OK)) return ps;
    free(ps);
  }

  return GetProgramExecutableName();
}

static void write_all(int fd, void *buf, size_t len)
{
  xwrite(fd, buf, len);
}

void agent_main(void)
{
  int fd, sv[2], type;
  socklen_t len = sizeof(type);
  pid_t pid;

  if (TT.o && !TT.t && !TT.r && !TT.w) error_exit("-o needs -t, or -r and -w");
  if (!TT.k) TT.k = "/zip/jumpbox";
  if (!TT.s && IsWindows()) TT.s = windows_session_shell();
  path_prepend_program_dir();

  if (TT.l) {
    char *addr = "127.0.0.1", *port = split_port(TT.l, &addr);
    int one = 1, lfd = xbindany(xgetaddrinfo(addr, port, AF_UNSPEC,
      SOCK_STREAM, 0, AI_PASSIVE));

    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (listen(lfd, 1)) perror_exit("listen");
    if ((fd = accept(lfd, 0, 0)) < 0) perror_exit("accept");
    close(lfd);
    serve(fd);
  }
  if (TT.c) {
    char *host = 0, *port = split_port(TT.c, &host);

    if (!host) error_exit("-c needs HOST:PORT");
    serve(xconnectany(xgetaddrinfo(host, port, AF_UNSPEC, SOCK_STREAM, 0, 0)));
  }

#if JUMPBOX_LINK
  if (TT.t || TT.r || TT.w) serve_link();
#else
  if (TT.t || TT.r || TT.w) error_exit("built without the link layer");
#endif

  // Standard input that is already a socket, as from inetd, is used as it is.
  if (!getsockopt(0, SOL_SOCKET, SO_TYPE, &type, &len)) serve(0);

  // Otherwise copy between standard input and output and a socket pair, since
  // Dropbear reads and writes the one descriptor.
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) perror_exit("socketpair");
  if (!(pid = xfork())) {
    close(sv[0]);
    serve(sv[1]);
  }
  close(sv[1]);
  // When standard input closes, pollinate() shuts down writing to Dropbear
  // so it sees the end of input, and waits for it to close its end. On
  // Windows the socket pair is a named pipe (libc/sock/socketpair-nt.c), where
  // shutdown() fails with ENOTSOCK, so the wait is bounded and the pair closed
  // after it. The client has gone by then, as an SSH client closes its output
  // only when it exits.
  pollinate(sv[0], 0, 1, sv[0], write_all, -1, AGENT_STDIN_CLOSED_WAIT);
  close(sv[0]);
  toys.exitval = xwaitpid(pid);
}
#else
void agent_main(void)
{
  error_exit("built without Dropbear (DROPBEAR=0)");
}
#endif
