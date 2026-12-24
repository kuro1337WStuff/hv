/** @file The in-place hypervisor itself: its memory, what it does before the first
 * VMRUN, and its exits. Included by ip_loader.c only.
 *
 * One image, two lives. The loader runs in the image as the firmware loaded it; the
 * hypervisor runs in a copy of it (ip_image.h) with tables of its own. Each has its own
 * static variables: what the loader sets after the copy the hypervisor does not see. So
 * everything both need is in IpHv, which lies in the block and not in the image, and no
 * static variable may hold an address inside the image.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Lines of the hypervisor:
 *   HV:IP:HOST   its tables are loaded. WRITEGP, READGP: did a write of MTRRcap and a
 *                read of the GHCB register fault, as the manual says? Each 1 is a way
 *                through its own #GP gate and back, with GIF = 0
 *   HV:STOCK:RUN the run loop begins: once in a boot, before any receipt of the wire. The
 *                bench tools count boots by it
 *   HV:IP:MSRGP  an MSR access of the guest ended in #GP; the first 32 of them
 *   HV:IP:EXITS  the number of exits is a power of two, from 4096 on: where the guest is
 *   HV:IP:EXIT, HV:IP:KERNEL
 *   HV:IP:APICBASE, HV:IP:MICROCODE, HV:IP:P0, HV:IP:SKINIT, HV:IP:MTRROFF
 *                what the guest did there; the first 32 of them together. MTRROFF: it
 *                cleared MTRRdefType.E, which is held back (ip_msr.h)
 *   HV:IP:STOP=<name>, HV:IP:AT and HV:IP:REGS, HV:STOCK:STOP:<name>
 * The last one is the line on which the bench tools end a run. No stop line is ever
 * left out. A minute later the hypervisor resets the machine, if its firmware says how. */
#ifndef HV_IP_HOST_H
#define HV_IP_HOST_H
#include "ip_acpi.h"
#include "ip_admit.h"
#include "ip_call.h"
#include "ip_clock.h"
#include "ip_entry.h"
#include "ip_exit.h"
#include "ip_gate.h"
#include "ip_log.h"
#include "ip_map.h"
#include "ip_msr.h"
#include "ip_port.h"
#include "ip_tables.h"
#include "stock_hypercall.h"
#pragma intrinsic(_disable)

enum { IpHostStack = 0x8000, IpIstStack = 0x2000, IpHostPool = 64 };

/** All memory of the hypervisor but its code and its two sets of page tables. The
 * members before `gdt` are whole pages. Zeroed by the loader. */
typedef struct {
    uint8_t vmcb[0x1000];
    uint8_t save[0x1000];  /**< for VM_HSAVE_PA: the processor's, never touched here */
    uint8_t host[0x1000];  /**< the host's side of VMSAVE */
    uint8_t iopm[IpIopmBytes];
    uint8_t msrpm[StockMsrpmBytes];
    uint64_t idt[512];
    uint8_t guard[0x1000]; /**< not mapped: a stack that is too deep ends in #DF */
    uint8_t stack[IpHostStack];
    uint8_t ist[IpIstCount][IpIstStack];
    uint64_t gdt[IpGdtBytes / 8];
    uint8_t tss[(IpTssBytes + 15) & ~15];
    IpBank bank;
    IpStart start;
    uint64_t block, bytes, low;    /**< the hidden block and the hidden page below 1 MiB */
    uint64_t bridge, bridge_bytes; /**< the original's code around MOV CR3 */
    StockNptPool pool;             /**< the hypervisor's own page tables */
    IpMap map;
    uint32_t fn80000001_edx, fn80000008_eax, fn8000001f_ebx;
    IpAdmit admit;
    IpMsrCpu cpu;
    IpMsrGuest guest;
    IpClock clock;
    uint64_t exits;
    uint16_t reset_port;           /**< of ip_acpi_reset_port(), 0 for none */
    uint8_t reset_value;
    uint8_t left, kernel;          /**< boot services have ended; EFER was written after */
    uint8_t keep;                  /**< the requests of ip_call.h stay open after that */
    uint8_t refused;               /**< HV:IP:MSRGP lines so far */
    uint8_t told;                  /**< lines so far of the five that ip_tell() counts */
    uint32_t cpus;                 /**< processors that the MADT enables */
    StockHvSession session;
    StockHvStats stats;
} IpHv;
_Static_assert(offsetof(IpHv, gdt) % 0x1000 == 0 && offsetof(IpHv, bank) % 16 == 0 && offsetof(IpHv, stack) % 0x1000 == 0,
               "pages are whole and MOVAPS is aligned");
