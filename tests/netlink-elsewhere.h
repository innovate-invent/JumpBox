// Makes the file it is included in believe it runs on a system without a
// kernel's netlink, for netlink.sh.
#undef IsLinux
#define IsLinux() 0
