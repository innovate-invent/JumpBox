/* run.c - Run a program or a command line the same way on every system
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_RUN(NEWTOY(run, "^c:", TOYFLAG_USR|TOYFLAG_BIN))

config RUN
  bool "run"
  default y
  help
    usage: run [-c LINE | PROGRAM [ARG...]]

    Run a program directly, or a command line with the system's command
    interpreter, wait for it and exit with its exit status. With neither,
    start the interpreter to read commands from standard input: /bin/sh, or
    on Windows %ComSpec% /d.

    -c	Run LINE with /bin/sh -c, or on Windows with %ComSpec% /d /s /c,
    	which gets LINE unchanged

    The binary run as "jumpbox -c LINE" runs "run -c LINE", and run by a name
    starting with "-" and no arguments, as a login shell is, runs "run", so
    it can serve as a shell.
*/

#define FOR_run
// Cosmopolitan's own functions, such as tprecode8to16(), need this before
// its headers.
#define _COSMO_SOURCE
#include "toys.h"
#include <cosmo.h>
#include "libc/nt/accounting.h"
#include "libc/nt/enum/startf.h"
#include "libc/nt/files.h"
#include "libc/nt/process.h"
#include "libc/nt/runtime.h"
#include "libc/nt/struct/processinformation.h"
#include "libc/nt/struct/startupinfo.h"
#include "libc/nt/synchronization.h"
#include <stdbool.h>
#include "libc/runtime/internal.h"

// This process's arguments as Cosmopolitan decoded them, declared in its
// libc/runtime/runtime.h, which the toybox build includes before
// _COSMO_SOURCE takes effect.
extern char **__argv;

GLOBALS(
  char *c;
)

// Wait for no time limit (WaitForSingleObject()).
#define RUN_WAIT_FOREVER -1u

// ARG as Windows gave it, if it is one of this process's arguments.
// Cosmopolitan rewrites an argument that starts with a drive path, C:\x
// becoming /C/x with every backslash a slash (WinMain() in
// libc/runtime/winmain.greg.c), which can't be undone and would change a
// command line starting with a program's path. So the command line is
// parsed again as Cosmopolitan parses it, with GetDosArgv() from its
// libc/runtime/internal.h, without the rewrite. Assumes it still splits the
// command line into __argv.
static char *windows_original_arg(char *arg)
{
  char16_t *cmdline = GetCommandLine();
  char *buf, **argv, *s = 0;
  size_t n = 0;
  int i, argc;

  for (i = 0; __argv[i] && __argv[i] != arg; i++);
  if (!__argv[i]) return arg;
  while (cmdline[n]) n++;
  // Each UTF-16 unit takes at most 3 bytes of UTF-8, and each argument a NUL.
  buf = xmalloc(3*n+n+2);
  argv = xmalloc((n+2)*sizeof(*argv));
  argc = GetDosArgv(cmdline, buf, 3*n+n+2, argv, n+2);
  if (i<argc) s = xstrdup(argv[i]);
  free(argv);
  free(buf);

  return s ? s : arg;
}

// Run %ComSpec% on Windows with ARGS after its name and return its exit
// status. The command line is built here, not by execve(), whose C runtime
// quoting (an embedded " becomes """, mkntcmdline() in Cosmopolitan's
// libc/calls/mkntcmdline.c) cmd.exe doesn't read. The child gets this
// process's standard handles as Windows gave them at start: Cosmopolitan
// doesn't update them when descriptors 0 to 2 are replaced (dup2()), so a
// caller that redirects them in-process isn't seen.
static int run_comspec_windows(char *args)
{
  char16_t comspec16[PATH_MAX], *cmdline16;
  char comspec[PATH_MAX*3], *cmdline;
  struct NtStartupInfo si = {.cb = sizeof(si),
    .dwFlags = kNtStartfUsestdhandles};
  struct NtProcessInformation pi;
  uint32_t n = GetEnvironmentVariable(u"ComSpec", comspec16,
    ARRAY_LEN(comspec16)), code;
  size_t len;
  int i;

  if (n && n < ARRAY_LEN(comspec16)) tprecode16to8(comspec, sizeof(comspec),
    comspec16);
  else strcpy(comspec, "cmd.exe");
  cmdline = xmprintf("\"%s\" %s", comspec, args);
  // A UTF-16 string has no more units than its UTF-8 form has bytes.
  len = strlen(cmdline)+1;
  cmdline16 = xmalloc(len*sizeof(*cmdline16));
  tprecode8to16(cmdline16, len, cmdline);

  // Standard input, output and error, made inheritable for the child.
  for (i = 0; i<3; i++)
    if (!DuplicateHandle(GetCurrentProcess(), GetStdHandle(kNtStdInputHandle-i),
        GetCurrentProcess(), &si.stdiofds[i], 0, 1, kNtDuplicateSameAccess))
      si.stdiofds[i] = 0;

  if (!CreateProcess(0, cmdline16, 0, 0, 1, 0, 0, 0, &si, &pi))
    error_exit("can't run %s", comspec);
  WaitForSingleObject(pi.hProcess, RUN_WAIT_FOREVER);
  if (!GetExitCodeProcess(pi.hProcess, &code)) code = 127;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  for (i = 0; i<3; i++) if (si.stdiofds[i]) CloseHandle(si.stdiofds[i]);
  free(cmdline16);
  free(cmdline);

  return code;
}

// Run LINE with the system's command interpreter, passing it unchanged, and
// return its exit status.
int run_command_line(char *line)
{
  char *argv[] = {"/bin/sh", "-c", line, 0}, *args;
  int rc;

  if (!IsWindows()) return xrun(argv);
  // With /s, cmd.exe removes only the first and last quote, so LINE between
  // them reaches it unchanged; /d skips its AutoRun commands.
  args = xmprintf("/d /s /c \"%s\"", line);
  rc = run_comspec_windows(args);
  free(args);

  return rc;
}

// Start the system's command interpreter reading commands from standard
// input, and return its exit status.
static int run_interpreter(void)
{
  char *argv[] = {"/bin/sh", 0};

  if (IsWindows()) return run_comspec_windows("/d");

  return xrun(argv);
}

// Run a program with these arguments, searching PATH, and return its exit
// status.
int run_argv(char **argv)
{
  return xrun(argv);
}

void run_main(void)
{
  if (TT.c) {
    if (*toys.optargs) help_exit("-c takes no PROGRAM");
    toys.exitval = run_command_line(IsWindows() ? windows_original_arg(TT.c)
      : TT.c);
  } else if (!*toys.optargs) toys.exitval = run_interpreter();
  else toys.exitval = run_argv(toys.optargs);
}