#define IP_HV_BYTES ((sizeof(IpHv) + 0xfff) & ~(size_t)0xfff)

static IpHv *ip_hv;       /* in the block; set before the copy is made */
static IpLog ip_log;      /* numbers only, so the copy starts with the text so far */
static uint8_t ip_inside; /* the loader's: it is a guest now and has no port */

static void ip_out(const char *text)
{
    if (ip_inside) ip_say(text); else ip_log_text(&ip_log, text);
}
static void ip_field(const char *name, uint64_t value)
{
    ip_out(name);
    if (ip_inside) ip_say_hex(value); else ip_log_hex(&ip_log, value);
}

/** The two lines of a stop. */
static void ip_stop_lines(const char *name)
{
    ip_out("HV:IP:STOP="); ip_out(name); ip_out("\r\n");
    if (ip_hv && ip_hv->exits) {
        const uint8_t *v = ip_hv->vmcb;
        const IpBank *b = &ip_hv->bank;
        ip_field("HV:IP:AT:EXITS=", ip_hv->exits);
        ip_field(":CODE=", ip_vmcb64(v, 0x070)); ip_field(":INFO1=", ip_vmcb64(v, 0x078));
        ip_field(":INFO2=", ip_vmcb64(v, 0x080)); ip_field(":INT=", ip_vmcb64(v, 0x088));
        ip_field(":NEXT=", ip_vmcb64(v, 0x0c8)); ip_field(":RIP=", ip_vmcb64(v, 0x578));
        ip_field(":CS=", ip_vmcb64(v, 0x410)); ip_field(":RFLAGS=", ip_vmcb64(v, 0x570));
        ip_field(":CR0=", ip_vmcb64(v, 0x558)); ip_field(":CR2=", ip_vmcb64(v, 0x640));
        ip_field(":CR3=", ip_vmcb64(v, 0x550)); ip_field(":CR4=", ip_vmcb64(v, 0x548));
        ip_field(":EFER=", ip_vmcb64(v, 0x4d0)); ip_out("\r\n");
        ip_field("HV:IP:REGS:RAX=", ip_vmcb64(v, 0x5f8)); ip_field(":RSP=", ip_vmcb64(v, 0x5d8));
        ip_field(":RBX=", b->rbx); ip_field(":RCX=", b->rcx); ip_field(":RDX=", b->rdx);
        ip_field(":RBP=", b->rbp); ip_field(":RSI=", b->rsi); ip_field(":RDI=", b->rdi);
        ip_field(":R8=", b->r8); ip_field(":R9=", b->r9); ip_field(":R10=", b->r10); ip_field(":R11=", b->r11);
        ip_field(":R12=", b->r12); ip_field(":R13=", b->r13); ip_field(":R14=", b->r14); ip_field(":R15=", b->r15);
        ip_out("\r\n");
    }
    ip_out("HV:STOCK:STOP:"); ip_out(name); ip_out("\r\n");
}

/** Stop the machine, and reset it after a minute. In the hypervisor GIF is 0, so nothing
 * wakes the HLT. In the loader as a guest the hypervisor prints and stops. */
__declspec(noreturn) static void ip_stop(const char *name)
{
    if (ip_inside) ip_send(IpCallStop, name);
    ip_stop_lines(name);
    ip_log_drain(&ip_log);
    if (ip_hv && ip_hv->reset_port) {
        const uint64_t deadline = ip_clock_deadline(&ip_hv->clock, 60 * IP_CLOCK_UNITS_PER_SECOND);
        while (!ip_clock_due(deadline)) _mm_pause();
        __outbyte(ip_hv->reset_port, ip_hv->reset_value);
    }
    for (;;) { _disable(); __halt(); }
}

/** Read what the processor says about memory types. An MSR it does not have counts as 0.
 * Needs ip_msr_gp_gate in the loaded IDT. */
