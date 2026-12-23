/** @file Guest-facing Q35 ICH9 AHCI controller (one ATA disk port) for the
 * private stock board. MMIO register writes are synchronous: command issue
 * executes the command through the board's backing block callback and clears
 * PxCI before returning to the guest. Command headers, command tables, PRDTs
 * and data buffers are guest physical addresses translated through the same
 * private low-DRAM owner. No guest pointer is dereferenced as a host pointer. */
#ifndef HV_STOCK_AHCI_H
#define HV_STOCK_AHCI_H
#include "q35_low_ram.h"
#include "q35_pci_windows.h"
/** Result of one transfer of the backing block callback. StockDiskError: the
 * transfer ended and failed, and the buffer is the caller's again.
 * StockDiskUnread: the same for a read whose data the medium did not give back.
 * StockDiskOk: it completed. StockDiskLost: its end was not seen, the backend
 * still owns the buffer and may read or write it at any later time, and the
 * run is about to end. Lost is nonzero: compare with StockDiskOk, never test
 * the result by truth value. */
typedef enum { StockDiskError=0, StockDiskOk=1, StockDiskLost=2, StockDiskUnread=3 } StockDiskResult;
typedef enum { StockDiskRead=0, StockDiskWrite=1, StockDiskFlush=2, StockDiskHasCache=3, StockDiskSize=4 } StockDiskOp;
/** The board's block device: @p sectors 512-byte sectors at @p lba, to or
 * from @p buf. StockDiskFlush (0, 0, no buffer) returns when every write that
 * completed before it is on the drive's non-volatile medium.
 * StockDiskHasCache (0, 0, no buffer) sends no command: StockDiskOk when the
 * drive has a volatile write cache, else StockDiskError.
 * StockDiskSize (0, 0) sends no command either: it stores the drive's size in
 * sectors, a uint64_t, at @p buf; 0 when there is no usable drive. */
typedef StockDiskResult (*StockDiskRw)(StockDiskOp op, uint64_t lba, uint32_t sectors, uint8_t *buf);
typedef struct {
    uint32_t ghc, is;
    uint32_t pxclb, pxclbu, pxfb, pxfbu;
    uint32_t pxis, pxie, pxcmd, pxtfd, pxsig, pxssts, pxsctl, pxserr, pxci;
    uint32_t last_cmd, last_ok, last_lba_lo, last_lba_hi, last_count, cmd_count, cmd_fail;
    /** A command failed: the port runs no command until software clears
     * PxCMD.ST, and PxCI keeps the bit of the failed one, `failed_slot`, and
     * of those behind it (AHCI 1.3.1, physical pp. 40, 77, 92 and 94). */
    uint32_t halted, failed_slot;
    /** The guest disabled the write cache (SET FEATURES 82h): every write is
     * flushed before it completes. 0, enabled, is the state after a reset. */
    uint32_t cache_off;
} AhciState;
/** ERROR field of a failed command: the device aborted it (T13/2161-D revision
 * 5, physical p. 90). */
#define ATA_ERROR_ABORT 0x04u
/** The same for a transfer that does not lie on the disk: ID NOT FOUND, with
 * ABORT clear (physical p. 90). */
#define ATA_ERROR_ID_NOT_FOUND 0x10u
/** The same for a read of an unreadable sector: UNCORRECTABLE ERROR, with ABORT
 * clear (physical pp. 90 and 91). The LBA field should name that sector
 * (physical p. 92); the drive's completion does not say which one it was, so the
 * field holds the first sector of the command. */
#define ATA_ERROR_UNCORRECTABLE 0x40u
/** What the device's Register FIS says at the end of a command beside the
 * status. A command starts with `error` = ATA_ERROR_ABORT and the rest zero. */
typedef struct {
    uint64_t lba;  /**< LBA field: of a failed transfer its first sector, so no sector before it is said to be done */
    uint8_t error; /**< ERROR field if the command fails */
    uint8_t code;  /**< ERROR field if it does not */
    uint8_t count; /**< COUNT field */
    BOOLEAN narrow; /**< a 28-bit address: its bits 27:24 are in the DEVICE field */
} AhciAnswer;
/** Offset of PxCI of port 0, the command register: a store there runs the
 * commands of its set bits, and nothing else in this model touches guest memory
 * or the backing device. */
