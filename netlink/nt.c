// The routes of Windows, from its IP helper library.
#include <errno.h>
#include <linux/rtnetlink.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <sys/socket.h>

#include "backend.h"
#include "libc/nt/dll.h"

#define NT_AF_INET 2
#define NT_AF_INET6 23

// NL_ROUTE_PROTOCOL and NL_ROUTE_ORIGIN, from nldef.h.
#define NT_PROTOCOL_LOCAL 2
#define NT_PROTOCOL_ICMP 4
#define NT_ORIGIN_DHCP 2
#define NT_ORIGIN_ROUTER_ADVERTISEMENT 3

// SOCKADDR_INET: a struct sockaddr_in or sockaddr_in6.
struct nt_address {
  uint16_t family __attribute__((__aligned__(4)));
  uint8_t bytes[26];
};

// MIB_IPFORWARD_ROW2 and MIB_IPFORWARD_TABLE2, from netioapi.h.
struct nt_route {
  uint64_t luid;
  uint32_t index;
  struct nt_address destination;
  uint8_t bits;
  struct nt_address next_hop;
  uint8_t site_prefix_length;
  uint32_t valid_lifetime, preferred_lifetime, metric, protocol;
  uint8_t loopback, autoconfigure, publish, immortal;
  uint32_t age, origin;
};
_Static_assert(sizeof(struct nt_route) == 104, "MIB_IPFORWARD_ROW2");
_Static_assert(offsetof(struct nt_route, next_hop) == 44, "NextHop");
_Static_assert(offsetof(struct nt_route, metric) == 84, "Metric");

struct nt_route_table {
  uint32_t count;
  struct nt_route rows[];
};

// MIB_IPINTERFACE_ROW, as far as it is needed.
struct nt_interface {
  uint16_t family;
  uint64_t luid;
  uint32_t index, ignored[32], metric, ignored_too[4];
};
_Static_assert(sizeof(struct nt_interface) == 168, "MIB_IPINTERFACE_ROW");
_Static_assert(offsetof(struct nt_interface, metric) == 148, "Metric");

typedef uint32_t __attribute__((__ms_abi__)) (*nt_table_fn)(uint16_t,
  struct nt_route_table **);
typedef uint32_t __attribute__((__ms_abi__)) (*nt_interface_fn)(
  struct nt_interface *);
typedef void __attribute__((__ms_abi__)) (*nt_free_fn)(void *);

static void address_copy(uint8_t *to, const struct nt_address *from)
{
  // After the family come the port and, for IPv6, the flow information.
  if (from->family == NT_AF_INET) memcpy(to, from->bytes+2, 4);
  else memcpy(to, from->bytes+6, 16);
}

static int route_protocol(const struct nt_route *row)
{
  if (row->protocol == NT_PROTOCOL_LOCAL) return RTPROT_KERNEL;
  if (row->protocol == NT_PROTOCOL_ICMP) return RTPROT_REDIRECT;
  if (row->origin == NT_ORIGIN_DHCP) return RTPROT_DHCP;
  if (row->origin == NT_ORIGIN_ROUTER_ADVERTISEMENT) return RTPROT_RA;

  return RTPROT_STATIC;
}

ssize_t netlink_routes_nt(struct netlink_route **routes)
{
  static const uint8_t none[16];
  int64_t dll = LoadLibraryA("iphlpapi.dll");
  nt_table_fn table_get = dll ? GetProcAddress(dll, "GetIpForwardTable2") : 0;
  nt_interface_fn interface_get =
    dll ? GetProcAddress(dll, "GetIpInterfaceEntry") : 0;
  nt_free_fn table_free = dll ? GetProcAddress(dll, "FreeMibTable") : 0;
  struct nt_route_table *table;
  uint32_t i;

  if (!table_get || !interface_get || !table_free) {
    errno = ENOSYS;

    return -1;
  }
  if (table_get(0, &table)) {
    errno = EIO;

    return -1;
  }

  if (!(*routes = calloc(table->count+1, sizeof(**routes)))) {
    table_free(table);

    return -1;
  }
  for (i = 0; i < table->count; i++) {
    const struct nt_route *row = table->rows+i;
    struct netlink_route *route = *routes+i;
    struct nt_interface interface = {
      .family = row->destination.family,
      .luid = row->luid,
    };

    route->family = row->destination.family == NT_AF_INET ? AF_INET : AF_INET6;
    route->bits = row->bits;
    route->index = row->index;
    route->type = RTN_UNICAST;
    route->protocol = route_protocol(row);
    address_copy(route->destination, &row->destination);
    address_copy(route->gateway, &row->next_hop);
    // The next hop is all zero for what the interface reaches by itself.
    route->has_gateway = !!memcmp(route->gateway, none, sizeof(none));

    // Windows chooses by the sum of the two, which "route print" shows.
    route->metric = row->metric;
    if (!interface_get(&interface)) route->metric += interface.metric;
  }
  i = table->count;
  table_free(table);

  return i;
}
