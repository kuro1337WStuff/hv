/* Host only. From the repository root (VS x64 developer prompt):
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\amd_vi_ivrs_test.c /Fobuild\amd_vi_ivrs_test.obj /Febuild\amd_vi_ivrs_test.exe && build\amd_vi_ivrs_test.exe
 *
 * Every table here is synthetic and built byte by byte from the offsets in
 * AMD IOMMU specification 48882 rev 3.11 chapter 5.2, independently of the
 * parser's field readers. No firmware dump is used.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/amd_vi_ivrs.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(EXIT_FAILURE); \
} } while (0)

typedef struct { uint8_t b[2048]; size_t n; } Tab;

static void p8(Tab *t, unsigned v) { CHECK(t->n < sizeof(t->b)); t->b[t->n++] = (uint8_t)v; }
static void p16(Tab *t, unsigned v) { p8(t, v & 0xff); p8(t, v >> 8); }
static void p32(Tab *t, uint32_t v) { p16(t, v & 0xffff); p16(t, v >> 16); }
static void p64(Tab *t, uint64_t v) { p32(t, (uint32_t)v); p32(t, (uint32_t)(v >> 32)); }

/* Table 85/86: 48-byte header; Length and Check are patched by seal(). */
static void header(Tab *t, unsigned revision, uint32_t ivinfo)
{
    memset(t, 0, sizeof(*t));
    memcpy(t->b, "IVRS", 4);
    t->b[8] = (uint8_t)revision;
    memcpy(t->b + 10, "HVTEST", 6);
    memcpy(t->b + 16, "SYNTHIVR", 8);
    t->n = 36;
    p32(t, ivinfo);
    p64(t, 0);
}

/* Tables 90/95/99. Returns the block offset for end_block(). */
static size_t ivhd(Tab *t, unsigned type, unsigned flags, unsigned device_id, uint64_t base, unsigned segment)
{
    const size_t at = t->n;
    p8(t, type); p8(t, flags); p16(t, 0); p16(t, device_id); p16(t, 0x40);
    p64(t, base);
    p16(t, segment); p16(t, 0x0b00); p32(t, 0);
    if (type != 0x10) { p64(t, UINT64_C(0x00000000d2000400)); p64(t, UINT64_C(0x800)); }
    return at;
}

static void end_block(Tab *t, size_t at)
{
    const size_t len = t->n - at;
    t->b[at + 2] = (uint8_t)len;
    t->b[at + 3] = (uint8_t)(len >> 8);
}

static void e4(Tab *t, unsigned type, unsigned device_id, unsigned dte) { p8(t, type); p16(t, device_id); p8(t, dte); }
static void alias(Tab *t, unsigned type, unsigned device_id, unsigned dte, unsigned source)
{
    e4(t, type, device_id, dte); p8(t, 0); p16(t, source); p8(t, 0);
}
static void ext(Tab *t, unsigned type, unsigned device_id, unsigned dte, uint32_t setting)
{
    e4(t, type, device_id, dte); p32(t, setting);
}
static void special(Tab *t, unsigned dte, unsigned handle, unsigned source, unsigned variety)
{
    e4(t, 0x48, 0, dte); p8(t, handle); p16(t, source); p8(t, variety);
}

/* Table 111/112. */
static void ivmd(Tab *t, unsigned type, unsigned flags, unsigned device_id, unsigned aux, unsigned segment,
                 uint64_t start, uint64_t length)
{
    p8(t, type); p8(t, flags); p16(t, 32); p16(t, device_id); p16(t, aux);
    p16(t, segment); p16(t, 0); p32(t, 0);
    p64(t, start); p64(t, length);
}

static void seal(Tab *t)
{
    uint8_t sum = 0;
    t->b[4] = (uint8_t)t->n; t->b[5] = (uint8_t)(t->n >> 8); t->b[6] = 0; t->b[7] = 0;
    t->b[9] = 0;
    for (size_t i = 0; i < t->n; ++i) sum = (uint8_t)(sum + t->b[i]);
    t->b[9] = (uint8_t)(0u - sum);
}

/* A refusal leaves nothing but the reason and its offset: compare the whole
 * object, padding included, against that expectation. */
static void refused_at(const Tab *t, size_t available, AmdViIvrsStatus why, const char *name, long offset)
{
    static AmdViIvrs out, want;
    memset(&out, 0xa5, sizeof(out));
    CHECK(amd_vi_ivrs_parse(t->b, available, &out) == why);
    CHECK(strcmp(amd_vi_ivrs_status_name(why), name) == 0);
    if (offset >= 0) CHECK(out.error_offset == (uint32_t)offset);
    memset(&want, 0, sizeof(want));
    want.status = why;
    want.error_offset = out.error_offset;
    CHECK(memcmp(&out, &want, sizeof(out)) == 0);
    {
        AmdViDeviceScope found;
        CHECK(amd_vi_ivrs_find_device(&out, 0, 0x0400, &found) == AMD_VI_LOOKUP_INVALID);
    }
}
#define REFUSED(t, why) refused_at((t), (t)->n, AMD_VI_IVRS_##why, #why, -1)
#define REFUSED_AT(t, why, off) refused_at((t), (t)->n, AMD_VI_IVRS_##why, #why, (long)(off))

enum { EFR = 1 };                              /* IVinfo[EFRSup] */
static const uint32_t IVINFO = 0x00203001;     /* VAsize 40h, PAsize 30h, EFRSup */
static const uint64_t BASE = UINT64_C(0xfd200000);

/* Smallest accepted table: revision 1, one type 10h IVHD, one range that
 * covers every DeviceID (5.2.2.1: "as little as a single range"). */
static void minimal(Tab *t)
{
    size_t at;
    header(t, 1, 0);
    at = ivhd(t, 0x10, 0x20, 0x0002, BASE, 0);
    e4(t, 3, 0x0000, 0);
    e4(t, 4, 0xffff, 0);
    end_block(t, at);
    seal(t);
}

