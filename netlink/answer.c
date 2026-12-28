// Answers to netlink requests from what getifaddrs() lists.
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netpacket/packet.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "backend.h"

// Append size zero bytes, rounded up to netlink's alignment. Returns their
// offset, or -1 with errno set.
static ssize_t answers_extend(struct netlink_answers *answers, size_t size)
{
  size_t start = answers->size, end = start+NLMSG_ALIGN(size);

  if (end > answers->capacity) {
    size_t capacity = end*2;
    char *new = realloc(answers->messages, capacity);

    if (!new) return -1;
    answers->messages = new;
    answers->capacity = capacity;
  }
  memset(answers->messages+start, 0, end-start);
  answers->size = end;

  return start;
}

static struct nlmsghdr *message_at(struct netlink_answers *answers,
  ssize_t offset)
{
  return (void *)(answers->messages+offset);
}

// Begin a message with its fixed part. Returns its offset, or -1.
static ssize_t message_begin(struct netlink_answers *answers,
  const struct nlmsghdr *request, int type, int flags, const void *fixed,
  size_t size)
{
  ssize_t offset = answers_extend(answers, NLMSG_LENGTH(size));
  struct nlmsghdr *message;

  if (offset == -1) return -1;
  message = message_at(answers, offset);
  message->nlmsg_len = NLMSG_LENGTH(size);
  message->nlmsg_type = type;
  message->nlmsg_flags = flags;
  message->nlmsg_seq = request->nlmsg_seq;
  // The kernel gives a socket its process's ID as an address if it can.
  message->nlmsg_pid = getpid();
  memcpy(NLMSG_DATA(message), fixed, size);

  return offset;
}

// Add an attribute to the message at offset, the last one.
static int attribute_add(struct netlink_answers *answers, ssize_t offset,
  int type, const void *value, size_t size)
{
  ssize_t start = answers_extend(answers, RTA_LENGTH(size));
  struct rtattr *attribute;

  if (start == -1) return -1;
  attribute = (void *)(answers->messages+start);
  attribute->rta_type = type;
  attribute->rta_len = RTA_LENGTH(size);
  memcpy(RTA_DATA(attribute), value, size);
  message_at(answers, offset)->nlmsg_len = answers->size-offset;

  return 0;
}

static int attribute_add_string(struct netlink_answers *answers,
  ssize_t offset, int type, const char *value)
{
  return attribute_add(answers, offset, type, value, strlen(value)+1);
}

// Report error, a positive errno, or acknowledge the request if it is 0.
static int message_error(struct netlink_answers *answers,
  const struct nlmsghdr *request, int error)
{
  struct nlmsgerr body = {.error = -error, .msg = *request};

  return message_begin(answers, request, NLMSG_ERROR, 0, &body, sizeof(body))
    == -1 ? -1 : 0;
}

static int message_link(struct netlink_answers *answers,
  const struct nlmsghdr *request, int flags, const struct ifaddrs *entry)
{
  const struct sockaddr_ll *address = (const void *)entry->ifa_addr;
  const struct cosmo_ifdata *data = entry->ifa_data;
  struct ifinfomsg info = {
    .ifi_family = AF_UNSPEC,
    .ifi_type = address->sll_hatype,
    .ifi_index = address->sll_ifindex,
    .ifi_flags = entry->ifa_flags,
  };
  struct rtnl_link_stats64 stats = {
    .rx_packets = data->ifd_rx_packets,
    .tx_packets = data->ifd_tx_packets,
    .rx_bytes = data->ifd_rx_bytes,
    .tx_bytes = data->ifd_tx_bytes,
    .rx_errors = data->ifd_rx_errors,
    .tx_errors = data->ifd_tx_errors,
    .rx_dropped = data->ifd_rx_dropped,
    .tx_dropped = data->ifd_tx_dropped,
  };
  // The loopback interface has an all-zero address in Linux's answers.
  unsigned char none[6] = {0};
  int has_address = address->sll_halen;
  ssize_t offset;

  offset = message_begin(answers, request, RTM_NEWLINK, flags, &info,
    sizeof(info));
  if (offset == -1) return -1;
  if (attribute_add_string(answers, offset, IFLA_IFNAME, entry->ifa_name)
    || attribute_add(answers, offset, IFLA_MTU, &data->ifd_mtu,
      sizeof(data->ifd_mtu))
    || attribute_add(answers, offset, IFLA_OPERSTATE, &data->ifd_operstate,
      sizeof(data->ifd_operstate))
    || attribute_add(answers, offset, IFLA_ADDRESS,
      has_address ? address->sll_addr : none,
      has_address ? address->sll_halen : sizeof(none))
    || attribute_add(answers, offset, IFLA_STATS64, &stats, sizeof(stats)))
    return -1;

  // The name was cut short, or differs in its spaces.
  if (strcmp(data->ifd_fullname, entry->ifa_name)
    && attribute_add_string(answers, offset, IFLA_IFALIAS,
      data->ifd_fullname)) return -1;

  return 0;
}

static const void *address_bytes(const struct sockaddr *address, size_t *size)
{
  if (address->sa_family == AF_INET) {
    *size = sizeof(struct in_addr);

    return &((const struct sockaddr_in *)address)->sin_addr;
  }
  *size = sizeof(struct in6_addr);

  return &((const struct sockaddr_in6 *)address)->sin6_addr;
}

static int prefix_length(const struct sockaddr *netmask)
{
  size_t size;
  const unsigned char *bytes = address_bytes(netmask, &size);
  int bits = 0;

  while (bits < size*8 && (bytes[bits/8] & (0x80>>bits%8))) bits++;

  return bits;
}

