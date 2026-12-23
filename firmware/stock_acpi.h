/** @file Minimal Q35 fw_cfg ACPI table publication for stock OVMF.
 *
 * OvmfPkg/Library/AcpiPlatformLib/QemuFwCfgAcpi.c installs tables found in
 * the AddPointer targets of "etc/table-loader".  This bundle serves the
 * tables and loader through the traditional PIO fw_cfg interface; it does
 * not publish an RSDP blob because OVMF's AcpiTableDxe builds and publishes
 * the RSDT/XSDT/RSDP itself from installed tables.  Internal FADT FACS/DSDT
 * pointers are left zero and are patched by AcpiTableDxe at install time.
 *
 * The tables describe the guest's vCPUs, so they are built once, for the
 * board's count, before the first guest entry (stock_acpi_build). ACPI 6.6
 * §5.2.12.2 (p. 207): "each processor in the system is required to have a
 * Processor Local APIC record in the MADT, and a processor device object in
 * the DSDT". A one-vCPU board publishes the MADT record only.
 */
#ifndef HV_STOCK_ACPI_H
#define HV_STOCK_ACPI_H
#include <stdint.h>
#include "stock_smp_madt.h" /* stock_smp_madt_emit_lapics: the guest MADT's processor records */
#include "stock_ioapic.h"   /* stock_ioapic_id: the same ID as the model's register */

#define STOCK_ACPI_DIR_ITEM 0x19u
#define STOCK_ACPI_TABLES_ITEM 0x20u
 #define STOCK_ACPI_LOADER_ITEM 0x21u
 #define STOCK_RAMFB_ITEM 0x22u
 #define STOCK_RAMFB_BYTES 28u
#define STOCK_ACPI_LOADER_ENTRIES 6u
#define STOCK_ACPI_DIR_BYTES (4u + 3u * 64u)

/* AML of the board itself: \_SB.PCI0, its resources and interrupt routing, and
 * last Name(\_S5, Package(4){7,0,0,0}): the sleep type PM1_CNT takes for soft
 * off (ACPI 6.6 Table 7.11, p. 579, and p. 583; 111b is S5 in Intel's ICH9
 * datasheet, 316972-004, physical p. 507). NameOp 08 (p. 1134), PackageOp 12
 * (p. 1141). There is no \_S1 to \_S4: the board has no sleep states. */
static const uint8_t stock_acpi_dsdt_aml[] = {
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
    0x08,0x5c,'_','S','5','_',0x12,0x07,0x04,0x0a,0x07,0x00,0x00,0x00,
};
/* The processor device of one vCPU (ACPI 6.6 §8.4, p. 594), appended for
 * every vCPU of a board with two or more inside a second Scope(\_SB):
 * Device(C0hh) { Name(_HID,"ACPI0007") Name(_UID,k) }. hh is k in hex; _UID
 * is an integer (§6.1.12, p. 446) equal to the MADT record's UID, which is
 * what ties the two together (Table 5.22, p. 207). Encodings: DeviceOp 5B 82
 * (§20.2.5.2, p. 1136), NameOp 08 (p. 1134), string 0D..00 and byte 0A
 * (§20.2.3, p. 1132), NameSeg (§20.2.2, p. 1131). The bytes at
 * STOCK_ACPI_CPU_NAME (two) and STOCK_ACPI_CPU_UID are filled per vCPU. */
static const uint8_t stock_acpi_cpu_aml[] = {
    0x5b,0x82,0x1b,'C','0','0','0',
    0x08,'_','H','I','D',0x0d,'A','C','P','I','0','0','0','7',0x00,
    0x08,'_','U','I','D',0x0a,0x00,
};
enum { StockAcpiCpuName=5, StockAcpiCpuUid=28 };

/* Named sizes of the tables blob, in bytes. The array is dimensioned for the
 * most vCPUs of a board: with the I/O APIC's ID behind theirs and FFh the
 * broadcast, an 8-bit ID leaves room for 254 (stock_ioapic_id). */