static void valid_minimal(void)
{
    static AmdViIvrs d;
    AmdViDeviceScope f;
    Tab t;
    minimal(&t);
    CHECK(t.n == 48 + 24 + 8);
    CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
    CHECK(d.status == AMD_VI_IVRS_OK && d.error_offset == 0 && d.revision == 1 && d.ivinfo == 0);
    CHECK(d.iommu_count == 1 && d.scope_count == 1 && d.unity_count == 0);
    CHECK(d.superseded_blocks == 0 && d.scope_overlaps == 0 && d.pad_entries == 0);
    CHECK(d.iommus[0].ivhd_type == 0x10 && d.iommus[0].flags == 0x20 && !d.iommus[0].efr_valid);
    CHECK(d.iommus[0].device_id == 2 && d.iommus[0].capability_offset == 0x40);
    CHECK(d.iommus[0].mmio_base == BASE && d.iommus[0].pci_segment == 0 && d.iommus[0].info == 0x0b00);
    CHECK(d.iommus[0].first_scope == 0 && d.iommus[0].scope_count == 1);
    CHECK(d.scopes[0].kind == AMD_VI_SCOPE_RANGE && d.scopes[0].first == 0 && d.scopes[0].last == 0xffff);
    CHECK(d.scopes[0].table_offset == 72);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0400, &f) == AMD_VI_LOOKUP_FOUND);
    CHECK(f.iommu == 0 && f.scope == 0 && f.source_id == 0x0400 && f.dte_setting == 0 && f.ext_setting == 0);
    CHECK(amd_vi_ivrs_find_device(&d, 1, 0x0400, &f) == AMD_VI_LOOKUP_NOT_COVERED);
    /* A larger mapping than the table is fine; a smaller one is not. */
    CHECK(amd_vi_ivrs_parse(t.b, sizeof(t.b), &d) == AMD_VI_IVRS_OK);
    refused_at(&t, t.n - 1, AMD_VI_IVRS_BAD_LENGTH, "BAD_LENGTH", 4);
    refused_at(&t, 47, AMD_VI_IVRS_TOO_SHORT, "TOO_SHORT", 0);
    CHECK(amd_vi_ivrs_parse(NULL, t.n, &d) == AMD_VI_IVRS_NULL_ARGUMENT && d.iommu_count == 0);
    CHECK(amd_vi_ivrs_parse(t.b, t.n, NULL) == AMD_VI_IVRS_NULL_ARGUMENT);
}

/* Synthetic revision-2 table: duplicate type 10h and 11h descriptions
 * of one IOMMU, a plain range up to @p plain_last and an alias range
 * FF00h-FFFFh. */
static void dev_entries(Tab *t, unsigned plain_last)
{
    e4(t, 3, 0x0003, 0);
    e4(t, 4, plain_last, 0);
    alias(t, 0x43, 0xff00, 0, 0x00a5);
    e4(t, 4, 0xffff, 0);
    special(t, 0xd7, 0x20, 0x00a0, 1);
    special(t, 0x00, 0x21, 0x0001, 1);
    special(t, 0x00, 0x00, 0x00a0, 2);
}

static void duplicate_ivhd_shape(void)
{
    static AmdViIvrs d;
    AmdViDeviceScope f;
    Tab t;
    size_t at;
    /* The plain range runs into the alias range: Table 107 forbids a type
     * 3 entry that includes peripherals an alias entry names. Refused at
     * the alias entry of the block that is kept (48 + 68 + 40 + 8). The
     * same shape with the plain range ending below the alias range is
     * accepted. */
    header(&t, 2, IVINFO);
    at = ivhd(&t, 0x10, 0xb0, 0x0002, BASE, 0); dev_entries(&t, 0xfffe); end_block(&t, at);
    at = ivhd(&t, 0x11, 0x30, 0x0002, BASE, 0); dev_entries(&t, 0xfffe); end_block(&t, at);
    seal(&t);
    CHECK(t.n == 200);
    REFUSED_AT(&t, ALIAS_OVERLAP, 164);
    header(&t, 2, IVINFO);
    at = ivhd(&t, 0x10, 0xb0, 0x0002, BASE, 0); dev_entries(&t, 0xfeff); end_block(&t, at);
    at = ivhd(&t, 0x11, 0x30, 0x0002, BASE, 0); dev_entries(&t, 0xfeff); end_block(&t, at);
    seal(&t);
    CHECK(t.n == 200);
    CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
    CHECK(d.revision == 2 && d.ivinfo == IVINFO);
    CHECK(amd_vi_ivinfo_pa_bits(d.ivinfo) == 48 && amd_vi_ivinfo_va_bits(d.ivinfo) == 64);
    /* One unit, described by the type 11h block; the 10h block is counted. */
    CHECK(d.iommu_count == 1 && d.superseded_blocks == 1 && d.unity_count == 0);
    CHECK(d.iommus[0].ivhd_type == 0x11 && d.iommus[0].flags == 0x30 && d.iommus[0].efr_valid);
    CHECK(d.iommus[0].efr == UINT64_C(0xd2000400) && d.iommus[0].efr2 == 0x800);
    CHECK(d.scope_count == 5 && d.iommus[0].scope_count == 5 && d.scope_overlaps == 0);
    CHECK(d.scopes[0].kind == AMD_VI_SCOPE_RANGE && d.scopes[0].first == 3 && d.scopes[0].last == 0xfeff);
    CHECK(d.scopes[1].kind == AMD_VI_SCOPE_ALIAS_RANGE && d.scopes[1].first == 0xff00 &&
          d.scopes[1].last == 0xffff && d.scopes[1].source_id == 0x00a5);
    CHECK(d.scopes[2].kind == AMD_VI_SCOPE_SPECIAL && d.scopes[2].variety == AMD_VI_SPECIAL_IOAPIC &&
          d.scopes[2].handle == 0x20 && d.scopes[2].source_id == 0x00a0 && d.scopes[2].dte_setting == 0xd7);
    CHECK(d.scopes[4].variety == AMD_VI_SPECIAL_HPET && d.scopes[4].source_id == 0x00a0);
    CHECK(d.scopes[0].table_offset == 48 + 44 + 24 + 40);
    /* 04:00.0 is inside the plain range and uses its own DeviceID. */
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0400, &f) == AMD_VI_LOOKUP_FOUND);
    CHECK(f.iommu == 0 && f.scope == 0 && f.source_id == 0x0400);
    /* The last DeviceID of the plain range, and the alias range. */
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0xfeff, &f) == AMD_VI_LOOKUP_FOUND && f.scope == 0 && f.source_id == 0xfeff);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0xff00, &f) == AMD_VI_LOOKUP_FOUND && f.scope == 1 && f.source_id == 0x00a5);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0xff10, &f) == AMD_VI_LOOKUP_FOUND);
    CHECK(f.scope == 1 && f.source_id == 0x00a5);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0xffff, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x00a5);
    /* The IOMMU function itself and 0000h-0002h are outside every scope;
     * a special device's source is not a bus member. */
    f.source_id = 0x5a5a;
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0002, &f) == AMD_VI_LOOKUP_NOT_COVERED && f.source_id == 0x5a5a);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0001, &f) == AMD_VI_LOOKUP_NOT_COVERED);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0400, NULL) == AMD_VI_LOOKUP_INVALID);
    CHECK(amd_vi_ivrs_find_device(NULL, 0, 0x0400, &f) == AMD_VI_LOOKUP_INVALID);
}

