// The two kinds of netlink.h socket, chosen by netlink.c.
#ifndef JUMPBOX_NETLINK_BACKEND_H
#define JUMPBOX_NETLINK_BACKEND_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

// Messages waiting to be received.
struct netlink_answers {
  char *messages;
  size_t size, capacity;      // bytes
  size_t received;            // bytes already given to the caller
};

// Append the answer to one request. Returns 0, or -1 with errno set.
int netlink_answer(struct netlink_answers *answers, const void *request,
  size_t size);

// A route, as far as the systems can tell.
struct netlink_route {
  int family;                 // AF_INET or AF_INET6
  int bits;                   // of the destination that count
  int index;                  // the interface's
  int type;                   // RTN_UNICAST, RTN_BLACKHOLE or RTN_UNREACHABLE
  int protocol;               // RTPROT_*: where it came from
  int has_gateway;
  uint32_t metric;            // 0: none
  uint8_t destination[16], gateway[16];
};

// List the routes in *routes, to be freed. Returns their number, or -1 with
// errno set.
ssize_t netlink_routes_xnu(struct netlink_route **routes);
ssize_t netlink_routes_nt(struct netlink_route **routes);

// Turn size bytes of macOS's routing messages into routes, which must have
// room for one per message. Returns their number.
size_t netlink_routes_xnu_parse(const void *messages, size_t size,
  struct netlink_route *routes);

struct ifaddrs;
struct nlmsghdr;

// Append routes as the answer to request. list, from getifaddrs(), tells which
// lead to the machine itself.
int netlink_answer_routes(struct netlink_answers *answers,
  const struct nlmsghdr *request, const struct ifaddrs *list,
  const struct netlink_route *routes, size_t count);

#endif
