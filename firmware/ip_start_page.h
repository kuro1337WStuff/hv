/** @file The page below 1 MiB on which another processor starts for the in-place
 * hypervisor: from the STARTUP to 64-bit code on the hypervisor's page tables.
 *
 * Page numbers are physical pages of the AMD APM volumes 1-5 PDF (24592 Rev. 3.25, 24593
 * Rev. 3.46); "MP" is the MultiProcessor Specification 1.4 (Intel's), from which the
 * meaning of the vector comes: execution begins in real mode at 000VV000h (MP p. 79).
 * The APM says the same in its section on the start after SKINIT (p. 1049).
 *
 * What the code finds is the state after INIT (pp. 965-967), which a STARTUP leaves as it
 * is but for CS:IP (MP p. 79): 16-bit real mode, RFLAGS = 2, EFER = 0, RDX = family, model
 * and stepping, every other general register 0. The exception is a start after SKINIT,
 * which also clears GIF and sets R_INIT (p. 1048); the hypervisor lets no guest execute
 * SKINIT (ip_exit.h).
 *
 * What it must not lose. INIT leaves CR0.CD and CR0.NW as they were (p. 965), and the
 * guest has to find them so, and RDX too. Both are overwritten on the way to long mode,
 * and so they are kept in registers and not in the page: several processors can be on it
 * at the same time. For that reason the page is only read here, and its descriptors have
 * their accessed bits set. The manual does not say that a set bit is not written again
 * (pp. 555, 557), so CR0.WP stays 0 until the code behind `entry` has a GDT of its own:
 * with WP = 0 the supervisor can write to a page that is read-only (p. 506).
 *
 * Order for long mode: CR4.PAE, CR3, EFER.LME, CR0.PG, then a branch, both in a page that
 * is mapped to itself (p. 975). NXE is set with LME, for the tables hold NX bits; every
 * processor of the machine is taken to have it once ip_admit() has seen it on the first.
 *
 * Until the 64-bit IDT is loaded no exception or interrupt may occur, and only hardware
 * can keep an NMI away (p. 976): one that was held through the INIT state is delivered
 * behind the STARTUP (p. 1137) and is lost here with the processor. The hypervisor sends
 * none to a processor on this way and passes none of the guest's on (ip_smp.h); one from
 * a device is a limit. A machine check with CR4.MCE = 0 is a shutdown (p. 784), as it is
 * for any processor that starts.
 *
 * ml64 assembles no 16-bit code, so the instructions are bytes. Pure: builds in memory.
 * Host tests: lab/tests/ip_start_page_test.c, and ip_start_page_emu_test.py beside it,
 * which executes the page in an emulator. */
#ifndef HV_IP_START_PAGE_H
#define HV_IP_START_PAGE_H
#include <stdint.h>

enum {
    IpStart32 = 0x20, IpStart64 = 0x58, IpStartGdt = 0x68, IpStartGdtr = 0x88,
    IpStartJump32 = 0x1a, IpStartCr3 = 0x34, IpStartJump64 = 0x52, IpStartGdtBase = 0x8a,
    IpStartArgument = 0x90, IpStartEntry = 0x98, IpStartBytes = 0xa0
};