/* Every entry and block kind once, two units, three IVMD types. */
static void every_kind(void)
{
    static AmdViIvrs d;
    AmdViDeviceScope f;
    Tab t;
    size_t at, hid;
    header(&t, 2, IVINFO | 2);
    at = ivhd(&t, 0x40, 0x20, 0x0002, BASE, 0);
    e4(&t, 2, 0x0008, 0x01);
    e4(&t, 0, 0, 0);
    alias(&t, 0x42, 0x0110, 0x02, 0x0008);
    ext(&t, 0x46, 0x0120, 0x04, UINT32_C(0x80000001));
    ext(&t, 0x47, 0x0200, 0x08, 0); e4(&t, 4, 0x02ff, 0);
    hid = t.n;
    e4(&t, 0xf0, 0x00a8, 0x40);
    p64(&t, UINT64_C(0x0000303130304d41)); p64(&t, 0); p8(&t, 2); p8(&t, 9);
    for (const char *s = "\\_SB.FUR0"; *s; ++s) p8(&t, (unsigned)*s);
    end_block(&t, at);
    ivmd(&t, 0x21, 0x07, 0x0120, 0, 0, UINT64_C(0x7a000123), UINT64_C(0x2000));
    ivmd(&t, 0x22, 0x08, 0x0200, 0x02ff, 0, UINT64_C(0x7b000000), UINT64_C(0x1000));
    at = ivhd(&t, 0x11, 0x20, 0x0002, UINT64_C(0xfd300000), 1);
    e4(&t, 1, 0x1234, 0x30);
    end_block(&t, at);
    ivmd(&t, 0x20, 0x00, 0xffff, 0xffff, 0xffff, UINT64_C(0xfed80000), UINT64_C(0x80000));
    seal(&t);

    CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
    CHECK(d.iommu_count == 2 && d.scope_count == 6 && d.unity_count == 3);
    CHECK(d.pad_entries == 1 && d.scope_overlaps == 0 && d.superseded_blocks == 0);
    CHECK(d.iommus[0].ivhd_type == 0x40 && d.iommus[0].scope_count == 5);
    CHECK(d.iommus[1].pci_segment == 1 && d.iommus[1].first_scope == 5 && d.iommus[1].scope_count == 1);
    CHECK(d.iommus[1].mmio_base == UINT64_C(0xfd300000));
    CHECK(d.scopes[0].kind == AMD_VI_SCOPE_SELECT && d.scopes[0].first == 8 && d.scopes[0].last == 8 &&
          d.scopes[0].dte_setting == 0x01);
    CHECK(d.scopes[1].kind == AMD_VI_SCOPE_ALIAS_SELECT && d.scopes[1].source_id == 0x0008);
    CHECK(d.scopes[2].kind == AMD_VI_SCOPE_EXT_SELECT && d.scopes[2].ext_setting == UINT32_C(0x80000001));
    CHECK(d.scopes[3].kind == AMD_VI_SCOPE_EXT_RANGE && d.scopes[3].first == 0x0200 && d.scopes[3].last == 0x02ff);
    CHECK(d.scopes[4].kind == AMD_VI_SCOPE_ACPI_HID && d.scopes[4].source_id == 0x00a8 &&
          d.scopes[4].variety == 2 && d.scopes[4].uid_length == 9 && d.scopes[4].table_offset == hid);
    CHECK(memcmp(t.b + d.scopes[4].table_offset + 22, "\\_SB.FUR0", 9) == 0);
    CHECK(d.scopes[5].kind == AMD_VI_SCOPE_ALL && d.scopes[5].first == 0 && d.scopes[5].last == 0xffff &&
          d.scopes[5].iommu == 1 && d.scopes[5].dte_setting == 0x30);

    CHECK(d.unity[0].type == 0x21 && d.unity[0].flags == 0x07 && d.unity[0].first == 0x0120 &&
          d.unity[0].last == 0x0120 && d.unity[0].start == UINT64_C(0x7a000123) && d.unity[0].length == 0x2000);
    CHECK(d.unity[1].type == 0x22 && d.unity[1].flags == 0x08 && d.unity[1].first == 0x0200 && d.unity[1].last == 0x02ff);
    CHECK(d.unity[2].type == 0x20 && d.unity[2].flags == 0 && d.unity[2].first == 0 && d.unity[2].last == 0xffff &&
          d.unity[2].pci_segment == 0 && d.unity[2].start == UINT64_C(0xfed80000));

    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0110, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x0008 &&
          f.dte_setting == 0x02);
    /* The alias target is itself a listed device with its own settings. */
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0008, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x0008 &&
          f.dte_setting == 0x01);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0120, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x0120 &&
          f.ext_setting == UINT32_C(0x80000001));
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0280, &f) == AMD_VI_LOOKUP_FOUND && f.scope == 3);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x00a8, &f) == AMD_VI_LOOKUP_NOT_COVERED);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0300, &f) == AMD_VI_LOOKUP_NOT_COVERED);
    CHECK(amd_vi_ivrs_find_device(&d, 1, 0x0300, &f) == AMD_VI_LOOKUP_FOUND && f.iommu == 1 && f.scope == 5);
}

