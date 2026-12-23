/** @file Host-only check of the guest's ACPI tables and the fw_cfg items that
 * describe its processors (firmware/stock_acpi.h, stock_pei_ports.h). No
 * guest instruction execution.
 *
 * One vCPU: every byte of the tables blob, the loader script and the file
 * directory is compared with bytes written down here, those a one-vCPU board
 * has always published. For 1..254 vCPUs a small parser walks the blob: table
 * bounds and checksums, the MADT records, the DSDT's packages, and one
 * processor device with _UID k for every record (ACPI 6.6 §5.2.12.2 p. 207,
 * §20.2 pp. 1131-1136). Everything that does not describe a processor is
 * compared with the one-vCPU bytes at every count (same_board), but for the
 * I/O APIC ID: it is the count, in the MADT and in the model's ID register.
 * cl /nologo /std:c11 /W4 /WX /TC lab\tests\stock_acpi_test.c */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* UEFI 2.11 §2.3.1 base types the board headers expect from the EFI prelude. */
typedef unsigned char BOOLEAN;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
#define FALSE 0
#define TRUE 1
#include "../../firmware/stock_pei_ports.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static void le32(uint8_t *p, uint32_t v)
{
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24);
}
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static uint8_t sum(const uint8_t *p, uint32_t len)
{
    uint8_t s=0;
    for (uint32_t i=0;i<len;++i) s=(uint8_t)(s+p[i]);
    return s;
}
static int filled(const uint8_t *p, uint32_t len, uint8_t v)
{
    for (uint32_t i=0;i<len;++i) if (p[i]!=v) return 0;
    return 1;
}

/* ---- the one-vCPU bytes ---- */
/* The 36-byte table header; the checksum byte is filled by `seal`. */
static void header(uint8_t *t, const char *signature, uint32_t len, uint8_t revision)
{
    memcpy(t,signature,4); le32(t+4,len); t[8]=revision;
    memcpy(t+10,"HVBRD ",6); memcpy(t+16,"HVQ35   ",8);
    le32(t+24,1); memcpy(t+28,"HV  ",4); le32(t+32,1);
}
static void seal(uint8_t *t, uint32_t len) { t[9]=0; t[9]=(uint8_t)(0u-sum(t,len)); }

static const uint8_t board_aml[159] = {
    0x10,0x40,0x09,0x5c,0x5f,0x53,0x42,0x5f,0x5b,0x82,0x47,0x08,
    0x50,0x43,0x49,0x30,0x08,0x5f,0x48,0x49,0x44,0x0c,0x41,0xd0,
    0x0a,0x08,0x08,0x5f,0x43,0x49,0x44,0x0c,0x41,0xd0,0x0a,0x03,
    0x08,0x5f,0x55,0x49,0x44,0x00,0x08,0x5f,0x43,0x52,0x53,0x11,
    0x4a,0x04,0x0a,0x46,0x88,0x0d,0x00,0x02,0x0c,0x00,0x00,0x00,
    0x00,0x00,0x7f,0x00,0x00,0x00,0x80,0x00,0x87,0x17,0x00,0x01,
    0x0c,0x03,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xff,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x87,0x17,
    0x00,0x00,0x0c,0x03,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x80,
    0xff,0xff,0xff,0xdf,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x60,
    0x79,0x00,0x14,0x16,0x5f,0x50,0x52,0x54,0x00,0xa4,0x12,0x0e,
    0x01,0x12,0x0b,0x04,0x0c,0xff,0xff,0x1f,0x00,0x00,0x00,0x0a,
    0x10,
    0x08,0x5c,0x5f,0x53,0x35,0x5f,0x12,0x07,0x04,0x0a,0x07,0x00, /* Name(\_S5, Package(4){7,0,0,0}) */
    0x00,0x00,
};
/* One Processor Local APIC record (UID 0, APIC ID 0, enabled), the I/O APIC
 * (ID 1, FEC00000h, GSI base 0) and the override of ISA IRQ0 to GSI 2. */
