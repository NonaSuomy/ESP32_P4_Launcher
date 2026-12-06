/* <endian.h> for newlib (libnsfb's plotters use the glibc names). */
#ifndef PAPP_COMPAT_ENDIAN_H
#define PAPP_COMPAT_ENDIAN_H
#include <machine/endian.h>
#ifndef __BYTE_ORDER
#define __BYTE_ORDER __BYTE_ORDER__
#define __LITTLE_ENDIAN __ORDER_LITTLE_ENDIAN__
#define __BIG_ENDIAN __ORDER_BIG_ENDIAN__
#endif
#endif
