/* agent.c - Serve one SSH session on a channel
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_AGENT(NEWTOY(agent, ">0l:c:k:s:[!lc]", TOYFLAG_USR|TOYFLAG_BIN))

config AGENT
  bool "agent"
  default y
  help
    usage: agent [-l [ADDR:]PORT | -c HOST:PORT] [-k DIR] [-s SHELL]

    Serve one SSH session, then exit. The session runs as the user who
    started the agent, whatever login name the client gives, and only
    public-key login is accepted. Sessions get the agent's environment, with
    the directory holding this program first in PATH, and "scp" commands run
    this program's scp.

    The channel is standard input and output unless one of these is given:
    -l	Listen on a TCP port, on loopback unless ADDR is given, for one connection
    -c	Connect out to HOST:PORT and serve the session over that connection

    -k	Directory holding authorized_keys (default /zip/jumpbox, inside this file)
    -s	Shell for sessions (default: %ComSpec% on Windows, else the login shell)
*/

#define FOR_agent
#include "toys.h"
#include <cosmo.h>

GLOBALS(
  char *s, *k, *c, *l;
)

#if JUMPBOX_DROPBEAR
// Dropbear's server, linked in from scripts/build-dropbear.sh. In inetd mode
// it serves one session on descriptor 0, which must be a socket or, with
// DROPBEAR_INETD_ANY_STREAM, a socket pair, and exits when it ends.
int dropbear_main(int argc, char **argv, const char *multipath);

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
// that includes PATH.
static void serve(int fd)
{
  char *argv[] = {"dropbear", "-i", "-R", "-E", "-e", "-D", TT.k,
    TT.s ? "-S" : 0, TT.s, 0};

  if (fd) {
    dup2(fd, 0);
    close(fd);
  }
  dropbear_main(TT.s ? ARRAY_LEN(argv)-1 : ARRAY_LEN(argv)-3, argv, 0);
  xexit();
}

// Put the directory holding this program first in PATH, so sessions can run
// it by name. Cosmopolitan gives PATH with ':' and '/' on every system,
// converting Windows' form at start (libc/runtime/getdosenviron.c).
static void path_prepend_program_dir(void)
{
  char *dir = xstrdup(GetProgramExecutableName()), *s = strrchr(dir, '/'),
    *path = getenv("PATH");

  if (s) {
    *s = 0;
    s = path && *path ? xmprintf("%s:%s", *dir ? dir : "/", path) : 0;
    xsetenv("PATH", s ? s : *dir ? dir : "/");
    free(s);
  }
  free(dir);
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

  if (!TT.k) TT.k = "/zip/jumpbox";
  if (!TT.s && IsWindows()) TT.s = getenv("ComSpec");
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
  pollinate(sv[0], 0, 1, sv[0], write_all, -1, -1);
  toys.exitval = xwaitpid(pid);
}
#else
void agent_main(void)
{
  error_exit("built without Dropbear (DROPBEAR=0)");
}
#endif
