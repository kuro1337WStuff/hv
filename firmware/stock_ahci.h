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
 * StockDiskOk: it completed. StockDiskLost: its end was not seen, the backend
 * still owns the buffer and may read or write it at any later time, and the
 * run is about to end. Lost is nonzero: compare with StockDiskOk, never test
 * the result by truth value. */
typedef enum { StockDiskError=0, StockDiskOk=1, StockDiskLost=2 } StockDiskResult;
typedef enum { StockDiskRead=0, StockDiskWrite=1, StockDiskFlush=2 } StockDiskOp;
/** The board's block device: @p sectors 512-byte sectors at @p lba, to or
 * from @p buf. StockDiskFlush (0, 0, no buffer) returns when every write that
 * completed before it is on the drive's non-volatile medium. */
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
} AhciState;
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
typedef struct { uint64_t gpa; uint32_t len; } AhciSeg;
static BOOLEAN ahci_segments(Q35LowRam *ram, uint64_t ct_gpa, uint16_t prdtl, AhciSeg *segs, uint32_t maxsegs, uint32_t *nsegs_out, uint64_t *total_out)
{
    if (!ram || !segs || !total_out || prdtl==0 || prdtl>maxsegs) return FALSE;
    uint64_t total=0;
    for (unsigned i=0;i<prdtl;++i) {
        uint64_t pa=0;
        if (!q35_low_ram_span(ram,ct_gpa+0x80ull+i*16ull,16,&pa)) return FALSE;
        const uint8_t *e=(const uint8_t *)(UINTN)pa;
        uint64_t gpa=(uint64_t)e[0]|((uint64_t)e[1]<<8)|((uint64_t)e[2]<<16)|((uint64_t)e[3]<<24);
        uint32_t dba_hi=(uint32_t)e[4]|((uint32_t)e[5]<<8)|((uint32_t)e[6]<<16)|((uint32_t)e[7]<<24);
        uint32_t dbc=(uint32_t)e[12]|((uint32_t)e[13]<<8)|((uint32_t)e[14]<<16)|((uint32_t)e[15]<<24);
        gpa|=(uint64_t)dba_hi<<32;
        uint32_t len=(dbc&0x3fffffu)+1u;
        uint64_t chk=0;
        if (!q35_low_ram_span(ram,gpa,len,&chk)) return FALSE;
        segs[i].gpa=gpa; segs[i].len=len; total+=len;
    }
    *nsegs_out=prdtl; *total_out=total; return TRUE;
}
static BOOLEAN ahci_guest_io(Q35LowRam *ram, const AhciSeg *segs, uint32_t nsegs, uint64_t off, uint8_t *buf, uint32_t len, int to_guest)
{
    uint64_t pos=0;
    uint32_t done=0;
    for (unsigned i=0;i<nsegs && done<len;++i) {
        uint64_t seg_end=pos+segs[i].len;
        if (off+len<=pos || off>=seg_end) { pos=seg_end; continue; }
        uint64_t start=(off>pos?off:pos)-pos;
        uint32_t avail=segs[i].len-(uint32_t)start;
        uint32_t n=len-done; if (n>avail) n=avail;
        uint64_t pa=0;
        if (!q35_low_ram_span(ram,segs[i].gpa+start,n,&pa)) return FALSE;
        uint8_t *host=(uint8_t *)(UINTN)pa;
        if (to_guest) ahci_copy8(host,buf+done,n); else ahci_copy8(buf+done,host,n);
        done+=n; pos=seg_end;
    }
    return done==len;
}
static BOOLEAN ahci_data_xfer(StockDiskRw rw, Q35LowRam *ram, BOOLEAN write, const AhciSeg *segs, uint32_t nsegs, uint64_t lba, uint32_t sectors)
{
    if (!rw || !sectors || ahci_bounce_owned) return FALSE;
    uint64_t total=(uint64_t)sectors*512ull, done=0;
    while (done<total) {
        uint32_t chunk=(uint32_t)((total-done)>AHCI_BOUNCE_BYTES?AHCI_BOUNCE_BYTES:(total-done));
        if (write) { if (!ahci_guest_io(ram,segs,nsegs,done,ahci_bounce,chunk,0)) return FALSE; }
        const StockDiskResult result=rw(write?StockDiskWrite:StockDiskRead,lba+done/512,chunk/512,ahci_bounce);
        if (result==StockDiskLost) ahci_bounce_owned=TRUE;
        if (result!=StockDiskOk) return FALSE;
        if (!write) { if (!ahci_guest_io(ram,segs,nsegs,done,ahci_bounce,chunk,1)) return FALSE; }
        done+=chunk;
    }
    return TRUE;
}
static BOOLEAN ahci_identify(Q35LowRam *ram, const AhciSeg *segs, uint32_t nsegs, uint64_t sectors)
{
    if (ahci_bounce_owned) return FALSE;
    ahci_zero8(ahci_bounce,512);
    uint16_t *id=(uint16_t *)ahci_bounce;
    id[0]=0x0040; id[1]=16383; id[3]=16; id[6]=63;
    ahci_ata_str(id+10,10,"HV-WIN10-DISK0001   ");
    ahci_ata_str(id+23,4,"0001");
    ahci_ata_str(id+27,20,"HV Q35 AHCI VIRTUAL DISK      ");
    id[47]=0x8001;
    id[49]=0x0300; /* LBA + DMA */
    id[53]=0x0001;
    uint64_t lba28=sectors>0x0fffffffull?0x0fffffffull:sectors;
    id[60]=(uint16_t)lba28; id[61]=(uint16_t)(lba28>>16);
    id[63]=0x0007; id[64]=0x0003; id[65]=0x0001; id[66]=0x0002;
    id[67]=0x0001; id[68]=0x0001;
    id[80]=0x0078;
    id[82]=0x4000;
    id[83]=(1u<<10)|(1u<<13);
    id[86]=(1u<<10)|(1u<<13);
    id[87]=(1u<<10)|(1u<<13);
    id[100]=(uint16_t)sectors; id[101]=(uint16_t)(sectors>>16);
    id[102]=(uint16_t)(sectors>>32); id[103]=(uint16_t)(sectors>>48);
    id[255]=0;
    return ahci_guest_io(ram,segs,nsegs,0,ahci_bounce,512,1);
}
static BOOLEAN ahci_exec_slot(AhciState *a, StockDiskRw rw, Q35LowRam *ram, unsigned slot)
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
    uint8_t cmd=cfis[2];
    a->last_cmd=cmd; a->last_lba_lo=0; a->last_lba_hi=0; a->last_count=0;
    AhciSeg segs[64]; uint32_t nsegs=0; uint64_t total=0;
    if (prdtl>64) return FALSE;
    if (prdtl && !ahci_segments(ram,ct,prdtl,segs,64,&nsegs,&total)) return FALSE;
    uint64_t lba48=(uint64_t)cfis[4]|((uint64_t)cfis[5]<<8)|((uint64_t)cfis[6]<<16)
                  |((uint64_t)cfis[8]<<24)|((uint64_t)cfis[9]<<32)|((uint64_t)cfis[10]<<40);
    uint64_t lba28=(uint64_t)cfis[4]|((uint64_t)cfis[5]<<8)|((uint64_t)cfis[6]<<16)|((uint64_t)(cfis[7]&0xf)<<24);
    switch (cmd) {
    case 0xec: { /* IDENTIFY DEVICE */
        if (!ahci_identify(ram,segs,nsegs,0x7800000ull)) return FALSE;
        *prdbc=512u; return TRUE;
    }
    case 0x25: case 0x60: { /* READ DMA EXT / READ FPDMA QUEUED */
        uint32_t count=(cmd==0x60)?((uint32_t)cfis[3]|((uint32_t)cfis[11]<<8)):((uint32_t)cfis[12]|((uint32_t)cfis[13]<<8));
        a->last_lba_lo=(uint32_t)lba48; a->last_lba_hi=(uint32_t)(lba48>>32); a->last_count=count;
        if (!count || total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(rw,ram,FALSE,segs,nsegs,lba48,count)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0x35: case 0x61: { /* WRITE DMA EXT / WRITE FPDMA QUEUED */
        uint32_t count=(cmd==0x61)?((uint32_t)cfis[3]|((uint32_t)cfis[11]<<8)):((uint32_t)cfis[12]|((uint32_t)cfis[13]<<8));
        a->last_lba_lo=(uint32_t)lba48; a->last_lba_hi=(uint32_t)(lba48>>32); a->last_count=count;
        if (!count || total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(rw,ram,TRUE,segs,nsegs,lba48,count)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0xc8: case 0xca: { /* legacy DMA */
        uint32_t count=cfis[12]?cfis[12]:256;
        a->last_lba_lo=(uint32_t)lba28; a->last_count=count;
        if (total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(rw,ram,cmd==0xca,segs,nsegs,lba28,count)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0x20: case 0x30: { /* PIO READ SECTORS / WRITE SECTORS */
        uint32_t count=cfis[12]?cfis[12]:256;
        a->last_lba_lo=(uint32_t)lba28; a->last_count=count;
        if (total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(rw,ram,cmd==0x30,segs,nsegs,lba28,count)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    case 0x24: case 0x34: { /* PIO READ/WRITE SECTORS EXT */
        uint32_t count=(uint32_t)cfis[12]|((uint32_t)cfis[13]<<8);
        a->last_lba_lo=(uint32_t)lba48; a->last_lba_hi=(uint32_t)(lba48>>32); a->last_count=count;
        if (!count || total<(uint64_t)count*512ull) return FALSE;
        if (!ahci_data_xfer(rw,ram,cmd==0x34,segs,nsegs,lba48,count)) return FALSE;
        *prdbc=count*512u; return TRUE;
    }
    /* SET FEATURES: subcommand 82h, disable the volatile write cache, flushes
     * it before it completes (ATA/ATAPI Command Set 3, T13/2161-D revision 5,
     * physical p. 253); every other one is accepted without effect. */
    case 0xef:
        if (cfis[3]!=0x82) return TRUE;
        /* fall through */
    /* STANDBY IMMEDIATE, FLUSH CACHE, FLUSH CACHE EXT: complete only when the
     * data is on the medium, or with an error (physical pp. 293, 124, 125). */
    case 0xe0: case 0xe7: case 0xea:
        return rw && rw(StockDiskFlush,0,0,0)==StockDiskOk;
    case 0xe1: case 0xe5: case 0x00: case 0x06: case 0x91: case 0xf5:
        return TRUE;
    default:
        return FALSE;
    }
}
static int stock_ahci_mmio(AhciState *a, Q35PciConfig *pci, StockDiskRw rw, Q35LowRam *ram, uint32_t off, unsigned bytes, int input, uint32_t *value)
{
    if (!a || !pci || !ram || !value || bytes!=4) return 0;
    if (input) {
        uint32_t v=0;
        if (off==0x00) v=0x0001F000u; /* NP=0, NCS=31, 32-bit, no NCQ */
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
        if (v&1u) { ahci_zero8(a,sizeof(*a)); a->pxcmd=0; a->pxtfd=0x50; a->pxssts=0x123; }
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
    else if (off==AHCI_PXCI) {
        a->pxci|=v;
        for (unsigned slot=0; slot<32 && a->pxci && !a->halted; ++slot) {
            uint32_t bit=1u<<slot;
            if (!(a->pxci&bit)) continue;
            BOOLEAN ok=ahci_exec_slot(a,rw,ram,slot);
            a->last_ok=ok?1u:0u; a->cmd_count++; if (!ok) a->cmd_fail++;
            if (ok) { a->pxci &= ~bit; a->pxis |= 0x1u; a->pxtfd=0x00000050u; }
            else { a->pxis |= (1u<<30); a->pxtfd=0x00000051u; a->halted=1; a->failed_slot=slot; }
        }
        if (a->pxie & a->pxis) a->is |= 1u;
    }
    return 1;
}
#endif
