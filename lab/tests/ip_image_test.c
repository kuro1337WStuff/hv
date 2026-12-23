/* Host test of firmware/ip_image.h: the headers of a loaded image, the rights of
 * its pages, and the copy with its relocations. The image is made here, byte by
 * byte, with addresses that are not where it lies in this process: a copy that
 * used a pointer in place of `base` or `at` is caught.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_image_test.c */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../../firmware/ip_image.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

enum {
    Page=0x1000, Bytes=6*Page,
    Text=Page, Data=2*Page, Rdata=4*Page, Reloc=5*Page, RelocBytes=36,
    Nt=0x80, Opt=Nt+24, OptBytes=0xf0, Sections=Opt+OptBytes, SectionCount=4
};
#define BASE UINT64_C(0x7e123000)

static uint8_t from[Bytes+Page], kept[Bytes+Page], to[Bytes+Page];

static void put16(uint32_t at, uint32_t v) { from[at]=(uint8_t)v; from[at+1]=(uint8_t)(v>>8); }
static void put32(uint32_t at, uint32_t v) { put16(at,v); put16(at+2,v>>16); }
static void put64(uint32_t at, uint64_t v) { put32(at,(uint32_t)v); put32(at+4,(uint32_t)(v>>32)); }
static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v,p,8); return v; }

/* Offset of a place that holds an address, and the offset it points to. The
 * second crosses a page, the third is not aligned, the fourth is the end of the
 * image and the fifth its first byte. */
static const struct { uint32_t place, target; } address[]={
    {Text+0x10,Data+0x20}, {Text+0xffc,Data+0x40}, {Data+0x123,Text+0x40},
    {Data+Page+8,Bytes}, {Data+Page+16,0}
};
enum { Addresses=sizeof address/sizeof address[0] };

static void section(unsigned n, uint32_t at, uint32_t bytes, uint32_t kind)
{
    put32(Sections+40*n+8,bytes); put32(Sections+40*n+12,at); put32(Sections+40*n+36,kind);
}

static void make(void)
{
    memset(from,0,sizeof from);
    for (uint32_t i=Page;i<Bytes;++i) from[i]=(uint8_t)(i*7+(i>>8)+3);
    from[0]='M'; from[1]='Z'; put32(0x3c,Nt);
    from[Nt]='P'; from[Nt+1]='E';
    put16(Nt+4,0x8664); put16(Nt+6,SectionCount); put16(Nt+20,OptBytes);
    put16(Opt,0x20b); put32(Opt+56,Bytes); put32(Opt+108,16);
    put32(Opt+112+40,Reloc); put32(Opt+112+44,RelocBytes);
    section(0,Text,0x300,0x60000020);
    section(1,Data,0x1800,0xc0000040);
    section(2,Rdata,0x10,0x40000040);
    section(3,Reloc,RelocBytes,0x42000040);
    put32(Reloc,Text); put32(Reloc+4,12); put16(Reloc+8,0xa010); put16(Reloc+10,0xaffc);
    put32(Reloc+12,Data); put32(Reloc+16,12); put16(Reloc+20,0xa123); put16(Reloc+22,0);
    put32(Reloc+24,Data+Page); put32(Reloc+28,12); put16(Reloc+32,0xa008); put16(Reloc+34,0xa010);
    for (unsigned i=0;i<Addresses;++i) put64(address[i].place,BASE+address[i].target);
}

static int is(const char *got, const char *want) { return got && !strcmp(got,want); }

static int check_copy(uint64_t at)
{
    IpImage im;
    make();
    memcpy(kept,from,sizeof from);
    memset(to,0xcc,sizeof to);
    CHECK(!ip_image_parse(from,Bytes,&im));
    CHECK(im.bytes==Bytes && im.reloc==Reloc && im.reloc_bytes==RelocBytes);
    CHECK(im.sections==Sections && im.section_count==SectionCount);
    CHECK(!ip_image_copy(to,from,&im,BASE,at));
    CHECK(!memcmp(from,kept,sizeof from));
    for (uint32_t i=Bytes;i<sizeof to;++i) CHECK(to[i]==0xcc);
    for (unsigned i=0;i<Addresses;++i) {
        CHECK(get64(to+address[i].place)==at+address[i].target);
        put64(address[i].place,at+address[i].target); /* the only bytes that may differ */
    }
    CHECK(!memcmp(to,from,Bytes));
    return 0;
}

static int check_rights(void)
{
    IpImage im;
    make();
    CHECK(!ip_image_parse(from,Bytes,&im));
    CHECK(ip_image_rights(from,&im,0)==IpMapRead);
    CHECK(ip_image_rights(from,&im,Text)==IpMapExec);
    CHECK(ip_image_rights(from,&im,Data)==IpMapWrite);
    CHECK(ip_image_rights(from,&im,Data+Page)==IpMapWrite);
    CHECK(ip_image_rights(from,&im,Rdata)==IpMapRead);
    CHECK(ip_image_rights(from,&im,Reloc)==IpMapRead);
    section(1,Data,0x1000,0xc0000040); /* its second page is then no section's */
    CHECK(ip_image_rights(from,&im,Data)==IpMapWrite);
    CHECK(ip_image_rights(from,&im,Data+Page)==IpMapRead);
    return 0;
}