static const uint8_t madt_one[30] = {
    0,8,0,0, 1,0,0,0,
    1,12,1,0, 0x00,0x00,0xc0,0xfe, 0,0,0,0,
    2,10,0,0, 2,0,0,0, 0,0,
};
/* Generic address structures of the FADT: system I/O, bit width, port. */
static void gas(uint8_t *p, uint8_t bits, uint16_t port)
{
    p[0]=1; p[1]=bits; p[4]=(uint8_t)port; p[5]=(uint8_t)(port>>8);
}
enum { OneBlob=732, Xsdt=0, Fadt=80, Facs=328, Dsdt=392, Madt=592, Mcfg=672 };
static void expected_blob(uint8_t b[OneBlob])
{
    memset(b,0,OneBlob);
    header(b+Xsdt,"XSDT",76,1);
    le32(b+36,Fadt); le32(b+44,Facs); le32(b+52,Dsdt); le32(b+60,Madt); le32(b+68,Mcfg);
    seal(b+Xsdt,76);
    uint8_t *f=b+Fadt;
    header(f,"FACP",244,4);
    f[0x2d]=1; f[0x2e]=9;
    le32(f+0x38,0x600); le32(f+0x40,0x604); le32(f+0x4c,0x608); le32(f+0x50,0x620);
    f[0x58]=4; f[0x59]=2; f[0x5b]=4; f[0x5c]=4;
    f[0x6c]=0x32; /* the century's index; no day alarm, no month alarm */
    le32(f+0x70,0x400); gas(f+0x74,8,0xcf9); f[0x80]=6; /* reset register: supported, port, value */
    gas(f+0x94,32,0x600); gas(f+0xac,16,0x604); gas(f+0xd0,32,0x608); gas(f+0xdc,32,0x620);
    seal(f,244);
    memcpy(b+Facs,"FACS",4); le32(b+Facs+4,64); b[Facs+0x20]=2;
    header(b+Dsdt,"DSDT",195,2);
    memcpy(b+Dsdt+36,board_aml,sizeof board_aml);
    seal(b+Dsdt,195);
    header(b+Madt,"APIC",74,3);
    le32(b+Madt+36,0xfee00000u); le32(b+Madt+40,1);
    memcpy(b+Madt+44,madt_one,sizeof madt_one);
    seal(b+Madt,74);
    header(b+Mcfg,"MCFG",60,1);
    le32(b+Mcfg+44,0xe0000000u); b[Mcfg+55]=255;
    seal(b+Mcfg,60);
}
static void expected_loader(uint8_t l[768])
{
    static const uint32_t pointer[5]={52,44,36,60,68}; /* XSDT entries: DSDT, FACS, FADT, MADT, MCFG */
    memset(l,0,768);
    le32(l,1); memcpy(l+4,"etc/acpi/tables",15); le32(l+60,8); l[64]=1;
    for (unsigned k=0;k<5;++k) {
        uint8_t *e=l+(k+1)*128;
        le32(e,2); memcpy(e+4,"etc/acpi/tables",15); memcpy(e+60,"etc/acpi/tables",15);
        le32(e+116,pointer[k]); e[120]=8;
    }
}
/* File directory: big-endian count and entries of size, select, name. The
 * tables' size is the one field that follows the vCPU count. */
static void expected_dir(uint8_t d[196], uint32_t tables)
{
    memset(d,0,196);
    d[3]=3;
    d[7]=28; d[9]=0x22; memcpy(d+12,"etc/ramfb",9);
    d[68+2]=(uint8_t)(tables>>8); d[68+3]=(uint8_t)tables; d[73]=0x20; memcpy(d+76,"etc/acpi/tables",15);
    d[132+2]=3; d[137]=0x21; memcpy(d+140,"etc/table-loader",16); /* 768 = 0300h */
}

/* ---- the walk ---- */
/* AML PkgLength at p: the bytes it takes, and in *value the length it
 * encodes, which counts those bytes. 0 when it does not fit before `end`. */
