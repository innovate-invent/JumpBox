/* agent.c - Serve one SSH session on a channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_AGENT(NEWTOY(agent, ">0al*c*k:s:t*b#r*w*o*K#<0u*H*", TOYFLAG_USR|TOYFLAG_BIN))

config AGENT
  bool "agent"
  default y
  # Serial lines and file pairs open through relay.c.
  depends on RELAY
  help
    usage: agent [-a] [-l [ADDR:]PORT]... [-c HOST:PORT]... [-t TTY]... [-b BAUD] [-r FILE -w FILE]... [-u VID:PID]... [-H VID:PID]... [-o KEY=VALUE]... [-k DIR] [-s SHELL] [-K SECONDS]

    Serve one SSH session, then exit. The session runs as the user who
    started the agent, whatever login name the client gives, and only
    public-key login is accepted. Sessions get the agent's environment, with
    the directory holding this program first in PATH, and "scp" commands run
    this program's scp.

    The channel is standard input and output unless one of these is given.
    Given several, or -a, the agent waits on all of them, retrying any that
    fail, and serves the first on which an operator answers:
    -a	Also use what the machine offers, now or later: serial ports on USB
    	devices, and pairs of files named jumpbox.to-agent and
    	jumpbox.from-agent, beside this program or at the root of a mounted
    	volume. Reads what other programs' USB serial devices send, and
    	opening a port resets some devices
    -l	Listen on a TCP port, on loopback unless ADDR is given, for one connection
    -c	Connect out to HOST:PORT and serve the session over that connection
    -t	Serve over the serial device TTY (/dev/ttyACM0, COM3)
    -b	Speed of serial devices, bit/s (default 115200)
    -r	With -w, serve over a pair of files: read FILE, written by the
    	other side, and write -w FILE, created if missing
    -u	Serve over the USB device with these vendor and product IDs, in
    	hexadecimal: its first vendor-specific interface with a bulk endpoint
    	each way. Only in builds with CHANNEL_USB=1, and on Apple Silicon
    	Macs with CHANNEL_USB_MACOS=1
    -H	Serve over the USB HID device with these IDs: its first interface
    	with a vendor-defined usage page, reports each way and no report
    	numbers. Slow, but needs no driver. Only in builds with
    	CHANNEL_HID=1, and on Apple Silicon Macs with CHANNEL_HID_MACOS=1

    Serial, file pairs, USB and HID carry the session with a link layer, tuned with
    -o KEY=VALUE: mtu (bytes, default 512), window (segments, 32), interval
    (ms, 10), timeout (s, 60: end the session when the other side has not
    answered for that long; 0 is never), poll (ms, 10: how often file pairs,
    COM ports, and USB and HID on Windows and macOS, are read), and
    for file pairs slots (64), slot-size (bytes, 4096, a multiple of 512) and lock-wait (s, 5: how
    long to wait for another program using the file to finish). Both sides must
    use the same slots and slot-size.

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

// How often, while waiting on several channels, the agent looks for new ones
// and retries those that failed.
#ifndef AGENT_SEARCH_INTERVAL
#define AGENT_SEARCH_INTERVAL 2000 /* ms */
#endif

GLOBALS(
  struct arg_list *H, *u;
  long K;
  struct arg_list *o, *w, *r;
  long b;
  struct arg_list *t;
  char *s, *k;
  struct arg_list *c, *l;
)

#if JUMPBOX_DROPBEAR
// Dropbear's server, linked in from scripts/build-dropbear.sh. In inetd mode
// it serves one session on descriptor 0, which must be a socket or, with
// DROPBEAR_INETD_ANY_STREAM, a socket pair, and exits when it ends.
int dropbear_main(int argc, char **argv, const char *multipath);

#include "channel.h"
#include "linklayer.h"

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

// In relay.c.
void relay_options(struct linklayer_options *o, struct arg_list *opts);
int relay_channel_open(struct channel *ch, struct linklayer_options *o,
  char *tty, long baud, char *read_file, char *write_file);