static void ip_map_read(IpMapCpu *c, uint32_t fn80000001_edx, uint32_t fn80000008_eax, uint32_t fn8000001f_ebx)
{
    uint32_t msr;
    ip_map_cpu_init(c, fn80000001_edx, fn80000008_eax, fn8000001f_ebx, __readmsr(0x277));
    for (unsigned i = 0; (msr = ip_map_cpu_msr(c, i)) != 0; ++i) {
        uint64_t value = 0;
        if (ip_msr_read(msr, &value)) value = 0;
        ip_map_cpu_set(c, msr, value);
    }
}

/* ---- before the first VMRUN ---- */
const char *IpPrepare(IpStart *start)
{
    IpHv *hv = ip_hv;
    const char *why = ip_state_fill(hv->vmcb, &start->live, (const uint8_t *)start->live.gdt_base);
    if (why) return why;
    ip_state_controls(hv->vmcb, (uint64_t)hv->iopm, (uint64_t)hv->msrpm, hv->map.root, 1, hv->cpus > 1);
    ip_admit_vmcb(hv->vmcb, &hv->admit);
    /* WP so that a read-only page is one for us too; no TS or EM, no CD or NW. */
    start->cr0 = (start->live.cr0 | 0x80010001u) & ~UINT64_C(0x6000000c);
    start->cr4 = 0x660; /* PAE, MCE, OSFXSR, OSXMMEXCPT; no global pages (pp. 510-512) */
    start->efer = start->live.efer | IpEferSvme | IpEferNxe;
#if HV_FAULT_IP == 5
    ip_vmcb_put32(hv->vmcb, IpVmcbInterrupt, IpIntMasking);
#elif HV_FAULT_IP == 6
    _sgdt(start->gdtr);
#endif
    why = ip_host_gate(hv->block, hv->bytes, start->gdtr, start->idtr, start->cr3, start->stack);
    return why ? why : ip_entry_gate(hv->vmcb, start->efer, hv->cpus > 1);
}

void IpHostStart(IpStart *start)
{
    IpHv *hv = ip_hv;
    for (uint64_t at = 0; at < hv->bridge_bytes; at += 0x1000) {
        ip_host_unmap(&hv->pool, start->cr3, hv->bridge + at);
        __invlpg((void *)(hv->bridge + at));
    }
    __writemsr(0xc0010117u, (uint64_t)hv->save);
    if (hv->cpu.tsc_ratio && hv->guest.tsc_ratio != UINT64_C(1) << 32) __writemsr(0xc0000104u, UINT64_C(1) << 32);
    if (hv->admit.guest_spec_ctrl) __writemsr(0x48, 0); /* the guest's own is in the VMCB */
    /* #GP: a write of MTRRcap (p. 688), and the GHCB register in host mode (p. 1087). */
    uint64_t ghcb;
    const int write_faulted = ip_msr_write(0xfe, 0), read_faulted = ip_msr_read(0xc0010130u, &ghcb);
    ip_field("HV:IP:HOST:WRITEGP=", (uint64_t)write_faulted); ip_field(":READGP=", (uint64_t)read_faulted);
    ip_field(":CR0=", __readcr0()); ip_field(":CR3=", __readcr3()); ip_field(":CR4=", __readcr4());
    ip_field(":EFER=", __readmsr(0xc0000080u)); ip_out("\r\nHV:STOCK:RUN\r\n");
}

void IpFault(const IpTrap *trap)
{
    ip_field("HV:IP:FAULT:VECTOR=", trap->vector); ip_field(":ERROR=", trap->error);
    ip_field(":RIP=", trap->rip); ip_field(":RSP=", trap->rsp); ip_field(":RFLAGS=", trap->rflags);
    ip_field(":CR2=", __readcr2()); ip_field(":RCX=", trap->rcx); ip_field(":RDX=", trap->rdx);
    ip_out("\r\n");
    ip_stop("HOST FAULT");
}

/* ---- exits ---- */
/** Flush the guest's translations at the next entry (Table 15-9, p. 1014). */
static void ip_flush(IpHv *hv)
{
    *(volatile uint8_t *)(hv->vmcb + 0x05c) = hv->admit.svm_edx >> 6 & 1 ? 3 : 1;
}

