/** @file Which code the guest may execute from the firmware's own start until
 * the DXE core runs.
 *
 * The phase begins with the first sealed page of the PEI volume and ends when
 * the DXE core is admitted. In it a fetch in long mode is decided here and
 * nowhere else: the page belongs to an image whose bytes are those of its file
 * in the pinned firmware (stock_image_pin.h), or the run stops by name. The
 * later owners (stock_dxe_admit.h), which check no content, are not asked. The
 * rule is one of the board: it asks neither which vCPU fetched nor how many
 * there are. A guest that never enters the PEI volume, a fixture guest, never
 * enters the phase.
 *
 * An image is found by the firmware's allocation record that holds the fault,
 * never by an address, size or entry known beforehand. The DXE core is the
 * image the firmware itself names: DxeIpl, whose own content was checked,
 * writes a module record with the core's file name before it enters the core
 * (edk2 556dcfb4, MdeModulePkg/Core/DxeIplPeim/DxeLoad.c, BuildModuleHob). So a
 * core that is not the pinned one is known for a core, and stops as one.
 *
 * What the check is worth: the content at entry, and what stores do to it until
 * the phase ends (stock_firmware_store). An image may store into its own
 * writable section. Any other store that faults on a page with code voids the
 * image: no page of it is executable any more, and the next fetch is judged
 * again. The stores that do not fault are listed under "What stays open". A
 * store into a page without code is not seen, because that page is writable. An
 * image loaded there is judged when it is entered and voids the one it covers.
 * The bytes behind SizeOfImage in the last page are not compared; that page is
 * executable if it holds code.
 *
 * What stays open. PcdPeim, ReportStatusCodeRouterPei, TdTcg2Pei, PlatformPei,
 * DxeIpl, S3Resume2Pei and both files CpuMpPei have the end of their code and
 * the start of their data in one page; the DXE core has not. The image's first
 * store into that page leaves it writable and executable, and later stores to
 * it, whoever makes them, are not seen. A changed image loaded over it then
 * runs without a comparison if it is entered in that page and covers no other
 * code page of the old one. That takes an old image with one code page
 * (ReportStatusCodeRouterPei), or a new one that begins at that page and is
 * entered in its first page (ReportStatusCodeRouterPei, TdTcg2Pei). The right
 * image loaded there runs too, but is not recorded, and stops the run at its
 * next page with code if it has one. The code that loads it was checked.
 * lab/tests/stock_firmware_image_test.c goes through every pair of images, and
 * its case "open:" shows a changed image run.
 * No newly loaded image is needed either: from an image's own first store on,
 * anybody can change the code of that same image in the shared page.
 * Two more ways past the rule, neither of which prints HV:FWIMAGE:VOID:
 *  - Data of a disk command is written into an admitted page with code whatever
 *    its rights are (ahci_guest_io, stock_ahci.h). The PEI volume lists no disk
 *    driver, so no command is expected before the DXE core is admitted. This is
 *    open with one vCPU only: with HV_STOCK_SMP=2 such a command stops the run
 *    before any data moves (stock_disk_command_early, stock_uefi.h).
 *  - A 64-bit store into a sealed page of the PEI volume is served in the phase
 *    and leaves that page writable and executable. The next audit of the tables
 *    fails, and a store into the sealed PEI core is then served too. */
#ifndef HV_STOCK_PEI_ADMIT_H
#define HV_STOCK_PEI_ADMIT_H
#include "stock_shadow_capture.h"
#include "stock_image_pin.h"
#include "stock_last_call.h"

/** Whether the phase described above lasts: FALSE before the first page of the
 * PEI volume is sealed, and from the admission of the DXE core on.
 *
 * An owner that makes pages executable for a started vCPU asks this too. While
 * it is TRUE, one rule holds between the two: the first 64-bit fetch from a
 * page faults and is judged by content, unless the page was granted to a
 * started vCPU and nobody has written to it since. This file makes only pages
 * of images executable that it has judged, and takes the right back when
 * anybody but the image writes to them (the limit is stated above), and from a
 * granted page when anybody writes to it (stock_firmware_store). The other
 * owner refuses every page for which stock_firmware_image_page() is TRUE.
 *
 * Reads the arena only. The caller has every vCPU of the board out of guest
 * mode, as for every edit of the nested tables. */