/* The four malformed tables named by the milestone, each in the variants
 * that reach a different check. */
static void milestone_negatives(void)
{
    Tab t;
    size_t at;

    /* Bad checksum: one payload bit flipped after sealing; and the Check
     * byte itself wrong. */
    minimal(&t); t.b[75] ^= 0x01; REFUSED_AT(&t, BAD_CHECKSUM, 9);
    minimal(&t); t.b[9] ^= 0x80; REFUSED(&t, BAD_CHECKSUM);

    /* Truncated IVHD: the table ends inside the block header... */
    minimal(&t); t.n = 48 + 3; seal(&t); REFUSED_AT(&t, BLOCK_TRUNCATED, 48);
    /* ...inside the block body (table Length cut, block Length intact)... */
    minimal(&t); t.n = 48 + 24 + 4; seal(&t); REFUSED_AT(&t, BLOCK_TRUNCATED, 50);
    /* ...or the block claims more than the table holds. */
    minimal(&t); t.b[50] = 0x40; seal(&t); REFUSED_AT(&t, BLOCK_TRUNCATED, 50);
    /* An IVHD shorter than its own header. */
    minimal(&t); t.b[50] = 23; seal(&t); REFUSED_AT(&t, IVHD_LENGTH, 50);

    /* Unknown block type, alone and after a good block. */
    minimal(&t); t.b[48] = 0x30; seal(&t); REFUSED_AT(&t, BLOCK_TYPE_UNKNOWN, 48);
    minimal(&t); at = t.n; ivmd(&t, 0x23, 0, 0, 0, 0, 0x1000, 0x1000); seal(&t);
    REFUSED_AT(&t, BLOCK_TYPE_UNKNOWN, at);

    /* Device-entry range past the block end: the start of range is the
     * last entry of its block, so its end would lie in the next block. */
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); e4(&t, 2, 8, 0); e4(&t, 3, 0x10, 0); end_block(&t, at);
    at = ivhd(&t, 0x10, 0, 3, BASE + 0x4000, 0); e4(&t, 4, 0x20, 0); end_block(&t, at);
    seal(&t);
    REFUSED_AT(&t, RANGE_UNTERMINATED, 48 + 24 + 4);
    /* The start of range ends the table, and the readable bytes after the
     * table happen to look like its end entry: they must not be read. */
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); e4(&t, 3, 0x10, 0); end_block(&t, at); seal(&t);
    e4(&t, 4, 0x20, 0);
    refused_at(&t, t.n, AMD_VI_IVRS_RANGE_UNTERMINATED, "RANGE_UNTERMINATED", 72);
    /* Same with an 8-byte alias start whose 4-byte end is cut off. */
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); alias(&t, 0x43, 0x10, 0, 0x08); end_block(&t, at); seal(&t);
    REFUSED(&t, RANGE_UNTERMINATED);
    /* An 8-byte entry with only four bytes left in the block. */
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); e4(&t, 2, 8, 0); e4(&t, 0x42, 0x10, 0); end_block(&t, at); seal(&t);
    REFUSED_AT(&t, ENTRY_TRUNCATED, 48 + 24 + 4);
    /* A variable-length entry whose UID runs past the block end. */
    header(&t, 2, EFR);
    at = ivhd(&t, 0x40, 0, 2, BASE, 0);
    e4(&t, 0xf0, 0xa8, 0); p64(&t, 1); p64(&t, 0); p8(&t, 2); p8(&t, 9); p8(&t, 'x');
    end_block(&t, at); seal(&t);
    REFUSED(&t, ENTRY_TRUNCATED);
}

static void header_negatives(void)
{
    Tab t;
    minimal(&t); t.b[0] = 'D'; seal(&t); REFUSED(&t, BAD_SIGNATURE);
    minimal(&t); t.b[4] = 47; REFUSED(&t, BAD_LENGTH);
    minimal(&t); t.b[8] = 0; seal(&t); REFUSED(&t, BAD_REVISION);
    minimal(&t); t.b[8] = 3; seal(&t); REFUSED(&t, BAD_REVISION);
    minimal(&t); t.b[36] = 0x04; seal(&t); REFUSED_AT(&t, IVINFO_RESERVED, 36);
    minimal(&t); t.b[39] = 0x80; seal(&t); REFUSED(&t, IVINFO_RESERVED);
    minimal(&t); t.b[47] = 1; seal(&t); REFUSED_AT(&t, HEADER_RESERVED, 40);
    header(&t, 1, 0); seal(&t); REFUSED_AT(&t, NO_IOMMU, 48);
}

/* One IVHD of the given type holding the entries written by fill(). */
static void one_block(Tab *t, unsigned revision, uint32_t ivinfo, unsigned type, void (*fill)(Tab *))
{
    size_t at;
    header(t, revision, ivinfo);
    at = ivhd(t, type, 0, 2, BASE, 0);
    if (fill) fill(t);
    end_block(t, at);
    seal(t);
}