#define STOCK_ACPI_VCPU_MAX 254u
#define STOCK_ACPI_ALIGN8(v) (((v) + 7u) & ~7u)
#define STOCK_ACPI_HEADER_LEN 36u
#define STOCK_ACPI_XSDT_LEN (STOCK_ACPI_HEADER_LEN + 5u * 8u)
#define STOCK_ACPI_FADT_OFF 0x50u
#define STOCK_ACPI_FADT_LEN 244u
#define STOCK_ACPI_FACS_OFF STOCK_ACPI_ALIGN8(STOCK_ACPI_FADT_OFF + STOCK_ACPI_FADT_LEN)
#define STOCK_ACPI_FACS_LEN 64u
#define STOCK_ACPI_DSDT_OFF STOCK_ACPI_ALIGN8(STOCK_ACPI_FACS_OFF + STOCK_ACPI_FACS_LEN)
#define STOCK_ACPI_CPU_AML ((uint32_t)sizeof stock_acpi_cpu_aml)
#define STOCK_ACPI_SCOPE_BODY(n) (5u + (n) * STOCK_ACPI_CPU_AML) /* "\_SB_" and the devices */
/* ScopeOp, the longest PkgLength used here (3 bytes), the body. */
#define STOCK_ACPI_SCOPE_MAX(n) (1u + 3u + STOCK_ACPI_SCOPE_BODY(n))
/* Header, I/O APIC (12) and source override (10) around 8 bytes per vCPU. */
#define STOCK_ACPI_MADT_LEN(n) (44u + 8u * (n) + 12u + 10u)
#define STOCK_ACPI_MCFG_LEN 60u
#define STOCK_ACPI_DSDT_MAX (STOCK_ACPI_HEADER_LEN + (uint32_t)sizeof stock_acpi_dsdt_aml + \
                             STOCK_ACPI_SCOPE_MAX(STOCK_ACPI_VCPU_MAX))
#define STOCK_ACPI_MADT_OFF_MAX STOCK_ACPI_ALIGN8(STOCK_ACPI_DSDT_OFF + STOCK_ACPI_DSDT_MAX)
#define STOCK_ACPI_BLOB_MAX (STOCK_ACPI_ALIGN8(STOCK_ACPI_MADT_OFF_MAX + \
                             STOCK_ACPI_MADT_LEN(STOCK_ACPI_VCPU_MAX)) + STOCK_ACPI_MCFG_LEN)
_Static_assert(sizeof stock_acpi_cpu_aml == StockAcpiCpuUid + 1u && sizeof stock_acpi_cpu_aml - 2u <= 63u,
               "a processor device ends with its UID and has a one-byte PkgLength");
_Static_assert(STOCK_ACPI_SCOPE_MAX(STOCK_ACPI_VCPU_MAX) <= 0xfffffu, "the processor scope fits a 3-byte PkgLength");

static uint8_t stock_acpi_blob[STOCK_ACPI_BLOB_MAX];
static uint32_t stock_acpi_blob_len;
static uint8_t stock_acpi_loader[128u * STOCK_ACPI_LOADER_ENTRIES];
static uint32_t stock_acpi_loader_len;
 static uint8_t stock_acpi_dir[STOCK_ACPI_DIR_BYTES];
 static uint32_t stock_acpi_dir_len;
 static uint8_t stock_ramfb_config[STOCK_RAMFB_BYTES];
 static uint32_t stock_ramfb_len;

