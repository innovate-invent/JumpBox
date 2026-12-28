// Compares the answers of netlink/answer.c with the kernel's, on Linux, and
// checks its errors. Prints a line for each check, as the other tests do.
#include <arpa/inet.h>
#include <errno.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend.h"
#include "netlink.h"

// Bytes for one receive: small enough that a listing takes several.
#define BUFFER_SIZE 8192
#define TEXT_SIZE 65536

struct request {
  struct nlmsghdr header;
  union {
    struct ifinfomsg link;
    struct rtgenmsg any;
  } body;
};

struct text {
  char bytes[TEXT_SIZE];
  size_t len;
};

static int failures;

static void check(const char *name, int ok)
{
  printf("%s %s\n", ok ? "ok" : "FAIL", name);
  if (!ok) failures++;
}

static void text_add(struct text *text, const char *format, ...)
{
  va_list args;

  va_start(args, format);
  text->len += vsnprintf(text->bytes+text->len, TEXT_SIZE-text->len, format,
    args);
  va_end(args);
}

static void text_add_bytes(struct text *text, const char *name,
  struct rtattr *attribute)
{
  unsigned char *bytes = RTA_DATA(attribute);

  text_add(text, " %s=", name);
  for (int i = 0; i < RTA_PAYLOAD(attribute); i++)
    text_add(text, "%02x", bytes[i]);
}

static void message_describe(struct text *text, struct nlmsghdr *message)
{
  struct rtattr *found[64] = {0}, *attribute;
  int link = message->nlmsg_type == RTM_NEWLINK, len;

  if (link) {
    attribute = IFLA_RTA(NLMSG_DATA(message));
    len = IFLA_PAYLOAD(message);
  } else {
    attribute = IFA_RTA(NLMSG_DATA(message));
    len = IFA_PAYLOAD(message);
  }
  for (; RTA_OK(attribute, len); attribute = RTA_NEXT(attribute, len))
    if (attribute->rta_type < 64) found[attribute->rta_type] = attribute;

  if (link) {
    struct ifinfomsg *info = NLMSG_DATA(message);
    struct rtnl_link_stats64 stats;

    memcpy(&stats, RTA_DATA(found[IFLA_STATS64]), sizeof(stats));
    text_add(text, "link %d type=%d flags=%x name=%s mtu=%u state=%d",
      info->ifi_index, info->ifi_type, info->ifi_flags,
      (char *)RTA_DATA(found[IFLA_IFNAME]),
      *(unsigned *)RTA_DATA(found[IFLA_MTU]),
      *(unsigned char *)RTA_DATA(found[IFLA_OPERSTATE]));
    if (found[IFLA_ADDRESS]) text_add_bytes(text, "address", found[IFLA_ADDRESS]);
    if (found[IFLA_IFALIAS])
      text_add(text, " alias=%s", (char *)RTA_DATA(found[IFLA_IFALIAS]));
    text_add(text, " rx=%lu/%lu tx=%lu/%lu\n", stats.rx_bytes,
      stats.rx_packets, stats.tx_bytes, stats.tx_packets);
  } else {
    struct ifaddrmsg *info = NLMSG_DATA(message);

    text_add(text, "address on %d family=%d/%d scope=%d", info->ifa_index,
      info->ifa_family, info->ifa_prefixlen, info->ifa_scope);

    // The kernel leaves IFA_LOCAL out where it is the same.
    if (!found[IFA_LOCAL]) found[IFA_LOCAL] = found[IFA_ADDRESS];
    text_add_bytes(text, "address", found[IFA_ADDRESS]);
    text_add_bytes(text, "local", found[IFA_LOCAL]);
    if (found[IFA_BROADCAST])
      text_add_bytes(text, "broadcast", found[IFA_BROADCAST]);
    if (found[IFA_LABEL])
      text_add(text, " label=%s", (char *)RTA_DATA(found[IFA_LABEL]));
    text_add(text, "\n");
  }
}

// Send one request, and describe the answers in text. Returns the errno of
// an NLMSG_ERROR message, 0 for an acknowledgement or the end of a listing,
// or -1 if receiving fails.
static int request_send(struct netlink *nl, struct netlink_answers *answers,
  int type, int flags, int index, struct text *text)
{
  struct request request = {
    .header.nlmsg_len = NLMSG_LENGTH(sizeof(request.body.link)),
    .header.nlmsg_type = type,
    .header.nlmsg_flags = NLM_F_REQUEST|flags,
    .header.nlmsg_seq = 7,
    .body.link.ifi_index = index,
  };
  char buffer[BUFFER_SIZE];

  text->len = 0;
  *text->bytes = 0;
  if (nl) {
    if (netlink_send(nl, &request, request.header.nlmsg_len) < 0) return -1;
  } else if (netlink_answer(answers, &request, request.header.nlmsg_len))
    return -1;

  for (;;) {
    struct nlmsghdr *message = (void *)buffer;
    int len;

    if (nl) len = netlink_recv(nl, buffer, sizeof(buffer));
    else {
      // netlink_recv() splits our own answers; here they are read whole.
      message = (void *)answers->messages;
      len = answers->size;
      answers->size = 0;
    }
    if (len <= 0) return -1;

    for (; NLMSG_OK(message, len); message = NLMSG_NEXT(message, len)) {
      if (message->nlmsg_seq != 7) return -1;
      if (message->nlmsg_type == NLMSG_DONE) return 0;
      if (message->nlmsg_type == NLMSG_ERROR)
        return -((struct nlmsgerr *)NLMSG_DATA(message))->error;
      message_describe(text, message);
    }
  }
}

static void compare(const char *name, struct netlink *kernel, int type,
  int flags, int index)
{
  static struct text theirs, ours;
  struct netlink_answers answers = {0};
  int result_theirs = request_send(kernel, 0, type, flags, index, &theirs);
  int result_ours = request_send(0, &answers, type, flags, index, &ours);
  int same = result_theirs == result_ours
    && !strcmp(theirs.bytes, ours.bytes);

  check(name, same);
  if (!same) printf("--- the kernel's: %d\n%s--- ours: %d\n%s", result_theirs,
    theirs.bytes, result_ours, ours.bytes);
  free(answers.messages);
}

int main(void)
{
  static struct text text;
  struct netlink *kernel = netlink_open();
  struct netlink_answers answers = {0};
  struct nlmsghdr alone = {.nlmsg_len = sizeof(alone)};

  if (!kernel) {
    perror("netlink");

    return 1;
  }
  compare("links", kernel, RTM_GETLINK, NLM_F_DUMP, 0);
  compare("addresses", kernel, RTM_GETADDR, NLM_F_DUMP, 0);
  compare("one-link", kernel, RTM_GETLINK, NLM_F_ACK, 1);
  compare("missing-link", kernel, RTM_GETLINK, NLM_F_ACK, 999999);

  check("unsupported", request_send(0, &answers, RTM_GETROUTE, NLM_F_DUMP, 0,
    &text) == EOPNOTSUPP);
  errno = 0;
  check("too-short", netlink_answer(&answers, &alone, sizeof(alone)) == -1
    && errno == EINVAL);

  netlink_close(kernel);
  free(answers.messages);
  printf("%d failed\n", failures);

  return !!failures;
}
