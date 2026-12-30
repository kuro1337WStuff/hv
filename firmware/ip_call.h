/** @file What the loader and the fixture of the in-place hypervisor ask of it once they
 * are its guest. The log port is hidden from them, so their lines go through it.
 *
 * Carrier: VMMCALL at CPL 0 with IP_CALL_KEY in RAX (ip_call.asm). It is no part of the
 * diagnostic wire (stock_hypercall.h), whose requests have RAX = 1. Registers only: the
 * hypervisor reads no memory of its guest. An unknown request is #UD, as VMMCALL is on
 * a machine without a hypervisor. So is every request once boot services have ended: an
 * operating system and what runs in it must find nothing here. Only the fixture keeps
 * the requests open, with IpCallKeep before it leaves. */
#ifndef HV_IP_CALL_H
#define HV_IP_CALL_H
#include <stdint.h>
#include "ip_selectors.h"

#define IP_CALL_KEY UINT64_C(0x4c4c414350495648) /* "HVIPCALL" */

/** Requests, in RCX. */
typedef enum {
    IpCallText = 1, /**< a, b, c, d: up to 32 characters for the log, ended by a zero */
    IpCallAsk,      /**< a: an IpAsk; the answer is the value */
    IpCallStop,     /**< a, b, c, d: the name of a stop, as for text; does not return */
    IpCallLeft,     /**< boot services have ended */
    IpCallKeep,     /**< answer after that too; refused once they have ended */
    IpCallArm,      /**< a: a page of the guest that loses rights until this processor touches it,
                     *   0 for none any more; b: those it keeps, 1 (read) or 0. Every other
                     *   processor leaves the guest for a moment. HV_IP_DELIVERY and HV_IP_VIEW only */
    IpCallPort,     /**< the guest is the other end of the serial line (ip_serial.h). a: bytes that it
                     *   sends, the lowest first; b: how many, at most 8. The answer: up to 7 that
                     *   have come, and their number in bits 63:56. HV_IP_ORDERS 2 to 5 and
                     *   processor 0 only */
    IpCallWatch,    /**< a: the frame of the top page table of the process that gets a nested root of
                     *   its own (ip_view.h), 0: none any more; b: that of its second one, or 0.
                     *   HV_IP_VIEW, HV_IP_TRACK, HV_IP_TRAP and HV_IP_CALLS only */
    IpCallSeen,     /**< a: number of a quadword of IpViewSeen, of the processor that asks; the answer
                     *   is its value. HV_IP_VIEW, HV_IP_TRACK, HV_IP_TRAP and HV_IP_CALLS only */
    IpCallTrack,    /**< a: IpTrackKeep, to copy what the watched process writes and runs (ip_track.h);
                     *   0: no longer. HV_IP_TRACK, HV_IP_TRAP and HV_IP_CALLS only */
    IpCallTold,     /**< a: an IpTrackTell; b, c: which one, and the quadword in it; the answer is its
                     *   value, all ones if there is none. HV_IP_TRACK, HV_IP_TRAP and HV_IP_CALLS only */
    IpCallCopy,     /**< a: the frame of the top page table of a process, b, c: from and to: copy its
                     *   memory as it is now (ip_copy_process()). a is 0: b, c: the frame of the first
                     *   page and how many (ip_copy_frames()). The answer is 1, or 0 if it was refused with
                     *   ip_copy_soon. HV_IP_COPY only */
    IpCallPart,     /**< a: an IpCopyTell; b, c: as for IpCallTold, about the last copy. HV_IP_COPY only */
#if HV_IP_TRAP || HV_IP_CALLS /* as for IpCallFrame */
    IpCallTrap,     /**< a: an IpTrapOrder of ip_trap.h; b: the address, or the number of the site; c: the
                     *   privilege level in bits 7:0 and above them the records that it may make. The answer is
                     *   the number of the site. A refusal stops the machine by its name */
    IpCallTrapTold, /**< a: from which site on, the first is 0; b: number of a quadword of IpTrapTold; the answer
                     *   is its value, all ones if there is no site from there on */
#endif
#if HV_IP_CALLS /* the same */
    IpCallCalls,    /**< a: an IpCallsOrder of ip_calls.h; b, c: from and to of the library. A refusal stops the machine
                     *   by its name */
    IpCallCallsSeen, /**< a: number of a quadword of IpCallsSeen; the answer is its value */
    IpCallCallsPlace, /**< a: from which place on, the first is 0; b: 0 for its number, or 1 + the number of a quadword of
                     *   IpCallPlace. The answer is the value, all ones if there is no place from there on */
    IpCallCallsCost, /**< a: which number of ip_trap_cost_word(); the answer is its value, all ones if there is none */
#endif
#if HV_IP_PACKETS >= 2 /* one name more changes other fixtures' images, though they do not use it */
    IpCallFrame     /**< the guest is the cable of the hypervisor's network port, and the PC at its other end.
                     *   a: an IpFrameCall of ip_net_guest.h; b, c, d: as it says there. Processor 0 only */
#endif
} IpCall;