static inline void stock_acpi_put16(uint8_t *p, uint32_t off, uint16_t v)
{
    p[off] = (uint8_t)v; p[off + 1u] = (uint8_t)(v >> 8);
}
static inline void stock_acpi_put32(uint8_t *p, uint32_t off, uint32_t v)
{
    p[off] = (uint8_t)v; p[off + 1u] = (uint8_t)(v >> 8);
    p[off + 2u] = (uint8_t)(v >> 16); p[off + 3u] = (uint8_t)(v >> 24);
}
static inline void stock_acpi_put64(uint8_t *p, uint32_t off, uint64_t v)
{
    stock_acpi_put32(p, off, (uint32_t)v);
    stock_acpi_put32(p, off + 4u, (uint32_t)(v >> 32));
}
static inline void stock_acpi_be32(uint8_t *p, uint32_t off, uint32_t v)
{
    p[off] = (uint8_t)(v >> 24); p[off + 1u] = (uint8_t)(v >> 16);
    p[off + 2u] = (uint8_t)(v >> 8); p[off + 3u] = (uint8_t)v;
}
static inline void stock_acpi_be16(uint8_t *p, uint32_t off, uint16_t v)
{
    p[off] = (uint8_t)(v >> 8); p[off + 1u] = (uint8_t)v;
}
static inline void stock_acpi_str(uint8_t *p, uint32_t off, const char *s, uint32_t max)
{
    volatile uint8_t *d = (volatile uint8_t *)(p + off);
    uint32_t i = 0;
    while (i < max && s[i]) { d[i] = (uint8_t)s[i]; ++i; }
    while (i < max) { d[i] = 0; ++i; }
}
static inline void stock_acpi_header(uint8_t *p, uint32_t off, const char *sig,
                                     uint32_t len, uint8_t rev)
{
    p[off] = (uint8_t)sig[0]; p[off + 1u] = (uint8_t)sig[1];
    p[off + 2u] = (uint8_t)sig[2]; p[off + 3u] = (uint8_t)sig[3];
    stock_acpi_put32(p, off + 4u, len);
    p[off + 8u] = rev;
    p[off + 9u] = 0;
    stock_acpi_str(p, off + 10u, "HVBRD ", 6u);
    stock_acpi_str(p, off + 16u, "HVQ35   ", 8u);
    stock_acpi_put32(p, off + 24u, 1u);
    stock_acpi_str(p, off + 28u, "HV  ", 4u);
    stock_acpi_put32(p, off + 32u, 1u);
}
static inline void stock_acpi_sum(uint8_t *p, uint32_t off, uint32_t len)
{
    p[off + 9u] = 0;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; ++i) sum = (uint8_t)(sum + p[off + i]);
    p[off + 9u] = (uint8_t)(0u - sum);
}
static inline void stock_acpi_gas_io(uint8_t *p, uint32_t off, uint8_t bits, uint64_t port)
{
    p[off] = 1u; p[off + 1u] = bits; p[off + 2u] = 0; p[off + 3u] = 0;
    stock_acpi_put64(p, off + 4u, port);
}
/* Bytes of the AML PkgLength of the processor scope, whose `body` is at least
 * two devices: 2 or 3 (a single byte ends at 63). The encoded value counts
 * the PkgLength bytes themselves, as the packages of stock_acpi_dsdt_aml do.
 * `body` stays below FFFFFh - 3. */
static inline uint32_t stock_acpi_pkg_bytes(uint32_t body)
{
    return body + 2u <= 0xfffu ? 2u : 3u;
}
/* Write that PkgLength at p (ACPI 6.6 §20.2.4, p. 1133): the lead byte holds
 * in bits 7:6 the number of bytes that follow and in bits 3:0 the value's low
 * nibble; the following bytes hold the rest, low first. Returns the bytes
 * written. */
static inline uint32_t stock_acpi_pkg(uint8_t *p, uint32_t body)
{
    const uint32_t bytes = stock_acpi_pkg_bytes(body), v = body + bytes;
    p[0] = (uint8_t)(((bytes - 1u) << 6) | (v & 0xfu));
    p[1] = (uint8_t)(v >> 4);
    if (bytes == 3u) p[2] = (uint8_t)(v >> 12);
    return bytes;
}

/** Write the five tables (XSDT, FADT, FACS, DSDT, MADT, MCFG) of a board with
 * `n` vCPUs into blob[0..room). XSDT entries are blob offsets until the
 * loader relocates them. vCPU k has MADT record k with UID and APIC ID k,
 * enabled, the boot processor first; for n >= 2 the DSDT also declares one
 * processor device per vCPU with _UID k.
 * @param len receives the bytes of the tables.
 * @return NULL, or the refusal, with nothing written: "ACPI VCPU COUNT" when
 *         n is 0 or above 254 (STOCK_ACPI_VCPU_MAX), "ACPI BLOB CAPACITY"
 *         when the tables do not fit in `room` bytes. */
