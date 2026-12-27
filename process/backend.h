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

#endif
