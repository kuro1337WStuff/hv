/** @file A firmware image in guest memory, compared with the file it was
 * loaded from, at whatever address it lies.
 *
 * The loader of the pinned firmware changes two things in an image it loads
 * (edk2 556dcfb4, MdePkg/Library/BasePeCoffLib/BasePeCoff.c,
 * PeCoffLoaderRelocateImage): it writes the load address into ImageBase and
 * adds "load address - ImageBase of the file" to every 64-bit word the
 * relocation table names. Undoing both gives the bytes of the file, and their
 * SHA-256 does not depend on the load address. stock_pei_layout.py takes the
 * pins from the firmware volume at build time.
 *
 * Why the table may be read from the image under test: it is hashed with the
 * rest and no fixup may lie in it. An image whose table differs from the
 * file's therefore has another hash, whatever the table says.
 *
 * Pure: reads the image only, through a host pointer to contiguous memory.
 * The caller has every processor that could write there stopped. */
#ifndef HV_STOCK_IMAGE_PIN_H
#define HV_STOCK_IMAGE_PIN_H
#include "hv_sha256.h"

/** One image of the pinned firmware as its file holds it. */
typedef struct {
    UINT32 bytes;       /**< SizeOfImage, a multiple of 64 (stock_pei_layout.py requires it) */
    UINT32 entry;       /**< AddressOfEntryPoint, relative to the image */
    UINT64 preferred;   /**< ImageBase of the file */
    UINT32 core;        /**< 1: the DXE core, 0: a PEI module */
    UINT8 name[16];     /**< GUID of its firmware file, as it lies in memory */
    UINT8 sha256[32];   /**< of the `bytes` bytes of the file's image */
} StockImagePin;

/** What the PE32+ header of an image says. All offsets are relative to the
 * image; none is trusted until the hash has matched, but all are in bounds. */
typedef struct {
    UINT32 bytes, entry;
    UINT32 headers;             /* SizeOfHeaders */
    UINT32 image_base;          /* where the ImageBase field lies */
    UINT32 reloc, reloc_end;    /* the base relocation directory */
    UINT32 exec, exec_end;      /* the pages that hold code */
    UINT32 data, data_end;      /* the bytes of the writable section; both 0: there is none */
} StockImageShape;

static UINT32 stock_image_u32(const UINT8 *p) { return *(const UINT32 *)p; }

/** Read the header of the image at `m`.
 * @param room bytes readable at `m`, at least one page.
 * @return FALSE for anything but an AMD64 PE32+ image whose sections and
 *         relocation directory lie behind the headers and inside SizeOfImage
 *         <= room, whose code is one run of pages that holds the entry point,
 *         and which has at most one writable section, without code in it. */
static BOOLEAN stock_image_shape(const UINT8 *m, UINT64 room, StockImageShape *s)
{
    if (m[0]!='M' || m[1]!='Z') return FALSE;
    const UINT32 pe=stock_image_u32(m+0x3c);
    if (pe>0x1000-(24+240)) return FALSE;
    const UINT8 *file=m+pe+4, *opt=m+pe+24, *section=opt+240;
    const UINT32 sections=*(const UINT16 *)(file+2);
    if (stock_image_u32(m+pe)!=0x4550 || *(const UINT16 *)file!=0x8664 || *(const UINT16 *)(file+16)!=240 ||
        *(const UINT16 *)opt!=0x20b || stock_image_u32(opt+108)<6) return FALSE;
    s->bytes=stock_image_u32(opt+56); s->entry=stock_image_u32(opt+16); s->headers=stock_image_u32(opt+60);
    s->image_base=pe+24+24; s->reloc=stock_image_u32(opt+152);
    const UINT32 table=stock_image_u32(opt+156);
    if (pe+24+240+40*sections>s->headers || s->bytes>room ||
        s->reloc<s->headers || table>s->bytes || s->reloc>s->bytes-table) return FALSE;
    s->reloc_end=s->reloc+table; s->exec=s->exec_end=s->data=s->data_end=0;
    BOOLEAN entered=FALSE;
    for (UINT32 i=0;i<sections;++i,section+=40) {
        const UINT32 size=stock_image_u32(section+8), at=stock_image_u32(section+12), flags=stock_image_u32(section+36);
        if (at<s->headers || size>s->bytes || at>s->bytes-size) return FALSE;
        if (flags&0x80000000u) { /* IMAGE_SCN_MEM_WRITE */
            if ((flags&0x20000000u) || s->data_end) return FALSE;
            s->data=at; s->data_end=at+size;
        }
        if (!(flags&0x20000000u)) continue; /* IMAGE_SCN_MEM_EXECUTE */
        const UINT32 first=at&~0xfffu, end=(at+size+0xfff)&~0xfffu;
        if (!s->exec_end) s->exec=first;
        else if (first<s->exec || first>s->exec_end) return FALSE;
        if (end>s->exec_end) s->exec_end=end;
        if (s->entry>=at && s->entry-at<size) entered=TRUE;
    }
    return entered;
}

