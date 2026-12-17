/** @file Real-mode start code for an application processor (AP) of the
 * machine the hypervisor runs on, as position-patched bytes.
 *
 * A STARTUP IPI with vector V is taken to start the target in 16-bit real
 * mode at physical address V × 1000h (CS = V << 8, IP = 0). AMD APM vol. 2
 * §16.5 says only that the processor starts "the platform firmware
 * boot-strap routine whose address is specified by the Vector field"; that
 * the field is a page number is the MultiProcessor Specification
 * convention (version 1.4, B.4.2), which is not among this repository's
 * manuals and is assumed here, not cited from them. ml64 cannot
 * assemble 16/32-bit code, so the three mode sections are bytes here; the
 * host tests lab/tests/stock_smp_tramp_test.c and
 * lab/tests/stock_smp_tramp_disasm_test.py disassemble the patched page
 * and check every instruction, branch target and patched operand.
 * Long-mode activation order per APM vol. 2 §14.6.1: CR4.PAE, CR3,
 * EFER.LME, then CR0.PG. EFER.NXE is set in the same write, before the
 * first table walk, because the page tables may carry NX bits.
 *
 * Entry (set up by the processor on SIPI): real mode, CS = base >> 4,
 * IP = 0, interrupts off, no stack. Uses no stack and no memory outside
 * the page. Clobbers EAX, ECX, EDX, DS, ES, SS, CR0, CR3, CR4, EFER, GDTR.
 * Exit: 64-bit mode, CS = 18h (trampoline GDT), DS/ES/SS = 10h flat, on
 * the supplied CR3, interrupts off, RSP undefined, `jmp` to the 64-bit
 * `entry` address. Any number of processors may run the same page.
 */
#ifndef HV_STOCK_SMP_TRAMP_H
#define HV_STOCK_SMP_TRAMP_H
#include <stdint.h>

enum {
    StockTrampPm32 = 0x1c, StockTrampLm64 = 0x53, StockTrampGdt = 0x60, StockTrampGdtr = 0x80,
    StockTrampJmp32 = 0x16, StockTrampCr4 = 0x27, StockTrampCr3 = 0x2f, StockTrampEfer = 0x3e,
    StockTrampCr0 = 0x45, StockTrampJmp64 = 0x4d, StockTrampGdtBase = 0x82, StockTrampEntry = 0x88,
    StockTrampBytes = 0x90
};

static const uint8_t stock_smp_tramp_code[StockTrampBytes] = {
    /* 16-bit real mode, CS:IP = base>>4 : 0 */
    0xfa,                               /* 00 cli */
    0xfc,                               /* 01 cld */
    0x8c, 0xc8,                         /* 02 mov ax, cs */
    0x8e, 0xd8,                         /* 04 mov ds, ax */
    0x66, 0x0f, 0x01, 0x16, 0x80, 0x00, /* 06 lgdt [0x80]  (o32: 32-bit base) */
    0x0f, 0x20, 0xc0,                   /* 0c mov eax, cr0 */
    0x0c, 0x01,                         /* 0f or al, 1     (PE) */
    0x0f, 0x22, 0xc0,                   /* 11 mov cr0, eax */
    0x66, 0xea, 0, 0, 0, 0, 0x08, 0x00, /* 14 jmp 0x08:base+0x1c */
    /* 32-bit protected mode, flat */
    0x66, 0xb8, 0x10, 0x00,             /* 1c mov ax, 0x10 */
    0x8e, 0xd8,                         /* 20 mov ds, ax */
    0x8e, 0xc0,                         /* 22 mov es, ax */
    0x8e, 0xd0,                         /* 24 mov ss, ax */
    0xb8, 0, 0, 0, 0,                   /* 26 mov eax, cr4 value (PAE) */
    0x0f, 0x22, 0xe0,                   /* 2b mov cr4, eax */
    0xb8, 0, 0, 0, 0,                   /* 2e mov eax, cr3 value */
    0x0f, 0x22, 0xd8,                   /* 33 mov cr3, eax */
    0xb9, 0x80, 0x00, 0x00, 0xc0,       /* 36 mov ecx, 0xc0000080 (EFER) */
    0x0f, 0x32,                         /* 3b rdmsr */
    0x0d, 0, 0, 0, 0,                   /* 3d or eax, efer bits (LME, NXE, SCE) */
    0x0f, 0x30,                         /* 42 wrmsr */
    0xb8, 0, 0, 0, 0,                   /* 44 mov eax, cr0 value (PG|PE...) */
    0x0f, 0x22, 0xc0,                   /* 49 mov cr0, eax  -> long mode active */
    0xea, 0, 0, 0, 0, 0x18, 0x00,       /* 4c jmp 0x18:base+0x53 */
    /* 64-bit mode */
    0x48, 0x8b, 0x05, 0x2e, 0, 0, 0,    /* 53 mov rax, [rip+0x2e]  (entry at 0x88) */
    0xff, 0xe0,                         /* 5a jmp rax */
    0xf4,                               /* 5c hlt */
    0xeb, 0xfd,                         /* 5d jmp 0x5c */
    0x90,                               /* 5f nop (pad) */
    /* 60 GDT: null, 08 code32, 10 data32, 18 code64 */
    0, 0, 0, 0, 0, 0, 0, 0,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0xcf, 0x00,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x92, 0xcf, 0x00,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0xaf, 0x00,
    0x1f, 0x00, 0, 0, 0, 0,             /* 80 GDTR: limit, base = base+0x60 */
    0, 0,                               /* 86 pad */
    0, 0, 0, 0, 0, 0, 0, 0              /* 88 64-bit entry address */
};

