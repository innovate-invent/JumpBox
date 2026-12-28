// The two kinds of netlink.h socket, chosen by netlink.c.
#ifndef JUMPBOX_NETLINK_BACKEND_H
#define JUMPBOX_NETLINK_BACKEND_H

#include <stddef.h>

// Messages waiting to be received.
struct netlink_answers {
  char *messages;
  size_t size, capacity;      // bytes
  size_t received;            // bytes already given to the caller
};

// Append the answer to one request. Returns 0, or -1 with errno set.
int netlink_answer(struct netlink_answers *answers, const void *request,
  size_t size);

#endif
