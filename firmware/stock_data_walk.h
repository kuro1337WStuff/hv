/** @file Stopped stock BSP, four-level supervisor data translation.
 * AMD APM vol. 2 §§5.4.2, 15.25. Table addresses are guest physical;
 * each paging slot must resolve to a guest-owned, writable NPT frame.
 */
#ifndef HV_STOCK_DATA_WALK_H
#define HV_STOCK_DATA_WALK_H
#include "w01_memory.h"
#include "stock_cr4.h"

typedef struct { UINT64 *entries[4]; unsigned depth; UINT64 gpa; } StockDataWalk;

/** Restrictive data-access profile: flat 64-bit CPL0, no LA57, SMAP,
 * protection keys or CET, and no RFLAGS bit of `refused_flags`. The
 * interrupt shadow is the caller's to judge. No exception injection on
 * refusal. */
static BOOLEAN stock_long_mode_profile_cpl(UINT8 *vmcb, UINT32 refused_flags, BOOLEAN allow_user)
{
    UINT8 cpl=FIELD(UINT8,0x4cb);
    return (cpl==0 || (allow_user && cpl==3)) && (FIELD(UINT16,Cs+2)&0x698)==0x298 &&
        (FIELD(UINT64,Cr0)&0x80000001ull)==0x80000001ull && (FIELD(UINT64,GuestEfer)&(1u<<10)) &&
        !(FIELD(UINT64,Cr4)&~(UINT64)STOCK_CPU_CR4) && (FIELD(UINT64,Cr4)&0x20) &&
        !(FIELD(UINT64,Flags)&refused_flags);
}
static BOOLEAN stock_long_mode_profile(UINT8 *vmcb, UINT32 refused_flags)
{
    return stock_long_mode_profile_cpl(vmcb,refused_flags,FALSE) && !(FIELD(UINT64,0x68)&1);
}
/** For the owners that neither complete the faulting instruction nor restart
 * it for one: no TF, VM, RF or interrupt shadow. */
static BOOLEAN stock_plain_long_mode(UINT8 *vmcb)
{
    return stock_long_mode_profile(vmcb,0x30100u);
}
/** For the owners that complete the instruction themselves, through
 * stock_event_insn_done() (MMIO, port, string port and the CODE flash
 * store): TF, an interrupt shadow and RF are accepted, because the
 * completion delivers the trap, ends the shadow and clears RF; VM is not.
 * RF is set at an instruction restarted after a fault (APM Vol. 2 §3.1.6,
 * p. 517), and a REP element with more to go leaves it set. */
static BOOLEAN stock_completing_long_mode(UINT8 *vmcb)
{
    return stock_long_mode_profile_cpl(vmcb,0x20000u,FALSE);
}
/** Restart-only NPT handlers do not retire the instruction: RF is consumed
 * by its re-execution, which also meets the guest's breakpoints. */
