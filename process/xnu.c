// Process listing on macOS: sysctl() for the processes and their command
// lines, and the proc_info system call for sizes, CPU times and directories.
// The layouts are those of a 64-bit caller in XNU's bsd/sys/sysctl.h,
// bsd/sys/proc.h and bsd/sys/proc_info.h, part of macOS's ABI.
#include <cosmo.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"

// sysctl() names, from bsd/sys/sysctl.h.
#define PROCESS_XNU_CTL_KERN 1
#define PROCESS_XNU_KERN_PROC 14
#define PROCESS_XNU_KERN_PROC_ALL 0
#define PROCESS_XNU_KERN_PROCARGS2 49
// The most KERN_PROCARGS2 accepts: ARG_MAX bytes after the leading int.
#define PROCESS_XNU_ARGS_MAX (1048576+sizeof(int))

// proc_info() call and flavors, from bsd/sys/proc_info.h.
#define PROCESS_XNU_CALL_PIDINFO 2
#define PROCESS_XNU_PIDTASKINFO 4
#define PROCESS_XNU_PIDVNODEPATHINFO 9
#define PROCESS_XNU_PIDPATHINFO 11
// MAXPATHLEN, bytes.
#define PROCESS_XNU_PATH_MAX 1024

// p_stat values, from bsd/sys/proc.h.
enum {
  PROCESS_XNU_IDLE = 1, PROCESS_XNU_RUN, PROCESS_XNU_SLEEP, PROCESS_XNU_STOP,
  PROCESS_XNU_ZOMBIE,
};

// The parts used here of struct kinfo_proc, 648 bytes a process.
struct process_xnu_kinfo {
  int64_t start_s;            // p_starttime
  char pad1[28];
  char stat;                  // p_stat
  char pad2[3];
  int32_t pid;                // p_pid
  char pad3[198];
  int8_t nice;                // p_nice
  char comm[17];              // p_comm
  char pad4[160];
  uint32_t uid;               // e_ucred.cr_uid, the effective user
  char pad5[136];
  int32_t ppid;               // e_ppid
  char pad6[84];
};
_Static_assert(offsetof(struct process_xnu_kinfo, stat) == 36, "p_stat");
_Static_assert(offsetof(struct process_xnu_kinfo, pid) == 40, "p_pid");
_Static_assert(offsetof(struct process_xnu_kinfo, nice) == 242, "p_nice");
_Static_assert(offsetof(struct process_xnu_kinfo, uid) == 420, "cr_uid");
_Static_assert(offsetof(struct process_xnu_kinfo, ppid) == 560, "e_ppid");
_Static_assert(sizeof(struct process_xnu_kinfo) == 648, "kinfo_proc");

// struct proc_taskinfo.
struct process_xnu_taskinfo {
  uint64_t virtual_size, resident_size;       // bytes
  uint64_t total_user, total_system;          // timebase ticks
  uint64_t threads_user, threads_system;
  int32_t policy, faults, pageins, cow_faults, messages_sent,
    messages_received, syscalls_mach, syscalls_unix, csw, threadnum,
    numrunning, priority;
};
_Static_assert(sizeof(struct process_xnu_taskinfo) == 96, "proc_taskinfo");

// struct proc_vnodepathinfo: the working directory, then the root directory.
struct process_xnu_directories {
  struct {
    char vnode_info[152];
    char path[PROCESS_XNU_PATH_MAX];
  } cwd, root;
};
_Static_assert(sizeof(struct process_xnu_directories) == 2352,
  "proc_vnodepathinfo");

// XNU's proc_info system call (336 in its bsd/kern/syscalls.master), which
// Cosmopolitan lists in libc/sysv/syscalls.sh but doesn't build. Returns the
// bytes written to buf, or -1 with errno set. This enters Cosmopolitan's
// system call dispatcher as its own stubs do (.scall in
// libc/sysv/macros.internal.h, 4.0.2), and relies on it keeping those
// registers.
int process_xnu_proc_info(int call, int pid, unsigned flavor,
  unsigned long arg, void *buf, int size);
#ifdef __x86_64__
// One number per system, packed as syscalls.sh describes: 0x2150 is XNU's
// 336, and fff means ENOSYS.
asm(".section .text.process_xnu_proc_info,\"ax\",@progbits\n"
    ".globl process_xnu_proc_info\n"
    "process_xnu_proc_info:\n\t"
    "push %rbp\n\t"
    "mov %rsp,%rbp\n\t"
    "movabs $0xfffffffff2150fff,%rax\n\t"
    "call *__systemfive(%rip)\n\t"
    "pop %rbp\n\t"
    "ret\n\t"
    ".previous");
#else // aarch64
// Linux's number, FreeBSD's and XNU's; 0xfff means ENOSYS.
asm(".section .text.process_xnu_proc_info,\"ax\",@progbits\n"
    ".globl process_xnu_proc_info\n"
    "process_xnu_proc_info:\n\t"
    "mov x8,#0xfff\n\t"
    "mov x9,#0xfff\n\t"
    "mov x16,#336\n\t"
    "b systemfive\n\t"
    ".previous");
#endif // __x86_64__

static int process_xnu_pidinfo(pid_t pid, unsigned flavor, void *buf, int size)
{
  return process_xnu_proc_info(PROCESS_XNU_CALL_PIDINFO, pid, flavor, 0, buf,
    size);
}

