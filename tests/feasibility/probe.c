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
#include "libc/nt/createfile.h"
#include "libc/nt/enum/creationdisposition.h"
#include "libc/nt/enum/fileflagandattributes.h"
#include "libc/nt/enum/startf.h"
#include "libc/nt/events.h"
#include "libc/nt/struct/overlapped.h"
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

// What a pipe that can only be written does when asked not to wait.
// declared here because files.h does not compile at adc7a323
bool32 WriteFile(int64_t, const void *, uint32_t, uint32_t *, struct NtOverlapped *);
bool32 ReadFile(int64_t, void *, uint32_t, uint32_t *, struct NtOverlapped *);
bool32 GetOverlappedResult(int64_t, struct NtOverlapped *, uint32_t *, bool32);
int64_t CreateFile(const char16_t *, uint32_t, uint32_t, const struct NtSecurityAttributes *, int, uint32_t, int64_t);
#define kNtGenericWrite 0x40000000u
#define kNtFileReadAttributes 0x0080u

static void probe_nowait(uint32_t access, const char *label) {
  static char buf[65536];
  static int serial;
  char16_t name[64];
  char ascii[64];
  uint32_t mode = kNtPipeNowait, wait = 0, wrote, total = 0, got, type = 0;
  int64_t r, w;
  int i, n, set[4], info;

  n = snprintf(ascii, sizeof(ascii), "\\\\.\\pipe\\jbprobe-%d-%d", getpid(), serial++);
  for (i = 0; i <= n; i++) name[i] = ascii[i];
  r = CreateNamedPipe(name, kNtPipeAccessInbound | kNtFileFlagOverlapped, 0, 1, 65536, 65536, 0, 0);
  w = CreateFile(name, access, 0, 0, kNtOpenExisting, kNtFileFlagOverlapped, 0);
  if (r == -1 || w == -1) { printf("  %s: open failed %d\n", label, GetLastError()); return; }
  info = GetNamedPipeInfo(w, &type, 0, 0, 0) ? 0 : GetLastError();
  set[0] = SetNamedPipeHandleState(w, &mode, 0, 0) ? 0 : GetLastError();
  printf("  %s: info error %d, set on an empty pipe: error %d\n", label, info, set[0]);
  // chunks of 16384 into 65536 bytes of buffer
  for (i = 0; i < 6; i++) {
    struct NtOverlapped o = {.hEvent = CreateEvent(0, 1, 0, 0)};
    wrote = 0;
    int ok = WriteFile(w, buf, 16384, 0, &o), e = ok ? 0 : GetLastError();
    int ok2 = GetOverlappedResult(w, &o, &wrote, 1), e2 = ok2 ? 0 : GetLastError();
    total += wrote;
    set[1] = SetNamedPipeHandleState(w, &wait, 0, 0) ? 0 : GetLastError();
    set[2] = SetNamedPipeHandleState(w, &mode, 0, 0) ? 0 : GetLastError();
    printf("    write %d: error %d result error %d wrote %u; set wait error %d nowait error %d\n", i, e, e2, wrote, set[1], set[2]);
  }
  CloseHandle(w);
  for (got = 0;;) {
    struct NtOverlapped o = {.hEvent = CreateEvent(0, 1, 0, 0)};
    uint32_t k = 0;
    ReadFile(r, buf, sizeof(buf), 0, &o);
    if (!GetOverlappedResult(r, &o, &k, 1) || !k) break;
    got += k;
  }
  printf("    reported written %u, read %u\n", total, got);
  CloseHandle(r);
  fflush(stdout);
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
  probe_nowait(kNtGenericWrite, "write access");
  probe_nowait(kNtGenericWrite | kNtFileReadAttributes, "write access and attributes");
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
