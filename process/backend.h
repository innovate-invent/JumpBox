// The per-system halves of process.h, chosen by process.c.
#ifndef JUMPBOX_PROCESS_BACKEND_H
#define JUMPBOX_PROCESS_BACKEND_H

#include "process.h"

int process_list_nt(int (*callback)(struct process_info *info, void *arg),
  void *arg);

int process_uid_byname_nt(const char *name, uid_t *uid);

int process_list_xnu(int (*callback)(struct process_info *info, void *arg),
  void *arg);
int process_cwd_xnu(pid_t pid, char *buf, size_t size);

int process_list_freebsd(
  int (*callback)(struct process_info *info, void *arg), void *arg);
int process_cwd_freebsd(pid_t pid, char *buf, size_t size);

// What the systems with sysctl() share (sysctl.c).

// Read the whole value of a sysctl() name with count parts, which may grow
// meanwhile. Returns it, to be freed, with its bytes in *size, or 0 with
// errno set.
void *process_sysctl_read(int *name, unsigned count, size_t *size);

// Replace info->name, which the kernel cut short, with the file name in path,
// the executable's.
void process_name_complete(struct process_info *info, const char *path);

#endif
