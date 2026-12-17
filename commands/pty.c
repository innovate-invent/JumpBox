/* pty.c - Run a program in a new pseudoterminal
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_PTY(NEWTOY(pty, "^<1a:s:r#<0", TOYFLAG_USR|TOYFLAG_BIN))

config PTY
  bool "pty"
  default y
  help
    usage: pty [-a NAME] [-s COLSxROWS] [-r FD] PROGRAM [ARG...]

    Run PROGRAM in a new pseudoterminal, pass standard input to it and its
    output to standard output, and exit with its exit status. For Windows,
    whose pseudoconsole a program can't open as a device: an SSH server on
    other systems gives sessions a terminal itself.

    -a	Give PROGRAM NAME as its argv[0], as a login shell's "-sh"
    -s	Terminal size (default 80x24)
    -r	Read size changes from FD, one "COLS ROWS" line each
*/

#define FOR_pty
// Cosmopolitan's own functions, such as mkntcmdline(), need this before its
// headers.
#define _COSMO_SOURCE
#include "toys.h"
#include <cosmo.h>
#include <pthread.h>
#include "libc/nt/accounting.h"
#include "libc/nt/console.h"
#include "libc/nt/enum/processcreationflags.h"
#include "libc/nt/enum/startf.h"
#include "libc/nt/ipc.h"
#include "libc/nt/process.h"
#include "libc/nt/runtime.h"
#include "libc/nt/startupinfo.h"
#include "libc/nt/struct/processinformation.h"
#include "libc/nt/struct/startupinfoex.h"
#include "libc/nt/synchronization.h"
#include "libc/proc/ntspawn.h"

// Cosmopolitan's PATH search, as execvp() finds a program, suffix included,
// declared in its libc/calls/calls.h for _COSMO_SOURCE, which the toybox
// build includes before that takes effect, under the name it gives it there
// (#define commandv __commandv).
char *__commandv(const char *, char *, size_t);

GLOBALS(
  long r;
  char *s;
  char *a;
)

#define PTY_COLS 80
#define PTY_ROWS 24
// Bytes copied at a time between the pseudoconsole and standard streams.
#define PTY_BUF 4096
// Longest Windows command line and environment block, in UTF-16 units
// (CreateProcess(), and Cosmopolitan's mkntcmdline() and mkntenvblock()).
#define PTY_CMDLINE_MAX 32767
#define PTY_ENV_MAX 32767
// PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, ProcThreadAttributeValue(22, FALSE,
// TRUE, FALSE) in Windows' processthreadsapi.h.
#define PTY_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
// Wait for no time limit (WaitForSingleObject()).
#define PTY_WAIT_FOREVER -1u

// Parse "COLSxROWS" or "COLS ROWS" into a Windows console size.
static int pty_parse_size(char *s, struct NtCoord *size)
{
  long cols, rows;
  char *end;

  cols = strtol(s, &end, 10);
  if (end == s || (*end != 'x' && *end != ' ')) return 0;
  rows = strtol(s = end+1, &end, 10);
  if (end == s || cols < 1 || rows < 1 || cols > SHRT_MAX || rows > SHRT_MAX)
    return 0;
  size->X = cols;
  size->Y = rows;

  return 1;
}

// Pass standard input to the pseudoconsole's input. At its end the
// pseudoconsole's input stays open, as a terminal's does, until the program
// exits.
static void *pty_copy_input(void *arg)
{
  int64_t h = (intptr_t)arg;
  char buf[PTY_BUF];
  uint32_t done;
  ssize_t n, i;

  while ((n = read(0, buf, sizeof(buf))) > 0)
    for (i = 0; i < n; i += done)
      if (!WriteFile(h, buf+i, n-i, &done, 0)) return 0;

  return 0;
}

// Apply each "COLS ROWS" line read from descriptor TT.r to the pseudoconsole.
static void *pty_read_sizes(void *arg)
{
  int64_t console = (intptr_t)arg;
  char line[64];
  struct NtCoord size;
  size_t len = 0;
  ssize_t n;
  char *nl;

  while ((n = read(TT.r, line+len, sizeof(line)-1-len)) > 0) {
    len += n;
    line[len] = 0;
    while ((nl = strchr(line, '\n'))) {
      *nl = 0;
      if (pty_parse_size(line, &size)) ResizePseudoConsole(console, size);
      len -= nl+1-line;
      memmove(line, nl+1, len+1);
    }
    // A line too long to be a size is dropped.
    if (len == sizeof(line)-1) len = 0;
  }

  return 0;
}

// Pass the pseudoconsole's output to standard output until it ends, when
// the pseudoconsole is closed.
static void *pty_copy_output(void *arg)
{
  int64_t h = (intptr_t)arg;
  char buf[PTY_BUF];
  uint32_t got;

  while (ReadFile(h, buf, sizeof(buf), &got, 0) && got)
    if (writeall(1, buf, got) != got) break;

  return 0;
}

// Variables Cosmopolitan's execve() gives a child (libc/proc/execve-nt.c):
// its descriptors' handles, parent, and signal state, which another
// Cosmopolitan program started from here would take as its own, its output
// then going to handles only valid in this process.
static int pty_is_cosmo_private(char *var)
{
  return strstart(&var, "_COSMO_") || strstart(&var, "_SIGS=")
    || strstart(&var, "_MASK=") || strstart(&var, "_IGNS=");
}