// A channel the operator may answer on.
struct candidate {
  struct candidate *next;
  enum {CANDIDATE_LISTEN, CANDIDATE_CONNECT, CANDIDATE_SERIAL, CANDIDATE_FILES,
    CANDIDATE_USB, CANDIDATE_HID} kind;
  // As given or found: [ADDR:]PORT, HOST:PORT, a serial device, the file of
  // a pair that this side reads, with the one it writes, or VID:PID.
  char *name, *write_file;
  // Found by -a, not named: it must exist already to be opened.
  int found;
  // A listening or connecting socket, or -1; and the address being tried.
  int fd;
  struct addrinfo *addresses, *address;
  // The link layer on ch, when open.
  struct channel ch;
  struct link *link;
  // Set once it has been reported open, and why it last failed, so that
  // neither is said again on each retry.
  int reported, error;
};

static struct candidate *candidates;

// Whether two names lead to one serial device or file, by whatever path.
static int same_channel(char *a, char *b)
{
  struct stat sta, stb;

  // Windows' COM ports aren't files.
  if (!(IsWindows() ? strcasecmp(a, b) : strcmp(a, b))) return 1;

  return !stat(a, &sta) && !stat(b, &stb) && same_file(&sta, &stb);
}

// Add a candidate at the end of the list, unless it is there already.
static void candidate_add(int kind, const char *name, const char *write_file,
  int found)
{
  struct candidate **c;

  for (c = &candidates; *c; c = &(*c)->next)
    if (found && (*c)->kind == kind && same_channel((*c)->name, (char *)name)) return;
  *c = xzalloc(sizeof(**c));
  (*c)->kind = kind;
  (*c)->name = xstrdup((char *)name);
  if (write_file) (*c)->write_file = xstrdup((char *)write_file);
  (*c)->found = found;
  (*c)->fd = -1;
}

static void found_serial(const char *path, void *arg)
{
  candidate_add(CANDIDATE_SERIAL, path, 0, 1);
}

static void found_files(const char *read_path, const char *write_path, void *arg)
{
  candidate_add(CANDIDATE_FILES, read_path, write_path, 1);
}

static void candidate_close(struct candidate *c)
{
  if (c->fd >= 0) close(c->fd);
  c->fd = -1;
  if (c->link) {
    linklayer_free(c->link);
    c->link = 0;
    c->ch.ops->close(&c->ch);
  }
}

// Open a listening socket. Exits on failure: the address is in use or wrong,
// which waiting doesn't mend.
static void candidate_listen(struct candidate *c)
{
  char *addr = "127.0.0.1", *spec = xstrdup(c->name), *port = split_port(spec, &addr);

  c->fd = xbindany(xgetaddrinfo(addr, port, AF_UNSPEC, SOCK_STREAM, 0, AI_PASSIVE));
  free(spec);
  // accept() must not wait for another client when one has left again.
  if (listen(c->fd, 1) || fcntl(c->fd, F_SETFL, O_NONBLOCK)) perror_exit("listen");
}

// Start connecting to the next of the host's addresses. Returns 0, or -1 with
// errno set.
static int candidate_connect(struct candidate *c)
{
  char *host = 0, *spec, *port;
  struct addrinfo hints = {.ai_socktype = SOCK_STREAM};
  int saved;

  if (!c->address) {
    if (c->addresses) freeaddrinfo(c->addresses);
    c->addresses = 0;
    port = split_port(spec = xstrdup(c->name), &host);
    // Looking the name up blocks, holding up the other channels; their
    // operators' packets are sent again.
    if (getaddrinfo(host, port, &hints, &c->addresses)) {
      c->addresses = 0;
      errno = EHOSTUNREACH;
    }
    free(spec);
    if (!(c->address = c->addresses)) return -1;
  }
  c->fd = socket(c->address->ai_family, c->address->ai_socktype, 0);
  if (c->fd >= 0 && !fcntl(c->fd, F_SETFL, O_NONBLOCK)
      && (!connect(c->fd, c->address->ai_addr, c->address->ai_addrlen)
        || errno == EINPROGRESS)) return 0;
  saved = errno;
  candidate_close(c);
  c->address = c->address->ai_next;
  errno = saved;

  return -1;
}

