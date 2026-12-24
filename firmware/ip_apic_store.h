/** @file What a guest's store to the xAPIC page wrote, and how long it was.
 *
 * With more than one processor the page is read-only in the nested map, so each store
 * to it is a nested page fault. ip_mov_store.h reads the instruction; here is what an APIC
 * takes of it: aligned doublewords only (p. 1125). Everything else is a name, and the caller
 * stops with it.
 *
 * Page numbers are physical pages of the AMD APM volumes 1-5 PDF (24593 Rev. 3.46,
 * 24594 Rev. 3.39).
 *
 * Pure: reads the VMCB and the bank only. Host test: lab/tests/ip_apic_store_test.c. */
#ifndef HV_IP_APIC_STORE_H
#define HV_IP_APIC_STORE_H
#include "ip_mov_store.h"

typedef struct {
    uint32_t offset; /**< of the register in the page */
    uint32_t value;
    uint64_t next;   /**< RIP behind the store, for ip_exit_done() */
} IpApicStore;

/** Read the store behind a nested page fault (exit 400h) on the xAPIC page. The caller
 * has compared the page of EXITINFO2. What it needs of the machine: ip_mov_store().
 * @return NULL, or the name of a stop, with *out unchanged:
 *   "APIC FAULT KIND"   IpMovKind;
 *   "APIC STORE BYTES"  IpMovBytes;
 *   "APIC STORE FORM"   IpMovForm;
 *   "APIC STORE SIZE"   not 32 bits, or not aligned to them. */
static inline const char *ip_apic_store(const uint8_t *vmcb, const IpBank *bank, IpApicStore *out)
{
    IpMovStore store;
    switch (ip_mov_store(vmcb, bank, &store)) {
    case IpMovTaken: break;
    case IpMovKind: return "APIC FAULT KIND";
    case IpMovBytes: return "APIC STORE BYTES";
    case IpMovWide: return "APIC STORE SIZE";
    default: return "APIC STORE FORM";
    }
    if (store.bytes != 4 || (store.where & 3)) return "APIC STORE SIZE";
    out->offset = (uint32_t)store.where & 0xfff;
    out->value = store.value;
    out->next = store.next;
    return 0;
}
#endif