// This process's environment as a Windows environment block, without
// Cosmopolitan's private variables, converted as Cosmopolitan's execve()
// does (mkntenvblock(), which also gives paths such as PATH in Windows form).
static char16_t *pty_environment(void)
{
  char **env, *buf = xmalloc(PTY_ENV_MAX);
  char16_t *block = xmalloc(PTY_ENV_MAX*sizeof(*block));
  int i, n;

  for (n = 0; environ[n]; n++);
  env = xmalloc((n+1)*sizeof(*env));
  for (i = n = 0; environ[i]; i++)
    if (!pty_is_cosmo_private(environ[i])) env[n++] = environ[i];
  env[n] = 0;
  if (mkntenvblock(block, env, 0, buf)) error_exit("environment too large");
  free(env);
  free(buf);

  return block;
}

// PATH in Windows' form, in place: Cosmopolitan's /c/dir is c:\dir. (Its
// mungentpath() is for PATH lists, and would turn the colon of c:/dir into
// a separator.)
static void pty_windows_path(char *path)
{
  if (path[0] == '/' && isalpha(path[1]) && path[2] == '/') {
    path[0] = path[1];
    path[1] = ':';
  }
  for (; *path; path++) if (*path == '/') *path = '\\';
}

// The program file to run for ARGV[0], in UTF-16, when -a gives it another
// argv[0]: Windows then can't find it from the command line.
static char16_t *pty_program_file(char *name)
{
  char path[PATH_MAX];
  char16_t *path16 = xmalloc(sizeof(path)*sizeof(*path16));

  if (!__commandv(name, path, sizeof(path))) perror_exit("%s", name);
  pty_windows_path(path);
  tprecode8to16(path16, sizeof(path), path);

  return path16;
}

static void pty_windows(char **argv, struct NtCoord size)
{
  int64_t in_read, in_write, out_read, out_write, console;
  struct NtStartupInfoEx si = {.StartupInfo = {.cb = sizeof(si),
    .dwFlags = kNtStartfUsestdhandles}};
  struct NtProcessInformation pi;
  char16_t *cmdline = xmalloc(PTY_CMDLINE_MAX*sizeof(*cmdline)), *program = 0;
  pthread_t input, output, sizes;
  size_t attrsize = 0;
  uint32_t code;
  long rc;

  if (!CreatePipe(&in_read, &in_write, 0, 0)
      || !CreatePipe(&out_read, &out_write, 0, 0))
    error_exit("can't make pipes");
  if ((rc = CreatePseudoConsole(size, in_read, out_write, 0, &console)))
    error_exit("can't make a pseudoconsole: %#lx", rc);

  // The program gets the pseudoconsole as its console and its standard
  // handles from it. dwFlags names null standard handles: without it,
  // Windows gives a console program this process's own, and the program
  // read the session's input from under the input thread, a byte after each
  // of its reads.
  InitializeProcThreadAttributeList(0, 1, 0, &attrsize);
  si.lpAttributeList = xzalloc(attrsize);
  if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attrsize)
      || !UpdateProcThreadAttribute(si.lpAttributeList, 0,
        PTY_ATTRIBUTE_PSEUDOCONSOLE, (void *)console, sizeof(console), 0, 0))
    error_exit("can't attach the pseudoconsole");
  if (TT.a) {
    program = pty_program_file(*argv);
    *argv = TT.a;
  }
  if (mkntcmdline(cmdline, argv, PTY_CMDLINE_MAX) >= PTY_CMDLINE_MAX)
    error_exit("command line too long");
  if (!CreateProcess(program, cmdline, 0, 0, 0,
      kNtExtendedStartupinfoPresent|kNtCreateUnicodeEnvironment,
      pty_environment(), 0, &si.StartupInfo, &pi))
    error_exit("can't run %s", *argv);
  // The pseudoconsole holds its own ends of the pipes.
  CloseHandle(in_read);
  CloseHandle(out_write);

  pthread_create(&input, 0, pty_copy_input, (void *)(intptr_t)in_write);
  pthread_detach(input);
  if (FLAG(r)) {
    pthread_create(&sizes, 0, pty_read_sizes, (void *)(intptr_t)console);
    pthread_detach(sizes);
  }
  pthread_create(&output, 0, pty_copy_output, (void *)(intptr_t)out_read);

  WaitForSingleObject(pi.hProcess, PTY_WAIT_FOREVER);
  if (!GetExitCodeProcess(pi.hProcess, &code)) code = 127;
  // Closing the pseudoconsole flushes its last output and ends the output
  // pipe, which the output thread reads meanwhile: ClosePseudoConsole()
  // can wait for that.
  ClosePseudoConsole(console);
  pthread_join(output, 0);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  DeleteProcThreadAttributeList(si.lpAttributeList);

  toys.exitval = code;
}

void pty_main(void)
{
  struct NtCoord size = {.X = PTY_COLS, .Y = PTY_ROWS};

  if (TT.s && !pty_parse_size(TT.s, &size)) error_exit("bad size '%s'", TT.s);
  if (!IsWindows())
    error_exit("needs Windows' pseudoconsole; other systems' SSH servers "
      "give sessions a terminal");
  pty_windows(toys.optargs, size);
}