static int address_scope(const struct sockaddr *address)
{
  size_t size;
  const unsigned char *bytes = address_bytes(address, &size);

  if (address->sa_family == AF_INET) {
    if (bytes[0] == 127) return RT_SCOPE_HOST;
    if (bytes[0] == 169 && bytes[1] == 254) return RT_SCOPE_LINK;
  } else {
    if (!memcmp(bytes, &in6addr_loopback, size)) return RT_SCOPE_HOST;
    if (bytes[0] == 0xfe && (bytes[1]&0xc0) == 0x80) return RT_SCOPE_LINK;
    if (bytes[0] == 0xfe && (bytes[1]&0xc0) == 0xc0) return RT_SCOPE_SITE;
  }

  return RT_SCOPE_UNIVERSE;
}

static int message_address(struct netlink_answers *answers,
  const struct nlmsghdr *request, int flags, const struct ifaddrs *entry,
  int index)
{
  size_t size;
  const void *local = address_bytes(entry->ifa_addr, &size);
  const void *peer = local;
  int v4 = entry->ifa_addr->sa_family == AF_INET;
  struct ifaddrmsg info = {
    .ifa_family = entry->ifa_addr->sa_family,
    .ifa_prefixlen = entry->ifa_netmask ? prefix_length(entry->ifa_netmask)
      : size*8,
    .ifa_scope = address_scope(entry->ifa_addr),
    .ifa_index = index,
  };
  ssize_t offset;

  offset = message_begin(answers, request, RTM_NEWADDR, flags, &info,
    sizeof(info));
  if (offset == -1) return -1;

  // IFA_ADDRESS is the other end's on a point-to-point interface.
  if ((entry->ifa_flags & IFF_POINTOPOINT) && entry->ifa_dstaddr)
    peer = address_bytes(entry->ifa_dstaddr, &size);
  if (attribute_add(answers, offset, IFA_ADDRESS, peer, size)
    || attribute_add(answers, offset, IFA_LOCAL, local, size)) return -1;

  // Only IPv4 has broadcast addresses, and labels.
  if (v4 && (entry->ifa_flags & IFF_BROADCAST) && entry->ifa_broadaddr
    && attribute_add(answers, offset, IFA_BROADCAST,
      address_bytes(entry->ifa_broadaddr, &size), size)) return -1;
  if (v4
    && attribute_add_string(answers, offset, IFA_LABEL, entry->ifa_name))
    return -1;

  return 0;
}

static int answer_links(struct netlink_answers *answers,
  const struct nlmsghdr *request, const struct ifaddrs *list)
{
  const struct ifinfomsg *wanted = NLMSG_DATA(request);
  int dump = (request->nlmsg_flags & NLM_F_DUMP) == NLM_F_DUMP;
  int found = 0, done = 0;

  // A bare struct rtgenmsg is enough to ask for all of them.
  if (!dump && request->nlmsg_len < NLMSG_LENGTH(sizeof(*wanted)))
    return message_error(answers, request, EINVAL);

  for (; list; list = list->ifa_next) {
    const struct sockaddr_ll *address = (const void *)list->ifa_addr;

    if (address->sll_family != AF_PACKET) continue;
    if (!dump && address->sll_ifindex != wanted->ifi_index) continue;
    found = 1;
    if (message_link(answers, request, dump ? NLM_F_MULTI : 0, list))
      return -1;
  }

  if (dump) return message_begin(answers, request, NLMSG_DONE, NLM_F_MULTI,
    &done, sizeof(done)) == -1 ? -1 : 0;
  if (!found) return message_error(answers, request, ENODEV);
  if (request->nlmsg_flags & NLM_F_ACK)
    return message_error(answers, request, 0);

  return 0;
}

// The index of the interface called name, or 0.
static int link_index(const struct ifaddrs *list, const char *name)
{
  for (; list; list = list->ifa_next) {
    const struct sockaddr_ll *address = (const void *)list->ifa_addr;

    if (address->sll_family == AF_PACKET && !strcmp(list->ifa_name, name))
      return address->sll_ifindex;
  }

  return 0;
}

static int answer_addresses(struct netlink_answers *answers,
  const struct nlmsghdr *request, const struct ifaddrs *list)
{
  const struct rtgenmsg *wanted = NLMSG_DATA(request);
  const struct ifaddrs *entry;
  int done = 0;

  // Like Linux, which can only give one address if asked for it by value.
  if ((request->nlmsg_flags & NLM_F_DUMP) != NLM_F_DUMP)
    return message_error(answers, request, EOPNOTSUPP);

  for (entry = list; entry; entry = entry->ifa_next) {
    int family = entry->ifa_addr->sa_family;

    if (family == AF_PACKET) continue;
    if (wanted->rtgen_family && wanted->rtgen_family != family) continue;
    if (message_address(answers, request, NLM_F_MULTI, entry,
      link_index(list, entry->ifa_name))) return -1;
  }

  return message_begin(answers, request, NLMSG_DONE, NLM_F_MULTI, &done,
    sizeof(done)) == -1 ? -1 : 0;
}

int netlink_answer(struct netlink_answers *answers, const void *data,
  size_t size)
{
  const struct nlmsghdr *request = data;
  struct ifaddrs *list;
  int result;

  if (size < NLMSG_LENGTH(sizeof(struct rtgenmsg))
    || request->nlmsg_len > size
    || request->nlmsg_len < NLMSG_LENGTH(sizeof(struct rtgenmsg)))
  {
    errno = EINVAL;

    return -1;
  }
  if (request->nlmsg_type != RTM_GETLINK && request->nlmsg_type != RTM_GETADDR)
    return message_error(answers, request, EOPNOTSUPP);

  if (getifaddrs(&list)) return -1;
  result = (request->nlmsg_type == RTM_GETLINK ? answer_links
    : answer_addresses)(answers, request, list);
  freeifaddrs(list);

  return result;
}
