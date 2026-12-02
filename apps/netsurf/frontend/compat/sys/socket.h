/* Just enough of <sys/socket.h> for NetSurf's address parsing: the network itself is
 * the launcher's NET interface (frontend/fetch_papp.c). */
#ifndef PAPP_COMPAT_SYS_SOCKET_H
#define PAPP_COMPAT_SYS_SOCKET_H
#include <stdint.h>
#include <sys/types.h>
#define AF_INET 2
#define AF_INET6 10
typedef uint32_t socklen_t;
typedef uint16_t sa_family_t;
#endif
