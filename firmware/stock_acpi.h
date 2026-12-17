/** @file Minimal Q35 fw_cfg ACPI table publication for stock OVMF.
 *
 * OvmfPkg/Library/AcpiPlatformLib/QemuFwCfgAcpi.c installs tables found in
 * the AddPointer targets of "etc/table-loader".  This bundle serves the
 * tables and loader through the traditional PIO fw_cfg interface; it does
 * not publish an RSDP blob because OVMF's AcpiTableDxe builds and publishes
 * the RSDT/XSDT/RSDP itself from installed tables.  Internal FADT FACS/DSDT
 * pointers are left zero and are patched by AcpiTableDxe at install time.
 */
#ifndef HV_STOCK_ACPI_H
#define HV_STOCK_ACPI_H
#include <stdint.h>

#define STOCK_ACPI_DIR_ITEM 0x19u
#define STOCK_ACPI_TABLES_ITEM 0x20u
 #define STOCK_ACPI_LOADER_ITEM 0x21u
 #define STOCK_RAMFB_ITEM 0x22u
 #define STOCK_RAMFB_BYTES 28u
 #define STOCK_ACPI_BLOB_MAX 1024u
#define STOCK_ACPI_LOADER_ENTRIES 6u
#define STOCK_ACPI_DIR_BYTES (4u + 3u * 64u)

static uint8_t stock_acpi_blob[STOCK_ACPI_BLOB_MAX];
static uint32_t stock_acpi_blob_len;
static uint8_t stock_acpi_loader[128u * STOCK_ACPI_LOADER_ENTRIES];
static uint32_t stock_acpi_loader_len;
 static uint8_t stock_acpi_dir[STOCK_ACPI_DIR_BYTES];
 static uint32_t stock_acpi_dir_len;
 static uint8_t stock_ramfb_config[STOCK_RAMFB_BYTES];
 static uint32_t stock_ramfb_len;
 static int stock_acpi_ready;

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
static inline uint32_t stock_acpi_align8(uint32_t v) { return (v + 7u) & ~7u; }