static inline const char *stock_acpi_tables(uint8_t *blob, uint32_t room, unsigned n, uint32_t *len)
{
    if (!n || n > STOCK_ACPI_VCPU_MAX) return "ACPI VCPU COUNT";
    const uint32_t xsdt_off = 0u;
    const uint32_t xsdt_len = STOCK_ACPI_XSDT_LEN;
    const uint32_t fadt_off = STOCK_ACPI_FADT_OFF;
    const uint32_t fadt_len = STOCK_ACPI_FADT_LEN;
    const uint32_t facs_off = STOCK_ACPI_FACS_OFF;
    const uint32_t facs_len = STOCK_ACPI_FACS_LEN;
    const uint32_t dsdt_off = STOCK_ACPI_DSDT_OFF;
    const uint32_t board_aml = (uint32_t)sizeof stock_acpi_dsdt_aml;
    const uint32_t scope_body = STOCK_ACPI_SCOPE_BODY(n);
    const uint32_t cpu_aml = n > 1u ? 1u + stock_acpi_pkg_bytes(scope_body) + scope_body : 0u;
    const uint32_t dsdt_len = STOCK_ACPI_HEADER_LEN + board_aml + cpu_aml;
    const uint32_t madt_off = STOCK_ACPI_ALIGN8(dsdt_off + dsdt_len);
    const uint32_t madt_len = STOCK_ACPI_MADT_LEN(n);
    const uint32_t mcfg_off = STOCK_ACPI_ALIGN8(madt_off + madt_len);
    const uint32_t mcfg_len = STOCK_ACPI_MCFG_LEN;
    const uint32_t total = mcfg_off + mcfg_len;
    if (total > room) return "ACPI BLOB CAPACITY";
    { volatile uint8_t *z = blob; for (uint32_t i = 0; i < total; ++i) z[i] = 0; }

    /* XSDT container: entries are relative table offsets until the loader
     * AddPointer commands relocate them to the allocated blob base. */
    stock_acpi_header(blob, xsdt_off, "XSDT", xsdt_len, 1u);
    stock_acpi_put64(blob, xsdt_off + 36u, fadt_off);
    stock_acpi_put64(blob, xsdt_off + 44u, facs_off);
    stock_acpi_put64(blob, xsdt_off + 52u, dsdt_off);
    stock_acpi_put64(blob, xsdt_off + 60u, madt_off);
    stock_acpi_put64(blob, xsdt_off + 68u, mcfg_off);
    stock_acpi_sum(blob, xsdt_off, xsdt_len);

    /* FADT: ACPI 3.0 (244 bytes, revision 4).  Only FACS/DSDT addresses are
     * left for AcpiTableDxe; PM1/PM timer blocks match stock_pei_ports.h. */
    uint8_t *f = blob + fadt_off;
    stock_acpi_header(blob, fadt_off, "FACP", fadt_len, 4u);
    f[0x2d] = 1u;                       /* Preferred_PM_Profile = Desktop */
    stock_acpi_put16(f, 0x2e, 9u);      /* SCI_INT */
    stock_acpi_put32(f, 0x30, 0u);      /* SMI_CMD: ACPI mode already on */
    stock_acpi_put32(f, 0x38, 0x600u);  /* PM1a_EVT_BLK */
    stock_acpi_put32(f, 0x40, 0x604u);  /* PM1a_CNT_BLK */
    stock_acpi_put32(f, 0x4c, 0x608u);  /* PM_TMR_BLK */
    stock_acpi_put32(f, 0x50, 0x620u);  /* GPE0_BLK */
    f[0x58] = 4u;                       /* PM1_EVT_LEN */
    f[0x59] = 2u;                       /* PM1_CNT_LEN */
    f[0x5b] = 4u;                       /* PM_TMR_LEN */
    f[0x5c] = 4u;                       /* GPE0_BLK_LEN */
    /* DAY_ALRM (+6ah) and MON_ALRM (+6bh) stay 0: the clock has neither alarm
     * (ACPI 6.6 table of FADT fields, physical p. 187). */
    f[0x6c] = 0x32u;                    /* CENTURY */
    stock_acpi_put16(f, 0x6d, 0u);      /* IA_PC_BOOT_ARCH */
    /* The reset register (ACPI 6.6 pp. 157, 187): port CF9h, where 06h is the
     * chipset's hard reset (ICH9, physical p. 486; stock_pei_ports.h). */
    stock_acpi_put32(f, 0x70, 1u<<10);  /* Flags: RESET_REG_SUP (p. 192) */
    stock_acpi_gas_io(f, 0x74, 8u, 0xcf9u);   /* RESET_REG */
    f[0x80] = 0x06u;                    /* RESET_VALUE */
    stock_acpi_gas_io(f, 0x94, 32u, 0x600u);  /* X_PM1a_EVT_BLK */
    stock_acpi_gas_io(f, 0xac, 16u, 0x604u);  /* X_PM1a_CNT_BLK */
    stock_acpi_gas_io(f, 0xd0, 32u, 0x608u);  /* X_PM_TMR_BLK */
    stock_acpi_gas_io(f, 0xdc, 32u, 0x620u);  /* X_GPE0_BLK */
    stock_acpi_sum(blob, fadt_off, fadt_len);

    /* FACS (64 bytes, revision 2); no checksum field. */
    uint8_t *a = blob + facs_off;
    stock_acpi_str(a, 0u, "FACS", 4u);
    stock_acpi_put32(a, 4u, facs_len);
    a[0x20] = 2u;

    stock_acpi_header(blob, dsdt_off, "DSDT", dsdt_len, 2u);
    { volatile uint8_t *d = (volatile uint8_t *)(blob + dsdt_off + STOCK_ACPI_HEADER_LEN);
      for (uint32_t i = 0; i < board_aml; ++i) d[i] = stock_acpi_dsdt_aml[i]; }
    if (n > 1u) {
        /* Scope(\_SB) (DefScope, ACPI 6.6 §20.2.5.1, p. 1134). */
        uint8_t *s = blob + dsdt_off + STOCK_ACPI_HEADER_LEN + board_aml;
        *s++ = 0x10u;
        s += stock_acpi_pkg(s, scope_body);
        stock_acpi_str(s, 0u, "\\_SB_", 5u);
        s += 5u;
        for (uint32_t k = 0; k < n; ++k, s += STOCK_ACPI_CPU_AML) {
            volatile uint8_t *d = s;
            for (uint32_t i = 0; i < STOCK_ACPI_CPU_AML; ++i) d[i] = stock_acpi_cpu_aml[i];
            d[StockAcpiCpuName] = (uint8_t)"0123456789ABCDEF"[k >> 4];
            d[StockAcpiCpuName + 1] = (uint8_t)"0123456789ABCDEF"[k & 15u];
            d[StockAcpiCpuUid] = (uint8_t)k;
        }
    }
    stock_acpi_sum(blob, dsdt_off, dsdt_len);

    /* MADT: the vCPUs' local APICs, the Q35 I/O APIC at 0xFEC00000 with the ID
     * stock_ioapic_id(n) (one byte, ACPI 6.6 §5.2.12.3, p. 208) and the
     * override of ISA IRQ0 to GSI 2. */
    stock_acpi_header(blob, madt_off, "APIC", madt_len, 3u);
    stock_acpi_put32(blob, madt_off + 36u, 0xfee00000u);
    stock_acpi_put32(blob, madt_off + 40u, 1u);
    uint32_t p = madt_off + 44u;
    p += stock_smp_madt_emit_lapics(blob + p, room - p, n);
    blob[p] = 1u; blob[p + 1u] = 12u;
    blob[p + 2u] = stock_ioapic_id(n); blob[p + 3u] = 0u;
    stock_acpi_put32(blob, p + 4u, 0xfec00000u);
    stock_acpi_put32(blob, p + 8u, 0u);
    p += 12u;
    blob[p] = 2u; blob[p + 1u] = 10u;
    blob[p + 2u] = 0u; blob[p + 3u] = 0u;
    stock_acpi_put32(blob, p + 4u, 2u);
    stock_acpi_put16(blob, p + 8u, 0u);
    stock_acpi_sum(blob, madt_off, madt_len);

    stock_acpi_header(blob, mcfg_off, "MCFG", mcfg_len, 1u);
    stock_acpi_put64(blob, mcfg_off + 44u, 0xe0000000ull);
    stock_acpi_put16(blob, mcfg_off + 52u, 0u);
    blob[mcfg_off + 54u] = 0u;
    blob[mcfg_off + 55u] = 255u;
    stock_acpi_sum(blob, mcfg_off, mcfg_len);
    *len = total;
    return 0;
}

