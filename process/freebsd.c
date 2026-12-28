// Process listing on FreeBSD, through sysctl().
#include <cosmo.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "sysctl.h"
#include "freebsd.h"

// sysctl() names, from sys/sys/sysctl.h.
#define PROCESS_FREEBSD_CTL_KERN 1
#define PROCESS_FREEBSD_KERN_PROC 14
#define PROCESS_FREEBSD_KERN_PROC_ARGS 7
#define PROCESS_FREEBSD_KERN_PROC_PROC 8 // processes, not each thread
#define PROCESS_FREEBSD_KERN_PROC_PATHNAME 12
#define PROCESS_FREEBSD_KERN_PROC_CWD 42

// ki_stat values, from sys/sys/proc.h.
enum {
  PROCESS_FREEBSD_IDLE = 1, PROCESS_FREEBSD_RUN, PROCESS_FREEBSD_SLEEP,
  PROCESS_FREEBSD_STOP, PROCESS_FREEBSD_ZOMBIE, PROCESS_FREEBSD_WAIT,
  PROCESS_FREEBSD_LOCK,
};

_Static_assert(offsetof(struct process_freebsd_kinfo, pid) == 72, "ki_pid");
_Static_assert(offsetof(struct process_freebsd_kinfo, uid) == 168, "ki_uid");
_Static_assert(offsetof(struct process_freebsd_kinfo, comm) == 447, "ki_comm");
_Static_assert(offsetof(struct process_freebsd_kinfo, utime) == 608,
  "ki_rusage");
_Static_assert(sizeof(struct process_freebsd_kinfo) == 1088, "kinfo_proc");

// Read what sysctl() says about one process.
static int process_freebsd_about(int what, pid_t pid, void *buf, size_t *size)
{
  int name[] = {PROCESS_FREEBSD_CTL_KERN, PROCESS_FREEBSD_KERN_PROC, what,
    pid};

  return sysctl(name, 4, buf, size, 0, 0);
}

static void process_freebsd_cmdline(struct process_info *info)
{
  int name[] = {PROCESS_FREEBSD_CTL_KERN, PROCESS_FREEBSD_KERN_PROC,
    PROCESS_FREEBSD_KERN_PROC_ARGS, info->pid};
  size_t size;
  char *args = sysctl_read(name, 4, &size);

  if (!args) return;

  // Kernel processes have no arguments, and the caller may not see others'.
  if (!size) {
    free(args);
    return;
  }

  // Each argument ends with a NUL, but the kernel may cut a long list short.
  args[size-1] = 0;
  info->cmdline = args;
  info->cmdline_len = size;
}

static void process_freebsd_name(struct process_info *info, char *comm)
{
  char path[1025] = {0};
  size_t size = sizeof(path)-1, len = strnlen(comm, PROCESS_FREEBSD_COMM_LEN);

  memcpy(info->name, comm, len);
  info->name[len] = 0;

  // A name this long may have been cut.
  if (len == PROCESS_FREEBSD_COMM_LEN
      && !process_freebsd_about(PROCESS_FREEBSD_KERN_PROC_PATHNAME, info->pid,
        path, &size))
    process_name_complete(info, path);
}

static char process_freebsd_state(int stat)
{
  switch (stat) {
    case PROCESS_FREEBSD_RUN: return 'R';
    case PROCESS_FREEBSD_SLEEP: return 'S';
    case PROCESS_FREEBSD_STOP: return 'T';
    case PROCESS_FREEBSD_ZOMBIE: return 'Z';
    case PROCESS_FREEBSD_WAIT: return 'I';    // an interrupt's idle thread
    case PROCESS_FREEBSD_LOCK: return 'D';    // blocked in the kernel
  }

  return '?';
}

static long long process_freebsd_ms(struct process_freebsd_timeval t)
{
  return t.s*1000+t.us/1000;
}

int process_list_freebsd(
  int (*callback)(struct process_info *info, void *arg), void *arg)
{
  int all[] = {PROCESS_FREEBSD_CTL_KERN, PROCESS_FREEBSD_KERN_PROC,
    PROCESS_FREEBSD_KERN_PROC_PROC};
  struct process_freebsd_kinfo *list, *k;
  struct process_info info;
  long page = getpagesize();
  size_t size;
  int stop = 0;

  if (!(list = sysctl_read(all, 3, &size))) return -1;

  // A kernel whose records differ would give nonsense.
  if (size < sizeof(*list) || list->structsize != sizeof(*list)) {
    free(list);
    errno = ENOSYS;
    return -1;
  }

  for (k = list; k < list+size/sizeof(*list) && !stop; k++) {
    memset(&info, 0, sizeof(info));
    info.pid = k->pid;
    info.ppid = k->ppid;
    info.uid = k->uid;
    info.nice = k->nice;
    info.state = process_freebsd_state(k->stat);
    info.vsize = k->size;
    info.rss = k->rssize*page;
    info.start = k->start.s;
    info.utime = process_freebsd_ms(k->utime);
    info.stime = process_freebsd_ms(k->stime);
    info.threads = k->numthreads;
    process_freebsd_name(&info, k->comm);
    process_freebsd_cmdline(&info);

    stop = callback(&info, arg);
    free(info.cmdline);
  }
  free(list);

  return 0;
}

int process_cwd_freebsd(pid_t pid, char *buf, size_t size)
{
  // Room for the records of kernels that add to the end.
  union {
    struct process_freebsd_file file;
    char room[4096];
  } u = {0};
  size_t len = sizeof(u);

  if (process_freebsd_about(PROCESS_FREEBSD_KERN_PROC_CWD, pid, &u, &len))
    return -1;
  u.file.path[sizeof(u.file.path)-1] = 0;

  // Nothing at all comes back for a kernel process.
  if (!len || !*u.file.path) {
    errno = ENOENT;
    return -1;
  }
  if (strlcpy(buf, u.file.path, size) >= size) {
    errno = ERANGE;
    return -1;
  }

  return 0;
}