static BOOLEAN stock_firmware_phase(StockArena *arena)
{
    return !stock_pe_record(arena)->core &&
        (w01_table(arena,W01PdRam)[W01PeiFvGpa>>21]&~0x60ull)==((UINTN)w01_page(arena,W01ExecPt)|7ull);
}

/* What the firmware's allocation records say. */
typedef struct {
    UINT64 base, bytes;                  /* the last boot-code record that holds the fault; 0: none */
    UINT64 core, core_bytes, core_entry; /* the module record that names the DXE core */
    UINT32 cores;                        /* how many such records there are */
    BOOLEAN is_core;                     /* the image at `base` has the content of the core */
    BOOLEAN loaded;                      /* a record that holds the fault names the core or begins with "MZ" */
} StockFirmwareRecords;

static const StockImagePin *stock_image_core(const StockImagePin *pins, UINTN count)
{
    for (UINTN i=0;i<count;++i) if (pins[i].core) return &pins[i];
    return NULL;
}

/* The record list that begins at guest-physical `hob`, and its length with the
 * end record; NULL if its first record names no end inside DRAM. */
static const UINT8 *stock_firmware_list(UINT64 hob, UINT64 *bytes)
{
    UINT64 pa;
    if ((hob&7) || !q35_low_ram_span(&stock_ram,hob,56,&pa)) return NULL;
    const UINT64 last=((const UINT64 *)(UINTN)pa)[6];
    if ((last&7) || last<hob+56 || last+8-hob>0x200000 || !q35_low_ram_span(&stock_ram,hob,last+8-hob,&pa)) return NULL;
    *bytes=last+8-hob;
    return (const UINT8 *)(UINTN)pa;
}

/* Whether an image file lies at guest-physical `base`, by its first two bytes. */
static BOOLEAN stock_firmware_mz(UINT64 base)
{
    UINT64 pa;
    if (!q35_low_ram_span(&stock_ram,base,2,&pa)) return FALSE;
    const UINT8 *m=(const UINT8 *)(UINTN)pa;
    return m[0]=='M' && m[1]=='Z';
}

/* What the list says of guest-physical `fault`. For `base` the last record
 * wins: the core has two, its pages and then its module record. `loaded` asks
 * every record that holds the fault, so none can hide another. Type 3 is boot
 * services code (UEFI 2.11 §7.2.1, EFI_MEMORY_TYPE, physical p. 239).
 * FALSE: the list is not well-formed. */
static BOOLEAN stock_firmware_collect(const UINT8 *list, UINT64 bytes, UINT64 fault, const StockImagePin *core, StockFirmwareRecords *r)
{
    for (UINT64 pos=56, size;bytes-pos>=8;pos+=size) {
        const UINT64 *q=(const UINT64 *)(list+pos);
        const UINT16 kind=(UINT16)q[0];
        size=(UINT16)(q[0]>>16);
        if (kind==0xffff) return TRUE;
        if (size<8 || (size&7) || size>bytes-pos) return FALSE;
        if (kind!=2 || size<48 || (UINT32)q[5]!=3) continue; /* memory allocation, EfiBootServicesCode */
        const BOOLEAN holds=fault>=q[3] && fault-q[3]<q[4];
        if (holds) { r->base=q[3]; r->bytes=q[4]; if (stock_firmware_mz(q[3])) r->loaded=TRUE; }
        /* gEfiHobMemoryAllocModuleGuid F8E21975-0899-4F58-A4BE-5525A9C6D77A, then the file name */
        if (size>=72 && q[1]==0x4f580899f8e21975ull && q[2]==0x7ad7c6a92555bea4ull && core &&
            q[6]==*(const UINT64 *)core->name && q[7]==*(const UINT64 *)(core->name+8)) {
            r->core=q[3]; r->core_bytes=q[4]; r->core_entry=q[8]; ++r->cores;
            if (holds) r->loaded=TRUE;
        }
    }
    return FALSE;
}

