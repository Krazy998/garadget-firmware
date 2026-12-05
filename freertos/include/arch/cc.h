#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>

#ifdef __cplusplus
extern "C" {
#endif

uint32_t lwip_p1_rand32(void);
void     p1_assert_failed(const char* file, int line);

#ifdef __cplusplus
}
#endif

#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif

#define LWIP_CHKSUM_ALGORITHM        3
#define LWIP_NO_INTTYPES_H           0
#define LWIP_NO_STDDEF_H             0
#define LWIP_NO_STDINT_H             0
#define LWIP_NO_CTYPE_H              0

#define PACK_STRUCT_FIELD(x)         x
#define PACK_STRUCT_STRUCT           __attribute__((packed))
#define PACK_STRUCT_BEGIN
#define PACK_STRUCT_END

#define LWIP_PLATFORM_DIAG(x)        do { } while (0)
#define LWIP_PLATFORM_ASSERT(x)      do { p1_assert_failed(__FILE__, __LINE__); } while (0)
#define LWIP_RAND()                  lwip_p1_rand32()
