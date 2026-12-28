// Checks macOS's routing messages, put together here as its kernel does, and
// the answers made of routes. Any system can run it.
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "backend.h"

// Flags of macOS's <net/route.h>.
#define UP 0x1
#define GATEWAY 0x2
#define HOST 0x4
#define REJECT 0x8
#define DYNAMIC 0x10
#define LLINFO 0x400
#define STATIC 0x800
#define WASCLONED 0x20000
#define IFSCOPE 0x1000000

#define INET 2
#define LINK 18
#define INET6 30

static int failures;
static uint8_t messages[4096];
static size_t size;

static void check(const char *name, int ok)
{
  printf("%s %s\n", ok ? "ok" : "FAIL", name);
  if (!ok) failures++;
}

// Append a socket address of len bytes, holding text's address.
static void address_append(int len, int family, const char *text)
{
  uint8_t whole[28] = {len, family};

  if (family == INET) inet_pton(AF_INET, text, whole+4);
  if (family == INET6) inet_pton(AF_INET6, text, whole+8);
  memcpy(messages+size, whole, len);
  size += len ? (len+3)&~3 : 4;
}

// Begin a message with the header's 92 bytes. Returns its offset.
static size_t message_begin(int flags, int addresses, int index)
{
  size_t start = size;
  uint8_t *header = messages+start;

  header[2] = 5; // RTM_VERSION
  header[3] = 4; // RTM_GET
  *(uint16_t *)(header+4) = index;
  *(uint32_t *)(header+8) = flags;
  *(uint32_t *)(header+12) = addresses;
  size += 92;

  return start;
}

static void message_end(size_t start)
{
  *(uint16_t *)(messages+start) = size-start;
}

static int is_route(const struct netlink_route *route, const char *destination,
  int bits, const char *gateway, int index)
{
  char text[64];

  inet_ntop(route->family, route->destination, text, sizeof(text));
  if (strcmp(text, destination) || route->bits != bits
    || route->index != index || route->has_gateway != !!gateway) return 0;
  if (!gateway) return 1;
  inet_ntop(route->family, route->gateway, text, sizeof(text));

  return !strcmp(text, gateway);
}

static void check_macos(void)
{
  struct netlink_route routes[16];
  size_t start, count;

  // A default route, whose mask has no bytes at all.
  start = message_begin(UP|GATEWAY|STATIC, 7, 4);
  address_append(16, INET, "0.0.0.0");
  address_append(16, INET, "192.168.1.1");
  address_append(0, 0, 0);
  message_end(start);

  // A network on the link. The mask ends after its last byte set.
  start = message_begin(UP|STATIC, 7, 4);
  address_append(16, INET, "192.168.0.0");
  address_append(20, LINK, 0);
  address_append(7, INET, "255.255.254.0");
  message_end(start);

  // One address, which has no mask.
  start = message_begin(UP|HOST|GATEWAY|DYNAMIC, 3, 4);
  address_append(16, INET, "10.1.2.3");
  address_append(16, INET, "192.168.1.9");
  message_end(start);

  // Both addresses hold the interface's index.
  start = message_begin(UP|GATEWAY, 7, 5);
  address_append(28, INET6, "::");
  address_append(28, INET6, "fe80:5::1");
  address_append(0, 0, 0);
  message_end(start);
  start = message_begin(UP, 7, 5);
  address_append(28, INET6, "fe80:5::");
  address_append(20, LINK, 0);
  address_append(16, INET6, "ffff:ffff:ffff:ffff::");
  message_end(start);

  start = message_begin(UP|REJECT, 7, 1);
  address_append(16, INET, "10.66.0.0");
  address_append(16, INET, "127.0.0.1");
  address_append(6, INET, "255.255.0.0");
  message_end(start);

  // A neighbour, a cloned and a scoped route, one that is down, and an
  // address longer than its message: none of them is listed.
  start = message_begin(UP|HOST|LLINFO, 3, 4);
  address_append(16, INET, "192.168.1.1");
  address_append(20, LINK, 0);
  message_end(start);
  start = message_begin(UP|HOST|WASCLONED, 1, 4);
  address_append(16, INET, "1.1.1.1");
  message_end(start);
  start = message_begin(UP|IFSCOPE, 1, 4);
  address_append(16, INET, "0.0.0.0");
  message_end(start);
  start = message_begin(0, 1, 4);
  address_append(16, INET, "10.5.0.0");
  message_end(start);
  start = message_begin(UP|HOST, 1, 4);
  address_append(16, INET, "10.6.0.0");
  messages[start+92] = 200;
  message_end(start);

  count = netlink_routes_xnu_parse(messages, size, routes);
  check("macos-count", count == 6);
  if (count != 6) return;
  check("macos-default", is_route(routes, "0.0.0.0", 0, "192.168.1.1", 4)
    && routes[0].protocol == RTPROT_BOOT);
  check("macos-network", is_route(routes+1, "192.168.0.0", 23, 0, 4));
  check("macos-host", is_route(routes+2, "10.1.2.3", 32, "192.168.1.9", 4)
    && routes[2].protocol == RTPROT_REDIRECT);
  check("macos-default-ipv6", is_route(routes+3, "::", 0, "fe80::1", 5));
  check("macos-network-ipv6", is_route(routes+4, "fe80::", 64, 0, 5));
  check("macos-reject", is_route(routes+5, "10.66.0.0", 16, 0, 1)
    && routes[5].type == RTN_UNREACHABLE);

  check("macos-cut-short",
    netlink_routes_xnu_parse(messages, 92+36-1, routes) == 0);
}

