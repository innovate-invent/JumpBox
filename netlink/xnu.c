// The routes of macOS, from the routing table's sysctl().
#include <linux/rtnetlink.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "backend.h"
#include "sysctl.h"
#include "xnu.h"

// A socket address there begins with its length and family, one byte each.
// Returns where the IP address starts in one of this family.
static size_t address_offset(int family)
{
  return family == AF_INET ? 4 : 8;
}

// Copy the IP address out of from, which ends early where the rest is zero.
static void address_copy(uint8_t *to, const uint8_t *from, int family)
{
  size_t offset = address_offset(family), size = family == AF_INET ? 4 : 16;
  size_t len = from[0];

  memset(to, 0, 16);
  if (len <= offset) return;
  memcpy(to, from+offset, len-offset < size ? len-offset : size);

  // The kernel keeps the interface's index inside link-local addresses.
  if (family == AF_INET6
    && ((to[0] == 0xfe && (to[1]&0xc0) == 0x80)
      || (to[0] == 0xff && (to[1]&0xf) == 2))) to[2] = to[3] = 0;
}

// Returns 0 if the message isn't about a route to be shown.
static int route_parse(const uint8_t *message, struct netlink_route *route)
{
  const uint8_t *addresses[XNU_RTAX_COUNT] = {0}, *next, *end;
  struct xnu_rt_msghdr header;
  int i;

  memcpy(&header, message, sizeof(header));
  if (header.rtm_version != XNU_RTM_VERSION) return 0;
  if (!(header.rtm_flags & XNU_RTF_UP)) return 0;

  // Neighbours and routes made for one connection aren't settings. Scoped
  // routes repeat the others for sockets bound to one interface.
  if (header.rtm_flags
    & (XNU_RTF_LLINFO|XNU_RTF_WASCLONED|XNU_RTF_IFSCOPE)) return 0;

  next = message+sizeof(header);
  end = message+header.rtm_msglen;
  for (i = 0; i < XNU_RTAX_COUNT; i++) {
    if (!(header.rtm_addrs & 1<<i)) continue;
    if (next >= end || next+next[0] > end) return 0;
    addresses[i] = next;
    // Each takes a multiple of four bytes, and an empty one takes four.
    next += next[0] ? (next[0]+3)&~3 : 4;
  }
  if (!addresses[XNU_RTAX_DST] || addresses[XNU_RTAX_DST][0] < 2) return 0;

  memset(route, 0, sizeof(*route));
  switch (addresses[XNU_RTAX_DST][1]) {
    case AF_INET: route->family = AF_INET; break;
    case XNU_AF_INET6: route->family = AF_INET6; break;
    default: return 0;
  }
  route->index = header.rtm_index;
  route->type = RTN_UNICAST;
  if (header.rtm_flags & XNU_RTF_REJECT) route->type = RTN_UNREACHABLE;
  if (header.rtm_flags & XNU_RTF_BLACKHOLE) route->type = RTN_BLACKHOLE;
  // The system doesn't say who else made it. ip shows nothing for "boot".
  route->protocol = header.rtm_flags & XNU_RTF_DYNAMIC ? RTPROT_REDIRECT
    : RTPROT_BOOT;
  address_copy(route->destination, addresses[XNU_RTAX_DST], route->family);

  if (header.rtm_flags & XNU_RTF_HOST)
    route->bits = route->family == AF_INET ? 32 : 128;
  else if (addresses[XNU_RTAX_NETMASK]) {
    const uint8_t *mask = addresses[XNU_RTAX_NETMASK];
    int bit = 8*address_offset(route->family);

    // Its family isn't always set, and it is cut short like the others.
    while (bit < 8*mask[0] && mask[bit/8] & 0x80>>bit%8) bit++, route->bits++;
  }

  // Without this flag it is the interface itself, or its address.
  if (header.rtm_flags & XNU_RTF_GATEWAY && addresses[XNU_RTAX_GATEWAY]
    && addresses[XNU_RTAX_GATEWAY][1] == addresses[XNU_RTAX_DST][1])
  {
    route->has_gateway = 1;
    address_copy(route->gateway, addresses[XNU_RTAX_GATEWAY], route->family);
  }

  return 1;
}

size_t netlink_routes_xnu_parse(const void *messages, size_t size,
  struct netlink_route *routes)
{
  const uint8_t *message = messages, *end = message+size;
  size_t count = 0;
  uint16_t len;

  for (; end-message >= sizeof(struct xnu_rt_msghdr); message += len) {
    memcpy(&len, message, sizeof(len));
    if (len < sizeof(struct xnu_rt_msghdr) || len > end-message) break;
    count += route_parse(message, routes+count);
  }

  return count;
}

ssize_t netlink_routes_xnu(struct netlink_route **routes)
{
  int name[] = {XNU_CTL_NET, XNU_PF_ROUTE, 0, 0, XNU_NET_RT_DUMP, 0};
  size_t size;
  char *messages = sysctl_read(name, 6, &size);
  ssize_t count = -1;

  if (!messages) return -1;
  *routes = calloc(size/sizeof(struct xnu_rt_msghdr)+1, sizeof(**routes));
  if (*routes) count = netlink_routes_xnu_parse(messages, size, *routes);
  free(messages);

  return count;
}
