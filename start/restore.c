// Change the program's file back after a start that had to convert it.
//
// Where nothing on a Linux machine can run Cosmopolitan's loader, the start
// script (scripts/start/linux.sh) writes an ELF header over the file's first
// bytes, so that the kernel can start it. The file would then run only on such
// machines, so this puts the portable header back before main(). A mark in the
// header tells it from a file converted on request with --assimilate, which
// stays as it is. A file left converted by a crash is put right by its next
// start.
#include <cosmo.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define HEADER_SIZE 64   // bytes, an ELF header
#define MARK_AT 15       // the last padding byte of e_ident
#define MARK 'J'         // as in scripts/start/embed.py
#define LOADER ".ape-1.10"
#ifdef __x86_64__
#define LOADER_ENTRY "/zip/jumpbox/ape-x86_64.elf"
#else
#define LOADER_ENTRY "/zip/jumpbox/ape-aarch64.elf"
#endif

// Copy from in to out until the end. Returns 0, or -1 with errno set.
static int start_copy(int in, int out)
{
  char buf[65536];
  ssize_t len, done, n;

  while ((len = read(in, buf, sizeof(buf))) > 0)
    for (done = 0; done < len; done += n)
      if ((n = write(out, buf + done, len - done)) < 0) return -1;

  return len;
}

static int start_copy_loader(int out)
{
  int in = open(LOADER_ENTRY, O_RDONLY), rc;

  if (in < 0) return -1;
  rc = start_copy(in, out);
  close(in);

  return rc;
}

// Put a portable copy in the file's place. The running program keeps the old
// file, which can't be written while it runs. Needs a writable directory.
static int start_replace_file(const char *path, const char *header)
{
  char new[PATH_MAX];
  struct timespec times[2];
  struct stat st;
  int in, out, ok;

  if (snprintf(new, sizeof(new), "%s.%d", path, getpid()) >= sizeof(new))
    return -1;
  if ((in = open(path, O_RDONLY|O_CLOEXEC)) < 0) return -1;
  // Another name for the same file would keep the converted one.
  if (fstat(in, &st) || st.st_nlink > 1
    || (out = open(new, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0600)) < 0)
  {
    close(in);
    return -1;
  }
  times[0] = st.st_atim;
  times[1] = st.st_mtim;
  ok = !start_copy(in, out)
    && pwrite(out, header, HEADER_SIZE, 0) == HEADER_SIZE
    // The owner before the mode, as changing it clears set-ID bits.
    && ((st.st_uid == geteuid() && st.st_gid == getegid())
      || !fchown(out, st.st_uid, st.st_gid))
    && !fchmod(out, st.st_mode & 07777);
  if (ok) futimens(out, times);
  ok = ok && !fsync(out);
  if (close(out)) ok = 0;
  if (ok && rename(new, path)) ok = 0;
  if (!ok) unlink(new);
  close(in);

  return ok ? 0 : -1;
}

// Write the header into the file itself: only while the kernel runs the
// loader, and not this file.
static int start_write_header(const char *path, const char *header)
{
  int fd = open(path, O_WRONLY|O_CLOEXEC), ok;

  if (fd < 0) return -1;
  ok = pwrite(fd, header, HEADER_SIZE, 0) == HEADER_SIZE && !fsync(fd);
  close(fd);

  return ok ? 0 : -1;
}

// Start this program again through the loader, which fexecve() copies from the
// zip into memory. Returns only if that fails.
static void start_through_loader(char *path, int argc, char **argv)
{
  char **args = calloc(argc + 4, sizeof(char *));
  int fd = open(LOADER_ENTRY, O_RDONLY|O_CLOEXEC);

  if (args && fd >= 0) {
    args[0] = "ape";
    args[1] = "-"; // the program's argv[0] follows its path
    args[2] = path;
    memcpy(args + 3, argv, argc * sizeof(char *));
    fexecve(fd, args, environ);
  }
  if (fd >= 0) close(fd);
  free(args);
}

// Keep the loader in dir, so that the next start needn't convert the file.
static void start_keep_loader(const char *dir, int length)
{
  char path[PATH_MAX], new[PATH_MAX];
  int fd;

  if (snprintf(path, sizeof(path), "%.*s/" LOADER, length, dir) >= sizeof(path)
    || snprintf(new, sizeof(new), "%s.%d", path, getpid()) >= sizeof(new)
    || !access(path, F_OK)
    || (fd = open(new, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0700)) < 0) return;
  // access() refuses on a noexec mount.
  if (start_copy_loader(fd) | close(fd) || access(new, X_OK)
    || rename(new, path)) unlink(new);
}

__attribute__((__constructor__))
static void start_restore(int argc, char **argv)
{
  char header[HEADER_SIZE], exe[PATH_MAX], *path, *dir;
  struct stat st;
  int fd, got, converted;

  if (!IsLinux()) return;
  // Asked before the file is replaced: Linux then calls it "PATH (deleted)".
  path = GetProgramExecutableName();
  if ((fd = open(path, O_RDONLY|O_CLOEXEC)) < 0) return;
  got = pread(fd, header, sizeof(header), 0);
  close(fd);
  converted = got == sizeof(header) && !memcmp(header, "\177ELF", 4)
    && header[MARK_AT] == MARK;
  if (!converted || issetugid()) return;

  if ((fd = open("/zip/jumpbox/header", O_RDONLY)) < 0) return;
  got = read(fd, header, sizeof(header));
  close(fd);
  if (got != sizeof(header)) return;

  if (start_replace_file(path, header) && start_write_header(path, header)) {
    got = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    // Already through the loader: another start has the file running, and
    // changes it back itself if it can.
    if (got > 0 && (exe[got] = 0, !strcmp(exe, path)))
      start_through_loader(path, argc, argv);
    fprintf(stderr, "jumpbox: %s runs only on this kind of machine now: it was"
      " converted to start here, and could not be changed back\n", path);
  }

  // The directory the start script looks in, where an empty name counts as none.
  if (!(dir = getenv("TMPDIR")) || !*dir) dir = getenv("HOME");
  if (dir && *dir) start_keep_loader(dir, strlen(dir));
  // Beside the program, unless others could replace the loader there.
  dir = strrchr(path, '/');
  if (dir && dir > path) {
    exe[0] = 0;
    snprintf(exe, sizeof(exe), "%.*s", (int)(dir - path), path);
    if (!stat(exe, &st) && !(st.st_mode & 022))
      start_keep_loader(path, dir - path);
  }
  errno = 0;
}
