// Checks how netlink_recv() hands out our own answers. netlink.c is built
// here for a system without a kernel's netlink, which only the sources can
// tell apart: see netlink.sh.
#include <errno.h>
#include <linux/rtnetlink.h>
#include <stdio.h>
#include <string.h>

#include "netlink.h"

static int failures;

static void check(const char *name, int ok)
{
  printf("%s %s\n", ok ? "ok" : "FAIL", name);
  if (!ok) failures++;
}

int main(void)
{
  struct {
    struct nlmsghdr header;
    struct ifinfomsg body;
  } request = {
    .header.nlmsg_len = sizeof(request),
    .header.nlmsg_type = RTM_GETLINK,
    .header.nlmsg_flags = NLM_F_REQUEST|NLM_F_DUMP,
  };
  struct netlink *nl = netlink_open();
  char buffer[512];
  int receives = 0, links = 0, done = 0;

  check("split-open", !!nl);
  errno = 0;
  check("split-nothing-asked", netlink_recv(nl, buffer, sizeof(buffer)) == -1
    && errno == EAGAIN);
  check("split-send", netlink_send(nl, &request, sizeof(request))
    == sizeof(request));
  errno = 0;
  check("split-no-room", netlink_recv(nl, buffer, 8) == -1
    && errno == EMSGSIZE);

  while (!done) {
    struct nlmsghdr *message = (void *)buffer;
    int len = netlink_recv(nl, buffer, sizeof(buffer));

    if (len <= 0) break;
    receives++;
    for (; NLMSG_OK(message, len); message = NLMSG_NEXT(message, len)) {
      if (message->nlmsg_type == RTM_NEWLINK) links++;
      if (message->nlmsg_type == NLMSG_DONE) done = 1;
    }
  }
  check("split-whole-messages", done && links > 2 && receives > 1);
  check("split-asked-again", netlink_send(nl, &request, sizeof(request)) > 0
    && netlink_recv(nl, buffer, sizeof(buffer)) > 0);

  netlink_close(nl);
  printf("%d failed\n", failures);

  return !!failures;
}