static BOOLEAN stock_restart_long_mode(UINT8 *vmcb)
{
    return stock_long_mode_profile(vmcb,0x20100u);
}
/** Processor state the lazy nested-table owners accept (stock_lazy_exec_page,
 * stock_lazy_write_page). They change one nested leaf and let the faulting
 * instruction execute again: nothing is retired and nothing is injected.
 *
 * Accepted: 64-bit code at CPL 0, 64-bit or compatibility code at CPL 3
 * (WoW64); long mode with paging; CR4 inside the stock set, PAE on; RFLAGS
 * without VM (RF is consumed by the re-execution). Breakpoints in DR7 are no
 * matter: the instruction meets them when it executes again, and an
 * instruction breakpoint already reported stays quiet as long as the saved
 * RF is still 1 (seen on VMware in trial 325, INSN-PAGE; the manual does not
 * say which RF #VMEXIT saves).
 *
 * RFLAGS.TF: accepted. Nothing has retired, so no trap is due yet, and VMRUN
 * with TF set traps after the first guest instruction, not before it (AMD64
 * APM Vol. 2, 24593 Rev. 3.46, §15.5.1, physical p. 990): the restarted
 * instruction gives the one #DB it owes. If the fault interrupted the delivery
 * of an event, the next entry injects that event again. A #DB is one of those:
 * its handler is entered with TF clear (§13.1.4, physical p. 872).
 *
 * Interrupt shadow (VMCB 068h bit 0; AMD64 APM Vol. 2 §15.21.5, Appendix B
 * Table B-1): accepted when the exit interrupted no event delivery.
 * #VMEXIT saves the field and VMRUN loads it, and these owners write
 * neither RIP nor the field. That the faulting instruction has changed no
 * state and executes again from the saved RIP is the premise of every lazy
 * owner on this board, with or without a shadow; it is the board's
 * assumption about a nested page fault, not a sentence quoted from the
 * manual. The guest therefore resumes at the boundary it faulted at, still
 * in the shadow of the STI, MOV SS or POP SS before it (Vol. 3).
 * On that entry stock_event_enter() accepts no new vector and injects no
 * NMI: inside a shadow it requests the VINTR window instead. Three things
 * it leaves to the processor, which holds each back for the shadow: a
 * vector already armed as V_IRQ before the exit, a vector that only the
 * task priority masks, which it offers as V_IRQ without accepting it, and
 * a pending V_NMI (stock_event.h).
 * The fault needs nothing unusual: the instruction after an STI is the
 * first one fetched from its page, or crosses into a page not fetched from
 * yet, or stores to a page the board holds read+execute. A Windows boot
 * stopped on the second of these while every shadow was refused here
 * (journal/trials/232.md); the fixture of event_fixture.h EF_MODE_STI takes
 * all three, and a pending vector across one. On the nested bench all
 * three were restarted (journal/trials/234.md), and the pending vector was
 * delivered once, with the return RIP after the instruction the shadow
 * covers (journal/trials/236.md). That run shows the vector was not taken
 * before that instruction. It does not show what held it back: had the
 * event layer armed the vector inside the shadow, the processor would have
 * held it for the same instruction and the guest would have seen the same
 * RIP. That the event layer arms nothing on that entry is pinned by the
 * host control (lab/tests/stock_lazy_shadow_test.c), and the run's exit
 * profile has the one VINTR exit the window takes instead.
 *
 * Still refused, as the caller's stop:
 *  - a shadow together with a valid EXITINTINFO (VMCB 088h bit 31,
 *    §15.7.2), whatever the event. For an exception or interrupt the event
 *    layer queues, the next entry is not a plain restart: it injects
 *    through EVENTINJ (§15.20) while 068h still holds the shadow, a
 *    combination no run has shown. A software interrupt, INT3 or INTO that
 *    the event layer lets re-execute would be a plain restart; it is
 *    refused all the same, conservatively: this check does not look at the
 *    event type. An exception the board reflects does not get here, because
 *    stock_event_exception() ends the shadow; what is left is an event the
 *    processor delivered itself;
 *  - VM, and every mode outside the list above.
 * Two other gates test the shadow and TF and refuse both:
 * stock_plain_long_mode (the PEI image and shadow admissions) and
 * stock_restart_long_mode above (the two image owners of
 * stock_dxe_admit.h, which restart like the lazy owners; a fault it refuses
 * for either goes on to the lazy owners). The owners that complete an
 * instruction accept it (stock_completing_long_mode above,
 * stock_cpu_insn_gate in stock_cpu_exit.h) and end it with the instruction
 * (stock_event_insn_done). Nothing is said here about handlers behind none
 * of these gates. */
static BOOLEAN stock_lazy_long_profile(UINT8 *vmcb)
{
    UINT8 cpl=FIELD(UINT8,0x4cb);
    UINT16 attrs=FIELD(UINT16,Cs+2);
    BOOLEAN code64=(attrs&0x698)==0x298;
    BOOLEAN code32=(attrs&0x698)==0x498;
    BOOLEAN mode_ok=(cpl==0 && code64) || (cpl==3 && (code64 || code32));
    BOOLEAN shadow=(FIELD(UINT32,0x68)&1)!=0, delivering=(FIELD(UINT32,0x88)&(1u<<31))!=0;
    return mode_ok && (FIELD(UINT64,Cr0)&0x80000001ull)==0x80000001ull &&
        (FIELD(UINT64,GuestEfer)&(1u<<10)) && !(FIELD(UINT64,Cr4)&~(UINT64)STOCK_CPU_CR4) &&
        (FIELD(UINT64,Cr4)&0x20) && !(FIELD(UINT64,Flags)&0x20000u) &&
        !(shadow && delivering);
}

/** Resolve a guest-virtual address through the guest's four-level tables
 * (4 KiB, 2 MiB or 1 GiB guest leaf; AMD64 APM Vol. 2 §5.3.3-5.3.5) to a
 * guest-physical address in w->gpa. Every table slot is itself read
 * through the nested table (stock_ram_write_at: guest-writable DRAM only,
 * §15.25.5), so this is the two-dimensional walk done in software.
 * A successful walk never grants access to that GPA and is not a host
 * address. The caller must bind it to its own RAM, flash or device. Stage,
 * but do not mutate, A/D bits. A large leaf with PAT (bit 12) set is
 * refused. Caller owns all state, with no other running CPU, DMA or
 * mapping changes. `vmcb` is the stopped vCPU's VMCB, `arena` the control
 * arena that holds the nested table. */