static struct netlink_route route_make(const char *destination, int bits,
  const char *gateway)
{
  struct netlink_route route = {
    .family = strchr(destination, ':') ? AF_INET6 : AF_INET,
    .bits = bits,
    .index = 1,
    .type = RTN_UNICAST,
    .protocol = RTPROT_BOOT,
    .has_gateway = !!gateway,
    .metric = 7,
  };

  inet_pton(route.family, destination, route.destination);
  if (gateway) inet_pton(route.family, gateway, route.gateway);

  return route;
}

// The type, table and scope that Linux would give each route.
static void check_answer(void)
{
  struct sockaddr_in own = {.sin_family = AF_INET},
    broadcast = {.sin_family = AF_INET};
  struct ifaddrs list = {
    .ifa_name = "en0",
    .ifa_flags = IFF_BROADCAST,
    .ifa_addr = (void *)&own,
    .ifa_broadaddr = (void *)&broadcast,
  };
  const struct netlink_route routes[] = {
    route_make("0.0.0.0", 0, "10.0.0.1"), route_make("10.0.0.0", 24, 0),
    route_make("10.0.0.5", 32, 0), route_make("10.0.0.255", 32, 0),
    route_make("10.0.0.9", 32, 0), route_make("224.0.0.0", 4, 0),
    route_make("127.0.0.0", 8, 0), route_make("fe80::", 64, 0),
    route_make("ff00::", 8, 0),
  };
  static const struct {
    const char *name;
    int type, table, scope;
  } want[] = {
    {"answer-default", RTN_UNICAST, RT_TABLE_MAIN, RT_SCOPE_UNIVERSE},
    {"answer-network", RTN_UNICAST, RT_TABLE_MAIN, RT_SCOPE_LINK},
    {"answer-own", RTN_LOCAL, RT_TABLE_LOCAL, RT_SCOPE_HOST},
    {"answer-broadcast", RTN_BROADCAST, RT_TABLE_LOCAL, RT_SCOPE_LINK},
    {"answer-host", RTN_UNICAST, RT_TABLE_MAIN, RT_SCOPE_LINK},
    {"answer-multicast", RTN_MULTICAST, RT_TABLE_LOCAL, RT_SCOPE_LINK},
    {"answer-loopback", RTN_LOCAL, RT_TABLE_LOCAL, RT_SCOPE_HOST},
    {"answer-link-ipv6", RTN_UNICAST, RT_TABLE_MAIN, RT_SCOPE_UNIVERSE},
    {"answer-multicast-ipv6", RTN_MULTICAST, RT_TABLE_LOCAL,
      RT_SCOPE_UNIVERSE},
  };
  struct {
    struct nlmsghdr header;
    struct rtgenmsg body;
  } request = {
    .header.nlmsg_len = NLMSG_LENGTH(sizeof(struct rtgenmsg)),
    .header.nlmsg_type = RTM_GETROUTE,
    .header.nlmsg_flags = NLM_F_REQUEST|NLM_F_DUMP,
  };
  struct netlink_answers answers = {0};
  struct nlmsghdr *message;
  int i, len, count = sizeof(want)/sizeof(*want);

  inet_pton(AF_INET, "10.0.0.5", &own.sin_addr);
  inet_pton(AF_INET, "10.0.0.255", &broadcast.sin_addr);
  check("answer-sent", !netlink_answer_routes(&answers, &request.header, &list,
    routes, count));

  message = (void *)answers.messages;
  len = answers.size;
  for (i = 0; i < count && NLMSG_OK(message, len); i++) {
    struct rtmsg *info = NLMSG_DATA(message);

    check(want[i].name, info->rtm_type == want[i].type
      && info->rtm_table == want[i].table && info->rtm_scope == want[i].scope
      && info->rtm_dst_len == routes[i].bits);
    message = NLMSG_NEXT(message, len);
  }
  check("answer-end", i == count && NLMSG_OK(message, len)
    && message->nlmsg_type == NLMSG_DONE);

  // One family only.
  answers.size = 0;
  request.body.rtgen_family = AF_INET6;
  netlink_answer_routes(&answers, &request.header, &list, routes, count);
  message = (void *)answers.messages;
  len = answers.size;
  for (i = 0; NLMSG_OK(message, len); message = NLMSG_NEXT(message, len)) i++;
  check("answer-family", i == 3);
  free(answers.messages);
}

int main(void)
{
  check_macos();
  check_answer();
  printf("%d failed\n", failures);

  return !!failures;
}