/** Values the BSP supplies. All are host values of the processor that
 * builds the page; none comes from a guest. */
typedef struct {
    uint64_t base;    /* host-physical page for the code: 1000h..FF000h, page aligned */
    uint64_t cr3;     /* BSP CR3; must be below 4 GiB (loaded by 32-bit code) */
    uint64_t cr4;     /* BSP CR4; only the bits legal before long mode are used;
                         with PCIDE (bit 17) CR3[11:0] must be 0 */
    uint64_t cr0;     /* BSP CR0; needs PE and PG */
    uint64_t efer;    /* BSP EFER; LME required, NXE and SCE copied, rest ignored */
    uint64_t entry;   /* canonical 64-bit address of the AP entry routine */
} StockSmpTrampArgs;

/** CR4 bits the 32-bit section may set: PSE, PAE, MCE, PGE, OSFXSR,
 * OSXMMEXCPT. PCIDE/LA57/CET need long mode or other state and are left
 * for the 64-bit entry to copy from the BSP. */
#define STOCK_TRAMP_CR4_MASK UINT64_C(0x6f0)
#define STOCK_TRAMP_EFER_MASK UINT64_C(0x901)

static inline void stock_tramp_put32(uint8_t *p, unsigned off, uint32_t v)
{ p[off] = (uint8_t)v; p[off + 1] = (uint8_t)(v >> 8); p[off + 2] = (uint8_t)(v >> 16); p[off + 3] = (uint8_t)(v >> 24); }

/** SIPI vector for a trampoline page, or 0 when the page cannot be named
 * by a vector (not page aligned, page 0, or at/above 1 MiB). */
static inline unsigned stock_smp_tramp_vector(uint64_t base)
{
    return (base & 0xfffu) || base < 0x1000u || base >= 0x100000u ? 0 : (unsigned)(base >> 12);
}

/** Write the patched start code into `page` (the 4 KiB at host-physical
 * a->base, identity mapped for the caller).
 * @return 1 on success; 0 with the page untouched when an argument cannot
 *         be encoded: base not a SIPI-addressable page, CR3 at or above
 *         4 GiB, CR4 without PAE, CR0 without PE|PG, EFER without LME, a
 *         null / non-canonical entry, or CR4.PCIDE with a non-zero PCID in
 *         CR3[11:0]. The last cannot be carried over: this page loads CR3
 *         with PCIDE clear, and the 64-bit code that later copies the BSP's
 *         CR4 would fault, since "attempting to set CR4.PCIDE with a MOV to
 *         CR4 if EFER.LMA = 0 or CR3[11:0] <> 0 causes a #GP exception"
 *         (APM vol. 2 §5.5.1).
 */
static inline int stock_smp_tramp_build(uint8_t *page, const StockSmpTrampArgs *a)
{
    if (!page || !a || !stock_smp_tramp_vector(a->base) || (a->cr3 >> 32) || !(a->cr4 & 0x20u) ||
        ((a->cr4 & 0x20000u) && (a->cr3 & 0xfffu)) ||
        (a->cr0 & UINT64_C(0x80000001)) != UINT64_C(0x80000001) || (a->cr0 >> 32) || !(a->efer & 0x100u) ||
        !a->entry || ((a->entry >> 47) != 0 && (a->entry >> 47) != 0x1ffffu)) return 0;
    /* volatile: the firmware links without a C runtime, so the compiler
     * must not turn this copy into a memcpy call. */
    { volatile uint8_t *d = page; for (unsigned i = 0; i < StockTrampBytes; ++i) d[i] = stock_smp_tramp_code[i]; }
    const uint32_t base = (uint32_t)a->base;
    stock_tramp_put32(page, StockTrampJmp32, base + StockTrampPm32);
    stock_tramp_put32(page, StockTrampCr4, (uint32_t)(a->cr4 & STOCK_TRAMP_CR4_MASK));
    stock_tramp_put32(page, StockTrampCr3, (uint32_t)a->cr3);
    stock_tramp_put32(page, StockTrampEfer, (uint32_t)(a->efer & STOCK_TRAMP_EFER_MASK));
    stock_tramp_put32(page, StockTrampCr0, (uint32_t)a->cr0);
    stock_tramp_put32(page, StockTrampJmp64, base + StockTrampLm64);
    stock_tramp_put32(page, StockTrampGdtBase, base + StockTrampGdt);
    stock_tramp_put32(page, StockTrampEntry, (uint32_t)a->entry);
    stock_tramp_put32(page, StockTrampEntry + 4, (uint32_t)(a->entry >> 32));
    return 1;
}
#endif