static BOOLEAN stock_data_walk(UINT8 *vmcb, StockArena *arena, UINT64 va, BOOLEAN store, StockDataWalk *w)
{
    const UINT64 frames=0x000ffffffffff000ull;
    UINT64 table=FIELD(UINT64,Cr3);
    if (!stock_canonical48(va) || (table&~frames)) return FALSE;
    UINT64 nx=FIELD(UINT64,GuestEfer)&(1u<<11)?W01_NX:0;
    w->depth=0;
    for (unsigned shift=39;;shift-=9) {
        UINT64 *address=(UINT64 *)stock_ram_write_at(vmcb,arena,table+((va>>shift)&511)*8);
        if (!address) return FALSE;
        UINT64 raw=*address;
        if (!(raw&1) || (store && !(raw&2)) || (raw&~(frames|nx|0x7ff0000000000fffull))) return FALSE;
        w->entries[w->depth++]=address;
        table=raw&frames;
        if (shift==12 || (raw&0x80)) {
            if ((raw&0x80) && shift!=21 && shift!=30) return FALSE; /* PS in a PML4E is reserved */
            UINT64 mask=(1ull<<shift)-1;
            if (table&mask) return FALSE;
            w->gpa=table+(va&mask);
            return TRUE;
        }
    }
}

/** Set Accessed in every guest entry of a finished walk and, for a store,
 * Dirty in the last one. With several vCPUs (HV_STOCK_SMP = 2) another one can
 * store to an entry meanwhile: a locked OR, which cannot undo that store. */
static void stock_data_commit(StockDataWalk *w, BOOLEAN store)
{
#if HV_STOCK_SMP >= 2
    for (unsigned n=0;n<w->depth;++n) (void)_InterlockedOr64((volatile __int64 *)w->entries[n],(store && n+1==w->depth)?0x60:0x20);
#else
    for (unsigned n=0;n<w->depth;++n) *w->entries[n]|=(store && n+1==w->depth)?0x60u:0x20u;
#endif
}

/** Longest guest copy one call may make, in bytes. */
#define STOCK_GUEST_COPY_MAX 0x10000u

/** Copy between hypervisor memory and a guest-virtual byte span on the
 * stopped stock BSP, CPL 0 data access.
 *
 * The whole span is validated before the first byte moves: every 4 KiB
 * linear page is walked on its own (adjacent linear pages need not be
 * adjacent guest-physical pages), its guest-physical page must be ordinary
 * DRAM (q35_low_ram_span: not the legacy hole, flash, a device or beyond
 * DRAM; DRAM never contains a hypervisor frame), and for a store the
 * nested table must map it guest-writable and unsealed (stock_ram_write_at).
 * A refusal anywhere copies nothing and changes no accessed/dirty bit.
 * As for stock_data_walk, the caller excludes concurrent changes and DMA.
 * Stores use the original translations throughout. Commit all A/D updates
 * before moving data, so a store to a paging slot can replace that slot
 * verbatim without redirecting the rest of the copy (APM Vol. 2 §§5.4.2,
 * 15.25.5; the all-or-nothing policy is local to this helper).
 *
 * @param vmcb   stopped guest's VMCB.
 * @param arena  base of the control arena that holds the nested table.
 * @param va     guest-virtual address of the first byte.
 * @param buffer private hypervisor memory disjoint from guest RAM, `bytes`
 *               long; destination of a read, source of a store.
 * @param bytes  1..STOCK_GUEST_COPY_MAX.
 * @param store  TRUE: buffer -> guest; FALSE: guest -> buffer (guest tables
 *               untouched).
 * @return TRUE when all bytes were copied. No exception is injected on
 *         refusal; that is the caller's decision. */
static inline BOOLEAN stock_guest_copy(UINT8 *vmcb, StockArena *arena, UINT64 va, UINT8 *buffer, UINTN bytes, BOOLEAN store)
{
    if (!vmcb || !arena || !buffer || !bytes || bytes>STOCK_GUEST_COPY_MAX || va>~0ull-(bytes-1)) return FALSE;
    /* A maximum-length unaligned span touches at most 17 pages. */
    struct Chunk { StockDataWalk walk; UINT64 pa; UINTN bytes; };
    struct Chunk chunks[1+(STOCK_GUEST_COPY_MAX+W01Page-2)/W01Page];
    unsigned count=0;
    for (UINTN done=0;done<bytes;) {
        const UINT64 at=va+done;
        struct Chunk *chunk=&chunks[count++];
        chunk->bytes=W01Page-(at&(W01Page-1));
        if (chunk->bytes>bytes-done) chunk->bytes=bytes-done;
        if (!stock_data_walk(vmcb,arena,at,store,&chunk->walk) ||
            !q35_low_ram_span(&stock_ram,chunk->walk.gpa,chunk->bytes,&chunk->pa) ||
            (store && !stock_ram_write_at(vmcb,arena,chunk->walk.gpa))) return FALSE;
        done+=chunk->bytes;
    }
    if (store)
        for (unsigned n=0;n<count;++n) stock_data_commit(&chunks[n].walk,TRUE);
    for (unsigned n=0;n<count;++n) {
        volatile UINT8 *guest=(volatile UINT8 *)(UINTN)chunks[n].pa;
        if (store) for (UINTN i=0;i<chunks[n].bytes;++i) guest[i]=buffer[i];
        else for (UINTN i=0;i<chunks[n].bytes;++i) buffer[i]=guest[i];
        buffer+=chunks[n].bytes;
    }
    return TRUE;
}
#endif