static inline void stock_acpi_build(void)
{
    if (stock_acpi_ready) return;
    const uint32_t xsdt_off = 0u;
    const uint32_t xsdt_len = 36u + 5u * 8u;
    const uint32_t fadt_off = 0x50u;
    const uint32_t fadt_len = 244u;
    const uint32_t facs_off = stock_acpi_align8(fadt_off + fadt_len);
    const uint32_t facs_len = 64u;
    const uint32_t dsdt_off = stock_acpi_align8(facs_off + facs_len);
    static const uint8_t dsdt_aml[] = {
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
};
    const uint32_t dsdt_len = 36u + (uint32_t)sizeof dsdt_aml;
    const uint32_t madt_off = stock_acpi_align8(dsdt_off + dsdt_len);
    const uint32_t madt_len = 74u;
    const uint32_t mcfg_off = stock_acpi_align8(madt_off + madt_len);
    const uint32_t mcfg_len = 60u;

    /* XSDT container: entries are relative table offsets until the loader
     * AddPointer commands relocate them to the allocated blob base. */
    stock_acpi_header(stock_acpi_blob, xsdt_off, "XSDT", xsdt_len, 1u);
    stock_acpi_put64(stock_acpi_blob, xsdt_off + 36u, fadt_off);
    stock_acpi_put64(stock_acpi_blob, xsdt_off + 44u, facs_off);
    stock_acpi_put64(stock_acpi_blob, xsdt_off + 52u, dsdt_off);
    stock_acpi_put64(stock_acpi_blob, xsdt_off + 60u, madt_off);
    stock_acpi_put64(stock_acpi_blob, xsdt_off + 68u, mcfg_off);
    stock_acpi_sum(stock_acpi_blob, xsdt_off, xsdt_len);

    /* FADT: ACPI 3.0 (244 bytes, revision 4).  Only FACS/DSDT addresses are
     * left for AcpiTableDxe; PM1/PM timer blocks match stock_pei_ports.h. */
    uint8_t *f = stock_acpi_blob + fadt_off;
    stock_acpi_header(stock_acpi_blob, fadt_off, "FACP", fadt_len, 4u);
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
    f[0x6a] = 0x0du;                    /* DAY_ALRM */
    f[0x6b] = 0x0cu;                    /* MON_ALRM */
    f[0x6c] = 0x32u;                    /* CENTURY */
    stock_acpi_put16(f, 0x6d, 0u);      /* IA_PC_BOOT_ARCH */
    stock_acpi_put32(f, 0x70, 0u);      /* Flags */
    stock_acpi_gas_io(f, 0x94, 32u, 0x600u);  /* X_PM1a_EVT_BLK */
    stock_acpi_gas_io(f, 0xac, 16u, 0x604u);  /* X_PM1a_CNT_BLK */
    stock_acpi_gas_io(f, 0xd0, 32u, 0x608u);  /* X_PM_TMR_BLK */
    stock_acpi_gas_io(f, 0xdc, 32u, 0x620u);  /* X_GPE0_BLK */
    stock_acpi_sum(stock_acpi_blob, fadt_off, fadt_len);

    /* FACS (64 bytes, revision 2); no checksum field. */
    uint8_t *a = stock_acpi_blob + facs_off;
    stock_acpi_str(a, 0u, "FACS", 4u);
    stock_acpi_put32(a, 4u, facs_len);
    a[0x20] = 2u;

    stock_acpi_header(stock_acpi_blob, dsdt_off, "DSDT", dsdt_len, 2u);
    { volatile uint8_t *d = (volatile uint8_t *)(stock_acpi_blob + dsdt_off + 36u);
      for (uint32_t i = 0; i < (uint32_t)sizeof dsdt_aml; ++i) d[i] = dsdt_aml[i]; }
    stock_acpi_sum(stock_acpi_blob, dsdt_off, dsdt_len);

    /* MADT: one BSP local APIC and the Q35 I/O APIC at 0xFEC00000. */
    stock_acpi_header(stock_acpi_blob, madt_off, "APIC", madt_len, 3u);
    stock_acpi_put32(stock_acpi_blob, madt_off + 36u, 0xfee00000u);
    stock_acpi_put32(stock_acpi_blob, madt_off + 40u, 1u);
    uint32_t p = madt_off + 44u;
    stock_acpi_blob[p] = 0u; stock_acpi_blob[p + 1u] = 8u;
    stock_acpi_blob[p + 2u] = 0u; stock_acpi_blob[p + 3u] = 0u;
    stock_acpi_put32(stock_acpi_blob, p + 4u, 1u);
    p += 8u;
    stock_acpi_blob[p] = 1u; stock_acpi_blob[p + 1u] = 12u;
    stock_acpi_blob[p + 2u] = 1u; stock_acpi_blob[p + 3u] = 0u;
    stock_acpi_put32(stock_acpi_blob, p + 4u, 0xfec00000u);
    stock_acpi_put32(stock_acpi_blob, p + 8u, 0u);
    p += 12u;
    stock_acpi_blob[p] = 2u; stock_acpi_blob[p + 1u] = 10u;
    stock_acpi_blob[p + 2u] = 0u; stock_acpi_blob[p + 3u] = 0u;
    stock_acpi_put32(stock_acpi_blob, p + 4u, 2u);
    stock_acpi_put16(stock_acpi_blob, p + 8u, 0u);
    stock_acpi_sum(stock_acpi_blob, madt_off, madt_len);

    stock_acpi_header(stock_acpi_blob, mcfg_off, "MCFG", mcfg_len, 1u);
    stock_acpi_put64(stock_acpi_blob, mcfg_off + 44u, 0xe0000000ull);
    stock_acpi_put16(stock_acpi_blob, mcfg_off + 52u, 0u);
    stock_acpi_blob[mcfg_off + 54u] = 0u;
    stock_acpi_blob[mcfg_off + 55u] = 255u;
    stock_acpi_sum(stock_acpi_blob, mcfg_off, mcfg_len);



    stock_acpi_blob_len = mcfg_off + mcfg_len;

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
        stock_acpi_put32(e, 116u, xsdt_off + entry_offs[k]);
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
    stock_acpi_ready = 1;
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