static uint32_t pkg(const uint8_t *p, const uint8_t *end, uint32_t *value)
{
    if (p>=end) return 0;
    const uint32_t follow=p[0]>>6;
    if ((uint32_t)(end-p)<1+follow) return 0;
    uint32_t v=follow ? p[0]&0xfu : p[0]&0x3fu;
    for (uint32_t i=0;i<follow;++i) v|=(uint32_t)p[1+i]<<(4+8*i);
    if (v<1+follow || v>(uint32_t)(end-p)) return 0;
    *value=v;
    return 1+follow;
}
/* The DSDT's term list: Scope(\_SB) packages holding Device objects, and one
 * Name(\_S5) with a package of four integers, the first of them 7. A device
 * whose first object is _HID with a string is a processor device and must be
 * exactly _HID "ACPI0007" and an integer _UID; any other device is skipped by
 * its length. seen[u] counts the processor devices with _UID u. */
static int devices(const uint8_t *p, const uint8_t *end, unsigned seen[256], unsigned *count)
{
    static char names[256][4];
    unsigned soft_off=0;
    while (p<end) {
        uint32_t len=0, used;
        if (*p==0x08) {
            static const uint8_t body[6]={4,0x0a,7,0,0,0};
            CHECK(end-p>=14 && !memcmp(p+1,"\\_S5_",5) && p[6]==0x12);
            used=pkg(p+7,end,&len);
            CHECK(used==1 && len==used+sizeof body && !memcmp(p+7+used,body,sizeof body));
            ++soft_off; p+=7+len;
            continue;
        }
        CHECK(*p==0x10);
        used=pkg(p+1,end,&len);
        CHECK(used && len>=used+5 && !memcmp(p+1+used,"\\_SB_",5));
        const uint8_t *scope_end=p+1+len;
        for (const uint8_t *d=p+1+used+5;d<scope_end;) {
            CHECK(scope_end-d>2 && d[0]==0x5b && d[1]==0x82);
            used=pkg(d+2,scope_end,&len);
            CHECK(used && len>=used+4);
            const uint8_t *next=d+2+len, *o=d+2+used+4;
            if (next-o>=6 && o[0]==0x08 && !memcmp(o+1,"_HID",4) && o[5]==0x0d) {
                CHECK(next-o==22 && !memcmp(o+6,"ACPI0007",9));
                o+=15;
                CHECK(o[0]==0x08 && !memcmp(o+1,"_UID",4) && o[5]==0x0a);
                CHECK(*count<256);
                for (unsigned i=0;i<*count;++i) CHECK(memcmp(names[i],d+2+used,4)); /* sibling names are distinct */
                memcpy(names[*count],d+2+used,4);
                ++seen[o[6]]; ++*count;
            }
            d=next;
        }
        p=scope_end;
    }
    CHECK(soft_off==1);
    return 0;
}
/* A table header against the one-vCPU one. Two fields may differ with the
 * vCPU count, Length (offset 4, four bytes) and Checksum (offset 9); the walk
 * checks both against the table itself. */
static int same_header(const uint8_t *t, const uint8_t *one)
{
    return !memcmp(t,one,4) && t[8]==one[8] && !memcmp(t+10,one+10,36-10);
}
/* What the vCPU count must not change, in the blob `b` of `n` vCPUs with its
 * five tables at `table`, against the one-vCPU blob `one`. */