static int candidate_open(struct candidate *c, struct linklayer_options *o)
{
  int serial = c->kind == CANDIDATE_SERIAL, rc;

  if (c->kind == CANDIDATE_LISTEN) {
    candidate_listen(c);
    return 0;
  }
  if (c->kind == CANDIDATE_CONNECT) return candidate_connect(c);
  // A found volume that has gone leaves a directory where opening would
  // create the file.
  if (c->found && !serial && (access(c->name, F_OK) || access(c->write_file, F_OK)))
    return -1;
#if CHANNEL_USB
  if (c->kind == CANDIDATE_USB) rc = channel_usb_open(&c->ch, c->name, o->poll);
  else
#endif // CHANNEL_USB
#if CHANNEL_HID
  if (c->kind == CANDIDATE_HID) rc = channel_hid_open(&c->ch, c->name, o->poll);
  else
#endif // CHANNEL_HID
  rc = relay_channel_open(&c->ch, o, serial ? c->name : 0, TT.b, c->name, c->write_file);
  if (rc) return -1;
  if (!(c->link = linklayer_open(&c->ch, o))) {
    int saved = errno;

    c->ch.ops->close(&c->ch);
    errno = saved;
    return -1;
  }

  return 0;
}

// Whether an operator has answered on an open candidate: 1, with c->fd the
// connection if it is a socket, 0 if not yet, or -1 with errno set.
static int candidate_answered(struct candidate *c, int revents)
{
  socklen_t len = sizeof(int);
  int fd, error;

  if (c->link) {
    // A device unplugged: its descriptor would poll ready from now on.
    if (revents & (POLLHUP|POLLERR|POLLNVAL)) {
      errno = EIO;
      return -1;
    }
    return linklayer_answered(c->link);
  }
  if (!revents) return 0;
  if (c->kind == CANDIDATE_LISTEN) {
    if ((fd = accept(c->fd, 0, 0)) < 0) return 0;
    close(c->fd);
    c->fd = fd;
  } else {
    if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &error, &len)) return -1;
    if (error) {
      c->address = c->address->ai_next;
      errno = error;
      return -1;
    }
  }

  // On macOS and the BSDs an accepted socket is non-blocking too, as the
  // listening one is.
  return fcntl(c->fd, F_SETFL, 0) ? -1 : 1;
}

// Report why a candidate failed, from errno, or exit if it isn't to be retried.
static void candidate_failed(struct candidate *c, int retry)
{
  // Of a file pair, the one another program has locked is the one written.
  char *name = errno == EBUSY && c->write_file ? c->write_file : c->name;

  if (!retry) perror_exit("%s", name);
  // What -a found may come and go without comment.
  if (errno != c->error && !(c->found && errno == ENOENT)) {
    perror_msg("%s", name);
    // Say so when a device is back, but not on each new try to connect.
    if (c->kind != CANDIDATE_CONNECT) c->reported = 0;
  }
  c->error = errno;
}

// Wait until an operator answers on one of the candidates, and return it with
// the others closed. With only one, named by an option, failure to open it is
// final; otherwise it is reported and tried again later.
static struct candidate *candidate_wait(struct linklayer_options *o)
{
  int retry = FLAG(a) || candidates->next, n, rc, timeout;
  long long search = 0, now;
  struct candidate *c, *other;
  struct pollfd *pfd = 0;
  char *dir = xstrdup(GetProgramExecutableName()), *s = strrchr(dir, '/');

  // The directory holding this program, keeping the slash if that's the root.
  if (s) s[s == dir] = 0;
  // A file in use is tried again with the other failures, without holding up
  // the other channels.
  if (retry) o->lock_wait = 0;
  for (;;) {
    now = millitime();
    if (now >= search) {
      if (FLAG(a)) {
        channel_serial_find(found_serial, 0);
        channel_files_find(dir, found_files, 0);
      }
      for (c = candidates; c; c = c->next) {
        // One address of a host having failed, the rest are tried at once.
        do rc = c->fd >= 0 || c->link ? 0 : candidate_open(c, o);
        while (rc && c->address);
        if (!rc) {
          if (retry && !c->reported) error_msg("waiting on %s", c->name);
          c->reported = 1;
        } else candidate_failed(c, retry);
      }
      search = millitime()+AGENT_SEARCH_INTERVAL;
    }

    timeout = maxof(search-now, 0);
    for (n = 0, c = candidates; c; c = c->next) n++;
    pfd = xrealloc(pfd, n*sizeof(*pfd));
    // One entry each, ignored by poll() where the descriptor is -1.
    for (n = 0, c = candidates; c; c = c->next, n++) {
      pfd[n].fd = c->link ? c->ch.fd : c->fd;
      pfd[n].events = c->link ? c->ch.events
        : c->kind == CANDIDATE_CONNECT ? POLLOUT : POLLIN;
      pfd[n].revents = 0;
      if (c->link && c->ch.fd < 0) timeout = minof(timeout, c->ch.poll_interval);
    }
    if (poll(pfd, n, timeout) < 0) {
      if (errno == EINTR) continue;
      perror_exit("poll");
    }
    for (n = 0, c = candidates; c; c = c->next, n++) {
      if (c->fd < 0 && !c->link) continue;
      if ((rc = candidate_answered(c, pfd[n].revents)) > 0) {
        for (other = candidates; other; other = other->next)
          if (other != c) candidate_close(other);
        if (retry) error_msg("serving %s", c->name);
        free(pfd);
        free(dir);
        return c;
      }
      if (!rc) continue;
      rc = errno;
      candidate_close(c);
      errno = rc;
      if (c->address) search = 0;
      else candidate_failed(c, retry);
    }
  }
}

