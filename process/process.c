// Process listing for systems without /proc: pick the running system's
// backend. OpenBSD and NetBSD have none yet and refuse with ENOSYS.
#include <cosmo.h>
#include <errno.h>

#include "backend.h"

int process_list(int (*callback)(struct process_info *info, void *arg),
  void *arg)
{
  if (IsWindows()) return process_list_nt(callback, arg);
  if (IsXnu()) return process_list_xnu(callback, arg);
  if (IsFreebsd()) return process_list_freebsd(callback, arg);
  errno = ENOSYS;

  return -1;
}

int process_uid_byname(const char *name, uid_t *uid)
{
  if (IsWindows()) return process_uid_byname_nt(name, uid);
  errno = ENOSYS;

  return -1;
}

int process_cwd(pid_t pid, char *buf, size_t size)
{
  if (IsXnu()) return process_cwd_xnu(pid, buf, size);
  if (IsFreebsd()) return process_cwd_freebsd(pid, buf, size);
  // Windows keeps another process's directory only in that process's
  // memory; elsewhere there's no backend yet.
  errno = IsWindows() ? ENOTSUP : ENOSYS;

  return -1;
}