static void f_select(Tab *t) { e4(t, 2, 8, 0); }
static void f_orphan_end(Tab *t) { e4(t, 2, 8, 0); e4(t, 4, 9, 0); }
static void f_reversed(Tab *t) { e4(t, 3, 0x20, 0); e4(t, 4, 0x1f, 0); }
static void f_start_then_select(Tab *t) { e4(t, 3, 0x20, 0); e4(t, 2, 0x2f, 0); }
static void f_end_dte(Tab *t) { e4(t, 3, 0x20, 0); e4(t, 4, 0x2f, 1); }
static void f_type5(Tab *t) { e4(t, 5, 8, 0); }
static void f_type40(Tab *t) { alias(t, 0x40, 0, 0, 0); }
static void f_type49(Tab *t) { alias(t, 0x49, 0, 0, 0); }
static void f_type80(Tab *t) { e4(t, 0x80, 8, 0); }
static void f_pad_dirty(Tab *t) { e4(t, 0, 0, 1); e4(t, 2, 8, 0); }
static void f_pad_only(Tab *t) { e4(t, 0, 0, 0); e4(t, 0, 0, 0); }
static void f_alias_b4(Tab *t) { alias(t, 0x42, 8, 0, 9); t->b[t->n - 4] = 1; }
static void f_alias_b7(Tab *t) { alias(t, 0x42, 8, 0, 9); t->b[t->n - 1] = 1; }
static void f_ext_reserved(Tab *t) { ext(t, 0x46, 8, 0, 0x8); }
static void f_special_devid(Tab *t) { special(t, 0, 1, 0xa0, 1); t->b[t->n - 7] = 1; }
static void f_special_variety0(Tab *t) { special(t, 0, 1, 0xa0, 0); }
static void f_special_variety3(Tab *t) { special(t, 0, 1, 0xa0, 3); }
static void f_hid(Tab *t) { e4(t, 0xf0, 0xa8, 0); p64(t, 1); p64(t, 0); p8(t, 0); p8(t, 0); }
static void f_hid_then_fixed(Tab *t) { f_hid(t); e4(t, 2, 8, 0); }
static void f_hid_format3(Tab *t) { f_hid(t); t->b[t->n - 2] = 3; t->b[t->n - 1] = 1; p8(t, 0); }
static void f_hid_uid_without_length(Tab *t) { f_hid(t); t->b[t->n - 2] = 1; }
static void f_hid_length_without_uid(Tab *t) { f_hid(t); t->b[t->n - 1] = 1; p8(t, 0); }
/* An alias entry and another entry that includes one of its DeviceIDs. */
static void f_alias_in_range(Tab *t) { e4(t, 3, 0x100, 0); e4(t, 4, 0x1ff, 0); alias(t, 0x42, 0x180, 0, 0x08); }
static void f_range_over_alias(Tab *t) { alias(t, 0x42, 0x180, 0, 0x08); e4(t, 3, 0x100, 0); e4(t, 4, 0x1ff, 0); }
static void f_alias_and_all(Tab *t) { alias(t, 0x43, 0x100, 0, 0x08); e4(t, 4, 0x1ff, 0); e4(t, 1, 0, 0); }
static void f_alias_and_select(Tab *t) { e4(t, 2, 0x1ff, 0); alias(t, 0x43, 0x100, 0, 0x08); e4(t, 4, 0x1ff, 0); }
static void f_alias_and_ext(Tab *t) { alias(t, 0x42, 0x180, 0, 0x08); ext(t, 0x46, 0x180, 0, 0); }
static void f_alias_twice(Tab *t) { alias(t, 0x42, 0x180, 0, 0x08); alias(t, 0x43, 0x180, 0, 0x09); e4(t, 4, 0x18f, 0); }
static void f_alias_beside_range(Tab *t)
{
    e4(t, 3, 0x100, 0); e4(t, 4, 0x17f, 0);
    alias(t, 0x42, 0x180, 0, 0x100);            /* the alias target is a member of the range: no overlap */
    special(t, 0, 1, 0x180, 1);                 /* a special device's source is not a member */
    alias(t, 0x43, 0x181, 0, 0x17f); e4(t, 4, 0x1ff, 0);
}
/* Section 5.2.2.1: a DeviceID used as an alias must be in the device list
 * as a select or a range. */
static void f_alias_target_unlisted(Tab *t) { e4(t, 2, 0x100, 0); alias(t, 0x42, 0x110, 0, 0x108); }
static void f_alias_target_is_alias(Tab *t) { alias(t, 0x42, 0x110, 0, 0x111); alias(t, 0x42, 0x111, 0, 0x100); e4(t, 2, 0x100, 0); }
static void f_alias_target_in_itself(Tab *t) { e4(t, 2, 0x200, 0); alias(t, 0x43, 0x100, 0, 0x100); e4(t, 4, 0x107, 0); }
static void f_alias_target_special(Tab *t) { e4(t, 2, 0x200, 0); special(t, 0, 1, 0x108, 1); alias(t, 0x42, 0x110, 0, 0x108); }
static void f_alias_target_later(Tab *t)
{
    alias(t, 0x42, 0x110, 0, 0x108);            /* the target's own entry may follow */
    alias(t, 0x43, 0x120, 0, 0x300); e4(t, 4, 0x12f, 0);
    ext(t, 0x46, 0x108, 0, 0);
    e4(t, 3, 0x300, 0); e4(t, 4, 0x3ff, 0);
}
/* Entries that are not aliases: a select inside a range, an extended
 * select inside both. */
