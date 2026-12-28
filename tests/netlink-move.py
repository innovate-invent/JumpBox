"""Move a network interface into another process's network namespace, which
JumpBox's ip can't do. Usage: netlink-move.py INTERFACE PID"""
import socket
import struct
import sys

NETLINK_ROUTE = 0
RTM_NEWLINK = 16
NLM_F_REQUEST_ACK = 1 | 4
IFLA_NET_NS_PID = 19

name, pid = sys.argv[1], int(sys.argv[2])
attribute = struct.pack("=HHI", 8, IFLA_NET_NS_PID, pid)
# struct ifinfomsg: family, type, index, flags, change
body = struct.pack("=BxHiII", 0, 0, socket.if_nametoindex(name), 0, 0) + attribute
header = struct.pack("=IHHII", 16 + len(body), RTM_NEWLINK, NLM_F_REQUEST_ACK, 1, 0)

with socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, NETLINK_ROUTE) as s:
    s.send(header + body)
    # The answer is an nlmsgerr, which starts with the error after the header.
    error = struct.unpack("=i", s.recv(4096)[16:20])[0]
if error:
    sys.exit(f"{name} not moved: error {-error}")