#define AHCI_PXCI 0x138u
#define AHCI_BOUNCE_BYTES 65536u
__declspec(align(4096)) static uint8_t ahci_bounce[AHCI_BOUNCE_BYTES];
/** Set when the callback returned StockDiskLost: the backend still owns
 * ahci_bounce. While it is set nothing writes the buffer: ahci_data_xfer and
 * ahci_identify, its only two writers, refuse at entry, so later command
 * slots of the same PxCI write fail without touching it. Never cleared. Not
 * in AhciState, which an HBA reset zeroes. */
static BOOLEAN ahci_bounce_owned;
static inline void ahci_zero8(void *p, UINTN n) { volatile uint8_t *v=(volatile uint8_t *)p; for (UINTN i=0;i<n;++i) v[i]=0; }
static inline void ahci_copy8(void *d, const void *s, UINTN n) { uint8_t *dd=(uint8_t *)d; const uint8_t *ss=(const uint8_t *)s; for (UINTN i=0;i<n;++i) dd[i]=ss[i]; }
static void ahci_ata_str(uint16_t *dst, unsigned words, const char *s)
{
    unsigned n=0; while (s[n] && n<words*2) ++n;
    for (unsigned i=0;i<words;++i) {
        unsigned a=i*2, b=a+1;
        uint8_t lo=a<n?(uint8_t)s[a]:' ', hi=b<n?(uint8_t)s[b]:' ';
        dst[i]=(uint16_t)(((uint16_t)lo<<8)|hi);
    }
}
/** The guest memory of one command: its descriptor table, up to 65535 entries
 * (AHCI 1.3.1, physical p. 48), and how far the transfer has come. Entries are
 * read from guest memory when they are used, and checked each time. */
typedef struct {
    Q35LowRam *ram;
    uint64_t table;        /* guest physical address of entry 0 */
    uint32_t count, entry; /* entries, and the one in use */
    uint32_t used;         /* bytes of that entry already moved */
} AhciData;
/** Entry @p i: where its data is and its length, 1 byte to 4 MiB (physical p. 51).
 * @return FALSE when the entry or its data is not guest memory. */
static BOOLEAN ahci_region(const AhciData *d, uint32_t i, uint64_t *gpa, uint32_t *len)
{
    uint64_t pa=0;
    if (!q35_low_ram_span(d->ram,d->table+i*16ull,16,&pa)) return FALSE;
    const volatile uint32_t *e=(const volatile uint32_t *)(UINTN)pa;
    *gpa=e[0]|((uint64_t)e[1]<<32);
    *len=(e[3]&0x3fffffu)+1u;
    return q35_low_ram_span(d->ram,*gpa,*len,&pa)!=0;
}
/** Bytes the whole table describes; FALSE when an entry is refused. */
static BOOLEAN ahci_data_bytes(const AhciData *d, uint64_t *total)
{
    uint64_t gpa;
    uint32_t len;
    *total=0;
    for (uint32_t i=0;i<d->count;++i) {
        if (!ahci_region(d,i,&gpa,&len)) return FALSE;
        *total+=len;
    }
    return TRUE;
}
/** Move the next @p len bytes between @p buf and the guest. */
static BOOLEAN ahci_guest_io(AhciData *d, uint8_t *buf, uint32_t len, int to_guest)
{
    while (len) {
        uint64_t gpa, pa=0;
        uint32_t size;
        if (d->entry==d->count || !ahci_region(d,d->entry,&gpa,&size)) return FALSE;
        if (d->used>=size) { ++d->entry; d->used=0; continue; }
        const uint32_t n=len<size-d->used?len:size-d->used;
        if (!q35_low_ram_span(d->ram,gpa+d->used,n,&pa)) return FALSE;
        uint8_t *host=(uint8_t *)(UINTN)pa;
        if (to_guest) ahci_copy8(host,buf,n); else ahci_copy8(buf,host,n);
        buf+=n; len-=n; d->used+=n;
    }
    return TRUE;
}
/** Sectors of the disk the guest sees: the drive's, at most the largest number
 * IDENTIFY can hold (T13/2161-D revision 5, physical p. 159). 0 without one. */