static void f_plain_overlaps(Tab *t)
{
    e4(t, 3, 0x100, 0x01); e4(t, 4, 0x1ff, 0);
    e4(t, 2, 0x180, 0x02);
    ext(t, 0x46, 0x180, 0x04, UINT32_C(0x80000000));
    e4(t, 2, 0x200, 0);
}
static void f_too_many(Tab *t) { for (unsigned i = 0; i <= AMD_VI_IVRS_MAX_SCOPES; ++i) e4(t, 2, i, 0); }
static void f_full(Tab *t) { for (unsigned i = 0; i < AMD_VI_IVRS_MAX_SCOPES; ++i) e4(t, 2, i, 0); }

static void block_negatives(void)
{
    static AmdViIvrs d;
    Tab t;
    size_t at;

    /* Type against revision and IVinfo[EFRSup]. */
    one_block(&t, 1, EFR, 0x40, f_select); REFUSED_AT(&t, BLOCK_TYPE_NOT_ALLOWED, 48);
    one_block(&t, 2, 0, 0x11, f_select); REFUSED(&t, BLOCK_TYPE_NOT_ALLOWED);
    one_block(&t, 2, 0, 0x40, f_select); REFUSED(&t, BLOCK_TYPE_NOT_ALLOWED);
    one_block(&t, 1, EFR, 0x11, f_select); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
    one_block(&t, 2, EFR, 0x40, f_hid); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
    CHECK(d.scopes[0].kind == AMD_VI_SCOPE_ACPI_HID && d.scopes[0].uid_length == 0);

    one_block(&t, 1, 0, 0x10, NULL); REFUSED_AT(&t, IVHD_NO_DEVICE_ENTRY, 48);
    one_block(&t, 1, 0, 0x10, f_pad_only); REFUSED(&t, IVHD_NO_DEVICE_ENTRY);
    one_block(&t, 1, 0, 0x10, f_orphan_end); REFUSED_AT(&t, RANGE_END_ORPHAN, 76);
    one_block(&t, 1, 0, 0x10, f_reversed); REFUSED(&t, RANGE_REVERSED);
    one_block(&t, 1, 0, 0x10, f_start_then_select); REFUSED_AT(&t, RANGE_UNTERMINATED, 72);
    one_block(&t, 1, 0, 0x10, f_end_dte); REFUSED_AT(&t, ENTRY_RESERVED, 76);
    one_block(&t, 1, 0, 0x10, f_type5); REFUSED(&t, ENTRY_TYPE_UNKNOWN);
    one_block(&t, 1, 0, 0x10, f_type40); REFUSED(&t, ENTRY_TYPE_UNKNOWN);
    one_block(&t, 1, 0, 0x10, f_type49); REFUSED(&t, ENTRY_TYPE_UNKNOWN);
    one_block(&t, 2, EFR, 0x40, f_type80); REFUSED(&t, ENTRY_TYPE_UNKNOWN);
    one_block(&t, 1, 0, 0x10, f_pad_dirty); REFUSED(&t, ENTRY_RESERVED);
    one_block(&t, 1, 0, 0x10, f_alias_b4); REFUSED(&t, ENTRY_RESERVED);
    one_block(&t, 1, 0, 0x10, f_alias_b7); REFUSED(&t, ENTRY_RESERVED);
    one_block(&t, 1, 0, 0x10, f_ext_reserved); REFUSED(&t, ENTRY_RESERVED);
    one_block(&t, 1, 0, 0x10, f_special_devid); REFUSED(&t, ENTRY_RESERVED);
    one_block(&t, 1, 0, 0x10, f_special_variety0); REFUSED(&t, SPECIAL_VARIETY);
    one_block(&t, 1, 0, 0x10, f_special_variety3); REFUSED(&t, SPECIAL_VARIETY);
    one_block(&t, 2, EFR, 0x11, f_hid); REFUSED(&t, ENTRY_TYPE_NOT_ALLOWED);
    one_block(&t, 2, EFR, 0x40, f_hid_then_fixed); REFUSED(&t, ENTRY_ORDER);
    one_block(&t, 2, EFR, 0x40, f_hid_format3); REFUSED(&t, ENTRY_RESERVED);
    one_block(&t, 2, EFR, 0x40, f_hid_uid_without_length); REFUSED(&t, ENTRY_RESERVED);
    one_block(&t, 2, EFR, 0x40, f_hid_length_without_uid); REFUSED(&t, ENTRY_RESERVED);
    /* Table 107: an alias entry and a type 1, 2 or 3 entry that include
     * the same peripheral, in either order; and the parser's own reading
     * for an extended entry and for a second alias. The offset is that of
     * the later entry of the pair (a range pair: its start entry). */
    one_block(&t, 1, 0, 0x10, f_alias_in_range); REFUSED_AT(&t, ALIAS_OVERLAP, 80);
    one_block(&t, 1, 0, 0x10, f_range_over_alias); REFUSED_AT(&t, ALIAS_OVERLAP, 80);
    one_block(&t, 1, 0, 0x10, f_alias_and_all); REFUSED_AT(&t, ALIAS_OVERLAP, 84);
    one_block(&t, 1, 0, 0x10, f_alias_and_select); REFUSED_AT(&t, ALIAS_OVERLAP, 76);
    one_block(&t, 1, 0, 0x10, f_alias_and_ext); REFUSED_AT(&t, ALIAS_OVERLAP, 80);
    one_block(&t, 1, 0, 0x10, f_alias_twice); REFUSED_AT(&t, ALIAS_OVERLAP, 80);
    one_block(&t, 1, 0, 0x10, f_alias_beside_range); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
    CHECK(d.scope_count == 4 && d.scope_overlaps == 0);
    {
        AmdViDeviceScope f;
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x17f, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x17f);
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x180, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x100);
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x181, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x17f);
        /* An alias whose target no select or range entry includes: not
         * listed at all, listed only as another alias, inside its own
         * alias range, or only the source of a special device. Refused at
         * the alias entry. Order within the block does not matter. */
        one_block(&t, 1, 0, 0x10, f_alias_target_unlisted); REFUSED_AT(&t, ALIAS_TARGET, 76);
        one_block(&t, 1, 0, 0x10, f_alias_target_is_alias); REFUSED_AT(&t, ALIAS_TARGET, 72);
        one_block(&t, 1, 0, 0x10, f_alias_target_in_itself); REFUSED_AT(&t, ALIAS_TARGET, 76);
        one_block(&t, 1, 0, 0x10, f_alias_target_special); REFUSED_AT(&t, ALIAS_TARGET, 84);
        one_block(&t, 1, 0, 0x10, f_alias_target_later); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
        CHECK(d.scope_count == 4 && d.scope_overlaps == 0);
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x110, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x108);
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x108, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x108);
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x125, &f) == AMD_VI_LOOKUP_FOUND && f.source_id == 0x300);
        /* Entries that are not aliases may overlap; each overlapping entry
         * is counted once and the last one supplies the settings, never a
         * different source. */
        one_block(&t, 1, 0, 0x10, f_plain_overlaps); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
        CHECK(d.scope_count == 4 && d.scope_overlaps == 2);
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x17f, &f) == AMD_VI_LOOKUP_FOUND && f.scope == 0 && f.dte_setting == 0x01);
        CHECK(amd_vi_ivrs_find_device(&d, 0, 0x180, &f) == AMD_VI_LOOKUP_FOUND && f.scope == 2 &&
              f.source_id == 0x180 && f.dte_setting == 0x04 && f.ext_setting == UINT32_C(0x80000000));
    }
    /* A superseded block is not kept, so its entries are not compared with
     * each other and its pads are not counted; the block that is kept
     * decides. */
    header(&t, 1, EFR);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); e4(&t, 0, 0, 0); f_alias_in_range(&t); e4(&t, 0, 0, 0); end_block(&t, at);
    at = ivhd(&t, 0x11, 0, 2, BASE, 0); f_select(&t); e4(&t, 0, 0, 0); end_block(&t, at);
    seal(&t); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK && d.superseded_blocks == 1);
    CHECK(d.pad_entries == 1 && d.scope_count == 1);
    header(&t, 1, EFR);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_alias_target_unlisted(&t); end_block(&t, at);
    at = ivhd(&t, 0x11, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    seal(&t); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK && d.superseded_blocks == 1);
    /* Each unit answers for its own aliases: the second unit's alias names
     * a DeviceID that only the first unit lists (48 + 32 + 24 = 104). */
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); e4(&t, 3, 0x100, 0); e4(&t, 4, 0x1ff, 0); end_block(&t, at);
    at = ivhd(&t, 0x10, 0, 3, BASE + 0x4000, 0); alias(&t, 0x42, 0x210, 0, 0x108); e4(&t, 2, 0x200, 0); end_block(&t, at);
    seal(&t); REFUSED_AT(&t, ALIAS_TARGET, 104);
    header(&t, 1, EFR);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    at = ivhd(&t, 0x11, 0, 2, BASE, 0); f_alias_in_range(&t); end_block(&t, at);
    seal(&t); REFUSED_AT(&t, ALIAS_OVERLAP, 48 + 28 + 40 + 8);

    one_block(&t, 1, 0, 0x10, f_full); CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK);
    CHECK(d.scope_count == AMD_VI_IVRS_MAX_SCOPES && d.scopes[AMD_VI_IVRS_MAX_SCOPES - 1].first == 95);
    one_block(&t, 1, 0, 0x10, f_too_many); REFUSED(&t, CAPACITY);

    /* Register base: zero, or not 16K aligned (capability offset 04h). */
    minimal(&t); memset(t.b + 56, 0, 8); seal(&t); REFUSED_AT(&t, IOMMU_BASE, 56);
    minimal(&t); t.b[57] = 0x10; seal(&t); REFUSED(&t, IOMMU_BASE);

    /* The same unit twice at one type; one unit with two bases; two units
     * with one base. A malformed superseded block still refuses. */
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    seal(&t); REFUSED(&t, IOMMU_CONFLICT);
    header(&t, 1, EFR);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    at = ivhd(&t, 0x11, 0, 2, BASE + 0x4000, 0); f_select(&t); end_block(&t, at);
    seal(&t); REFUSED(&t, IOMMU_CONFLICT);
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    at = ivhd(&t, 0x10, 0, 3, BASE, 0); f_select(&t); end_block(&t, at);
    seal(&t); REFUSED(&t, IOMMU_CONFLICT);
    header(&t, 1, EFR);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_type5(&t); end_block(&t, at);
    at = ivhd(&t, 0x11, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    seal(&t); REFUSED_AT(&t, ENTRY_TYPE_UNKNOWN, 72);

    /* More units than the description holds. */
    header(&t, 1, 0);
    for (unsigned i = 0; i <= AMD_VI_IVRS_MAX_IOMMUS; ++i) {
        at = ivhd(&t, 0x10, 0, 2 + i, BASE + i * UINT64_C(0x4000), 0); f_select(&t); end_block(&t, at);
    }
    seal(&t); REFUSED(&t, CAPACITY);
}