/* Position in the relocation table; `floor` is the end of the last fixup. */
typedef struct { UINT32 at, block_end, page, floor; } StockFixups;

/* The next DIR64 fixup: 1 with its offset in *fixup, 0 at the end of the table,
 * -1 for a table this file does not accept: another type, a block that does not
 * fit, or fixups that overlap, descend, or lie in the headers or from the table
 * on. */
static int stock_image_next_fixup(const UINT8 *m, const StockImageShape *s, StockFixups *f, UINT32 *fixup)
{
    for (;;) {
        if (f->at==f->block_end) {
            const UINT32 left=s->reloc_end-f->at;
            if (!left) return 0;
            if (left<8) return -1;
            const UINT32 size=stock_image_u32(m+f->at+4);
            if (size<8 || (size&3) || size>left) return -1;
            f->page=stock_image_u32(m+f->at); f->block_end=f->at+size; f->at+=8;
            continue;
        }
        const UINT32 entry=*(const UINT16 *)(m+f->at), offset=entry&0xfff;
        f->at+=2;
        if (!(entry>>12)) continue; /* IMAGE_REL_BASED_ABSOLUTE: padding */
        if (entry>>12!=10 || f->page+offset<f->floor || f->page+offset>s->reloc-8) return -1;
        *fixup=f->page+offset; f->floor=*fixup+8;
        return 1;
    }
}

/** Whether the image at `m`, loaded at guest-physical `base`, is the pinned
 * file. Hashes in blocks of 64 bytes and puts the file's value in place of
 * each relocated word on the way, so the image is neither copied nor changed.
 * @param s shape of the same image, from stock_image_shape(). */
static BOOLEAN stock_image_matches(const UINT8 *m, const StockImageShape *s, UINT64 base, const StockImagePin *pin)
{
    if (s->bytes!=pin->bytes || s->entry!=pin->entry || *(const UINT64 *)(m+s->image_base)!=base) return FALSE;
    UINT32 h[8]={0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u}, w[16];
    StockFixups f={s->reloc,s->reloc,0,s->headers};
    UINT32 word=s->image_base; /* the word to replace next */
    UINT64 value=pin->preferred;
    int more=1;
    for (UINT32 pos=0;pos<s->bytes;pos+=64) {
        for (unsigned i=0;i<16;++i) w[i]=hv_sha256_be32(m+pos+4*i);
        while (more && word<pos+64) {
            for (UINT32 i=0;i<8;++i) {
                if (word+i<pos || word+i>=pos+64) continue;
                const UINT32 at=word+i-pos, shift=24-8*(at&3);
                w[at>>2]=(w[at>>2]&~(0xffu<<shift))|((UINT32)(UINT8)(value>>(8*i))<<shift);
            }
            if (word+8>pos+64) break; /* its other bytes lie in the next block */
            more=stock_image_next_fixup(m,s,&f,&word);
            if (more<0) return FALSE;
            if (more) value=*(const UINT64 *)(m+word)-base+pin->preferred;
        }
        hv_sha256_compress(h,w);
    }
    for (unsigned i=1;i<14;++i) w[i]=0;
    w[0]=0x80000000u; w[14]=s->bytes>>29; w[15]=s->bytes<<3;
    hv_sha256_compress(h,w);
    for (unsigned i=0;i<8;++i) if (h[i]!=hv_sha256_be32(pin->sha256+4*i)) return FALSE;
    return TRUE;
}
#endif