static uint64_t ahci_sectors(StockDiskRw rw)
{
    uint64_t sectors=0;
    if (!rw || rw(StockDiskSize,0,0,(uint8_t *)&sectors)!=StockDiskOk) return 0;
    return sectors>0xffffffffffffull?0xffffffffffffull:sectors;
}
/** Move @p sectors sectors between the backing device and the guest, in parts of
 * at most AHCI_BOUNCE_BYTES. @p data NULL, for a read only: the sectors are read
 * and dropped (READ VERIFY). A range that does not lie on the disk as a whole
 * is the guest's error, and no part of it reaches the drive. */
static BOOLEAN ahci_data_xfer(const AhciState *a, StockDiskRw rw, BOOLEAN write, AhciData *data, uint64_t lba, uint32_t sectors,
                              AhciAnswer *answer)
{
    if (!rw || !sectors || ahci_bounce_owned) return FALSE;
    const uint64_t size=ahci_sectors(rw);
    if (sectors>size || lba>size-sectors) { answer->error=ATA_ERROR_ID_NOT_FOUND; return FALSE; }
    uint64_t total=(uint64_t)sectors*512ull, done=0;
    while (done<total) {
        uint32_t chunk=(uint32_t)((total-done)>AHCI_BOUNCE_BYTES?AHCI_BOUNCE_BYTES:(total-done));
        if (write) { if (!ahci_guest_io(data,ahci_bounce,chunk,0)) return FALSE; }
        const StockDiskResult result=rw(write?StockDiskWrite:StockDiskRead,lba+done/512,chunk/512,ahci_bounce);
        if (result==StockDiskLost) ahci_bounce_owned=TRUE;
        if (result==StockDiskUnread) answer->error=ATA_ERROR_UNCORRECTABLE;
        if (result!=StockDiskOk) return FALSE;
        if (!write && data) { if (!ahci_guest_io(data,ahci_bounce,chunk,1)) return FALSE; }
        done+=chunk;
    }
    return !write || !a->cache_off || rw(StockDiskFlush,0,0,0)==StockDiskOk;
}
static BOOLEAN ahci_identify(const AhciState *a, StockDiskRw rw, AhciData *data)
{
    if (ahci_bounce_owned) return FALSE;
    const uint64_t sectors=ahci_sectors(rw);
    ahci_zero8(ahci_bounce,512);
    uint16_t *id=(uint16_t *)ahci_bounce;
    id[0]=0x0040; id[1]=16383; id[3]=16; id[6]=63;
    ahci_ata_str(id+10,10,"HV-WIN10-DISK0001   ");
    ahci_ata_str(id+23,4,"0001");
    ahci_ata_str(id+27,20,"HV Q35 AHCI VIRTUAL DISK      ");
    id[47]=0x8001;
    id[49]=0x0300; /* LBA + DMA */
    id[53]=0x0003; /* bit 1: words 64 to 70 are valid, as on every SATA disk (T13/2161-D revision 5, physical p. 149) */
    uint64_t lba28=sectors>0x0fffffffull?0x0fffffffull:sectors;
    id[60]=(uint16_t)lba28; id[61]=(uint16_t)(lba28>>16);
    id[63]=0x0007; id[64]=0x0003;
    id[65]=id[66]=id[67]=id[68]=0x0078; /* the value of a SATA disk (physical p. 150) */
    /* Bit 6: not every optional 28-bit command is served (T13/2161-D revision
     * 5, physical pp. 150 and 460). READ MULTIPLE, WRITE MULTIPLE and SET
     * MULTIPLE MODE are not; without a successful SET MULTIPLE MODE the MULTIPLE
     * commands of the 48-bit set must abort as well (pp. 209, 318 and 320). */
    id[69]=1u<<6;
    id[80]=0x0078;
    /* T13/2161-D revision 5, physical pp. 133 to 138 and 154 to 157: bit 14 of
     * words 83 and 87 makes words 82, 83 and 85 to 87 valid; bit 5 is the
     * volatile write cache, supported in word 82 and enabled in word 85. Word
     * 84 stays invalid: this disk has no World Wide Name. */
    const BOOLEAN cache=rw && rw(StockDiskHasCache,0,0,0)==StockDiskOk;
    id[82]=(uint16_t)(0x4008u|(cache?0x20u:0u));
    id[83]=(1u<<14)|(1u<<13)|(1u<<12)|(1u<<10);
    id[85]=(uint16_t)(0x4008u|(cache && !a->cache_off?0x20u:0u));
    id[86]=(1u<<13)|(1u<<12)|(1u<<10);
    id[87]=1u<<14;
    id[100]=(uint16_t)sectors; id[101]=(uint16_t)(sectors>>16);
    id[102]=(uint16_t)(sectors>>32); id[103]=(uint16_t)(sectors>>48);
    id[255]=0;
    return ahci_guest_io(data,ahci_bounce,512,1);
}
/** Sector count of a 48-bit command: 0 is 65536 (T13/2161-D revision 5,
 * physical pp. 202, 310 and 323). */