/** ip_exit_done() with the guest's DebugCtl.BTF, which is in the MSR: branch recording is
 * not virtualized here (p. 1025). */
static const char *ip_done(IpHv *hv, uint64_t next)
{
    const int tf = (int)(ip_vmcb64(hv->vmcb, 0x570) >> 8 & 1);
    return ip_exit_done(hv->vmcb, next, tf && (__readmsr(0x1d9) >> 1 & 1));
}

static uint64_t ip_answer(const IpHv *hv, uint64_t what)
{
    const IpLive *l = &hv->start.live;
    switch (what) {
    case IpAskBlock: return hv->block;
    case IpAskBlockBytes: return hv->bytes;
    case IpAskLow: return hv->low;
    case IpAskExits: return hv->exits;
    case IpAskClock: return ip_clock_now(&hv->clock);
    case IpAskCr0: return l->cr0;
    case IpAskCr3: return l->cr3;
    case IpAskCr4: return l->cr4;
    case IpAskEfer: return l->efer;
    case IpAskPat: return l->pat;
    case IpAskDr7: return l->dr7;
    case IpAskGdtBase: return l->gdt_base;
    case IpAskGdtLimit: return l->gdt_limit;
    case IpAskIdtBase: return l->idt_base;
    case IpAskIdtLimit: return l->idt_limit;
    case IpAskEs: return l->es;
    case IpAskCs: return l->cs;
    case IpAskSs: return l->ss;
    case IpAskDs: return l->ds;
    case IpAskMapTables: return hv->map.pool.used;
    default: return 0;
    }
}

/** A request of ip_call.h. @return 0 if it is none. */
static int ip_exit_call(IpHv *hv, IpBank *b)
{
    char text[33];
    const uint64_t part[4] = {b->rdx, b->r8, b->r9, b->r10};
    if (hv->vmcb[0x4cb] || ip_vmcb64(hv->vmcb, 0x5f8) != IP_CALL_KEY || (hv->left && !hv->keep)) return 0;
    switch (b->rcx) {
    case IpCallText:
    case IpCallStop:
        for (unsigned i = 0; i < 32; ++i) text[i] = (char)(part[i >> 3] >> (8 * (i & 7)));
        text[32] = 0;
        if (b->rcx == IpCallStop) ip_stop(text);
        ip_out(text);
        return 1;
    case IpCallAsk:
        if (part[0] >= IpAskCount) return 0;
        ip_vmcb_put64(hv->vmcb, 0x5f8, ip_answer(hv, part[0]));
        return 1;
    case IpCallLeft:
        hv->left = 1;
        ip_field("HV:IP:EXIT:EXITS=", hv->exits); ip_out("\r\n");
        return 1;
    case IpCallKeep:
        if (hv->left) return 0;
        hv->keep = 1;
        return 1;
    default:
        return 0;
    }
}

/** A request of the diagnostic wire (stock_hypercall.h), with the receipt the board
 * prints. @return 0 if it is none. */
static int ip_exit_wire(IpHv *hv, IpBank *b)
{
#if HV_WIRE
    UINT64 rax = ip_vmcb64(hv->vmcb, 0x5f8);
    hv->stats.exits = hv->exits;
    if (!stock_wire_dispatch(&rax, &b->rcx, &b->rdx, &b->r8, &b->r10, &b->r11, hv->vmcb[0x4cb],
                             &hv->session, &hv->stats, 0)) return 0;
    ip_vmcb_put64(hv->vmcb, 0x5f8, rax);
    const int accepted = b->r10 == HV_WIRE_ACCEPTED;
    const StockWireReceipt receipt = stock_wire_receipt(&hv->stats, accepted);
    if (receipt == StockWireQuiet) return 1;
    ip_field("HV:WIRE:RCX=", hv->stats.wire_last_rcx); ip_field(":R10=", b->r10); ip_field(":RAX=", rax);
    ip_field(":CPL=", hv->vmcb[0x4cb]); ip_field(":CR3=", ip_vmcb64(hv->vmcb, 0x550)); ip_out("\r\n");
    if (receipt == StockWirePrintLast) { ip_field("HV:WIRE:LIMIT:ACCEPTED=", (uint64_t)accepted); ip_out("\r\n"); }
    return 1;
#else
    (void)hv; (void)b;
    return 0;
#endif
}

