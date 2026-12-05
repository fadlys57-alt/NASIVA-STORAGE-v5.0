#ifndef _TYPES_H_
#define _TYPES_H_

#include <assert.h>
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#define LOG(...) ((void)0)
#define dbglogger_printf(...) ((void)0)

#ifdef __lv2ppu__
#include <ppu-types.h>
#else
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
#endif

#if !defined(MAX_PATH)
#define MAX_PATH 260
#endif

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#define ES16(_val) ((u16)(((((u16)_val) & 0xff00) >> 8) | ((((u16)_val) & 0x00ff) << 8)))
#define ES32(_val) ((u32)(((((u32)_val) & 0xff000000) >> 24) | ((((u32)_val) & 0x00ff0000) >> 8) | \
                          ((((u32)_val) & 0x0000ff00) << 8)  | ((((u32)_val) & 0x000000ff) << 24)))
#define ES64(_val) ((u64)(((((u64)_val) & 0xff00000000000000ull) >> 56) | \
                          ((((u64)_val) & 0x00ff000000000000ull) >> 40) | \
                          ((((u64)_val) & 0x0000ff0000000000ull) >> 24) | \
                          ((((u64)_val) & 0x000000ff00000000ull) >> 8)  | \
                          ((((u64)_val) & 0x00000000ff000000ull) << 8)  | \
                          ((((u64)_val) & 0x0000000000ff0000ull) << 24) | \
                          ((((u64)_val) & 0x000000000000ff00ull) << 40) | \
                          ((((u64)_val) & 0x00000000000000ffull) << 56)))

#define countof(_array) (sizeof(_array) / sizeof(_array[0]))
#define min(_a, _b) ((_a) < (_b) ? (_a) : (_b))
#define max(_a, _b) ((_a) > (_b) ? (_a) : (_b))

#endif /* !_TYPES_H_ */