static int same_board(const uint8_t *b, const uint8_t *const table[5], unsigned n, const uint8_t *one)
{
    /* XSDT: Length is 76 at every count; Checksum differs, and so do two of
     * the five table addresses, the MADT's (offset 60) and the MCFG's (68),
     * which lie behind tables that grow. The addresses of FACP, FACS and DSDT
     * (36, 44, 52) do not move. */
    CHECK(same_header(b,one) && rd32(b+4)==rd32(one+4) && !memcmp(b+36,one+36,3*8));
    CHECK(!memcmp(table[0],one+Fadt,244)); /* FACP: nothing differs */
    CHECK(!memcmp(table[1],one+Facs,64));  /* FACS: nothing differs */
    CHECK(!memcmp(table[4],one+Mcfg,60));  /* MCFG: nothing differs, only its address */
    /* DSDT: header but Length and Checksum, then the board's own 159 AML
     * bytes; the processor devices follow them. */
    CHECK(same_header(table[2],one+Dsdt) && !memcmp(table[2]+36,one+Dsdt+36,sizeof board_aml));
    /* MADT: header but Length and Checksum, the local APIC address and flags,
     * and behind the n processor records the I/O APIC (12 bytes) and the
     * interrupt source override (10). One byte of the I/O APIC record must
     * differ: the I/O APIC ID at its offset 2, which is n, the lowest number
     * the local APIC IDs leave free. */
    CHECK(same_header(table[3],one+Madt) && !memcmp(table[3]+36,one+Madt+36,8));
    const uint8_t *io=table[3]+44+8*n, *io_one=one+Madt+44+8;
    CHECK(!memcmp(io,io_one,2) && io[2]==(uint8_t)n && !memcmp(io+3,io_one+3,12+10-3));
    return 0;
}
/* The whole blob of `n` vCPUs, `len` bytes; `one` is the one-vCPU blob. */
static int walk(const uint8_t *b, uint32_t len, unsigned n, const uint8_t *one)
{
    static const char *const signature[5]={"FACP","FACS","DSDT","APIC","MCFG"};
    const uint8_t *table[5];
    uint32_t size[5], end=76;
    CHECK(len>=76 && !memcmp(b,"XSDT",4) && rd32(b+4)==76 && !sum(b,76));
    for (unsigned i=0;i<5;++i) {
        const uint32_t at=rd32(b+36+8*i);
        CHECK(!rd32(b+40+8*i) && at>=end && !(at&7) && at<len && len-at>=8);
        table[i]=b+at; size[i]=rd32(b+at+4);
        CHECK(!memcmp(b+at,signature[i],4) && size[i]<=len-at);
        if (i!=1) CHECK(size[i]>=36 && !sum(b+at,size[i])); /* FACS has no checksum */
        end=at+size[i];
    }
    CHECK(end==len);
    unsigned records=0, io_apics=0, overrides=0;
    CHECK(size[3]==44+8*n+22);
    for (uint32_t off=44;off<size[3];) {
        const uint8_t *e=table[3]+off;
        CHECK(size[3]-off>=2 && e[1]>=2 && (uint32_t)e[1]<=size[3]-off);
        if (e[0]==0) { /* record k: UID k, APIC ID k, enabled, the boot processor first */
            CHECK(e[1]==8 && e[2]==(uint8_t)records && e[3]==(uint8_t)records && rd32(e+4)==1);
            ++records;
        } else if (e[0]==1) { CHECK(e[1]==12); ++io_apics; }
        else { CHECK(e[0]==2 && e[1]==10); ++overrides; }
        off+=e[1];
    }
    CHECK(records==n && io_apics==1 && overrides==1);
    unsigned seen[256]={0}, count=0;
    CHECK(!devices(table[2]+36,table[2]+size[2],seen,&count));
    CHECK(count==(n>1 ? n : 0u));
    for (unsigned u=0;u<256;++u) CHECK(seen[u]==(n>1 && u<n ? 1u : 0u));
    return same_board(b,table,n,one);
}

/* ---- the fw_cfg bytes ---- */
static int select_item(StockPeiPorts *b, uint16_t item)
{
    uint32_t v=item;
    return stock_pei_port(b,0x510,2,0,&v);
}
static int next_is(StockPeiPorts *b, uint8_t expected)
{
    uint32_t v=~(uint32_t)expected;
    return stock_pei_port(b,0x511,1,1,&v) && v==(uint32_t)expected;
}
static int item_is(StockPeiPorts *b, uint16_t item, const uint8_t *want, uint32_t len)
{
    if (!select_item(b,item)) return 0;
    for (uint32_t i=0;i<len;++i) if (!next_is(b,want[i])) return 0;
    return next_is(b,0) && next_is(b,0) && b->offset==len; /* past the end: zeros, the cursor stays */
}
/* The I/O APIC's ID register through the board's MMIO dispatch: register 0
 * selected at FEC0_0000h (IOREGSEL), accessed at FEC0_0010h (IOWIN), 82093AA
 * §3.1 p. 9. */