/* Read the records through the PEI Services pointer in front of the guest's
 * IDT (edk2 556dcfb4: PeiServicesTablePointerLibIdt). FALSE: there is no
 * well-formed list that the guest maps one to one. */
static BOOLEAN stock_firmware_records(UINT8 *vmcb, StockArena *arena, UINT64 fault, const StockImagePin *core, StockFirmwareRecords *r)
{
    const UINT64 idt=FIELD(UINT64,0x488);
    UINT64 ps, hob, bytes;
    if (!stock_pei_qword(vmcb,arena,idt-8,&ps) || !stock_pei_qword(vmcb,arena,ps+0xc0,&hob)) return FALSE;
    const UINT8 *list=stock_firmware_list(hob,&bytes);
    return list && stock_pei_identity_span(vmcb,arena,hob,hob+bytes) && stock_firmware_collect(list,bytes,fault,core,r);
}

/** Whether guest-physical `page` (page aligned) belongs to an image this file
 * has admitted or will be asked about: an admitted image, the sealed PEI core,
 * or an image that is loaded and not entered yet. A page made executable for
 * another reason, as the start page of a vCPU, must not be one of these: the
 * image would be entered without a fault and nobody would compare it.
 *
 * Loaded is what the firmware's records say: a module record that names the
 * DXE core, or a boot services code allocation that begins with "MZ". Every
 * record that holds the page is asked. A start page is such an allocation as
 * well, without an image in it (edk2 556dcfb4,
 * UefiCpuPkg/Library/MpInitLib/PeiMpLib.c, AllocateCodePage). The list is the
 * one the PEI core had when it was sealed.
 * The core restarted in memory keeps its address (MdeModulePkg/Core/Pei,
 * PeiMain/PeiMain.c and Memory/MemoryServices.c). So no vCPU's registers are
 * needed, and a vCPU in real mode can ask.
 *
 * Not covered: memory an image is loaded into later. The rule at
 * stock_firmware_phase() covers it, because loading writes.
 *
 * @return FALSE for every page outside the phase: no image is judged there,
 *         and the memory of these images may be used for anything. FALSE also
 *         before the PEI core is sealed: there is no list to ask yet, and no
 *         image is admitted. TRUE for every page of the phase while the list
 *         cannot be read. */
static BOOLEAN stock_firmware_image_page(StockArena *arena, const StockImagePin *pins, UINTN count, UINT64 page)
{
    const StockPeRecord *record=stock_pe_record(arena);
    const UINT64 *seal=w01_table(arena,StockShadowInfo);
    if (!seal[0] || !stock_firmware_phase(arena)) return FALSE;
    for (UINT64 k=0;k<record->count;++k) if (page>=record->image[k].base && page<record->image[k].end) return TRUE;
    if (page>=seal[0] && page-seal[0]<0x8000) return TRUE;
    StockFirmwareRecords r={0,0,0,0,0,0,FALSE,FALSE};
    UINT64 bytes;
    const UINT8 *list=stock_firmware_list(seal[1],&bytes);
    return !list || !stock_firmware_collect(list,bytes,page,stock_image_core(pins,count),&r) || r.loaded;
}

/* The table with the 4 KiB leaves of the block at `window`, if one of the
 * board's own tables is linked there: that of the PEI images, one of the
 * sealed shadow, or the one the window registry names, whoever split the
 * block. NULL for a block that is not split and for any other table. */
