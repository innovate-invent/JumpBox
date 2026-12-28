// macOS's routing messages, apart from its own headers, which the build
// doesn't have. tests/netlink-macos-layout.c compares the two on macOS.
#ifndef JUMPBOX_NETLINK_XNU_H
#define JUMPBOX_NETLINK_XNU_H

#include <stdint.h>

// From Apple's bsd/net/route.h and bsd/sys/socket.h (xnu f6217f89).
#define XNU_CTL_NET 4
#define XNU_PF_ROUTE 17
#define XNU_NET_RT_DUMP 1
#define XNU_AF_INET6 30
#define XNU_RTM_VERSION 5

// rtm_flags
#define XNU_RTF_UP 0x1
#define XNU_RTF_GATEWAY 0x2
#define XNU_RTF_HOST 0x4
#define XNU_RTF_REJECT 0x8
#define XNU_RTF_DYNAMIC 0x10
#define XNU_RTF_LLINFO 0x400
#define XNU_RTF_BLACKHOLE 0x1000
#define XNU_RTF_WASCLONED 0x20000
#define XNU_RTF_IFSCOPE 0x1000000

// The socket addresses after the header, in this order, each there if its bit
// of rtm_addrs is set.
enum { XNU_RTAX_DST, XNU_RTAX_GATEWAY, XNU_RTAX_NETMASK, XNU_RTAX_COUNT };

struct xnu_rt_msghdr {
  uint16_t rtm_msglen;
  uint8_t rtm_version, rtm_type;
  uint16_t rtm_index;
  int32_t rtm_flags, rtm_addrs, rtm_pid, rtm_seq, rtm_errno, rtm_use;
  uint32_t rtm_inits;
  uint32_t rtm_rmx[14];
};

#endif