static StockXapic vapic=STOCK_XAPIC_COLD;
static int ioapic_id_reads(StockPeiPorts *b, uint32_t expected)
{
    uint32_t select=0, v=~expected;
    return stock_pei_mmio(b,&vapic,0xfec00000u,4,0,&select) &&
           stock_pei_mmio(b,&vapic,0xfec00010u,4,1,&v) && v==expected;
}
static int ioapic_id_write(StockPeiPorts *b, uint32_t v)
{
    uint32_t select=0;
    return stock_pei_mmio(b,&vapic,0xfec00000u,4,0,&select) && stock_pei_mmio(b,&vapic,0xfec00010u,4,0,&v);
}
/* Select, write and read the other registers: version, arbitration and one
 * redirection word. None of this is an access to the ID register. */
static int other_registers_used(StockPeiPorts *b)
{
    static const uint32_t reg[3]={1,2,0x10};
    for (unsigned i=0;i<3;++i) {
        uint32_t select=reg[i], v=0x5a5a5a5au;
        if (!stock_pei_mmio(b,&vapic,0xfec00000u,4,0,&select) || !stock_pei_mmio(b,&vapic,0xfec00010u,4,0,&v) ||
            !stock_pei_mmio(b,&vapic,0xfec00010u,4,1,&v)) return 0;
    }
    return 1;
}
/* The three file items have no bytes. */
static int no_files(StockPeiPorts *b)
{
    static const uint16_t item[3]={0x19,0x20,0x21};
    for (unsigned i=0;i<3;++i) if (!item_is(b,item[i],0,0)) return 0;
    return 1;
}