static UINT64 *stock_image_table(StockArena *arena, UINT64 window)
{
    const UINTN gig=(UINTN)(window>>30);
    if ((w01_table(arena,Pml4)[0]&~0x20ull)!=((UINTN)w01_page(arena,W01Pdpt)|7ull) ||
        (w01_table(arena,W01Pdpt)[gig]&~0x20ull)!=((UINTN)w01_page(arena,W01PdRam+gig)|7ull)) return NULL;
    const UINT64 link=w01_table(arena,W01PdRam+gig)[(window>>21)&511]&~0x20ull;
    const UINTN own[4]={StockPePt,StockShadowPt,StockShadowPt+1,(UINTN)stock_dxe_window_find(window)};
    for (unsigned i=0;i<4;++i)
        if (own[i] && link==((UINTN)w01_page(arena,own[i])|7ull)) return w01_table(arena,own[i]);
    return NULL;
}

/* The same, but a block that is one large page is split first, its rights
 * unchanged. The first such block gets the table of the PEI images, every
 * further one a table of the pool. */
static UINT64 *stock_image_split(StockArena *arena, UINT64 window)
{
    UINT64 *pt=stock_image_table(arena,window);
    if (pt) return pt;
    const UINTN gig=(UINTN)(window>>30), pde=(UINTN)((window>>21)&511);
    if ((w01_table(arena,W01PdRam+gig)[pde]&~0x60ull)!=((stock_ram.backing_pa+window)|W01_NX|0x87)) return NULL;
    UINTN ti=StockPePt;
    if (w01_table(arena,ti)[0]) ti=(UINTN)stock_dxe_window_get(arena,window,TRUE,&pt);
    if (!ti) return NULL;
    pt=w01_table(arena,ti);
    for (UINTN i=0;i<512;++i) pt[i]=(stock_ram.backing_pa+window+i*W01Page)|W01_NX|7ull;
    w01_link(arena,W01PdRam+gig,pde,ti);
    return stock_image_table(arena,window);
}

/* The leaf of `gpa`, or NULL if its block has no table of ours or the leaf does
 * not name the page's own frame. */
static UINT64 *stock_image_leaf(StockArena *arena, UINT64 gpa)
{
    UINT64 *pt=stock_image_table(arena,gpa&~0x1fffffull);
    if (!pt) return NULL;
    UINT64 *leaf=&pt[(gpa>>12)&511];
    return (*leaf&0x000ffffffffff001ull)==((stock_ram.backing_pa+(gpa&~0xfffull))|1) ? leaf : NULL;
}

/* Take image `k` out of the record: every page of it becomes read and write and
 * loses the right to execute, and the registry forgets it, because
 * stock_dxe_rebuild_window() would give the right back. Needs the flush this
 * requests (AMD APM vol. 2 §15.16.1, 24593 Rev. 3.46 physical p. 1014). In every
 * build one line for each of the first eight of a boot, with the exit that
 * caused it:
 *   HV:FWIMAGE:VOID:GPA=<fault>:RIP=<guest RIP>:BASE=<image>:BYTES=<its length>
 * That is a store, or the first fetch of an image loaded over this one. If the
 * voided image is still in use, its next instruction stops the run
 * (stock_firmware_fetch; WHY=ENTRY while its header is whole). */
static void stock_image_void(UINT8 *vmcb, StockArena *arena, UINT64 k)
{
    StockPeRecord *record=stock_pe_record(arena);
    const UINT64 base=record->image[k].base, end=record->image[k].end;
    if (record->voids++<8) {
        stock_uart("HV:FWIMAGE:VOID:GPA="); stock_uart_hex(FIELD(UINT64,Info2));
        stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
        stock_uart(":BASE="); stock_uart_hex(base); stock_uart(":BYTES="); stock_uart_hex(end-base); stock_uart("\r\n");
    }
    for (UINT64 gpa=base;gpa<end;gpa+=W01Page)
        stock_image_table(arena,gpa&~0x1fffffull)[(gpa>>12)&511]=(stock_ram.backing_pa+gpa)|W01_NX|7ull;
    stock_dxe_reg_drop(base,end-base);
    record->image[k]=record->image[record->count-1];
    --record->count;
    stock_npt_flush(vmcb);
}