/** A line about something that the guest may do as often as it likes, with one counter for
 * all of them: a line takes the UART milliseconds, and the guest waits for it. */
static void ip_tell(IpHv *hv, const char *name, uint64_t value)
{
    if (hv->told == 32) return;
    ++hv->told;
    ip_field(name, value); ip_out("\r\n");
}

/** #GP(0) for an MSR access. The first ones get a line: a guest that did not expect the
 * fault ends without saying where.
 * @param value of a write; a read has none. */
static const char *ip_refuse_msr(IpHv *hv, uint32_t msr, int write, uint64_t value)
{
    if (hv->refused < 32) {
        ++hv->refused;
        ip_field("HV:IP:MSRGP:MSR=", msr); ip_field(":WRITE=", (uint64_t)write);
        ip_field(":VALUE=", write ? value : 0); ip_field(":RIP=", ip_vmcb64(hv->vmcb, 0x578)); ip_out("\r\n");
    }
    return ip_exit_fault(hv->vmcb, IP_EVENT_GP0);
}

/** The guest writes a register that decides memory types: split the map first, for the
 * old and the new value. The register is read back afterwards, for a write can leave
 * something else there: reserved bits of SMM_ADDR and SMM_MASK read as zero (p. 797), and
 * a model may ignore the write, as Family 1Ah Model 44h does for these two while
 * HWCR.SmmLock is set (PPR 57896 Rev. 3.00, pp. 27, 204, 213-214). The map follows what
 * the register holds, whatever the reason. A value that takes WB from the hypervisor's own
 * memory stops the machine before it is written. */
static const char *ip_exit_mtrr(IpHv *hv, uint32_t msr, uint64_t value, uint64_t next)
{
    IpMapCpu c;
    BOOLEAN flush = FALSE;
    ip_map_read(&c, hv->fn80000001_edx, hv->fn80000008_eax, hv->fn8000001f_ebx);
    const char *why = ip_map_write(&hv->map, &c, msr, value, &flush);
    if (!why) why = ip_map_own_type(&hv->map, &c);
    if (why) return why;
    const int faulted = ip_msr_write(msr, value);
    uint64_t held = value;
    if (!faulted && !ip_msr_read(msr, &held) && held != value) {
        ip_map_cpu_set(&c, msr, held);
        why = ip_map_fit(&hv->map, &c, &flush);
        if (why) return why;
    }
    if (flush) ip_flush(hv);
    if (!faulted && msr == 0x2ff) hv->guest.mtrr_off = 0;
    return faulted ? ip_refuse_msr(hv, msr, 1, value) : ip_done(hv, next);
}

static const char *ip_exit_msr(IpHv *hv, IpBank *b, uint64_t next)
{
    uint8_t *v = hv->vmcb;
    const int write = ip_vmcb64(v, 0x078) & 1;
    const uint32_t msr = (uint32_t)b->rcx;
    uint64_t value = (uint64_t)(uint32_t)b->rdx << 32 | (uint32_t)ip_vmcb64(v, 0x5f8);
    switch (ip_msr_exit(&hv->cpu, &hv->guest, v, msr, write, &value)) {
    case IpMsrNext:
        if (!write) {
#if HV_FAULT_IP == 3
            if (msr == 0xc0000080u) value |= IpEferSvme;
#endif
            ip_vmcb_put64(v, 0x5f8, (uint32_t)value);
            b->rdx = value >> 32;
        }
        return ip_done(hv, next);
    case IpMsrGp:
        return ip_refuse_msr(hv, msr, write, value);
    case IpMsrEferSet:
        ip_flush(hv);
        if (hv->left && !hv->kernel) {
            hv->kernel = 1;
            ip_field("HV:IP:KERNEL:EFER=", value); ip_field(":RIP=", ip_vmcb64(v, 0x578)); ip_out("\r\n");
        }
        return ip_done(hv, next);
    case IpMsrTscSet:
        return ip_done(hv, next);
    case IpMsrApicBase: {
        const uint64_t page = value & UINT64_C(0x000ffffffffff000);
        if (page - hv->block < hv->bytes || page == hv->low) return "APIC BASE IN BLOCK";
        if (ip_msr_write(msr, value)) return ip_refuse_msr(hv, msr, 1, value);
        ip_tell(hv, "HV:IP:APICBASE=", value);
        return ip_done(hv, next);
    }
    case IpMsrIcr:
        _mm_mfence(); /* WRMSR of an x2APIC register does not serialize (p. 1153) */
        if (ip_msr_write(msr, value)) return ip_refuse_msr(hv, msr, 1, value);
        hv->guest.icr = value;
        return ip_done(hv, next);
    case IpMsrMtrr:
        return ip_exit_mtrr(hv, msr, value, next);
    case IpMsrMtrrOff:
        ip_flush(hv);
        ip_tell(hv, "HV:IP:MTRROFF:HELD=", value);
        return ip_done(hv, next);
    case IpMsrMicrocode:
        ip_tell(hv, "HV:IP:MICROCODE:DROPPED=", value);
        return ip_done(hv, next);
    case IpMsrPState:
        ip_tell(hv, "HV:IP:P0:WRITTEN=", value);
        return ip_done(hv, next);
    }
    return "MSR RESULT";
}

