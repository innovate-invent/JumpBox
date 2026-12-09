/* scp.c - Copy files over SSH, as Dropbear's scp
 *
 * Copyright 2026 The JumpBox authors
 *
 * No standard

USE_SCP(NEWTOY(scp, 0, TOYFLAG_USR|TOYFLAG_BIN))

config SCP
  bool "scp"
  default y
  help
    usage: scp [-pqrv] [-P PORT] [-i IDENTITY] [-S PROGRAM] SOURCE... TARGET

    Dropbear's scp. An agent session runs it to send and receive files
    when the operator uses scp (OpenSSH needs "scp -O"). Copying from this
    machine to another needs an SSH client, named with -S.
*/

#define FOR_scp
#include "toys.h"

#if JUMPBOX_DROPBEAR
// Dropbear's scp_main(), renamed by scripts/build-dropbear.sh so that it
// doesn't clash with this command's function.
int dropbear_scp_main(int argc, char **argv);

void scp_main(void)
{
  int argc = 0;

  while (toys.argv[argc]) argc++;
  toys.exitval = dropbear_scp_main(argc, toys.argv);
}
#else
void scp_main(void)
{
  error_exit("built without Dropbear (DROPBEAR=0)");
}
#endif
