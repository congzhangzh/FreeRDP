/* What h3wt.c and wtcerts.c of libfreerdp/core need of WinPR, for the hub, which is built without it. */
#ifndef FREERDP_SESSION_HUB_WTYPES_H
#define FREERDP_SESSION_HUB_WTYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <strings.h>

typedef uint8_t BYTE;
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef int64_t INT64;
typedef uint64_t UINT64;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define WINPR_ATTR_NODISCARD __attribute__((warn_unused_result))
#define WINPR_C_ARRAY_INIT { 0 }
#define WINPR_ASSERT(x) ((void)(x))
#define _snprintf snprintf
#define _strnicmp strncasecmp
#if !defined(__cplusplus) && (__STDC_VERSION__ < 202311L)
#define nullptr NULL
#endif

#endif
