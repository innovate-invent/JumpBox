// Process listing for systems without /proc: Windows through a Toolhelp
// snapshot. macOS and the BSDs are still to come and refuse with ENOSYS.
#include <cosmo.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libc/nt/accounting.h"
#include "libc/nt/dll.h"
#include "libc/nt/enum/accessmask.h"
#include "libc/nt/enum/processaccess.h"
#include "libc/nt/enum/th32cs.h"
#include "libc/nt/enum/tokeninformationclass.h"
#include "libc/nt/files.h"
#include "libc/nt/nt/process.h"
#include "libc/nt/process.h"
#include "libc/nt/runtime.h"
#include "libc/nt/struct/filetime.h"
#include "libc/nt/struct/processentry32.h"
#include "libc/nt/struct/processmemorycounters.h"

#include "process.h"

// Windows FILETIME: 100 ns since 1601; the epoch is this many of them in.
#define PROCESS_NT_EPOCH 116444736000000000ll
// 100 ns intervals in a millisecond and in a second.
#define PROCESS_NT_PER_MS 10000ll
#define PROCESS_NT_PER_S 10000000ll
// NtQueryInformationProcess() class for the command line (Windows 8.1+).
#define PROCESS_NT_COMMAND_LINE 60
// NTSTATUS for a buffer too small.
#define PROCESS_NT_LENGTH_MISMATCH 0xc0000004u

// What ProcessCommandLineInformation returns: a UNICODE_STRING whose
// buffer follows it.
struct process_nt_unicode_string {
  uint16_t length, maximum_length;
  char16_t *buffer;
};

// TOKEN_USER: a SID_AND_ATTRIBUTES.
struct process_nt_token_user {
  void *sid;
  uint32_t attributes;
};

// Neither is among Cosmopolitan's imports; both are in advapi32.
typedef int32_t __attribute__((__ms_abi__)) (*process_token_information_fn)(
  int64_t, int, void *, uint32_t, uint32_t *);
typedef int32_t __attribute__((__ms_abi__)) (*process_lookup_sid_fn)(
  const char16_t *, void *, char16_t *, uint32_t *, char16_t *, uint32_t *,
  int *);

static long long process_nt_ms(struct NtFileTime t)
{
  return ((long long)t.dwHighDateTime<<32 | t.dwLowDateTime)/PROCESS_NT_PER_MS;
}

// Nice from the base priority of a process's priority class: idle 4,
// below normal 6, normal 8, above normal 10, high 13, realtime 24.
static int process_nt_nice(int base)
{
  if (base <= 4) return 19;
  if (base <= 6) return 10;
  if (base <= 8) return 0;
  if (base <= 10) return -5;
  if (base <= 13) return -10;
  return -20;
}

// Split a Windows command line after its program, by the C runtime's rule
// for argv[0]: quoted up to the next quote, otherwise up to the first space
// or tab. ps shows NAME from what precedes the first NUL.
static void process_nt_split_program(char *s, size_t len)
{
  size_t i = 0;

  if (len && *s == '"') {
    for (i = 1; i < len && s[i] != '"'; i++);
    if (i < len) i++;
  } else for (; i < len && s[i] != ' ' && s[i] != '\t'; i++);
  if (i < len) s[i] = 0;
}

static void process_nt_cmdline(int64_t h, struct process_info *info)
{
  uint32_t size = 0;
  struct process_nt_unicode_string *u;
  size_t max;

  if (NtQueryInformationProcess(h, PROCESS_NT_COMMAND_LINE, 0, 0, &size)
      != PROCESS_NT_LENGTH_MISMATCH || !size) return;
  // Room for a NUL after the string, which may end the buffer.
  if (!(u = malloc(size+sizeof(char16_t)))) return;
  if (!NtQueryInformationProcess(h, PROCESS_NT_COMMAND_LINE, u, size, &size)
      && u->buffer) {
    // UTF-8 takes at most 3 bytes for each UTF-16 unit.
    max = u->length/2*3+1;
    if ((info->cmdline = malloc(max))) {
      u->buffer[u->length/2] = 0;
      info->cmdline_len = tprecode16to8(info->cmdline, max, u->buffer).ax;
      process_nt_split_program(info->cmdline, info->cmdline_len);
    }
  }
  free(u);
}