/** Publish the fw_cfg files of a board with `n` vCPUs: the tables
 * (stock_acpi_tables) in the static blob, the loader script and the file
 * directory. Call before the first guest entry; a call replaces what an
 * earlier one published. No fw_cfg access builds anything.
 * @return NULL, or stock_acpi_tables()'s refusal; then all three files have
 *         length 0. */
static inline const char *stock_acpi_build(unsigned n)
{
    stock_acpi_blob_len = stock_acpi_loader_len = stock_acpi_dir_len = 0;
    uint32_t blob_len = 0;
    const char *stop = stock_acpi_tables(stock_acpi_blob, (uint32_t)sizeof stock_acpi_blob, n, &blob_len);
    if (stop) return stop;
    stock_acpi_blob_len = blob_len;

    /* Loader: allocate the tables blob, then relocate each table pointer in
     * the XSDT container so OVMF identifies and installs all five tables. */
    uint8_t *e = stock_acpi_loader;
    stock_acpi_put32(e, 0u, 1u); /* QemuLoaderCmdAllocate */
    stock_acpi_str(e, 4u, "etc/acpi/tables", 56u);
    stock_acpi_put32(e, 60u, 8u);
    e[64u] = 1u; /* QemuLoaderAllocHigh */
    const uint32_t entry_offs[5] = {52u, 44u, 36u, 60u, 68u};
    for (uint32_t k = 0; k < 5u; ++k) {
        e = stock_acpi_loader + (k + 1u) * 128u;
        stock_acpi_put32(e, 0u, 2u); /* QemuLoaderCmdAddPointer */
        stock_acpi_str(e, 4u, "etc/acpi/tables", 56u);
        stock_acpi_str(e, 60u, "etc/acpi/tables", 56u);
        stock_acpi_put32(e, 116u, entry_offs[k]); /* the XSDT is at blob offset 0 */
        e[120u] = 8u;
    }
    stock_acpi_loader_len = 128u * STOCK_ACPI_LOADER_ENTRIES;

    /* fw_cfg file directory: big-endian count and fixed 64-byte entries. */
    stock_acpi_be32(stock_acpi_dir, 0u, 3u);
    stock_acpi_be32(stock_acpi_dir, 4u, STOCK_RAMFB_BYTES);
    stock_acpi_be16(stock_acpi_dir, 8u, STOCK_RAMFB_ITEM);
    stock_acpi_str(stock_acpi_dir, 12u, "etc/ramfb", 56u);
    stock_acpi_be32(stock_acpi_dir, 68u, stock_acpi_blob_len);
    stock_acpi_be16(stock_acpi_dir, 72u, STOCK_ACPI_TABLES_ITEM);
    stock_acpi_str(stock_acpi_dir, 76u, "etc/acpi/tables", 56u);
    stock_acpi_be32(stock_acpi_dir, 132u, stock_acpi_loader_len);
    stock_acpi_be16(stock_acpi_dir, 136u, STOCK_ACPI_LOADER_ITEM);
    stock_acpi_str(stock_acpi_dir, 140u, "etc/table-loader", 56u);
    stock_acpi_dir_len = STOCK_ACPI_DIR_BYTES;
    return 0;
}

static inline int stock_fw_cfg_file(uint16_t item, const uint8_t **data, uint32_t *len)
{
    if (item == STOCK_ACPI_DIR_ITEM) { *data = stock_acpi_dir; *len = stock_acpi_dir_len; return 1; }
    if (item == STOCK_ACPI_TABLES_ITEM) { *data = stock_acpi_blob; *len = stock_acpi_blob_len; return 1; }
    if (item == STOCK_ACPI_LOADER_ITEM) { *data = stock_acpi_loader; *len = stock_acpi_loader_len; return 1; }
    if (item == STOCK_RAMFB_ITEM) { *data = stock_ramfb_config; *len = STOCK_RAMFB_BYTES; return 1; }
    return 0;
}
#endif
