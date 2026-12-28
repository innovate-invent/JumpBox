// A NETLINK_ROUTE socket on every system. Linux and FreeBSD (13.2 and later)
// have one in the kernel. On macOS and Windows, requests for interfaces,
// addresses and lists of routes are answered here, and others get EOPNOTSUPP
// in an NLMSG_ERROR message, as from a kernel.
#ifndef JUMPBOX_NETLINK_H
#define JUMPBOX_NETLINK_H

#include <sys/types.h>

struct netlink;

// Returns 0 with errno set if it can't be opened (ENOSYS on a system with
// neither a kernel's nor our own).
struct netlink *netlink_open(void);
void netlink_close(struct netlink *nl);

// As send() and recv() on the socket. A request must be one whole message.
ssize_t netlink_send(struct netlink *nl, const void *request, size_t size);
ssize_t netlink_recv(struct netlink *nl, void *buf, size_t size);

#endif