/* One damaged field each, `width` bytes at `at`, and the refusal. */
typedef struct { int line; uint32_t at; unsigned width; uint64_t value; const char *name; } Damage;
static void damage(const Damage *d)
{
    make();
    if (d->width==2) put16(d->at,(uint32_t)d->value);
    else if (d->width==4) put32(d->at,(uint32_t)d->value);
    else put64(d->at,d->value);
}

static int check_parse_refusals(void)
{
    static const char header[]="IMAGE HEADER", reloc[]="IMAGE RELOCATIONS", sect[]="IMAGE SECTION";
    static const Damage bad[]={
        {__LINE__,0,2,0x5a4c,header},
        {__LINE__,0x3c,4,Bytes,header},
        {__LINE__,0x3c,4,0xfffffff0u,header},
        {__LINE__,Nt,4,0x00014550,header},
        {__LINE__,Nt+4,2,0x014c,header},
        {__LINE__,Opt,2,0x010b,header},
        {__LINE__,Opt+56,4,0,header},
        {__LINE__,Opt+56,4,Bytes-0x200,header},
        {__LINE__,Opt+56,4,Bytes+Page,header},
        {__LINE__,Nt+20,2,0x90,reloc},
        {__LINE__,Opt+108,4,5,reloc},
        {__LINE__,Opt+112+40,4,0,reloc},
        {__LINE__,Opt+112+40,4,Bytes,reloc},
        {__LINE__,Opt+112+44,4,0,reloc},
        {__LINE__,Opt+112+44,4,Page+1,reloc},
        {__LINE__,Nt+6,2,0,sect},
        {__LINE__,Nt+6,2,0xffff,sect},
        {__LINE__,Sections+12,4,0,sect},
        {__LINE__,Sections+12,4,Text+0x200,sect},
        {__LINE__,Sections+12,4,Bytes,sect},
        {__LINE__,Sections+40+8,4,4*Page+1,sect},
        {__LINE__,Sections+36,4,0xe0000020u,sect},
    };
    IpImage im;
    for (unsigned i=0;i<sizeof bad/sizeof bad[0];++i) {
        damage(&bad[i]);
        memset(&im,0x5a,sizeof im);
        const IpImage before=im;
        const char *got=ip_image_parse(from,Bytes,&im);
        if (!is(got,bad[i].name) || memcmp(&im,&before,sizeof im)) {
            fprintf(stderr,"line %d: %s\n",bad[i].line,got?got:"accepted");
            return 1;
        }
    }
    make();
    CHECK(is(ip_image_parse(0,Bytes,&im),header));
    CHECK(is(ip_image_parse(from,0x3f,&im),header));
    CHECK(is(ip_image_parse(from,Bytes-1,&im),header));
    return 0;
}

static int check_copy_refusals(void)
{
    static const char block[]="RELOCATION BLOCK", kind[]="RELOCATION KIND", place[]="RELOCATION PLACE",
                      value[]="RELOCATION VALUE";
    static const Damage bad[]={
        {__LINE__,Reloc+4,4,4,block},
        {__LINE__,Reloc+4,4,11,block},
        {__LINE__,Reloc+28,4,14,block},
        {__LINE__,Opt+112+44,4,RelocBytes+4,block},
        {__LINE__,Reloc+8,2,0x3010,kind},
        {__LINE__,Reloc+24,4,Bytes,place},
        {__LINE__,Reloc+24,4,0xfffff000u,place},
        {__LINE__,Text+0x10,8,BASE-1,value},
        {__LINE__,Text+0x10,8,BASE+Bytes+1,value},
        {__LINE__,Data+Page+16,8,0,value},
    };
    IpImage im;
    for (unsigned i=0;i<sizeof bad/sizeof bad[0];++i) {
        damage(&bad[i]);
        memset(to,0xcc,sizeof to);
        CHECK(!ip_image_parse(from,Bytes,&im));
        const char *got=ip_image_copy(to,from,&im,BASE,0x00400000);
        if (!is(got,bad[i].name)) { fprintf(stderr,"line %d: %s\n",bad[i].line,got?got:"accepted"); return 1; }
        for (uint32_t b=Bytes;b<sizeof to;++b) CHECK(to[b]==0xcc);
    }
    /* A block size that is odd or too short, in a table whose rest would still parse. */
    make(); put32(Opt+112+44,RelocBytes+1); put32(Reloc+28,13); put16(Reloc+36,0);
    CHECK(!ip_image_parse(from,Bytes,&im) && is(ip_image_copy(to,from,&im,BASE,0x00400000),block));
    make(); put32(Reloc+28,4); put32(Reloc+32,8);
    CHECK(!ip_image_parse(from,Bytes,&im) && is(ip_image_copy(to,from,&im,BASE,0x00400000),block));
    /* The last place that fits, and the first that does not. */
    make(); put32(Reloc+24,Reloc); put16(Reloc+32,0xaff8); put16(Reloc+34,0); put64(Bytes-8,BASE);
    CHECK(!ip_image_parse(from,Bytes,&im) && !ip_image_copy(to,from,&im,BASE,0x00400000));
    CHECK(get64(to+Bytes-8)==0x00400000);
    put16(Reloc+32,0xaff9);
    CHECK(is(ip_image_copy(to,from,&im,BASE,0x00400000),place));
    return 0;
}

int main(void)
{
    if (check_copy(UINT64_C(0x00400000)) || check_copy(UINT64_C(0x987654000)) || check_copy(BASE)) return 1;
    if (check_rights() || check_parse_refusals() || check_copy_refusals()) return 1;
    puts("ip_image: copy, relocation, rights and refusals passed");
    return 0;
}