static uint32_t ahci_count48(uint8_t low, uint8_t high)
{
    const uint32_t count=(uint32_t)low|((uint32_t)high<<8);
    return count?count:65536u;
}
/** End a command as the device's Register FIS does: PxTFD takes its status and
 * error, and while PxCMD.FRE is set the FIS is written to PxFB+40h (AHCI 1.3.1,
 * physical pp. 36, 46 and 67). Nothing is written when that is not guest
 * memory. The model sends this FIS after a PIO read as well, where a device
 * sends a PIO Setup FIS. Bytes of the FIS as edk2 556dcfb4 reads them
 * (AhciMode.c, AhciDumpPortStatus) and QEMU v9.2.0 writes them
 * (hw/ide/ahci.c, ahci_write_fis_d2h). */
static void ahci_answer(AhciState *a, const Q35LowRam *ram, BOOLEAN ok, const AhciAnswer *answer)
{
    const uint8_t status=ok?0x50u:0x51u, error=ok?answer->code:answer->error;
    a->pxtfd=status|((uint32_t)error<<8);
    uint64_t pa=0;
    if (!(a->pxcmd&0x10u) ||
        !q35_low_ram_span(ram,((a->pxfb&~0xffu)|((uint64_t)a->pxfbu<<32))+0x40u,20,&pa)) return;
    const uint64_t lba=answer->lba, high=answer->narrow?0:lba>>24;
    const uint8_t fis[20]={0x34,0x40,status,error,
        (uint8_t)lba,(uint8_t)(lba>>8),(uint8_t)(lba>>16),(uint8_t)(0x40u|(answer->narrow?(lba>>24)&15u:0u)),
        (uint8_t)high,(uint8_t)(high>>8),(uint8_t)(high>>16),0,answer->count};
    ahci_copy8((void *)(UINTN)pa,fis,sizeof(fis));
}
/** Run the command of @p slot.
 * @return FALSE when it failed; @p answer then holds the ERROR field. */
