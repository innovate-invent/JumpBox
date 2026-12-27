// Compares process/freebsd.h with FreeBSD's own headers. Compile it on
// FreeBSD, with -fsyntax-only and process/ in the include path.
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/user.h>

#include "freebsd.h"

#define SAME(ours, theirs) \
  _Static_assert(offsetof(struct process_freebsd_kinfo, ours) \
      == offsetof(struct kinfo_proc, theirs) \
    && sizeof(((struct process_freebsd_kinfo *)0)->ours) \
      == sizeof(((struct kinfo_proc *)0)->theirs), #theirs)

SAME(structsize, ki_structsize);
SAME(pid, ki_pid);
SAME(ppid, ki_ppid);
SAME(uid, ki_uid);
SAME(size, ki_size);
SAME(rssize, ki_rssize);
SAME(start, ki_start);
SAME(stat, ki_stat);
SAME(nice, ki_nice);
SAME(comm, ki_comm);
SAME(numthreads, ki_numthreads);
SAME(utime, ki_rusage.ru_utime);
SAME(stime, ki_rusage.ru_stime);
_Static_assert(sizeof(struct process_freebsd_kinfo)
  == sizeof(struct kinfo_proc), "kinfo_proc");
_Static_assert(offsetof(struct process_freebsd_file, path)
  == offsetof(struct kinfo_file, kf_path), "kf_path");