/* Give an image whose content was checked its rights: pages with code become
 * read and execute, its other pages read and write. It may lie in several
 * blocks. An image admitted before that it covers, even in part, is void; no
 * other leaf outside the image changes. Removing the write permission needs the
 * flush this requests (AMD APM vol. 2 §15.16.1, 24593 Rev. 3.46 physical
 * p. 1014). The registry learns the image too, because
 * stock_dxe_rebuild_window() derives a whole block from it.
 * FALSE: no room for the record, or a block without a table of ours; no page
 * has become executable then. */
static BOOLEAN stock_image_grant(UINT8 *vmcb, StockArena *arena, UINT64 base, UINT64 bytes, const StockImageShape *s, BOOLEAN core)
{
    StockPeRecord *record=stock_pe_record(arena);
    const UINT64 exec=base+s->exec, exec_end=base+s->exec_end;
    if (record->count>=STOCK_PE_IMAGES) return FALSE;
    for (UINT64 window=base&~0x1fffffull;window<base+bytes;window+=0x200000)
        if (!stock_image_split(arena,window)) return FALSE;
    for (UINT64 gpa=base;gpa<base+bytes;gpa+=W01Page) if (!stock_image_leaf(arena,gpa)) return FALSE;
    for (UINT64 k=0;k<record->count;) {
        if (base<record->image[k].end && record->image[k].base<base+bytes) stock_image_void(vmcb,arena,k);
        else ++k;
    }
    StockDxeImageInfo image;
    image.base=base; image.size=bytes; image.entry=base+s->entry;
    image.exec_count=1; image.exec[0].start=exec; image.exec[0].end=exec_end;
    if (!stock_dxe_reg_add(&image)) return FALSE;
    for (UINT64 gpa=base;gpa<base+bytes;gpa+=W01Page)
        *stock_image_leaf(arena,gpa)=(stock_ram.backing_pa+gpa)|(gpa>=exec && gpa<exec_end ? 5ull : W01_NX|7ull);
    StockPeImage *entry=&record->image[record->count++];
    entry->base=base; entry->end=base+bytes; entry->exec=exec; entry->exec_end=exec_end;
    entry->data=base+s->data; entry->data_end=base+s->data_end;
    if (core) record->core=base;
    stock_npt_flush(vmcb);
    return TRUE;
}

/* Whether the store that faulted is one of `image` itself into its writable
 * section. The instruction at RIP makes it, in 64-bit code at CPL 0 that the
 * guest maps one to one. A push of an event delivery is the processor's own,
 * and RIP does not name its writer (EXITINTINFO bit 31; AMD APM vol. 2 §15.7.2,
 * 24593 Rev. 3.46 physical p. 993 and 994). */
static BOOLEAN stock_image_own_store(UINT8 *vmcb, StockArena *arena, const StockPeImage *image)
{
    const UINT64 fault=FIELD(UINT64,Info2), rip=FIELD(UINT64,Rip);
    return fault>=image->data && fault<image->data_end && rip>=image->base && rip<image->end &&
        !FIELD(UINT8,0x4cb) && stock_lazy_long_profile(vmcb) && !(FIELD(UINT32,0x88)&(1u<<31)) &&
        stock_pei_identity_span(vmcb,arena,rip,rip+1);
}

/** Decide a store to a present page that is not writable while the phase of
 * this file lasts, if the page belongs to an admitted image. The image may
 * store into its own writable section: the page becomes writable and stays
 * executable, because the code around that store may lie in it. For any other
 * store the image is void (stock_image_void) and its pages are writable.
 * With several vCPUs it also decides a store to a page granted to a started vCPU
 * that belongs to no admitted image: the page becomes writable and loses the
 * right to execute, whoever stores. What is loaded over it is judged at its
 * first fetch then, and nothing is entered in the image registry before.
 *
 * Preconditions, not checked here: stock_firmware_phase() is TRUE, the exit is
 * a nested page fault of a final write to a present page (EXITINFO1 bits 0, 1
 * and 32; AMD APM vol. 2 §15.25.7, 24593 Rev. 3.46 physical p. 1038), and the
 * caller lets an instruction in this processor state start again. A store from
 * anything but 64-bit code at CPL 0 is never the image's own.
 *
 * EXITINFO2 is taken as the address of the byte, not of the page. A processor
 * that gave the page alone would void the image: a stop, not a gap.
 *
 * @param vmcb  VMCB of the stopped vCPU; no other vCPU of the board is in guest
 *              mode, since the tables change.
 * @param arena control arena of the board.
 * @param last  that vCPU's record (stock_last_call.h).
 * @return TRUE: the page is writable, a flush is requested and the instruction
 *         restarts. FALSE: neither kind of page; nothing was changed. */
