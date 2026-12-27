// Process listing for systems without /proc. On Linux, toybox reads /proc
// itself and doesn't call these.
#ifndef JUMPBOX_PROCESS_H
#define JUMPBOX_PROCESS_H

#include <sys/types.h>

// User names are at most this long, with the terminating NUL.
#define PROCESS_USER_MAX 257

struct process_info {
  pid_t pid, ppid;
  uid_t uid;
  // Owner's account name or "?" if it can't be read, on systems whose user
  // database can't name other users from their uid (Windows). Empty
  // elsewhere: look uid up.
  char user[PROCESS_USER_MAX];
  char state;                 // R running, S sleeping, Z zombie, ... or ?
  int nice;
  char name[256];             // executable's file name
  char *cmdline;              // arguments separated by NULs, or 0
  size_t cmdline_len;         // bytes in cmdline
  long long rss, vsize;       // resident and virtual size, bytes
  long long start;            // start time, s since the epoch
  long long utime, stime;     // user and system CPU time, ms
  int threads;
};

// Call callback(info, arg) for each process the caller may see, stopping
// early if it returns non-zero. info and its cmdline are valid only during
// the call. Returns 0, or -1 with errno set (ENOSYS where no backend exists).
int process_list(int (*callback)(struct process_info *info, void *arg),
  void *arg);

// Find the uid that process_list() gives the processes of an account the user
// database doesn't list. Returns 0, or -1 with errno set (ENOENT where there
// is no such account, ENOSYS where the user database lists them all).
int process_uid_byname(const char *name, uid_t *uid);

// Write pid's working directory to buf. Returns 0, or -1 with errno set.
int process_cwd(pid_t pid, char *buf, size_t size);

#endif
