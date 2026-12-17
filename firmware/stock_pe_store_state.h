/** @file Pure descriptor and refusal checks for pinned PEI store emulation.
 * The guest instruction fault is a write to a read-execute page; no page
 * permission is changed. The caller supplies the stopped-BSP observation. */
#ifndef HV_STOCK_PE_STORE_STATE_H
#define HV_STOCK_PE_STORE_STATE_H
#ifdef HV_DXE_STATE_HOST_TYPES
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
#define STOCK_PE_STORE_SITE_COUNT 3
typedef struct {
    UINT64 base;
    UINT64 rip_rva;
    UINT64 dest_rva;
    UINT64 value;
    UINT8 len;
    UINT8 bytes[16];
    UINT8 is_register;
    UINT8 register_index;
    UINT8 max_hits;
} StockPeStoreSite;
static const StockPeStoreSite stock_pe_store_sites[STOCK_PE_STORE_SITE_COUNT] = {
    {0x7fc5c000ull,0x13d0ull,0x1950ull,0x80600cull,11,
     {0x48,0xc7,0x05,0x75,0x05,0x00,0x00,0x0c,0x60,0x80,0x00,0,0,0,0,0},0,0,1},
    {0x7fc5c000ull,0x13dbull,0x1948ull,0x806fdcull,11,
     {0x48,0xc7,0x05,0x62,0x05,0x00,0x00,0xdc,0x6f,0x80,0x00,0,0,0,0,0},0,0,1},
    {0x7fc5e000ull,0x0ad6ull,0x1d68ull,0,7,
     {0x48,0x89,0x1d,0x8b,0x12,0x00,0x00,0,0,0,0,0,0,0,0,0},1,3,1}
};
static inline BOOLEAN stock_pe_store_match(const StockPeStoreSite *s, UINT64 rip,
    UINT64 fault, const UINT8 *insn, UINTN insn_len, UINT32 hits)
{
    if (!s || !insn || insn_len < s->len || hits >= s->max_hits) return FALSE;
    if (rip != s->base + s->rip_rva) return FALSE;
    if ((fault & ~0xfffull) != ((s->base + s->dest_rva) & ~0xfffull)) return FALSE;
    for (unsigned i=0;i<s->len;++i) if (insn[i]!=s->bytes[i]) return FALSE;
    return TRUE;
}
static inline UINT64 stock_pe_store_value(const StockPeStoreSite *s, UINT64 reg)
{
    if (s->is_register) return reg;
    return (UINT64)(UINT32)s->value;
}
#endif