static BOOLEAN stock_firmware_store(UINT8 *vmcb, StockArena *arena, StockLazyLast *last)
{
    const StockPeRecord *record=stock_pe_record(arena);
    const UINT64 fault=FIELD(UINT64,Info2), page=fault&~0xfffull;
    for (UINT64 k=0;k<record->count;++k) {
        if (fault<record->image[k].base || fault>=record->image[k].end) continue;
        if (stock_image_own_store(vmcb,arena,&record->image[k])) {
            stock_image_table(arena,page&~0x1fffffull)[(page>>12)&511]=(stock_ram.backing_pa+page)|7ull;
            stock_npt_flush(vmcb);
        } else stock_image_void(vmcb,arena,k);
        last->write_last_page=page;
        return TRUE;
    }
#if HV_STOCK_SMP >= 2
    if (stock_apstart_granted(page)) {
        /* The block of a granted page is split: the first one from the start,
         * with a table of its own, any other one by the grant at the latest. */
        UINT64 *const pt=page<0x200000 ? w01_table(arena,W01PtRam) : stock_image_table(arena,page&~0x1fffffull);
        pt[(page>>12)&511]=(stock_ram.backing_pa+page)|W01_NX|7ull;
        last->write_last_page=page;
        stock_npt_flush(vmcb);
        return TRUE;
    }
#endif
    return FALSE;
}

/* Judge a fetch of the phase. NULL: the page may execute now. Else the word for
 * the refusal line, with no page made executable. The processor state is the
 * one the lazy owners accept at CPL 0, for their reason: nothing is retired and
 * the instruction starts again. */
static const char *stock_firmware_judge(UINT8 *vmcb, StockArena *arena, const StockImagePin *pins, UINTN count, StockFirmwareRecords *r)
{
    const UINT64 fault=FIELD(UINT64,Info2), rip=FIELD(UINT64,Rip);
    const StockImagePin *pin=NULL;
    StockImageShape s;
    UINT64 pa;
    const BOOLEAN listed=stock_firmware_records(vmcb,arena,fault,stock_image_core(pins,count),r);
    if (FIELD(UINT8,0x4cb) || !stock_lazy_long_profile(vmcb)) return "STATE";
    if (!w01_table(arena,StockShadowInfo)[0]) return "PEI CORE NOT SEALED";
    if (!listed) return "NO RECORD LIST";
    if (!r->base) return "NO RECORD";
    if (((r->base|r->bytes)&0xfff) || !q35_low_ram_span(&stock_ram,r->base,r->bytes,&pa)) return "RECORD";
    const UINT8 *m=(const UINT8 *)(UINTN)pa;
    if (!stock_image_shape(m,r->bytes,&s)) return "HEADER";
    if (((s.bytes+0xfffull)&~0xfffull)!=r->bytes) return "SIZE";
    for (UINTN i=0;i<count;++i) if (pins[i].bytes==s.bytes && pins[i].entry==s.entry) pin=&pins[i];
    if (!pin) return "NO SUCH IMAGE";
    if (rip!=r->base+s.entry || (fault&~0xfffull)!=(rip&~0xfffull)) return "ENTRY";
    if (!stock_pei_identity_span(vmcb,arena,r->base,r->base+r->bytes)) return "TRANSLATION";
#if HV_FAULT_DXE_CORE
    /* The dxe-core-changed image: one byte in the middle of the core's code.
     * The refusal below ends the run, so this happens once. */
    if (pin->core) ((UINT8 *)(UINTN)pa)[s.exec+(s.exec_end-s.exec)/2]^=1;
#endif
    if (!stock_image_matches(m,&s,r->base,pin)) return "CONTENT";
    r->is_core=pin->core!=0;
    if (r->is_core ? r->cores!=1 || r->core!=r->base || r->core_bytes!=r->bytes || r->core_entry!=rip
                   : r->cores && r->core==r->base) return "MODULE RECORD";
    if (!stock_image_grant(vmcb,arena,r->base,r->bytes,&s,r->is_core)) return "TABLE";
    HV_LOG_NPT( stock_uart("HV:PEIBA="); stock_uart_hex(r->base); stock_uart(":"); stock_uart_hex(r->base+r->bytes); stock_uart("\r\n"); );
    HV_LOG_BOOT( if (r->is_core) {
        stock_uart("HV:DXECORE:BASE="); stock_uart_hex(r->base);
        stock_uart(":TEXT="); stock_uart_hex(r->base+s.exec); stock_uart(":"); stock_uart_hex(r->base+s.exec_end);
        stock_uart(":BLOCKS="); stock_uart_hex(((r->base+r->bytes-1)>>21)-(r->base>>21)+1); stock_uart("\r\n");
    } );
    return NULL;
}

