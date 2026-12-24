/** @file What the loader (ip_loader.c) and the look program (ip_look.c) do in the same way
 * before anything of the hypervisor runs: an IDT for RDMSRs that may fault, the firmware's
 * memory map with the ACPI tables in it, and the wait for a key. One copy, so that the look
 * program says what the loader would meet.
 *
 * "p." is a physical page of UEFI 2.11 where it says so, else of AMD APM vol. 2, 24593
 * Rev. 3.46. */
#ifndef HV_IP_FIRMWARE_H
#define HV_IP_FIRMWARE_H
#include <Uefi.h>
#include <intrin.h>
#include "ip_acpi.h"
#include "ip_msr.h"
#include "ip_selectors.h"
#include "ip_tables.h"
#pragma intrinsic(_disable)

/** An IDT for a short time, with interrupts off: the firmware's, but for the #GP gate
 * that ip_msr_read() needs. The firmware's own is not written. */
typedef struct { uint8_t firmware[16]; uint64_t flags; } Probe;
static uint64_t probe_idt[512];
/** @return NULL; "SHADOW STACK"; "FIRMWARE IDT": it has no gate for #GP, or more than 256.
 *          After a refusal nothing is changed. */
static const char *probe_begin(Probe *p)
{
    uint8_t own[16];
    uint16_t selector[8];
    /* ip_msr_gp_gate drops the fault's frame and leaves with RET: with a shadow stack,
     * CR4.CET (p. 510), that near RET raises #CP (18.3, p. 1173; Table 8-8, p. 728). S_CET can
     * leave it off all the same (p. 1172); that is not asked. */
    if (__readcr4() >> 23 & 1) return "SHADOW STACK";
    p->flags = __readeflags();
    _disable();
    __sidt(p->firmware);
    const uint16_t limit = ip_le16(p->firmware);
    if (limit < 14 * 16 - 1 || limit >= sizeof probe_idt) {
        __writeeflags(p->flags);
        return "FIRMWARE IDT";
    }
    __movsb((uint8_t *)probe_idt, (const uint8_t *)ip_le64(p->firmware + 2), limit + 1u);
    ip_selectors(selector);
    ip_idt_gate(probe_idt, 13, (uint64_t)ip_msr_gp_gate, selector[1], 0);
    __movsb(own, p->firmware, 2);
    ip_put64(own + 2, (uint64_t)probe_idt);
    __lidt(own);
    return 0;
}
static void probe_end(const Probe *p)
{
    __lidt((void *)p->firmware);
    __writeeflags(p->flags);
}

/** The firmware's memory map as it was at one moment. Zeroed before the first use. */
typedef struct { uint8_t *at; UINTN bytes, stride; } FirmwareMap;
static void map_drop(EFI_BOOT_SERVICES *bs, FirmwareMap *m)
{
    if (m->at) bs->FreePool(m->at);
    m->at = 0;
    m->bytes = 0;
}
/** Read it, in place of an older one.
 * @return NULL, or "MEMORY MAP": there is none, and the record is empty. */
static const char *map_read(EFI_BOOT_SERVICES *bs, FirmwareMap *m)
{
    UINTN size = 0, key = 0;
    UINT32 version = 0;
    map_drop(bs, m);
    (void)bs->GetMemoryMap(&size, 0, &key, &m->stride, &version);
    size += 8 * (m->stride ? m->stride : sizeof(EFI_MEMORY_DESCRIPTOR));
    if (bs->AllocatePool(EfiLoaderData, size, (void **)&m->at) != EFI_SUCCESS) {
        m->at = 0;
        return "MEMORY MAP";
    }
    if (bs->GetMemoryMap(&size, (EFI_MEMORY_DESCRIPTOR *)m->at, &key, &m->stride, &version) != EFI_SUCCESS || !m->stride) {
        map_drop(bs, m);
        return "MEMORY MAP";
    }
    m->bytes = size;
    return 0;
}

/** The mapper of ip_acpi.h. A pointer in a table may lead anywhere, and what the map does not
 * describe need not be mapped (UEFI p. 112): a read there would end in the firmware's fault
 * handler. @param ctx the FirmwareMap. */
static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len)
{
    const FirmwareMap *m = ctx;
    return ip_acpi_readable(m->at, m->bytes, m->stride, pa, len) ? (const uint8_t *)pa : 0;
}

/** Twenty seconds, or a key. A key that was pressed before does not count. */
static void wait_for_key(EFI_SYSTEM_TABLE *st)
{
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in = st->ConIn;
    EFI_INPUT_KEY key;
    for (unsigned i = 0; in && i < 64 && in->ReadKeyStroke(in, &key) == EFI_SUCCESS; ++i) {}
    for (unsigned i = 0; i < 200; ++i) {
        if (in && in->ReadKeyStroke(in, &key) == EFI_SUCCESS) return;
        st->BootServices->Stall(100000);
    }
}
#endif
