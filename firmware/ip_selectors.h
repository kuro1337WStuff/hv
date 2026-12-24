/** @file The segment selectors of the caller (ip_selectors.asm). */
#ifndef HV_IP_SELECTORS_H
#define HV_IP_SELECTORS_H
#include <stdint.h>

/** ES, CS, SS, DS, FS, GS, TR and LDTR, in this order. */
void ip_selectors(uint16_t out[8]);
#endif