// The owner's name, and a uid made from it as Cosmopolitan makes the
// current user's (sys_getuid_nt() in libc/calls/getuid-nt.c, 4.0.2: FNV-1
// of the first size/2 bytes of the name, where size counts the terminating
// NUL, masked to 15 bits and never 0), so the current user's processes get
// getuid() and others a number of their own.
static void process_nt_owner(int64_t h, struct process_info *info)
{
  static process_token_information_fn get_token_information;
  static process_lookup_sid_fn lookup_account_sid;
  char buf[256], *p;
  char16_t name[PROCESS_USER_MAX], domain[256];
  uint32_t size, name_len = PROCESS_USER_MAX, domain_len = 256;
  int64_t token, advapi32;
  int use;

  if (!get_token_information) {
    if (!(advapi32 = LoadLibraryA("advapi32.dll"))) return;
    get_token_information = GetProcAddress(advapi32, "GetTokenInformation");
    lookup_account_sid = GetProcAddress(advapi32, "LookupAccountSidW");
    if (!get_token_information || !lookup_account_sid) return;
  }
  if (!OpenProcessToken(h, kNtTokenQuery, &token)) return;
  if (get_token_information(token, kNtTokenUser, buf, sizeof(buf), &size)
      && lookup_account_sid(0, ((struct process_nt_token_user *)buf)->sid,
           name, &name_len, domain, &domain_len, &use)) {
    tprecode16to8(info->user, sizeof(info->user), name);
    info->uid = __fnv(name, (name_len+1)>>1) & 32767;
    if (!info->uid) info->uid = 1;
    // Account names don't differ by case alone.
    if ((p = getlogin()) && !strcasecmp(p, info->user)) info->uid = getuid();
  }
  CloseHandle(token);
}

static int process_list_windows(
  int (*callback)(struct process_info *info, void *arg), void *arg)
{
  struct NtProcessEntry32 pe = {.dwSize = sizeof(pe)};
  struct NtProcessMemoryCountersEx mem;
  struct NtFileTime created, exited, kernel, user;
  struct process_info info;
  int64_t snapshot, h;
  int rc = 0;

  if ((snapshot = CreateToolhelp32Snapshot(kNtTh32csSnapprocess, 0)) == -1) {
    errno = EPERM;
    return -1;
  }
  for (int ok = Process32First(snapshot, &pe); ok && !rc;
       ok = Process32Next(snapshot, &pe)) {
    memset(&info, 0, sizeof(info));
    info.pid = pe.th32ProcessID;
    // An owner that can't be read (system processes) isn't root's.
    info.uid = -1;
    strcpy(info.user, "?");
    info.ppid = pe.th32ParentProcessID;
    info.threads = pe.cntThreads;
    info.nice = process_nt_nice(pe.cPriClassBase);
    // Windows keeps no run state that a snapshot can see.
    info.state = '?';
    tprecode16to8(info.name, sizeof(info.name), pe.szExeFile);
    // System processes refuse even limited queries; list them anyway.
    if ((h = OpenProcess(kNtProcessQueryLimitedInformation, 0, info.pid))) {
      if (GetProcessTimes(h, &created, &exited, &kernel, &user)) {
        info.start = (((long long)created.dwHighDateTime<<32
          | created.dwLowDateTime)-PROCESS_NT_EPOCH)/PROCESS_NT_PER_S;
        info.utime = process_nt_ms(user);
        info.stime = process_nt_ms(kernel);
      }
      mem.cb = sizeof(mem);
      if (GetProcessMemoryInfo(h, &mem, sizeof(mem))) {
        info.rss = mem.WorkingSetSize;
        info.vsize = mem.PrivateUsage;
      }
      process_nt_cmdline(h, &info);
      process_nt_owner(h, &info);
      CloseHandle(h);
    }
    rc = callback(&info, arg);
    free(info.cmdline);
  }
  CloseHandle(snapshot);

  return 0;
}

int process_list(int (*callback)(struct process_info *info, void *arg),
  void *arg)
{
  if (IsWindows()) return process_list_windows(callback, arg);
  errno = ENOSYS;

  return -1;
}

int process_cwd(pid_t pid, char *buf, size_t size)
{
  (void)pid, (void)buf, (void)size;
  // Windows keeps another process's directory only in that process's
  // memory; elsewhere there's no backend yet.
  errno = IsWindows() ? ENOTSUP : ENOSYS;

  return -1;
}
