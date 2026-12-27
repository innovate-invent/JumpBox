// The parts used here of FreeBSD's process records, as a 64-bit kernel gives
// them (sys/sys/user.h, the same from 13.0 to 15.2).
// tests/process-freebsd-layout.c compares them with the system's own header.
#ifndef JUMPBOX_PROCESS_FREEBSD_H
#define JUMPBOX_PROCESS_FREEBSD_H

#include <stddef.h>
#include <stdint.h>

// ki_comm holds this many bytes of a name, and a NUL.
#define PROCESS_FREEBSD_COMM_LEN 19

struct process_freebsd_timeval {
  int64_t s, us;
};

// struct kinfo_proc.
struct process_freebsd_kinfo {
  int32_t structsize;         // ki_structsize
  char pad1[68];
  int32_t pid, ppid;          // ki_pid, ki_ppid
  char pad2[88];
  uint32_t uid;               // ki_uid, the effective user
  char pad3[84];
  uint64_t size;              // ki_size, bytes
  int64_t rssize;             // ki_rssize, pages
  char pad4[64];
  struct process_freebsd_timeval start;       // ki_start
  char pad5[36];
  char stat;                  // ki_stat
  int8_t nice;                // ki_nice
  char pad6[57];
  char comm[PROCESS_FREEBSD_COMM_LEN+1];      // ki_comm
  char pad7[129];
  int32_t numthreads;         // ki_numthreads
  char pad8[8];
  struct process_freebsd_timeval utime, stime;        // ki_rusage
  char pad9[448];
};

// struct kinfo_file, up to the end of its path.
struct process_freebsd_file {
  char pad[368];
  char path[1024];            // kf_path
};

#endif
