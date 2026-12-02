#ifndef PAPP_COMPAT_NETINET_IN_H
#define PAPP_COMPAT_NETINET_IN_H
#include <sys/socket.h>
typedef uint32_t in_addr_t;
struct in_addr { in_addr_t s_addr; };
struct in6_addr { uint8_t s6_addr[16]; };
#endif