/** Events whose delivery an exit has interrupted (ip_event.h), on the processor that asks. */
typedef enum {
    IpBackKickRerun,  /**< at an NMI of the hypervisor (61h): the instruction ran again */
    IpBackKickInject, /**< there: injected again */
    IpBackPageRerun,  /**< at the page of IpCallArm (400h) */
    IpBackPageInject,
    IpBackCount
} IpBack;

/** Values the hypervisor keeps, for a comparison by its guest. The registers are those
 * of the processor before the hypervisor changed any. */
typedef enum {
    IpAskBlock, IpAskBlockBytes, IpAskLow, IpAskExits,
    IpAskClock, /**< the hypervisor's clock now, in units of 100 ns */
    IpAskCr0, IpAskCr3, IpAskCr4, IpAskEfer, IpAskPat, IpAskDr7,
    IpAskGdtBase, IpAskGdtLimit, IpAskIdtBase, IpAskIdtLimit,
    IpAskEs, IpAskCs, IpAskSs, IpAskDs,
    IpAskMapTables, /**< table pages of the nested map in use: more after a split */
    IpAskHidden,    /**< the hidden PCI device: 10000h | bus << 8 | device << 3, and | function if only that one is; 0 for none */
    IpAskBack,      /**< and the next ones, by IpBack: HV_IP_DELIVERY only, else 0 */
#if HV_IP_SCREEN
    IpAskLogPort = IpAskBack + IpBackCount, /**< the first port that is hidden for the log, 0 for none */
    IpAskCount
#elif HV_IP_IOMMU
    IpAskMark = IpAskBack + IpBackCount, /**< a page of the hidden block, IpUnit.mark of ip_iommu_host.h; */
    IpAskMarkKept,   /**< 1: it is still as the hypervisor has written it */
    IpAskShut,       /**< a page of ordinary memory that no device reaches, */
    IpAskShutFaults, /**< and how often one has tried so far: the unit's log is read for the answer */
    IpAskUnit,       /**< where the unit's registers are */
    IpAskUnitOthers, /**< records of the unit's log that are no fault of IpAskShut; the log is read for this too */
#if HV_UNIT_SHOTS    /* what the hypervisor has done with its own port before the guest: ip_iommu_shots.h */
    IpAskUnitPlace,  /**< as IpAskHidden, which names the port here: the function of the unit */
    IpAskRings,      /**< the last page of the rings of the hypervisor's network port, in the hidden block */
    IpAskShotRead,   /**< records of the unit's log about the port reading the target page, */
    IpAskShotWrite,  /**< and about it writing there */
    IpAskShotDone,   /**< 1: the port has said that it is done with the read, blocked or not */
    IpAskTargetKept, /**< 1: that page was behind both as the hypervisor has written it */
#endif
    IpAskCount
#else
    IpAskCount = IpAskBack + IpBackCount
#endif
} IpAsk;

uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
/** Send text of any length with IpCallText, or the first 32 characters of a name with
 * IpCallStop. */
static inline void ip_send(IpCall op, const char *text)
{
    do {
        uint64_t part[4] = {0, 0, 0, 0};
        for (unsigned i = 0; i < 32 && *text; ++i, ++text) part[i >> 3] |= (uint64_t)(uint8_t)*text << (8 * (i & 7));
        ip_call(op, part[0], part[1], part[2], part[3]);
    } while (*text);
}

static inline void ip_say(const char *text) { ip_send(IpCallText, text); }

/** Send a value as 16 hexadecimal digits. */
static inline void ip_say_hex(uint64_t value)
{
    char text[17];
    for (unsigned i = 0; i < 16; ++i) text[i] = "0123456789ABCDEF"[value >> (60 - 4 * i) & 15];
    text[16] = 0;
    ip_say(text);
}
#endif