/* Padding is counted exactly however much of it there is. Five units, four
 * with 16,376 pads and one with 32: 65,536 in all, which a 16-bit counter
 * reported as 0. Each block is as long as its 16-bit Length field allows a
 * block of pads and one real entry to be (24 + 16,376 * 4 + 4 = 65,532). */
static void many_pads(void)
{
    enum { BLOCKS = 5, BIG_PADS = 16376, SMALL_PADS = 32,
           BYTES = 48 + 4 * (24 + BIG_PADS * 4 + 4) + (24 + SMALL_PADS * 4 + 4) };
    static uint8_t big[BYTES];
    static AmdViIvrs d;
    Tab t;
    size_t n = 48;
    uint8_t sum = 0;
    header(&t, 1, 0);
    memset(big, 0, sizeof(big));
    memcpy(big, t.b, 48);
    for (unsigned i = 0; i < BLOCKS; ++i) {
        const size_t pads = i < 4 ? BIG_PADS : SMALL_PADS, length = 24 + pads * 4 + 4;
        t.n = 0;
        ivhd(&t, 0x10, 0, 2 + i, BASE + i * UINT64_C(0x4000), 0);
        CHECK(t.n == 24 && n + length <= sizeof(big));
        memcpy(big + n, t.b, 24);
        big[n + 2] = (uint8_t)length;
        big[n + 3] = (uint8_t)(length >> 8);
        big[n + 24 + pads * 4] = 2;                      /* one select entry after the pads */
        big[n + 24 + pads * 4 + 1] = (uint8_t)(8 + i);
        n += length;
    }
    CHECK(n == sizeof(big) && n == 262332);
    big[4] = (uint8_t)n; big[5] = (uint8_t)(n >> 8); big[6] = (uint8_t)(n >> 16);
    for (size_t i = 0; i < n; ++i) sum = (uint8_t)(sum + big[i]);
    big[9] = (uint8_t)(0u - sum);
    CHECK(amd_vi_ivrs_parse(big, n, &d) == AMD_VI_IVRS_OK);
    CHECK(d.iommu_count == BLOCKS && d.scope_count == BLOCKS && d.superseded_blocks == 0);
    CHECK(d.pad_entries == 4 * BIG_PADS + SMALL_PADS && d.pad_entries == 65536);
    CHECK(d.scopes[4].first == 12 && d.scopes[4].table_offset == n - 4);
}