static BOOLEAN ahci_exec_slot(AhciState *a, StockDiskRw rw, Q35LowRam *ram, unsigned slot, AhciAnswer *answer)
{
    uint64_t clb=(uint64_t)a->pxclb|((uint64_t)a->pxclbu<<32);
    uint64_t hpa=0;
    if (!q35_low_ram_span(ram,clb+slot*32ull,32,&hpa)) return FALSE;
    const uint8_t *h=(const uint8_t *)(UINTN)hpa;
    uint32_t dw0=(uint32_t)h[0]|((uint32_t)h[1]<<8)|((uint32_t)h[2]<<16)|((uint32_t)h[3]<<24);
    uint32_t dw2=(uint32_t)h[8]|((uint32_t)h[9]<<8)|((uint32_t)h[10]<<16)|((uint32_t)h[11]<<24);
    uint32_t dw3=(uint32_t)h[12]|((uint32_t)h[13]<<8)|((uint32_t)h[14]<<16)|((uint32_t)h[15]<<24);
    uint16_t prdtl=(uint16_t)(dw0>>16);
    uint64_t ct=(uint64_t)dw2|((uint64_t)dw3<<32);
    uint64_t cpa=0;
    if (!q35_low_ram_span(ram,ct,64,&cpa)) return FALSE;
    const uint8_t *cfis=(const uint8_t *)(UINTN)cpa;
    volatile uint32_t *prdbc=(volatile uint32_t *)(UINTN)(hpa+4);
    if (cfis[0]!=0x27) return FALSE;
    /* C bit clear: the FIS carries the Device Control register and no command.
     * That is a software reset (AHCI 1.3.1, physical p. 114). The write cache
     * setting survives it (T13/2161-D revision 5, physical p. 257). The model
     * answers both FISes of the sequence with the signature of an ATA disk; a
     * device answers the second only. */
    if (!(cfis[1]&0x80u)) {
        answer->code=1; answer->count=1; answer->lba=1;
        return TRUE;
    }
    uint8_t cmd=cfis[2];
    a->last_cmd=cmd; a->last_lba_lo=0; a->last_lba_hi=0; a->last_count=0;
    AhciData data={ram,ct+0x80,prdtl,0,0};
    uint64_t total;
    if (!ahci_data_bytes(&data,&total)) return FALSE;
    uint64_t lba48=(uint64_t)cfis[4]|((uint64_t)cfis[5]<<8)|((uint64_t)cfis[6]<<16)
                  |((uint64_t)cfis[8]<<24)|((uint64_t)cfis[9]<<32)|((uint64_t)cfis[10]<<40);
    uint64_t lba28=(uint64_t)cfis[4]|((uint64_t)cfis[5]<<8)|((uint64_t)cfis[6]<<16)|((uint64_t)(cfis[7]&0xf)<<24);
    /* The address of the 48-bit commands and of the 28-bit ones served below. */
    const BOOLEAN wide=(cmd>=0x24 && cmd<0x30) || (cmd>=0x34 && cmd<0x40) || cmd==0x42 || cmd==0x60 || cmd==0x61;
    answer->narrow=cmd==0x20 || cmd==0x30 || cmd==0x40 || cmd==0xc8 || cmd==0xca || !cmd;
    if (wide || answer->narrow) answer->lba=wide?lba48:lba28;
    switch (cmd) {
    case 0xec: { /* IDENTIFY DEVICE */
        if (!ahci_identify(a,rw,&data)) return FALSE;
        *prdbc=512u; return TRUE;
    }
    case 0x25: case 0x60: { /* READ DMA EXT / READ FPDMA QUEUED */
        uint32_t count=(cmd==0x60)?ahci_count48(cfis[3],cfis[11]):ahci_count48(cfis[12],cfis[13]);
        a->last_lba_lo=(uint32_t)lba48; a->last_lba_hi=(uint32_t)(lba48>>32); a->last_count=count;
        if (total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(a,rw,FALSE,&data,lba48,count,answer)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0x35: case 0x3d: case 0x61: { /* WRITE DMA EXT / WRITE DMA FUA EXT / WRITE FPDMA QUEUED */
        uint32_t count=(cmd==0x61)?ahci_count48(cfis[3],cfis[11]):ahci_count48(cfis[12],cfis[13]);
        a->last_lba_lo=(uint32_t)lba48; a->last_lba_hi=(uint32_t)(lba48>>32); a->last_count=count;
        if (total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(a,rw,TRUE,&data,lba48,count,answer)) return FALSE;
        /* FUA: on the medium before the command ends, whatever the cache setting
         * (physical p. 311). With the cache off the transfer has flushed. */
        if (cmd==0x3d && !a->cache_off && rw(StockDiskFlush,0,0,0)!=StockDiskOk) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0x40: case 0x42: { /* READ VERIFY SECTOR(S) / EXT: no data for the guest (physical pp. 216 and 217) */
        uint32_t count=cmd==0x42?ahci_count48(cfis[12],cfis[13]):cfis[12]?cfis[12]:256;
        a->last_lba_lo=(uint32_t)answer->lba; a->last_lba_hi=(uint32_t)(answer->lba>>32); a->last_count=count;
        return ahci_data_xfer(a,rw,FALSE,NULL,answer->lba,count,answer);
    }
    case 0xc8: case 0xca: { /* legacy DMA */
        uint32_t count=cfis[12]?cfis[12]:256;
        a->last_lba_lo=(uint32_t)lba28; a->last_count=count;
        if (total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(a,rw,cmd==0xca,&data,lba28,count,answer)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0x20: case 0x30: { /* PIO READ SECTORS / WRITE SECTORS */
        uint32_t count=cfis[12]?cfis[12]:256;
        a->last_lba_lo=(uint32_t)lba28; a->last_count=count;
        if (total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(a,rw,cmd==0x30,&data,lba28,count,answer)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0x24: case 0x34: { /* PIO READ/WRITE SECTORS EXT */
        uint32_t count=ahci_count48(cfis[12],cfis[13]);
        a->last_lba_lo=(uint32_t)lba48; a->last_lba_hi=(uint32_t)(lba48>>32); a->last_count=count;
        if (total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(a,rw,cmd==0x34,&data,lba48,count,answer)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    /* SET FEATURES: subcommand 02h enables the volatile write cache; 82h
     * disables it and flushes it before it completes (ATA/ATAPI Command Set 3,
     * T13/2161-D revision 5, physical p. 253). Every other one is accepted
     * without effect. */
    case 0xef:
        if (cfis[3]==0x02) a->cache_off=0;
        if (cfis[3]!=0x82) return TRUE;
        a->cache_off=1;
        /* fall through */
    /* STANDBY IMMEDIATE, FLUSH CACHE, FLUSH CACHE EXT: complete only when the
     * data is on the medium, or with an error (physical pp. 293, 124, 125).
     * STANDBY and SLEEP, which with IDLE belong to the Power Management set
     * every disk has (pp. 56 and 133), are served like STANDBY IMMEDIATE. The
     * model has no power states: no timer runs, and after SLEEP it still
     * answers. */
    case 0xe0: case 0xe2: case 0xe6: case 0xe7: case 0xea:
        return rw && rw(StockDiskFlush,0,0,0)==StockDiskOk;
    case 0xe5: /* CHECK POWER MODE: FFh is Active or Idle, 00h would be Standby (physical p. 367) */
        answer->count=0xff;
        return TRUE;
    case 0x90: /* EXECUTE DEVICE DIAGNOSTIC: never an error; code 01h is "passed", with the ATA signature (physical pp. 123 and 370) */
        answer->code=1; answer->count=1; answer->lba=1;
        return TRUE;
    /* IDLE IMMEDIATE, IDLE, and three more without effect. */
    case 0xe1: case 0xe3: case 0x06: case 0x91: case 0xf5:
        return TRUE;
    case 0x00: /* NOP always ends with an error and gives COUNT and LBA back (physical pp. 195 and 399) */
        answer->count=cfis[12];
        return FALSE;
    default:
        return FALSE;
    }
}
static int stock_ahci_mmio(AhciState *a, Q35PciConfig *pci, StockDiskRw rw, Q35LowRam *ram, uint32_t off, unsigned bytes, int input, uint32_t *value)
{
    if (!a || !pci || !ram || !value || bytes!=4) return 0;
    if (input) {
        uint32_t v=0;
        /* CAP (AHCI 1.3.1, section 3.1.1, physical pp. 23 to 25): S64A=0 and
         * SNCQ=0, so 32-bit addresses and no NCQ; NCS=10h, so 17 command slots;
         * NP=0, one port. FBSS, PMD, SSC and PSC are set too; FBSS without SPM
         * is a value the specification does not allow (physical p. 24). */
        if (off==0x00) v=0x0001F000u;
        else if (off==0x04) v=a->ghc & ~1u;
        else if (off==0x08) v=a->is;
        else if (off==0x0c) v=1u;
        else if (off==0x10) v=0x00010000u;
        else if (off==0x100) v=a->pxclb;
        else if (off==0x104) v=a->pxclbu;
        else if (off==0x108) v=a->pxfb;
        else if (off==0x10c) v=a->pxfbu;
        else if (off==0x110) v=a->pxis;
        else if (off==0x114) v=a->pxie;
        else if (off==0x118) /* a halted port: CR is 0 and CCS names the failed slot (physical pp. 35 and 94) */
            v=a->pxcmd | (a->halted?a->failed_slot<<8:(a->pxcmd&1u)?0x8000u:0u) | ((a->pxcmd&0x10u)?0x4000u:0u);
        else if (off==0x120) v=a->pxtfd;
        else if (off==0x124) v=0x00000101u;
        else if (off==0x128) v=0x00000123u;
        else if (off==0x12c) v=a->pxsctl;
        else if (off==0x130) v=a->pxserr;
        else if (off==0x134) v=0u;
        else if (off==AHCI_PXCI) v=a->pxci;
        *value=v; return 1;
    }
    uint32_t v=*value;
    if (off==0x04) {
        if (v&1u) {
            /* The two addresses of the port survive (AHCI 1.3.1, physical p. 115): the
             * next Register FIS goes where the guest said, not to address 40h. */
            const uint32_t clb=a->pxclb, clbu=a->pxclbu, fb=a->pxfb, fbu=a->pxfbu;
            ahci_zero8(a,sizeof(*a)); a->pxcmd=0; a->pxtfd=0x50; a->pxssts=0x123;
            a->pxclb=clb; a->pxclbu=clbu; a->pxfb=fb; a->pxfbu=fbu;
        }
        else a->ghc=v & ~1u;
    } else if (off==0x08) {
        a->is &= ~v;
    } else if (off==0x100) a->pxclb=v;
    else if (off==0x104) a->pxclbu=v;
    else if (off==0x108) a->pxfb=v;
    else if (off==0x10c) a->pxfbu=v;
    else if (off==0x110) a->pxis &= ~v;
    else if (off==0x114) a->pxie=v;
    else if (off==0x118) {
        a->pxcmd=v & ~0xff00u; /* CR, FR, MPSS and CCS are read-only (physical p. 35) */
        if (!(v&1u)) { a->pxci=0; a->halted=0; a->failed_slot=0; }
    } else if (off==0x120) a->pxtfd=v;
    else if (off==0x12c) a->pxsctl=v;
    else if (off==0x130) a->pxserr &= ~v;
    else if (off==AHCI_PXCI && (a->pxcmd&1u)) { /* only while PxCMD.ST is set (AHCI 1.3.1, physical pp. 36 and 40) */
        a->pxci|=v;
        for (unsigned slot=0; slot<32 && a->pxci && !a->halted; ++slot) {
            uint32_t bit=1u<<slot;
            if (!(a->pxci&bit)) continue;
            AhciAnswer answer={0,ATA_ERROR_ABORT,0,0,FALSE};
            BOOLEAN ok=ahci_exec_slot(a,rw,ram,slot,&answer);
            ahci_answer(a,ram,ok,&answer);
            a->last_ok=ok?1u:0u; a->cmd_count++; if (!ok) a->cmd_fail++;
            if (ok) { a->pxci &= ~bit; a->pxis |= 0x1u; }
            else { a->pxis |= (1u<<30); a->halted=1; a->failed_slot=slot; }
        }
    }
    /* PxIS AND PxIE is a level that sets the bit of IS, whichever register was
     * written (AHCI 1.3.1, physical p. 118). So a command that failed while the
     * driver handled the one before it keeps its interrupt when IS is cleared,
     * and a cause that is enabled late gets one. */
    if (a->pxie & a->pxis) a->is |= 1u;
    return 1;
}
#endif
