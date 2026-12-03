// Send a file to a program's standard input and save what it copies to its
// output, which is a pipe since a Cosmopolitan file is opened for overlapped I/O. Usage: pipeprobe pipe|socketpair block|nonblock FILE OUT PROGRAM ARG...
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv) {
  static char buf[16384];
  int p[2], o[2], in, out, pid, saver, status = 0;
  ssize_t n, w, done;

  if (argc < 6) return 100;
  in = open(argv[3], O_RDONLY);
  out = open(argv[4], O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (in < 0 || out < 0) return perror("open"), 1;
  if (argv[1][0] == 's' ? socketpair(AF_UNIX, SOCK_STREAM, 0, p) : pipe(p)) return perror(argv[1]), 1;
  if (pipe(o)) return perror("pipe"), 1;
  // socketpair: child reads p[0] too, so both cases write to p[1]
  if (!(pid = fork())) {
    dup2(p[0], 0);
    dup2(o[1], 1);
    close(p[0]);
    close(p[1]);
    close(o[0]);
    close(o[1]);
    execv(argv[5], argv + 5);
    perror(argv[5]);
    _exit(127);
  }
  close(p[0]);
  close(o[1]);
  if (!(saver = fork())) {
    close(p[1]);
    while ((n = read(o[0], buf, sizeof(buf))) > 0) write(out, buf, n);
    _exit(0);
  }
  close(o[0]);
  if (argv[2][0] == 'n') fcntl(p[1], F_SETFL, fcntl(p[1], F_GETFL) | O_NONBLOCK);
  while ((n = read(in, buf, sizeof(buf))) > 0)
    for (done = 0; done < n; done += w) {
      if ((w = write(p[1], buf + done, n - done)) >= 0) continue;
      w = 0;
      if (errno != EAGAIN) return perror("write"), 1;
      poll(&(struct pollfd){.fd = p[1], .events = POLLOUT}, 1, 100); // 100 ms
    }
  close(p[1]);
  waitpid(pid, &status, 0);
  waitpid(saver, 0, 0);
  printf("wait status %#x\n", status);
  return 0;
}