/** Every exit form B has. NULL: enter again. */
static const char *ip_exit_one(IpHv *hv)
{
    uint8_t *v = hv->vmcb;
    IpBank *b = &hv->bank;
    const uint64_t code = ip_vmcb64(v, 0x070), info1 = ip_vmcb64(v, 0x078), next = ip_vmcb64(v, 0x0c8);
    const char *why;
    switch (code) {
    case 0x76: /* INVD: what the hypervisor has in the caches must not be lost */
        __wbinvd();
        return ip_done(hv, next);
    case 0x7b: {
        uint64_t rax = ip_vmcb64(v, 0x5f8);
        why = ip_port_exit(info1, &ip_log.guest, ip_log.base, ip_log.ports, &rax);
        if (why) return why;
#if HV_FAULT_IP == 8
        StockIoio io; /* the negative image port-ones: every IN reads ones, as before ip_uart.h */
        if (!stock_ioio_decode(info1, &io) && io.in) rax |= (UINT64_C(1) << 8 * io.bytes) - 1;
#endif
        ip_vmcb_put64(v, 0x5f8, rax);
        return ip_done(hv, ip_vmcb64(v, 0x080));
    }
    case 0x7c: return ip_exit_msr(hv, b, next);
    case 0x7f: return "GUEST SHUTDOWN";
    case 0x81:
        if (ip_exit_call(hv, b) || ip_exit_wire(hv, b)) return ip_done(hv, next);
        return ip_exit_fault(v, IP_EVENT_UD);
    case 0x400: return "NESTED FAULT";
    case ~UINT64_C(0): return "INVALID VMCB";
    }
    switch (ip_exit_svm(code, hv->admit.unlocked)) {
    case IpSvmUd: return ip_exit_fault(v, IP_EVENT_UD);
    case IpSvmNop: return ip_done(hv, next);
    case IpSvmSkinit:
        ip_tell(hv, "HV:IP:SKINIT:RIP=", ip_vmcb64(v, 0x578));
        return ip_exit_fault(v, IP_EVENT_UD);
    case IpSvmNone: break;
    }
    return "UNLISTED EXIT";
}

void IpExit(IpStart *start)
{
    IpHv *hv = ip_hv;
    ++hv->exits;
    ip_exit_begin(hv->vmcb);
    /* Not at a VMMCALL: the loader and the fixture send one line of text with several. */
    if (hv->exits >= 4096 && !(hv->exits & (hv->exits - 1)) && ip_vmcb64(hv->vmcb, 0x070) != 0x81) {
        ip_field("HV:IP:EXITS=", hv->exits); ip_field(":CODE=", ip_vmcb64(hv->vmcb, 0x070));
        ip_field(":INFO1=", ip_vmcb64(hv->vmcb, 0x078)); ip_field(":RCX=", hv->bank.rcx);
        ip_field(":RIP=", ip_vmcb64(hv->vmcb, 0x578)); ip_field(":CR3=", ip_vmcb64(hv->vmcb, 0x550)); ip_out("\r\n");
    }
    const char *why = ip_exit_one(hv);
    if (!why) why = ip_entry_gate(hv->vmcb, start->efer, hv->cpus > 1);
    if (why) ip_stop(why);
}
#endif
