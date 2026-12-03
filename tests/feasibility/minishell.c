// A stand-in for a shell, to tell shell faults from SSH ones.
// Usage: minishell -c "exit N" | -c "count" | -c "slowcopy" | -c "run PROGRAM ARG..."
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
  static unsigned char buf[65536];
  char *args[16], *s;
  unsigned long total = 0, sum = 5381; // djb2 starting value
  ssize_t n;
  int i = 0;

  if (argc < 3 || strcmp(argv[1], "-c")) return 100;
  if (!strncmp(argv[2], "exit ", 5)) return atoi(argv[2] + 5);
  if (!strcmp(argv[2], "count")) {
    while ((n = read(0, buf, sizeof(buf))) > 0) {
      for (ssize_t k = 0; k < n; k++) sum = sum * 33 + buf[k];
      total += n;
    }
    printf("bytes %lu sum %lx last read %zd\n", total, sum, n);
    return n < 0;
  }
  if (!strcmp(argv[2], "slowcopy")) {
    // smaller reads than the writer's, with pauses, so that the pipe fills up
    while ((n = read(0, buf, 1000)) > 0) {
      write(1, buf, n);
      if (++i % 8 == 0) usleep(1000); // 1000 us
    }
    return n < 0;
  }
  if (!strncmp(argv[2], "run ", 4)) {
    for (s = strtok(argv[2] + 4, " "); s && i < 15; s = strtok(0, " ")) args[i++] = s;
    args[i] = 0;
    execvp(args[0], args);
    perror(args[0]);
    return 127;
  }
  return 101;
}
