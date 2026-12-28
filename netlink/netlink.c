// Choosing between the kernel's netlink and our own answers.
#include <cosmo.h>
#include <errno.h>
#include <linux/if_arp.h>
#include <linux/rtnetlink.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "backend.h"
#include "netlink.h"

struct netlink {
  int fd;                     // the kernel's socket, or -1 to answer here
  struct netlink_answers answers;
};

struct netlink *netlink_open(void)
{
  struct netlink *nl;

  if (IsOpenbsd() || IsNetbsd()) {
    errno = ENOSYS;

    return 0;
  }

  if (!(nl = calloc(1, sizeof(*nl)))) return 0;
  nl->fd = -1;
  if (IsLinux() || IsFreebsd()) {
    nl->fd = socket(AF_NETLINK, SOCK_RAW|SOCK_CLOEXEC, NETLINK_ROUTE);
    if (nl->fd == -1) {
      free(nl);

      return 0;
    }
  }

  return nl;
}

void netlink_close(struct netlink *nl)
{
  if (nl->fd != -1) close(nl->fd);
  free(nl->answers.messages);
  free(nl);
}

// FreeBSD (15.2, sys/netlink/route/{iface,rt}.c) gives interfaces their IANA
// type where Linux has an ARPHRD_ number, and the main routing table its own
// number, 0. Change both to Linux's.
static void messages_from_freebsd(void *messages, int size)
{
  struct nlmsghdr *message = messages;

  for (; NLMSG_OK(message, size); message = NLMSG_NEXT(message, size)) {
    if (message->nlmsg_type == RTM_NEWLINK) {
      struct ifinfomsg *info = NLMSG_DATA(message);

      switch (info->ifi_type) {
        case 6: // ethernetCsmacd
        case 209: // bridge
          info->ifi_type = ARPHRD_ETHER;
          break;
        case 23: // ppp
          info->ifi_type = ARPHRD_PPP;
          break;
        case 24: // softwareLoopback
          info->ifi_type = ARPHRD_LOOPBACK;
          break;
        case 131: // tunnel
        case 240: // FreeBSD's own number for gif
          info->ifi_type = ARPHRD_TUNNEL;
          break;
        default:
          info->ifi_type = ARPHRD_VOID;
      }
    } else if (message->nlmsg_type == RTM_NEWROUTE) {
      struct rtmsg *route = NLMSG_DATA(message);

      struct rtattr *attribute = RTM_RTA(route);
      int left = RTM_PAYLOAD(message);

      if (!route->rtm_table) route->rtm_table = RT_TABLE_MAIN;
      // The number is also in an attribute, which counts where there is one.
      for (; RTA_OK(attribute, left); attribute = RTA_NEXT(attribute, left)) {
        uint32_t *table = RTA_DATA(attribute);

        if (attribute->rta_type == RTA_TABLE && !*table)
          *table = RT_TABLE_MAIN;
      }
    }
  }
}

ssize_t netlink_send(struct netlink *nl, const void *request, size_t size)
{
  if (nl->fd != -1) return send(nl->fd, request, size, 0);

  return netlink_answer(&nl->answers, request, size) ? -1 : size;
}

ssize_t netlink_recv(struct netlink *nl, void *buf, size_t size)
{
  struct netlink_answers *answers = &nl->answers;
  const char *start = answers->messages+answers->received;
  size_t len = 0, left = answers->size-answers->received;

  if (nl->fd != -1) {
    ssize_t received = recv(nl->fd, buf, size, 0);

    if (IsFreebsd() && received > 0) messages_from_freebsd(buf, received);

    return received;
  }

  // A kernel would wait for a message, which here could never come.
  if (!left) {
    errno = EAGAIN;

    return -1;
  }

  // As many whole messages as fit.
  while (len < left) {
    const struct nlmsghdr *message = (const void *)(start+len);
    size_t next = len+NLMSG_ALIGN(message->nlmsg_len);

    if (next > size) break;
    len = next;
  }
  if (!len) {
    errno = EMSGSIZE;

    return -1;
  }
  memcpy(buf, start, len);
  answers->received += len;
  if (answers->received == answers->size)
    answers->received = answers->size = 0;

  return len;
}