// How many of proc_taskinfo's time units make a second. They are Mach
// absolute time: 24 MHz on Apple Silicon, nanoseconds on Intel.
static uint64_t process_xnu_timebase(void)
{
  uint64_t hz = 0;
  size_t size = sizeof(hz);

  if (sysctlbyname("hw.tbfrequency", &hz, &size, 0, 0) || !hz)
    hz = 1000000000;          // Hz

  return hz;
}

// Read every process's record. Returns how many, or -1 with errno set; free
// *list afterwards.
static long process_xnu_read_all(struct process_xnu_kinfo **list)
{
  int name[] = {PROCESS_XNU_CTL_KERN, PROCESS_XNU_KERN_PROC,
    PROCESS_XNU_KERN_PROC_ALL, 0};
  size_t size;
  void *new;

  *list = 0;
  for (;;) {
    if (sysctl(name, 4, 0, &size, 0, 0)) break;
    // Leave room for processes started since the size was read.
    size += size/4;
    if (!(new = realloc(*list, size))) break;
    *list = new;
    if (!sysctl(name, 4, *list, &size, 0, 0)) return size/sizeof(**list);
    // ENOMEM: even more started, so ask for the size again.
    if (errno != ENOMEM) break;
  }
  free(*list);
  *list = 0;

  return -1;
}

// Point info->cmdline at pid's arguments within buf, which holds
// PROCESS_XNU_ARGS_MAX bytes. Only the owner and root may read them.
static void process_xnu_cmdline(struct process_info *info, char *buf)
{
  int name[] = {PROCESS_XNU_CTL_KERN, PROCESS_XNU_KERN_PROCARGS2, info->pid};
  size_t size = PROCESS_XNU_ARGS_MAX;
  char *s, *end, *args;
  int argc;

  if (sysctl(name, 3, buf, &size, 0, 0) || size <= sizeof(argc)) return;
  // argc, the executable's path, NULs up to alignment, the arguments, then
  // the environment.
  memcpy(&argc, buf, sizeof(argc));
  end = buf+size;
  s = buf+sizeof(argc);
  s += strnlen(s, end-s);
  while (s < end && !*s) s++;
  for (args = s; argc > 0 && s < end; argc--) {
    s += strnlen(s, end-s);
    // An argument cut off by the end of the data has no NUL to step over.
    if (s < end) s++;
  }
  if (s == args) return;
  // Keep the last argument terminated.
  if (s[-1]) s[-1] = 0;
  info->cmdline = args;
  info->cmdline_len = s-args;
}

// The kernel cuts names to 16 bytes, so take a name that long from the
// executable's path, which any user may ask for.
static void process_xnu_name(struct process_info *info, char *comm, size_t len)
{
  char path[PROCESS_XNU_PATH_MAX+1] = {0}, *base;

  len = strnlen(comm, len);
  memcpy(info->name, comm, len);
  info->name[len] = 0;
  if (len < 16
      || process_xnu_pidinfo(info->pid, PROCESS_XNU_PIDPATHINFO, path,
        PROCESS_XNU_PATH_MAX) == -1) return;
  base = strrchr(path, '/');
  base = base ? base+1 : path;
  // A file renamed since it was started no longer matches the name.
  if (!strncmp(base, info->name, len)) strlcpy(info->name, base,
    sizeof(info->name));
}

static char process_xnu_state(int stat, struct process_xnu_taskinfo *task)
{
  switch (stat) {
    case PROCESS_XNU_ZOMBIE: return 'Z';
    case PROCESS_XNU_STOP: return 'T';
    case PROCESS_XNU_SLEEP: return 'S';
    case PROCESS_XNU_RUN:     // every live process, running or not
      if (task) return task->numrunning ? 'R' : 'S';
  }

  return '?';
}

int process_list_xnu(int (*callback)(struct process_info *info, void *arg),
  void *arg)
{
  struct process_xnu_kinfo *list, *k;
  struct process_xnu_taskinfo task;
  struct process_info info;
  uint64_t hz = process_xnu_timebase();
  long count = process_xnu_read_all(&list);
  char *args;
  int readable;

  if (count == -1) return -1;
  if (!(args = malloc(PROCESS_XNU_ARGS_MAX))) {
    free(list);
    return -1;
  }
  for (k = list; k < list+count; k++) {
    memset(&info, 0, sizeof(info));
    info.pid = k->pid;
    info.ppid = k->ppid;
    info.uid = k->uid;
    info.nice = k->nice;
    info.start = k->start_s;
    process_xnu_name(&info, k->comm, sizeof(k->comm));
    // Only the owner and root may read these; they stay 0 for others.
    readable = process_xnu_pidinfo(info.pid, PROCESS_XNU_PIDTASKINFO, &task,
      sizeof(task)) == sizeof(task);
    if (readable) {
      info.vsize = task.virtual_size;
      info.rss = task.resident_size;
      info.utime = (long long)((double)task.total_user*1000/hz);
      info.stime = (long long)((double)task.total_system*1000/hz);
      info.threads = task.threadnum;
    }
    info.state = process_xnu_state(k->stat, readable ? &task : 0);
    process_xnu_cmdline(&info, args);
    if (callback(&info, arg)) break;
  }
  free(args);
  free(list);

  return 0;
}

int process_cwd_xnu(pid_t pid, char *buf, size_t size)
{
  struct process_xnu_directories dirs;

  if (process_xnu_pidinfo(pid, PROCESS_XNU_PIDVNODEPATHINFO, &dirs,
      sizeof(dirs)) == -1) return -1;
  dirs.cwd.path[sizeof(dirs.cwd.path)-1] = 0;
  if (strlcpy(buf, dirs.cwd.path, size) >= size) {
    errno = ERANGE;
    return -1;
  }

  return 0;
}
