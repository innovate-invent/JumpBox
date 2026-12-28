// Compiled on macOS: netlink/xnu.h against Apple's own headers.
#include <net/route.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/sysctl.h>

#include "xnu.h"

#define SAME(name) _Static_assert(XNU_##name == name, #name)
#define SAME_FIELD(field) \
  _Static_assert(offsetof(struct xnu_rt_msghdr, field) \
    == offsetof(struct rt_msghdr, field), #field)

SAME(CTL_NET);
SAME(PF_ROUTE);
SAME(NET_RT_DUMP);
SAME(AF_INET6);
SAME(RTM_VERSION);
SAME(RTF_UP);
SAME(RTF_GATEWAY);
SAME(RTF_HOST);
SAME(RTF_REJECT);
SAME(RTF_DYNAMIC);
SAME(RTF_LLINFO);
SAME(RTF_BLACKHOLE);
SAME(RTF_WASCLONED);
SAME(RTF_IFSCOPE);
SAME(RTAX_DST);
SAME(RTAX_GATEWAY);
SAME(RTAX_NETMASK);

SAME_FIELD(rtm_msglen);
SAME_FIELD(rtm_version);
SAME_FIELD(rtm_type);
SAME_FIELD(rtm_index);
SAME_FIELD(rtm_flags);
SAME_FIELD(rtm_addrs);
SAME_FIELD(rtm_rmx);
_Static_assert(sizeof(struct xnu_rt_msghdr) == sizeof(struct rt_msghdr),
  "struct rt_msghdr");
