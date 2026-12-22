/** @file Host-build integer types for the pure NPT policy headers.
 * The firmware build gets these names from EDK2; a host test defines
 * HV_NPT_HOST_TYPES before including a stock_npt_*.h header. */
#ifndef HV_STOCK_NPT_TYPES_H
#define HV_STOCK_NPT_TYPES_H
#ifdef HV_NPT_HOST_TYPES
#include <stdint.h>
#include <stddef.h>
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
typedef int BOOLEAN;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
#endif
#endif