static void ivmd_negatives(void)
{
    static AmdViIvrs d;
    AmdViDeviceScope f;
    Tab t;
    size_t at;

    header(&t, 1, 0); ivmd(&t, 0x20, 0, 0, 0, 0, 0x1000, 0x1000);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); f_select(&t); end_block(&t, at);
    seal(&t); REFUSED_AT(&t, IVMD_ORPHAN, 48);

    minimal(&t); at = t.n; ivmd(&t, 0x21, 0x07, 8, 0, 0, 0x1000, 0x1000); t.b[at + 2] = 24; seal(&t);
    REFUSED_AT(&t, IVMD_LENGTH, at + 2);
    minimal(&t); at = t.n; ivmd(&t, 0x21, 0x07, 8, 0, 0, 0x1000, 0x1000); t.n -= 8; seal(&t);
    REFUSED(&t, BLOCK_TRUNCATED);
    minimal(&t); ivmd(&t, 0x21, 0x17, 8, 0, 0, 0x1000, 0x1000); seal(&t); REFUSED(&t, IVMD_FLAGS);
    /* Table 112: IR=IW=0 forbids mapping, so Unity must be clear... */
    minimal(&t); ivmd(&t, 0x21, 0x01, 8, 0, 0, 0x1000, 0x1000); seal(&t); REFUSED(&t, IVMD_FLAGS);
    /* ...unless ExclusionRange is set, which makes the other three ignored. */
    minimal(&t); ivmd(&t, 0x21, 0x09, 8, 0, 0, 0x1000, 0x1000); seal(&t);
    CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK && d.unity_count == 1 && d.unity[0].flags == 0x09);
    minimal(&t); at = t.n; ivmd(&t, 0x21, 0x07, 8, 0, 0, 0x1000, 0x1000); t.b[at + 12] = 1; seal(&t);
    REFUSED_AT(&t, IVMD_RESERVED, at + 12);
    minimal(&t); ivmd(&t, 0x21, 0x07, 8, 0, 0, 0x1000, 0); seal(&t); REFUSED(&t, IVMD_RANGE);
    minimal(&t); ivmd(&t, 0x21, 0x07, 8, 0, 0, UINT64_C(0xfffffffffffff000), 0x1000); seal(&t);
    REFUSED(&t, IVMD_RANGE);
    minimal(&t); ivmd(&t, 0x22, 0x07, 9, 8, 0, 0x1000, 0x1000); seal(&t); REFUSED(&t, IVMD_RANGE);
    minimal(&t);
    for (unsigned i = 0; i <= AMD_VI_IVRS_MAX_UNITY; ++i) ivmd(&t, 0x20, 0x07, 0, 0, 0, 0x1000 * (i + 1), 0x1000);
    seal(&t); REFUSED(&t, CAPACITY);

    /* Two units on one segment that both claim a DeviceID. */
    header(&t, 1, 0);
    at = ivhd(&t, 0x10, 0, 2, BASE, 0); e4(&t, 3, 0x100, 0); e4(&t, 4, 0x1ff, 0); end_block(&t, at);
    at = ivhd(&t, 0x10, 0, 3, BASE + 0x4000, 0); e4(&t, 3, 0x180, 0); e4(&t, 4, 0x2ff, 0); end_block(&t, at);
    seal(&t);
    CHECK(amd_vi_ivrs_parse(t.b, t.n, &d) == AMD_VI_IVRS_OK && d.iommu_count == 2 && d.scope_overlaps == 0);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0100, &f) == AMD_VI_LOOKUP_FOUND && f.iommu == 0);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0200, &f) == AMD_VI_LOOKUP_FOUND && f.iommu == 1);
    CHECK(amd_vi_ivrs_find_device(&d, 0, 0x0180, &f) == AMD_VI_LOOKUP_AMBIGUOUS);
}

int main(void)
{
    valid_minimal();
    duplicate_ivhd_shape();
    every_kind();
    milestone_negatives();
    header_negatives();
    block_negatives();
    many_pads();
    ivmd_negatives();
    puts("PASS: IVRS parser accepts valid synthetic tables and refuses each malformed one whole, by name.");
    return 0;
}