int main(void)
{
    static uint8_t want_blob[OneBlob], want_loader[768], want_dir[196];
    static uint8_t buf[16384];
    Q35LowRam ram={0};
    CHECK(q35_low_ram_bind(&ram,0x200000,Q35_LOW_DRAM_BYTES));
    StockPeiPorts board=STOCK_PEI_COLD(&ram);

    /* Nothing is published before the build, and no read builds anything.
     * Item 5 is the board's count, 1 on a cold board. */
    CHECK(board.vcpus==1);
    CHECK(ioapic_id_reads(&board,0x01000000u));
    CHECK(no_files(&board) && no_files(&board));
    { static const uint8_t one[2]={1,0}; CHECK(item_is(&board,5,one,2)); }
    CHECK(!stock_acpi_blob_len && !stock_acpi_loader_len && !stock_acpi_dir_len);

    /* One vCPU, also after the largest build: nothing of that stays. */
    expected_blob(want_blob); expected_loader(want_loader); expected_dir(want_dir,OneBlob);
    CHECK(!stock_acpi_build(254) && !stock_acpi_build(1));
    CHECK(item_is(&board,0x20,want_blob,OneBlob));
    CHECK(item_is(&board,0x21,want_loader,768));
    CHECK(item_is(&board,0x19,want_dir,196));
    CHECK(!walk(want_blob,OneBlob,1,want_blob));

    /* Sizes: MADT 8 bytes and, from two vCPUs on, a 29-byte device per vCPU
     * behind a 5-byte scope name and its opcode and length. */
    static const struct { unsigned n; uint32_t len; } sized[]={
        {1,732},{2,804},{3,844},{4,876},{8,1028},{9,1060},{254,10132}};
    for (unsigned i=0;i<sizeof(sized)/sizeof(sized[0]);++i) {
        const unsigned n=sized[i].n;
        const uint32_t len=sized[i].len;
        uint32_t got=0;
        memset(buf,0xa5,sizeof buf);
        CHECK(!stock_acpi_tables(buf,len,n,&got) && got==len);
        CHECK(filled(buf+len,(uint32_t)sizeof buf-len,0xa5));
        CHECK(!walk(buf,len,n,want_blob));
        /* One byte less room: the named refusal, and nothing is written. */
        got=77; memset(buf,0xa5,sizeof buf);
        const char *stop=stock_acpi_tables(buf,len-1,n,&got);
        CHECK(stop && !strcmp(stop,"ACPI BLOB CAPACITY") && got==77 && filled(buf,(uint32_t)sizeof buf,0xa5));
    }

    /* Every count of a board, through the published files; the array is as
     * large as the largest of them and no larger. */
    for (unsigned n=1;n<=254;++n) {
        CHECK(!stock_acpi_build(n));
        CHECK(stock_acpi_blob_len<=sizeof stock_acpi_blob && !walk(stock_acpi_blob,stock_acpi_blob_len,n,want_blob));
        expected_dir(want_dir,stock_acpi_blob_len);
        CHECK(item_is(&board,0x19,want_dir,196) && item_is(&board,0x21,want_loader,768));
        board.vcpus=(uint16_t)n;
        uint8_t count[2]={0,0};
        count[0]=(uint8_t)n;
        CHECK(item_is(&board,5,count,2));
        /* The register and the MADT name the same ID, the count. */
        const uint8_t madt_id=stock_acpi_blob[rd32(stock_acpi_blob+60)+44+8*n+2];
        CHECK(madt_id==(uint8_t)n && ioapic_id_reads(&board,(uint32_t)madt_id<<24));
    }
    CHECK(stock_acpi_blob_len==10132 && sizeof stock_acpi_blob==10132);

    /* The ID register before any write, and what a write leaves in it, on a
     * board that was never written: 0 as the first write, another ID, the
     * default itself and 0 again each read back as written. */
    static const struct { unsigned n; uint32_t id; } cold_id[]={
        {1,0x01000000u},{2,0x02000000u},{15,0x0f000000u},{16,0x10000000u},{254,0xfe000000u}};
    for (unsigned i=0;i<sizeof(cold_id)/sizeof(cold_id[0]);++i) {
        StockPeiPorts fresh=STOCK_PEI_COLD(&ram);
        fresh.vcpus=(uint16_t)cold_id[i].n;
        CHECK(ioapic_id_reads(&fresh,cold_id[i].id));
        CHECK(other_registers_used(&fresh) && ioapic_id_reads(&fresh,cold_id[i].id));
        CHECK(ioapic_id_write(&fresh,0) && ioapic_id_reads(&fresh,0));
        CHECK(ioapic_id_write(&fresh,0x0a000000u) && ioapic_id_reads(&fresh,0x0a000000u));
        CHECK(ioapic_id_write(&fresh,cold_id[i].id) && ioapic_id_reads(&fresh,cold_id[i].id));
        CHECK(ioapic_id_write(&fresh,0) && ioapic_id_reads(&fresh,0));
        /* Reserved bits are kept too (stock_ioapic.h), and the other registers
         * leave a written ID alone. */
        CHECK(ioapic_id_write(&fresh,0xffffffffu) && other_registers_used(&fresh) &&
              ioapic_id_reads(&fresh,0xffffffffu));
    }

    /* A count outside 1..254 is refused, writes nothing and leaves no file of
     * an earlier build. 255 is the first too many: its I/O APIC would be FFh. */
    static const unsigned bad[]={0,255,256,0xffffffffu};
    for (unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
        uint32_t got=77;
        memset(buf,0xa5,sizeof buf);
        const char *refused=stock_acpi_tables(buf,(uint32_t)sizeof buf,bad[i],&got);
        CHECK(refused && !strcmp(refused,"ACPI VCPU COUNT") && got==77 && filled(buf,(uint32_t)sizeof buf,0xa5));
        CHECK(!stock_acpi_build(2));
        const char *stop=stock_acpi_build(bad[i]);
        CHECK(stop && !strcmp(stop,"ACPI VCPU COUNT"));
        CHECK(!stock_acpi_blob_len && !stock_acpi_loader_len && !stock_acpi_dir_len && no_files(&board));
    }
    puts("stock ACPI: PASS (one vCPU byte for byte; 1..254 vCPUs: checksums, MADT records, a DSDT device per vCPU, I/O APIC ID in MADT and register; capacity and count refused)");
    return 0;
}
