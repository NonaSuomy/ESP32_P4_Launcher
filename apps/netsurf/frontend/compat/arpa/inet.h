#ifndef PAPP_COMPAT_ARPA_INET_H
#define PAPP_COMPAT_ARPA_INET_H
#include <netinet/in.h>
int inet_aton(const char *cp, struct in_addr *inp);   /* NetSurf's utils/utils.c */
int inet_pton(int af, const char *src, void *dst);
#endif
