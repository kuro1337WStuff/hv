/** @file The C side of ip_entry.asm: what the entry reads and writes, and the
 * functions on both sides. The assembly has the offsets as numbers; each one is
 * asserted here, so a field that moves stops the build.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_ENTRY_H
#define HV_IP_ENTRY_H
#include <stddef.h>
#include <stdint.h>
#include "ip_state.h"

/** The guest's registers that neither VMRUN nor VMSAVE switches (pp. 986-987, 990)
 * and that C code may change. RAX, RSP and RIP are in the VMCB. XMM6 to XMM15 are
 * not here: the compiler preserves them, so they stay the guest's. */
typedef struct {
    uint64_t rbx, rcx, rdx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15;
    uint8_t xmm[6][16]; /**< XMM0 to XMM5; MOVAPS needs a multiple of 16 */
} IpBank;

/** Everything the entry needs, in the hypervisor's own block. Physical addresses are
 * the hypervisor's addresses too: its tables map one to one. */
typedef struct {
    uint64_t vmcb;          /**< physical; 4 KiB aligned */
    uint64_t host;          /**< physical; page for the host's side of VMSAVE */
    IpBank *bank;           /**< in the block, 16-byte aligned */
    uint64_t cr3, cr0, cr4; /**< the hypervisor's; CR4.PGE clear */
    uint64_t efer;          /**< the hypervisor's: SVME and NXE set */
    uint64_t stack;         /**< end of its stack, a multiple of 16 */
    uint64_t arrive;        /**< IpArrive of the copy */
    uint8_t gdtr[16];       /**< limit in bytes 0-1, base in 2-9 */
    uint8_t idtr[16];
    IpLive live;            /**< written by IpTakeOver; by IpJoin only cr0, as INIT left it */
    uint32_t id;            /**< APIC ID, by which IpJoin finds its record */
    uint32_t signature;     /**< EDX as INIT left it, written by IpJoin */
    uint8_t begun;          /**< not the first start: the VMCB has the guest's VMSAVE state */
    volatile long *beat;    /**< counted up while the processor waits for a real INIT */
} IpStart;

/** What IpJoin gets as its argument: the records of all processors. */
typedef struct {
    IpStart *first;
    uint64_t stride; /**< bytes from one to the next */
    uint64_t count;
} IpOthers;

/** The stack of a gate, from RSP up. */
typedef struct {
    uint64_t rax, rcx, rdx, r8, r9, r10, r11;
    uint64_t vector, error; /**< error is 0 where the processor pushes none */
    uint64_t rip, cs, rflags, rsp, ss;
} IpTrap;

#define IP_AT(type, field, at) _Static_assert(offsetof(type, field) == (at), #type "." #field " moved: ip_entry.asm")
IP_AT(IpBank, rbx, 0);
IP_AT(IpBank, rdx, 16);
IP_AT(IpBank, rbp, 24);
IP_AT(IpBank, r8, 48);
IP_AT(IpBank, r15, 104);
IP_AT(IpBank, xmm, 112);
IP_AT(IpStart, vmcb, 0);
IP_AT(IpStart, host, 8);
IP_AT(IpStart, bank, 16);
IP_AT(IpStart, cr3, 24);
IP_AT(IpStart, cr0, 32);
IP_AT(IpStart, cr4, 40);
IP_AT(IpStart, efer, 48);
IP_AT(IpStart, stack, 56);
IP_AT(IpStart, arrive, 64);
IP_AT(IpStart, gdtr, 72);
IP_AT(IpStart, idtr, 88);
IP_AT(IpStart, live, 104);
IP_AT(IpStart, id, 224);
IP_AT(IpStart, signature, 228);
IP_AT(IpStart, begun, 232);
IP_AT(IpStart, beat, 240);
IP_AT(IpOthers, first, 0);
IP_AT(IpOthers, stride, 8);
IP_AT(IpOthers, count, 16);
IP_AT(IpLive, cr0, 0);
IP_AT(IpLive, cr2, 8);
IP_AT(IpLive, cr3, 16);
IP_AT(IpLive, cr4, 24);
IP_AT(IpLive, efer, 32);
IP_AT(IpLive, dr6, 40);
IP_AT(IpLive, dr7, 48);
IP_AT(IpLive, rflags, 56);
IP_AT(IpLive, pat, 64);
IP_AT(IpLive, rip, 72);
IP_AT(IpLive, rsp, 80);
IP_AT(IpLive, gdt_base, 88);
IP_AT(IpLive, idt_base, 96);
IP_AT(IpLive, gdt_limit, 104);
IP_AT(IpLive, idt_limit, 106);
IP_AT(IpLive, es, 108);
IP_AT(IpLive, cs, 110);
IP_AT(IpLive, ss, 112);
IP_AT(IpLive, ds, 114);
IP_AT(IpTrap, vector, 56);
IP_AT(IpTrap, error, 64);
IP_AT(IpTrap, rip, 72);

/* ---- ip_entry.asm; the contracts stand beside the labels ---- */
const char *IpTakeOver(IpStart *start);
void IpArrive(void);  /**< an address for IpStart.arrive, never called from C */
void IpJoin(void);    /**< an address for ip_start_build(), never called from C */
void IpGates(void);   /**< first of 256 gates, IP_GATE_BYTES apart; an address too */
void IpVmrunAt(void); /**< the address of the one VMRUN */
void ip_window(void); /**< GIF = 1 for a moment */
void ip_nmi_gate(void);
void ip_sx_gate(void); /**< both only for the IDT, with more than one processor */
void ip_end_gate(void);
void ip_end_sx_gate(void); /**< both only for the IDT, while the machine waits for its reset */
enum { IP_GATE_BYTES = 16 };

/* ---- what the entry calls ---- */
/** In the original image, on the firmware's tables, interrupts off. Fills the VMCB
 * from start->live. @return NULL, or a name: then nothing of the machine changed. */
const char *IpPrepare(IpStart *start);
/** In the copy, on the hypervisor's own tables, before the first VMRUN of each start of a
 * processor. @return as IpExit(). */
int IpHostStart(IpStart *start);
/** After each #VMEXIT, GIF = 0.
 * @return 0: enter the guest. 1: the processor waits for a real INIT. */
int IpExit(IpStart *start);
/** An NMI, and a redirected INIT, that came in ip_window() or while waiting for the INIT. */
void IpHostNmi(void);
void IpHostInit(void);
/** An exception in the hypervisor itself. Prints and does not return. */
void IpFault(const IpTrap *trap);
#endif
