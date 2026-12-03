// Report which operating-system facilities JumpBox can reach from an APE.
// Each line is "ok NAME" or "no NAME: reason".
#include <cosmo.h>
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pty.h>
#include <spawn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <netinet/in.h>
#include "libc/dlopen/dlfcn.h"
#include "libc/nt/console.h"
#include "libc/nt/dll.h"
#include "libc/nt/enum/startf.h"
#include "libc/nt/ipc.h"
#include "libc/nt/runtime.h"
#include "libc/nt/struct/coord.h"

static void report(const char *name, int ok, const char *why) {
  if (ok) printf("ok %s\n", name);
  else printf("no %s: %s\n", name, why);
  fflush(stdout);
}

static void probe_fork(void) {
  int status, pid = fork();
  if (!pid) _exit(7);
  report("fork", pid > 0 && waitpid(pid, &status, 0) == pid
    && WIFEXITED(status) && WEXITSTATUS(status) == 7, strerror(errno));
}

static void probe_spawn(void) {
  extern char **environ;
  char *win[] = {"/C/Windows/System32/cmd.exe", "/c", "echo spawned", 0};
  char *nix[] = {"/bin/sh", "-c", "echo spawned", 0};
  char **argv = IsWindows() ? win : nix, buf[64] = {0};
  posix_spawn_file_actions_t fa;
  int p[2], pid, err, status;
  ssize_t n = 0;

  if (pipe(p)) return report("spawn", 0, strerror(errno));
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, p[1], 1);
  err = posix_spawn(&pid, argv[0], &fa, 0, argv, environ);
  close(p[1]);
  if (!err) {
    n = read(p[0], buf, sizeof(buf) - 1);
    waitpid(pid, &status, 0);
  }
  close(p[0]);
  report("spawn", !err && n > 0 && strstr(buf, "spawned"), err ? strerror(err) : buf);
}

// How a child's end is reported: its exit code, or the signal that killed it.
static void probe_status(void) {
  extern char **environ;
  char *win[] = {"/C/Windows/System32/cmd.exe", "/c", "exit 7", 0};
  char *nix[] = {"/bin/sh", "-c", "exit 7", 0};
  char **argv = IsWindows() ? win : nix, why[32];
  int pid, status = -1;

  if (!posix_spawn(&pid, argv[0], 0, 0, argv, environ)) waitpid(pid, &status, 0);
  snprintf(why, sizeof(why), "wait status %#x", status);
  report("native-exit-code", WIFEXITED(status) && WEXITSTATUS(status) == 7, why);

  status = -1;
  if (!(pid = fork())) for (;;) pause();
  usleep(100000); // 100000 us
  kill(pid, SIGKILL);
  waitpid(pid, &status, 0);
  snprintf(why, sizeof(why), "wait status %#x", status);
  report("killed-child", WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, why);

  status = -1;
  if (!(pid = fork())) abort();
  waitpid(pid, &status, 0);
  snprintf(why, sizeof(why), "wait status %#x", status);
  report("aborted-child", WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, why);
}

// Wait on a pipe and a socket in one poll() call.
static void probe_poll(void) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  socklen_t len = sizeof(a);
  int p[2], l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0), s, n;

  if (pipe(p) || bind(l, (void *)&a, len) || listen(l, 1)
    || getsockname(l, (void *)&a, &len) || connect(c, (void *)&a, len)
    || (s = accept(l, 0, 0)) < 0) return report("poll-pipe-socket", 0, strerror(errno));
  struct pollfd f[] = {{.fd = p[0], .events = POLLIN}, {.fd = s, .events = POLLIN}};
  n = poll(f, 2, 100); // 100 ms
  if (n) return report("poll-pipe-socket", 0, "ready while empty");
  write(p[1], "x", 1);
  write(c, "x", 1);
  usleep(200000); // 200000 us
  n = poll(f, 2, 1000); // 1000 ms
  report("poll-pipe-socket", n == 2 && f[0].revents & POLLIN && f[1].revents & POLLIN, strerror(errno));
}

static void probe_sockets(void) {
  struct sockaddr_storage a;
  socklen_t len = sizeof(a);
  int sv[2], ok = !socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
  report("socketpair", ok, strerror(errno));
  if (ok) report("socketpair-getpeername", !getpeername(sv[0], (void *)&a, &len), strerror(errno));
}

static void probe_pty(void) {
  int m, s;
  report("openpty", !openpty(&m, &s, 0, 0, 0), strerror(errno));
}

static void probe_windows(void) {
  int64_t in_r, in_w, out_r, out_w, pc = 0, dll;
  struct NtCoord size = {80, 25}; // columns, rows
  long hr;
  char why[32];

  dll = LoadLibrary(u"winusb.dll");
  report("winusb", dll && GetProcAddress(dll, "WinUsb_Initialize"), "not loadable");
  if (!CreatePipe(&in_r, &in_w, 0, 0) || !CreatePipe(&out_r, &out_w, 0, 0))
    return report("conpty-create", 0, "CreatePipe failed");
  hr = CreatePseudoConsole(size, in_r, out_w, 0, &pc);
  snprintf(why, sizeof(why), "HRESULT %#lx", hr);
  report("conpty-create", !hr && pc, why);
}

static void probe_macos(void) {
  void *h = cosmo_dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
  report("iokit", h && cosmo_dlsym(h, "IOServiceMatching"), "not loadable");
}

int main(void) {
  probe_fork();
  probe_spawn();
  probe_status();
  probe_poll();
  probe_sockets();
  probe_pty();
  if (IsWindows()) probe_windows();
  if (IsXnu()) probe_macos();
  return 0;
}