/** Selectors 10h and 18h are IpSelData and IpSelCode of ip_tables.h. */
static const uint8_t ip_start_code[IpStartBytes] = {
    /* 16-bit, CS:IP = VV00:0000h */
    0x8c, 0xc8,                         /* 00 mov ax, cs */
    0x8e, 0xd8,                         /* 02 mov ds, ax */
    0x66, 0x89, 0xd6,                   /* 04 mov esi, edx */
    0x0f, 0x20, 0xc7,                   /* 07 mov edi, cr0 */
    0x66, 0x0f, 0x01, 0x16, 0x88, 0x00, /* 0a lgdt [88h], with a 32-bit base */
    0x66, 0x89, 0xf8,                   /* 10 mov eax, edi */
    0x0c, 0x01,                         /* 13 or al, 1: PE. NW without CD would be #GP (p. 720) */
    0x0f, 0x22, 0xc0,                   /* 15 mov cr0, eax */
    0x66, 0xea, 0, 0, 0, 0, 0x08, 0x00, /* 18 jmp 08h:base + 20h */
    /* 32-bit, flat */
    0xb8, 0x10, 0x00, 0x00, 0x00,       /* 20 mov eax, 10h */
    0x8e, 0xd8,                         /* 25 mov ds, ax */
    0x8e, 0xc0,                         /* 27 mov es, ax */
    0x8e, 0xd0,                         /* 29 mov ss, ax */
    0xb8, 0x20, 0x00, 0x00, 0x00,       /* 2b mov eax, 20h: PAE */
    0x0f, 0x22, 0xe0,                   /* 30 mov cr4, eax */
    0xb8, 0, 0, 0, 0,                   /* 33 mov eax, <cr3> */
    0x0f, 0x22, 0xd8,                   /* 38 mov cr3, eax */
    0xb9, 0x80, 0x00, 0x00, 0xc0,       /* 3b mov ecx, C0000080h: EFER */
    0xb8, 0x00, 0x09, 0x00, 0x00,       /* 40 mov eax, 900h: LME, NXE */
    0x31, 0xd2,                         /* 45 xor edx, edx */
    0x0f, 0x30,                         /* 47 wrmsr */
    0xb8, 0x11, 0x00, 0x00, 0x80,       /* 49 mov eax, 80000011h: PG, ET, PE; caches on */
    0x0f, 0x22, 0xc0,                   /* 4e mov cr0, eax */
    0xea, 0, 0, 0, 0, 0x18, 0x00,       /* 51 jmp 18h:base + 58h */
    /* 64-bit */
    0x48, 0x8b, 0x0d, 0x31, 0, 0, 0,    /* 58 mov rcx, [90h] */
    0xff, 0x25, 0x33, 0, 0, 0,          /* 5f jmp [98h] */
    0, 0, 0,                            /* 65 */
    /* 68 GDT: null, 32-bit code, flat data, 64-bit code */
    0, 0, 0, 0, 0, 0, 0, 0,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9b, 0xcf, 0x00,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x00,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9b, 0xaf, 0x00,
    0x1f, 0x00, 0, 0, 0, 0,             /* 88 limit and base of the GDT */
    0, 0,                               /* 8e */
    0, 0, 0, 0, 0, 0, 0, 0,             /* 90 argument */
    0, 0, 0, 0, 0, 0, 0, 0              /* 98 entry */
};

/** The vector of a STARTUP that names this page, or 0 when none does: the address is no
 * whole page, page 0, or not below 1 MiB. Vectors A0h to BFh are reserved (MP p. 79). */
static inline unsigned ip_start_vector(uint64_t base)
{
    const uint64_t vector = base >> 12;
    return (base & 0xfff) || vector > 0xff || (vector >= 0xa0 && vector <= 0xbf) ? 0 : (unsigned)vector;
}

/** Write the start code.
 *
 * At `entry`: 64-bit mode with interrupts off, on `cr3`, CS = 18h, DS = ES = SS = 10h;
 * RCX = `argument`; ESI = EDX and EDI = CR0 as INIT left them. The upper halves of the two
 * are undefined, as those of all registers are behind 32-bit code (p. 70). CR0 = 80000011h,
 * CR4 = 20h, EFER = LMA, LME and NXE. No stack; the GDT is that of this page, the IDT still
 * that of real mode. FS, GS, LDTR and TR, all floating-point and media state and every MSR
 * but EFER are as INIT left them.
 * @param page     where the caller reaches the page, 4 KiB; only IpStartBytes are written.
 * @param base     its physical address. The tables of `cr3` map it to itself, executable.
 * @param cr3      loaded by 32-bit code, so below 4 GiB (p. 976).
 * @param entry    mapped there too.
 * @return NULL; "START PAGE ADDRESS": no vector names it; "START PAGE CR3". After a
 *         refusal the page is unchanged. */
static inline const char *ip_start_build(uint8_t *page, uint64_t base, uint64_t cr3, uint64_t entry, uint64_t argument)
{
    volatile uint8_t *to = page; /* volatile: no memcpy call without a C runtime */
    if (!ip_start_vector(base)) return "START PAGE ADDRESS";
    if (cr3 >> 32) return "START PAGE CR3";
    for (unsigned i = 0; i < IpStartBytes; ++i) to[i] = ip_start_code[i];
    for (unsigned i = 0; i < 4; ++i) {
        to[IpStartJump32 + i] = (uint8_t)((base + IpStart32) >> 8 * i);
        to[IpStartJump64 + i] = (uint8_t)((base + IpStart64) >> 8 * i);
        to[IpStartGdtBase + i] = (uint8_t)((base + IpStartGdt) >> 8 * i);
        to[IpStartCr3 + i] = (uint8_t)(cr3 >> 8 * i);
    }
    for (unsigned i = 0; i < 8; ++i) {
        to[IpStartArgument + i] = (uint8_t)(argument >> 8 * i);
        to[IpStartEntry + i] = (uint8_t)(entry >> 8 * i);
    }
    return 0;
}
#endif