/** Decide a nested page fault of an instruction fetch (EXITINFO1 bits 4 and 32,
 * bit 0 for a present page; AMD APM vol. 2 §15.25.7, 24593 Rev. 3.46 physical
 * p. 1038) while the phase of this file lasts.
 *
 * Only a fetch in long mode (EFER.LMA; Table 14-4, physical p. 974). A
 * processor that is started and has not got there runs no firmware image yet;
 * its fetch is left to the caller.
 *
 * @param vmcb  VMCB of the stopped vCPU; no other vCPU of the board is in guest
 *              mode, since guest memory is judged and tables change.
 * @param arena control arena of the board.
 * @param pins  the images of the pinned firmware, `count` of them, no two with
 *              the same size and entry (stock_pei_layout.py requires it).
 * @param stop  receives NULL, or the terminal reason:
 *              "DXE CORE CONTENT": the firmware has named a DXE core, or the
 *              image has its content, and it is not the pinned core as the
 *              module record describes it;
 *              "FIRMWARE FETCH BEFORE DXE CORE": any other refusal.
 *              Before either, in every build, one line:
 *              HV:FWIMAGE:REFUSED:GPA=<fault>:RIP=<guest RIP>:BASE=<record>
 *              :BYTES=<its length>:CORE=<base in the module record, 0: none>
 *              :WHY=<text of stock_firmware_judge>
 * @return FALSE: not a fetch of this phase; nothing was changed. TRUE with
 *         *stop NULL: the page is executable, a flush is requested and the
 *         instruction restarts. */
static BOOLEAN stock_firmware_fetch(UINT8 *vmcb, StockArena *arena, const StockImagePin *pins, UINTN count, const char **stop)
{
    *stop=NULL;
    if (FIELD(UINT64,ExitCode)!=0x400 || (FIELD(UINT64,Info1)&~4ull)!=((1ull<<32)|0x11) ||
        !(FIELD(UINT64,GuestEfer)&(1u<<10)) || !stock_firmware_phase(arena)) return FALSE;
    StockFirmwareRecords r={0,0,0,0,0,0,FALSE,FALSE};
    const char *why=stock_firmware_judge(vmcb,arena,pins,count,&r);
    if (!why) return TRUE;
    stock_uart("HV:FWIMAGE:REFUSED:GPA="); stock_uart_hex(FIELD(UINT64,Info2));
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":BASE="); stock_uart_hex(r.base); stock_uart(":BYTES="); stock_uart_hex(r.bytes);
    stock_uart(":CORE="); stock_uart_hex(r.core); stock_uart(":WHY="); stock_uart(why); stock_uart("\r\n");
    *stop=r.cores || r.is_core ? "DXE CORE CONTENT" : "FIRMWARE FETCH BEFORE DXE CORE";
    return TRUE;
}
#endif