// Serve the session over a channel that needs the link layer, through
// it and a socket pair to Dropbear. Doesn't return.
static void serve_link(struct candidate *c)
{
  int sv[2], rc;
  pid_t pid;

  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) perror_exit("socketpair");
  if (!(pid = xfork())) {
    candidate_close(c);
    close(sv[0]);
    serve(sv[1]);
  }
  close(sv[1]);
  signal(SIGPIPE, SIG_IGN);
  // The client starts the session, so take its conversation.
  rc = linklayer_relay(c->link, 0, sv[0], sv[0]);
  if (rc) perror_msg("link");
  close(sv[0]);
  candidate_close(c);
  toys.exitval = xwaitpid(pid);
  if (rc && !toys.exitval) toys.exitval = 1;
  xexit();
}

static void write_all(int fd, void *buf, size_t len)
{
  xwrite(fd, buf, len);
}

void agent_main(void)
{
  int sv[2], type;
  socklen_t len = sizeof(type);
  pid_t pid;
  struct linklayer_options o;
  struct arg_list *r, *w;

  if (!TT.k) TT.k = "/zip/jumpbox";
  if (!TT.s && IsWindows()) TT.s = windows_session_shell();
  path_prepend_program_dir();

  relay_options(&o, TT.o);
  for (r = TT.l; r; r = r->next) candidate_add(CANDIDATE_LISTEN, r->arg, 0, 0);
  for (r = TT.c; r; r = r->next) {
    if (!strchr(r->arg, ':')) error_exit("-c needs HOST:PORT");
    candidate_add(CANDIDATE_CONNECT, r->arg, 0, 0);
  }
  for (r = TT.t; r; r = r->next) candidate_add(CANDIDATE_SERIAL, r->arg, 0, 0);
  // Each -r goes with the -w at the same place among them.
  for (r = TT.r, w = TT.w; r && w; r = r->next, w = w->next)
    candidate_add(CANDIDATE_FILES, r->arg, w->arg, 0);
  if (r || w) error_exit("-r and -w go together");
  for (r = TT.u; r; r = r->next) {
#if CHANNEL_USB
    int vendor, product;

    if (channel_usb_id(r->arg, &vendor, &product)) error_exit("-u needs VID:PID");
    candidate_add(CANDIDATE_USB, r->arg, 0, 0);
#else // !CHANNEL_USB
    error_exit("built without the USB channel (CHANNEL_USB=0)");
#endif // CHANNEL_USB
  }
  for (r = TT.H; r; r = r->next) {
#if CHANNEL_HID
    int vendor, product;

    if (channel_usb_id(r->arg, &vendor, &product)) error_exit("-H needs VID:PID");
    candidate_add(CANDIDATE_HID, r->arg, 0, 0);
#else // !CHANNEL_HID
    error_exit("built without the HID channel (CHANNEL_HID=0)");
#endif // CHANNEL_HID
  }
  if (TT.o && !FLAG(a) && !TT.t && !TT.r && !TT.u && !TT.H)
    error_exit("-o needs -a, -t, -u, -H, or -r and -w");
  if (candidates || FLAG(a)) {
    struct candidate *c = candidate_wait(&o);

    if (c->link) serve_link(c);
    serve(c->fd);
  }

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
