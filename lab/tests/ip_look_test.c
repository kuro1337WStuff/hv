/** @file Host test of the look program's pure parts (firmware/ip_look.h) and of what
 * the program must never do: a list that is held against its source, its build words
 * and, where `build.cmd inplace look` ran, its object and image.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_test.c, run from the repository
 * root without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_look.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* ---- CPUID ---- */
static uint32_t basic_last = 0xd, extended_last = 0x80000021u;
static void cpuid(void *ctx, uint32_t leaf, uint32_t sub, uint32_t r[4])
{
    (void)ctx;
    r[0] = leaf == 0 ? basic_last : leaf == 0x80000000u ? extended_last : leaf + 1;
    r[1] = sub;
    r[2] = r[3] = 0;
    if (leaf == 0xd && sub != 0 && sub != 9 && sub != 63) r[0] = r[1] = 0;
}
static struct { uint32_t leaf, sub, eax; } seen[2048];
static unsigned seen_count;
static void see_leaf(void *ctx, uint32_t leaf, uint32_t sub, const uint32_t r[4])
{
    (void)ctx;
    if (seen_count < 2048) {
        seen[seen_count].leaf = leaf;
        seen[seen_count].sub = sub;
        seen[seen_count].eax = r[0];
        ++seen_count;
    }
}
static unsigned subs(uint32_t leaf)
{
    unsigned n = 0;
    for (unsigned i = 0; i < seen_count; ++i) n += seen[i].leaf == leaf;
    return n;
}
static void check_cpuid(void)
{
    static const uint32_t many[] = {4, 7, 0xb, 0xf, 0x10, 0x12, 0x14, 0x17, 0x18, 0x1d, 0x1f,
                                    0x8000001du, 0x80000020u, 0x80000026u};
    for (unsigned i = 0; i < sizeof many / sizeof many[0]; ++i) CHECK(ip_look_subleaves(many[i]) == 8);
    CHECK(ip_look_subleaves(0xd) == 64);
    CHECK(ip_look_subleaves(0) == 1 && ip_look_subleaves(1) == 1 && ip_look_subleaves(0x80000001u) == 1);
    seen_count = 0;
    ip_look_cpuid(cpuid, see_leaf, 0);
    CHECK(seen_count && seen[0].leaf == 0 && seen[0].eax == 0xd);
    for (uint32_t leaf = 0; leaf <= 0xc; ++leaf)
        CHECK(subs(leaf) == (leaf == 4 || leaf == 7 || leaf == 0xb ? 8u : 1u));
    CHECK(subs(0xd) == 3 && subs(0xe) == 0);      /* the zero subleaves are left out */
    CHECK(subs(0x80000000u) == 1 && subs(0x80000008u) == 1 && subs(0x8000001du) == 8 && subs(0x80000020u) == 8 &&
          subs(0x80000021u) == 1 && subs(0x80000022u) == 0);
    unsigned last = 0;
    for (unsigned i = 0; i < seen_count; ++i)
        if (seen[i].leaf == 7 && seen[i].sub == 7) last = 1;
    CHECK(last);
    /* A maximum below its range, and one without sense. */
    basic_last = 0xffffffffu;
    extended_last = 0;
    seen_count = 0;
    ip_look_cpuid(cpuid, see_leaf, 0);
    CHECK(subs(0xff) == 1 && subs(0x100) == 0 && subs(0x80000000u) == 1 && subs(0x80000001u) == 0);
    basic_last = 0xd;
    extended_last = 0x80000021u;
}

/* ---- MSRs ---- */
static void check_msrs(void)
{
    static uint32_t msr[IpLookMsrMost];
    static const uint32_t wanted[] = {
        0x10, 0x1b, 0x3b, 0x48, 0x8b, 0xfe, 0x179, 0x200, 0x20f, 0x23f, 0x250, 0x258, 0x259, 0x268, 0x26f, 0x277, 0x2ff,
        0xc0000080u, 0xc0010010u, 0xc0010015u, 0xc001001au, 0xc001001du, 0xc0010020u, 0xc0010061u, 0xc0010062u,
        0xc0010050u, 0xc0010051u, 0xc0010052u, 0xc0010053u, 0xc0010054u, 0xc0010058u,
        0xc0010063u, 0xc0010064u, 0xc0010065u, 0xc001006bu, 0xc0010111u, 0xc0010112u, 0xc0010113u, 0xc0010114u,
        0xc0010117u, 0xc0010118u, 0xc0010130u};
    const unsigned n = ip_look_msrs(msr, IpLookMsrMost);
    CHECK(n <= IpLookMsrMost && n > sizeof wanted / sizeof wanted[0]);
    for (unsigned w = 0; w < sizeof wanted / sizeof wanted[0]; ++w) {
        unsigned times = 0;
        for (unsigned i = 0; i < n && i < IpLookMsrMost; ++i) times += msr[i] == wanted[w];
        if (times != 1) { printf("FAIL: MSR %08X is read %u times\n", wanted[w], times); ++failures; }
    }
    for (unsigned i = 0; i < n && i < IpLookMsrMost; ++i)
        for (unsigned k = i + 1; k < n && k < IpLookMsrMost; ++k) CHECK(msr[i] != msr[k]);
    uint32_t few[3] = {0, 0, 0xabcd};
    CHECK(ip_look_msrs(few, 2) == n && few[2] == 0xabcd);
    CHECK(ip_look_mtrr(0xfe) && ip_look_mtrr(0x2ff) && ip_look_mtrr(0x200) && ip_look_mtrr(0x26f) && ip_look_mtrr(0x250));
    CHECK(!ip_look_mtrr(0x277) && !ip_look_mtrr(0x1b) && !ip_look_mtrr(0x270) && !ip_look_mtrr(0xc0000080u));
    const uint64_t a = ip_look_sum(ip_look_sum(IP_LOOK_SUM_START, 1), 2);
    CHECK(a != ip_look_sum(ip_look_sum(IP_LOOK_SUM_START, 2), 1));
    CHECK(a != ip_look_sum(ip_look_sum(IP_LOOK_SUM_START, 1), 2 | UINT64_C(1) << 63));
    CHECK(ip_look_value_msr[IpLookVmcr] == 0xc0010114u && ip_look_value_msr[IpLookPat] == 0x277 &&
          ip_look_value_msr[IpLookDef] == 0x2ff && ip_look_value_msr[IpLookMtrrs] == 0 &&
          ip_look_value_msr[IpLookSmmAddr] == 0xc0010112u && ip_look_value_msr[IpLookSmmMask] == 0xc0010113u &&
          ip_look_value_msr[IpLookApicBase] == 0x1b && ip_look_value_msr[IpLookPatch] == 0x8b &&
          ip_look_value_msr[IpLookHwcr] == 0xc0010015u && ip_look_value_msr[IpLookEfer] == 0xc0000080u &&
          ip_look_value_msr[IpLookSyscfg] == 0xc0010010u && ip_look_value_msr[IpLookTom] == 0xc001001au &&
          ip_look_value_msr[IpLookTom2] == 0xc001001du && ip_look_value_msr[IpLookTscAdjust] == 0x3b);
    for (unsigned i = 0; i < IpLookValues; ++i) CHECK(ip_look_value_name[i] != 0);
    CHECK(!ip_look_differs(IpLookApicBase, 0xfee00800u, 0xfee00900u));
    CHECK(ip_look_differs(IpLookApicBase, 0xfee00000u, 0xfee00900u));
    CHECK(ip_look_differs(IpLookPat, 0x100, 0) && ip_look_differs(IpLookVmcr, UINT64_C(1) << 63, 0) &&
          !ip_look_differs(IpLookHwcr, 5, 5));
}

/* ---- the serial port ---- */
/** Is this the name? A missing one is a failed check and no crash. */
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }
static void check_choice(void)
{
    IpLogPci card;
    memset(&card, 0, sizeof card);
    card.base = 0xe000; card.ports = 8; card.divisor = 4; card.decode = 1; card.window = 1;
    IpLookPort p = ip_look_choose(0, &card);
    CHECK(!strcmp(p.use, "CARD") && p.base == 0xe000 && p.ports == 8 && p.divisor == 4 && p.on_card);
    p = ip_look_choose("NO LOG CARD", &card);
    CHECK(!strcmp(p.use, "3F8") && p.base == 0x3f8 && p.ports == IpUartPorts && p.divisor == 1 && !p.on_card);
    p = ip_look_choose("LOG CARD BAR", &card);
    CHECK(p.base == 0x3f8);
    card.decode = 0;
    CHECK(ip_look_choose(0, &card).base == 0x3f8);
    card.decode = 1; card.window = 0;
    p = ip_look_choose(0, &card);
    CHECK(p.base == 0x3f8);
    /* What the loader makes of it. A UART at 3F8h that answers does not stand in for a card. */
    CHECK(is(ip_look_refused(0, &p, 0), "LOG CARD CLOSED"));
    CHECK(is(ip_look_refused("LOG CARD BAR", &p, 0), "LOG CARD BAR"));
    CHECK(is(ip_look_refused("CF8 FAULTS", &p, "NO LOG PORT"), "CF8 FAULTS"));
    CHECK(!ip_look_refused("NO LOG CARD", &p, 0));
    CHECK(is(ip_look_refused("NO LOG CARD", &p, "NO LOG PORT"), "NO LOG PORT"));
    card.window = 1;
    p = ip_look_choose(0, &card);
    CHECK(!ip_look_refused(0, &p, 0) && is(ip_look_refused(0, &p, "NO LOG PORT"), "NO LOG PORT"));
    CHECK(ip_look_block(32) - ip_look_block(1) == 31ull * IpLookEach && ip_look_block(1) > IpLookImage + IpLookTables);
}

/* ---- lines ---- */
static void check_lines(void)
{
    static IpLookLine l;
    ip_look_field(&l, "HV:A=", UINT64_C(0x0123456789abcdef));
    ip_look_field(&l, ":B=", 0);
    CHECK(!strcmp(ip_look_end(&l), "HV:A=0123456789ABCDEF:B=0000000000000000\r\n") && l.lines == 1 && !l.used);
    static const uint8_t bytes[] = {0x00, 0x1f, 'A', 0x7e, 0x7f, 0xf0};
    ip_look_bytes(&l, bytes, 6);
    ip_look_text(&l, "|");
    ip_look_ascii(&l, bytes, 6);
    CHECK(!strcmp(ip_look_end(&l), "001F417E7FF0|..A~..\r\n") && l.lines == 2 && !l.cut);
    for (unsigned i = 0; i < IpLookLineMost + 3; ++i) ip_look_char(&l, 'x');
    CHECK(l.cut == 3);
    CHECK(strlen(ip_look_end(&l)) == IpLookLineMost + 2 && l.lines == 3);
    CHECK(!strcmp(ip_look_end(&l), "\r\n") && l.lines == 4);
}

/* ---- PCI ---- */
typedef struct { uint32_t at; uint32_t reg[64]; } Function;
static Function tree[16];
static unsigned tree_count;
static uint32_t reads_past; /* reads of a register outside the 256 bytes of a function */
static Function *add(uint32_t bus, uint32_t device, uint32_t function, uint32_t id, uint8_t header)
{
    Function *f = &tree[tree_count++];
    memset(f, 0, sizeof *f);
    f->at = bus << 16 | device << 11 | function << 8;
    f->reg[0] = id;
    f->reg[3] = (uint32_t)header << 16;
    return f;
}
static uint32_t config(void *ctx, uint32_t address)
{
    (void)ctx;
    if (address & 3 || address >> 24) ++reads_past;
    for (unsigned i = 0; i < tree_count; ++i)
        if (tree[i].at == (address & ~0xffu)) return tree[i].reg[(address & 0xff) / 4];
    return 0xffffffffu;
}
static IpLookFunction found[16];
static unsigned found_count;
static void see_function(void *ctx, const IpLookFunction *f)
{
    (void)ctx;
    if (found_count < 16) found[found_count++] = *f;
}
static const IpLookFunction *at(uint32_t bus, uint32_t device, uint32_t function)
{
    for (unsigned i = 0; i < found_count; ++i)
        if (found[i].at == (bus << 16 | device << 11 | function << 8)) return &found[i];
    return 0;
}
static void check_pci(void)
{
    static IpLookFunction room;
    /* Root bus 0 with a bridge to bus 1, and a second root bus 40h that no bridge names. */
    Function *host = add(0, 0, 0, 0x14801022u, 0);
    host->reg[1] = 0x00100006u; /* Status bit 4: a capability list */
    host->reg[13] = 0x43;       /* the low two bits are not part of the pointer */
    host->reg[0x40 / 4] = 0x5001;
    host->reg[0x50 / 4] = 0x0005;
    Function *bridge = add(0, 1, 0, 0x14831022u, 1);
    bridge->reg[1] = 0x00100007u;
    bridge->reg[6] = 0x00010100u;
    bridge->reg[13] = 0x60;
    bridge->reg[0x60 / 4] = 0x6010; /* points at itself: a circle */
    /* One function: the other seven alias it and must not be seen. */
    for (uint32_t function = 0; function < 8; ++function) add(0, 2, function, 0x11111111u, 0);
    add(1, 0, 0, 0x99229710u, 0x80)->reg[13] = 0x40; /* several functions, no list: Status bit 4 is 0 */
    add(1, 0, 7, 0x99229711u, 0);
    add(0x40, 31, 0, 0x22222222u, 0);
    found_count = 0;
    const uint32_t n = ip_look_pci(config, 0, see_function, 0, &room);
    CHECK(n == 6 && found_count == 6 && !reads_past);
    CHECK(at(0, 0, 0) && at(0, 1, 0) && at(0, 2, 0) && !at(0, 2, 1) && at(1, 0, 0) && at(1, 0, 7) && at(0x40, 31, 0));
    const IpLookFunction *f = at(0, 0, 0);
    CHECK(f && f->caps == 2 && f->cap_id[0] == 1 && f->cap_id[1] == 5 && f->reg[0] == 0x14801022u);
    f = at(0, 1, 0);
    CHECK(f && f->caps == IpLookCaps && f->cap_id[0] == 0x10 && f->reg[6] == 0x00010100u);
    f = at(1, 0, 0);
    CHECK(f && f->caps == 0);
}

/* ---- ACPI ---- */
static uint8_t memory[0x4000];
static const uint8_t *map(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx;
    return pa < 0x1000 || pa >= 0x1000 + sizeof memory || len > 0x1000 + sizeof memory - pa ? 0 : memory + pa - 0x1000;
}
static void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static void sum(uint8_t *p, uint32_t length, unsigned where)
{
    uint8_t s = 0;
    p[where] = 0;
    for (uint32_t i = 0; i < length; ++i) s = (uint8_t)(s + p[i]);
    p[where] = (uint8_t)(0 - s);
}
static uint8_t *table_at(uint32_t offset, const char *name, uint32_t length)
{
    uint8_t *t = memory + offset;
    memcpy(t, name, 4);
    put32(t + 4, length);
    memcpy(t + 16, "OEMTABLE", 8);
    if (length >= 36 && offset + length <= sizeof memory) sum(t, length, 9);
    return t;
}
static struct { uint64_t pa; char name[5]; uint32_t length; int whole; } tables[8];
static unsigned table_count;
static void see_table(void *ctx, uint64_t pa, const uint8_t *header, const uint8_t *table, uint32_t length)
{
    (void)ctx;
    if (table_count >= 8) {
        printf("FAIL: the walk over the tables does not end\n");
        exit(1);
    }
    {
        tables[table_count].pa = pa;
        memcpy(tables[table_count].name, header, 4);
        tables[table_count].length = length;
        tables[table_count].whole = table != 0;
        ++table_count;
    }
}
static void check_acpi(void)
{
    static const char *const in_full[] = {"APIC", "FACP", "IVRS", "MCFG", "WSMT"};
    static const char *const listed[] = {"SSDT", "DSDT", "APIX", "XACP", "HPET"};
    for (unsigned i = 0; i < 5; ++i) {
        CHECK(ip_look_in_full((const uint8_t *)in_full[i]));
        CHECK(!ip_look_in_full((const uint8_t *)listed[i]));
    }
    memset(memory, 0, sizeof memory);
    /* FADT with both DSDT fields: X_DSDT counts. */
    uint8_t *fadt = memory + 0x600;
    put32(fadt + 40, 0x1900);
    put32(fadt + 140, 0x1800);
    table_at(0x600, "FACP", 148);
    table_at(0x800, "DSDT", 48);
    table_at(0x900, "DSDT", 52);
    table_at(0x200, "APIC", 44);
    table_at(0x300, "SSDT", 40);
    table_at(0x400, "HUGE", 0x20000);
    uint8_t *xsdt = memory + 0x100;
    static const uint64_t entry[] = {0x1200, 0x9000000, 0x1300, 0x1400, 0x1600};
    for (unsigned i = 0; i < 5; ++i) put32(xsdt + 36 + 8 * i, (uint32_t)entry[i]);
    table_at(0x100, "XSDT", 36 + 8 * 5);
    uint8_t *rsdp = memory;
    memcpy(rsdp, "RSD PTR ", 8);
    rsdp[15] = 2;
    put32(rsdp + 20, 36);
    put32(rsdp + 24, 0x1100);
    sum(rsdp, 20, 8);
    sum(rsdp, 36, 32);
    table_count = 0;
    CHECK(!ip_look_acpi(0x1000, map, 0, see_table, 0));
    CHECK(table_count == 5);
    CHECK(tables[3].pa == 0x1600 && !strcmp(tables[3].name, "FACP") && tables[4].pa == 0x1800 &&
          !strcmp(tables[4].name, "DSDT") && tables[4].length == 48);
    CHECK(tables[0].pa == 0x1200 && !strcmp(tables[0].name, "APIC") && tables[0].length == 44 && tables[0].whole);
    CHECK(tables[1].pa == 0x1300 && !strcmp(tables[1].name, "SSDT") && tables[1].whole);
    CHECK(!strcmp(tables[2].name, "HUGE") && tables[2].length == 0x20000 && !tables[2].whole);
    table_count = 0;
    xsdt[9] ^= 1; /* its sum */
    const char *why = ip_look_acpi(0x1000, map, 0, see_table, 0);
    CHECK(why && !strcmp(why, "NO XSDT") && !table_count);
    xsdt[9] ^= 1;
    why = ip_look_acpi(0, map, 0, see_table, 0);
    CHECK(why && !strcmp(why, "NO RSDP") && !table_count);
    /* A FADT that names itself as the DSDT is seen once. */
    put32(fadt + 140, 0x1600);
    sum(fadt, 148, 9);
    table_count = 0;
    CHECK(!ip_look_acpi(0x1000, map, 0, see_table, 0) && table_count == 4);
}

/* ---- what the program must never do ---- */
/** A file of the repository with its comments taken out. */
static char *source(const char *path, int comments)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL: cannot read %s\n", path); exit(1); }
    static char room[4][200000];
    static unsigned next;
    char *text = room[next++ & 3];
    size_t n = fread(text, 1, sizeof room[0] - 1, f), kept = 0;
    fclose(f);
    for (size_t i = 0; i < n; ++i) if (text[i] != '\r') text[kept++] = text[i];
    n = kept;
    text[n] = 0;
    if (!comments) return text;
    size_t out = 0;
    for (size_t i = 0; i < n;) {
        if (text[i] == '/' && text[i + 1] == '*') {
            for (i += 2; i < n && !(text[i] == '*' && text[i + 1] == '/'); ++i) {}
            i += 2;
        } else if (text[i] == '/' && text[i + 1] == '/') {
            while (i < n && text[i] != '\n') ++i;
        } else text[out++] = text[i++];
    }
    text[out] = 0;
    return text;
}
static unsigned times(const char *text, const char *word)
{
    unsigned n = 0;
    for (const char *p = text; (p = strstr(p, word)) != 0; ++p) ++n;
    return n;
}
/** Names that the program's source must not hold, and why. `asked`: ip_ask.h may, which looks
 * whether a file is there; check_ask() holds it to that. */
static const struct { const char *word, *what; int asked; } never[] = {
    {"__writemsr", "writes an MSR"}, {"ip_msr_write", "writes an MSR"}, {"IP_MSR_WRITE", "writes an MSR"},
    {"ip_msr_exit", "writes MSRs for a guest"}, {"__svm_", "an SVM instruction: VMRUN, VMMCALL, SKINIT and the rest"},
    {"ip_call", "VMMCALL"}, {"__asm", "an instruction outside this list"}, {"__wbinvd", "WBINVD"}, {"__invd", "INVD"},
    {"__writecr", "writes a control register"}, {"__writedr", "writes a debug register"},
    {"ExitBootServices", "ends boot services"}, {"SetVariable", "writes a variable"}, {"ResetSystem", "resets"},
    {"EFI_BLOCK_IO", "a disk", 1}, {"EFI_DISK_IO", "a disk"}, {"EFI_SIMPLE_FILE_SYSTEM", "a file system", 1},
    {"EFI_FILE", "a file", 1}, {"ReadBlocks", "a disk"}, {"WriteBlocks", "a disk"}, {"OpenVolume", "a file system", 1},
    {"ip_mmcfg_write", "a configuration write"}, {"IP_WAY_WRITE", "a configuration write"},
    {"ip_way_back", "configuration writes"}, {"ip_pci_log_way", "configuration writes"},
    {"IP_PCI_OUT", "a port write"}, {"ip_pci_out", "a port write"}, {"ip_pci_port(", "port writes for a guest"},
    {"AllocatePages", "takes memory for good"}, {"ConnectController", "starts drivers"}, {"DisconnectController", "stops drivers"},
    {"->OpenProtocol(", "can stop a driver"}, {"hide_build(", "closes a device"}, {"shut_build(", "closes a device"},
    {"LoadImage", "starts an image"}, {"StartImage", "starts an image"}, {"EFI_PCI_ROOT_BRIDGE", "configuration writes"},
    {"Pci.Write", "a configuration write"}, {"Io.Write", "a port write"}, {"Mem.Write", "a memory write"},
    {"SerialNumber", "serial numbers"}, {"EFI_SMBIOS", "changes the SMBIOS table"}, {"SetBarAttributes", "changes a BAR"},
    {"__outbyte", "a port write"}, {"__outword", "a port write"}, {"__outbytestring", "a port write"},
    {"__outwordstring", "a port write"}, {"__outdwordstring", "a port write"}, {"IP_LOG_OUT", "a port write"},
};
static void check_source(const char *path, int asks)
{
    const char *text = source(path, 1);
    for (unsigned i = 0; i < sizeof never / sizeof never[0]; ++i)
        if (!(asks && never[i].asked) && strstr(text, never[i].word)) {
            printf("FAIL: %s holds %s: %s\n", path, never[i].word, never[i].what);
            ++failures;
        }
}
/** Code of the look program, the loader and the hypervisor that has to stay as it is: each holds
 * a bound or an order that no host run could show. */
static const struct { const char *code, *what; } stays[] = {
    {"    _disable();\n    __outdword(0xcf8, 0x80000000u | address);\n    const uint32_t value = __indword(0xcfc);\n"
     "    __writeeflags(flags);\n", "interrupts off between CF8h and CFCh"},
    {"static void probe_end(const Probe *p)\n{\n    __lidt((void *)p->firmware);\n    __writeeflags(p->flags);\n}",
     "the firmware's IDT is loaded again"},
    {"    if (__readcr4() >> 23 & 1) return \"SHADOW STACK\";\n    p->flags = __readeflags();",
     "no #GP gate of ours under a shadow stack"},
    {"mp->StartupAllAPs(mp, processor_entry, FALSE, 0, 1000000, 0, 0)", "the other processors get one second"},
    {"if (slot < IpLookCpus) processor_read(&others[slot]);", "no processor writes behind the table"},
    {"msr_known(0xc0010015u, &hwcr) && (hwcr >> 20 & 1) ? \"CF8 FAULTS\"", "HWCR bit 20 is IoCfgGpFault"},
    {"    for (unsigned i = 0; i < 200; ++i) {\n        if (in && in->ReadKeyStroke(in, &key) == EFI_SUCCESS) return;\n"
     "        st->BootServices->Stall(100000);\n    }", "the wait for a key ends after 20 seconds"},
    {"return ip_acpi_readable(m->at, m->bytes, m->stride, pa, len) ? (const uint8_t *)pa : 0;",
     "no table is read outside the firmware's memory map"},
    {"have >> i & 1 ? __readmsr(ip_look_value_msr[i]) : 0;", "another processor reads only what the first read"},
    {"p->cfg_base = have_cfg_base ? __readmsr(0xc0010058u) : 0;", "the same for the base of configuration space"},
    {"have_cfg_base = msr_known(0xc0010058u, &ignored);", "that one is known from a read without fault"},
    {"if (ip_look_value_msr[i] && msr_known(ip_look_value_msr[i], &ignored)) have |= 1u << i;",
     "what the first processor read is what it read without fault"},
    {"if (ip_look_mtrr(msr_number[i]) && !msr_fault[i]) mtrr_list[mtrr_count++] = msr_number[i];",
     "another processor reads no MTRR that faulted"},
    {"bs->SetWatchdogTimer(300, 0x10000, 0, 0)", "the watchdog gets 5 minutes"},
    {"    watchdog();\n    look();\n    pause(\"A key, or 20 seconds, for the next group.\");\n    ip_look_page_stop(&page);\n",
     "each group starts the watchdog and ends with a stop"},
    {"static void pause(const char *question)\n{\n    screen(question);\n    watchdog();\n    wait_for_key(system_table);\n",
     "a stop starts the watchdog and waits, also where the card takes the log"},
    {"        ip_look_page_line(&page, head.used);\n        screen(ip_look_end(&head));\n    }\n",
     "the screen says its part behind each such stop"},
    {"    if (ip_look_page_full(&page, length)) {\n        static IpLookLine head;\n        pause(", "a full screen stops"},
    {"    console_open();\n    show(start, sizeof start - 3);\n    watchdog();\n    msr_read_all();", "the text mode is chosen before the first line"},
    {"        if (out->SetMode(out, (UINTN)best) == EFI_SUCCESS) break;\n        size[best] = 0;\n",
     "a mode that cannot be set is asked once"},
    {"    wait_for_key(system_table);\n    console_back(); \n    \n    return EFI_ABORTED;\n}",
     "the old text mode is set again on the way back, behind the last wait"},
    {"    const uint32_t length = line.used;\n    const char *t = ip_look_end(&line);\n    show(t, length);\n    ip_log_text(&port, t);\n",
     "each line is counted, shown, and goes whole to the serial port"},
    {"    show(ip_look_end(&brief), length);\n    ip_log_text(&port, ip_look_end(&line));\n", "the serial port gets the whole hash"},
    {"out->QueryMode(out, (UINTN)out->Mode->Mode, &columns, &rows)", "the size of the screen is that of its mode"},
    {"    group(look_log, 0);\n    group(look_cpuid, 0);\n    group(look_msr, 0);\n    group(look_firmware, 0);\n    group(look_map, 0);\n"
     "    group(look_tables, 0);\n    group(look_hashes, 1);\n    group(look_pci, 0);\n    group(look_net, 1);\n    group(look_other, 1);\n"
     "    group(look_boots, 1);\n    group(look_cpus, 0);\n    group(look_clock, 0);\n    group(look_would, 1);\n    group(look_link, 1);\n",
     "no group goes without its stop, and those that decide something stop at each full screen"},
    {"text(\":LISTED=\"); text(ip_boot_listed(boot_order, boot_order_bytes, boot_order_known, number));",
     "LISTED is what BootOrder says"},
    {"    watchdog();\n    look_log();\n    said(\"HV:LOOK:WOULD:GO=\", go);\n    const uint64_t lines",
     "the choice of the port and the loader's answer are said at the end"},
    {"if (ask_have >> i & 1) p->msr[i] = __readmsr(ip_alike_msr[i]);", "another processor reads only what the first read"},
    {"        if (ip_msr_read(msr, &value)) continue;\n        ask_types.msr[ask_types.count] = msr;",
     "another processor reads no memory type register that faulted"},
    {"mp->StartupThisAP(mp, ask_record_there, i, 0, 1000000, &ask_other, 0)", "another processor gets one second"},
    {"mp->StartupThisAP(mp, ask_tsc_there, i, 0, 1000000, &there, 0)", "the same for its TSC"},
    {"mp->StartupThisAP(mp, shut_there, i, 0, 1000000, &other, 0)", "and for what it says about configuration space"},
    {"    why = probe_begin(&probe);\n    if (why) return why;\n    first.has = !ip_msr_read(0xc0010058u, &first.base);\n"
     "    probe_end(&probe);\n", "a processor without C001_0058h does not fault in the loader's question about `link`"},
    {"    if (t->has) t->base = __readmsr(0xc0010058u);\n", "nor does another one there"},
    {"    text(head); text(why ? why : \"OK\"); field(\":PORT=\", at);\n", "OK about `link` stands only where nothing refused"},
    {"    const char *why = ask_link(at, 0);\n    link_said(\"HV:LOOK:WOULD:LINK=\", at, stand_in, why);\n"
     "    if (why && ip_look_same(why, \"LINK NOT ALONE\")) {\n        why = ask_link(at, 1);\n"
     "        link_said(\"HV:LOOK:WOULD:LINK:SHARED=\", at, stand_in, why);\n    }\n"
     "    said(\"HV:LOOK:WOULD:LINK:NOT ASKED=\", \"GAP,TABLES,WINDOWS,TWO DEVICES,IN USE,NET,IOMMU\");\n}",
     "each answer about `link` is the one that was given, and what was not asked stands below"},
    {"    IpIommuAnswer a = ip_iommu_would(&q);\n    if (!a.why) a = ip_iommu_ask(&q, &unit[0].more, &demand);\n"
     "    if (!a.why) a.why = ask_unit(view, rsdp, &memory_map, unit[0].at >> 8, &hide);\n"
     "    if (!a.why) a.why = ivrs_ask(&tables, rsdp, &lists);\n"
     "    if (!a.why && link_processors && ip_look_same(link_processors, \"CF8 TRAPS\")) a.why = link_processors;\n"
     "    if (!a.why) a.why = ask_leave(view, rsdp, &memory_map);\n"
     "    text(\"HV:LOOK:WOULD:IOMMU=\"); text(a.why ? a.why : \"OK\");\n",
     "OK about the IOMMU stands only where nothing refused, also not what the loader asks besides"},
    {"        why = link_processors = ask_processors(bs, &memory, ids, census.count, 1);\n"
     "        if (why && ip_look_same(why, \"CF8 TRAPS\") && !(choice.on_card && !port_stop))\n"
     "            why = ask_processors(bs, &memory, ids, census.count, 0);\n",
     "the answer with the I/O traps is kept for `link` and the IOMMU, also where the plain loader is asked for again"},
    {"        look_admit(p, !wanted);\n        would_iommu(p, &view);\n    }\n    if (!nets) {\n", "the IOMMU is asked about for each port that is"},
    {"        would_iommu(0, &view);\n    }\n", "and without any port too"},
    {"    q.units = units;\n    q.id = unit[0].at >> 8;\n    q.block = unit[0].block;\n    q.head = unit[0].more.head;\n"
     "    q.registers = &unit[0].registers;\n    q.port = p ? p->f->at >> 8 : IP_IOMMU_NO_PORT;\n    q.ivrs = ivrs_stop;\n"
     "    q.table = ivrs;\n    q.len = ivrs_bytes;\n    q.own = own_at;\n    q.own_bytes = own_bytes;\n"
     "    IpIommuAnswer a = ip_iommu_would(&q);\n",
     "the IOMMU is judged by what was read of it, with its place and the port's as DeviceIDs"},
    {"block = free_below(UINT64_C(1) << 32, (2 * bytes + 0x1000) >> 12), low = free_below(0x100000, 1);\n"
     "    own_at = block;\n    own_bytes = block ? 2 * bytes + 0x1000 : 0;\n",
     "the memory that IVRS may not name is the piece that the loader would ask for"},
    {"        for (uint32_t i = 0; i < blocks; ++i, ++units) {\n", "each capability block counts as an IOMMU"},
    {"= ip_link_iommus(ip_card_read, 0, f->at, block, LookUnits);", "a function hands out no more of them than there is room for"},
    {"            if (units >= LookUnits) continue;", "and no more are kept than there is room for"},
    {"            unit[units].at = f->at;\n            unit[units].block = block[i];\n", "and is kept with its function"},
    {"of_class += functions.f[i].class_code >> 16 == 0x0806;", "the functions that are counted have the IOMMU's class"},
    {"        unit[i].more = ip_iommu_block(ip_card_read, 0, unit[i].at, unit[i].block.capability);\n"
     "        ip_iommu_registers(unit_read, &unit[i].block, unit[i].more.head, r);\n", "each unit is read at its own place"},
    {"    small(\":EFRSUP=\", b->head >> 27 & 1); small(\":IOTLB=\", b->head >> 24 & 1); small(\":PABITS=\", b->misc >> 8 & 0x7f);\n"
     "    small(\":VABITS=\", b->misc >> 15 & 0x7f); end();\n", "the fields of the block (48882 Rev. 3.11 pp. 206, 209, 210)"},
    {"            small(\":LEVELS=\", ip_iommu_levels(r->features)); small(\":HASUP=\", r->features >> 49 & 1);\n"
     "            small(\":HDSUP=\", r->features >> 52 & 1); small(\":IASUP=\", r->features >> 6 & 1);\n"
     "            small(\":PCSUP=\", r->features >> 9 & 1); small(\":HTIGNORE=\", r->features2 >> 11 & 1); end();\n",
     "the fields of the feature registers (48882 Rev. 3.11 pp. 225-228, 250)"},
    {"    look_extended(at);\n    for (uint32_t i = 0; i < p->bridges; ++i) look_extended(functions.f[p->way[i]].at);\n",
     "ACS and ATS of the port and of each bridge above it"},
    {"        page_at = ip_pci_page(&one, at >> 8);\n", "from the page of that very function"},
    {"        if (ivrs_holds.memory++ >= LookIvrsMemory) return;\n", "the lines that a table can cause are bounded: memory ranges"},
    {"        if (ivrs_holds.units++ >= LookIvrs) return;\n", "units"},
    {"        if (ivrs_holds.aliases++ >= LookIvrs) return;\n", "aliases"},
    {"    said(head, why);\n    if (!go) go = why;\n", "the first refusal is the answer, not the last"},
    {"    watchdog();\n    wait_for_key(system_table);\n", "the last wait starts the watchdog"},
    {"if (limit < 14 * 16 - 1 || limit >= sizeof probe_idt) {", "no IDT is copied that is longer than ours"},
    {"if (!why && hides) why = ip_pci_trapped(&p->msr[IpAlikeTrap]);", "I/O traps refuse where a device is hidden"},
    {"open += (uint32_t)ip_alike_smm_open(&ask_other);", "every processor is asked for SmmLock"},
    {"if (a->value[i] == b->value[i] && a->id[i] == b->id[i] && a->kind[i] == b->kind[i]) continue;",
     "another value is a difference"},
    {"if (status == EFI_SUCCESS) *switched = io;", "a card that was switched on is remembered"},
    {"    ip_log_drain(&port);\n    ip_card_back(card_switched);\n", "the look program switches it off, behind its last line"},
    {"    map_drop(bs, &memory_map);\n    ip_card_back(card_switched);\n", "so does a refusal"},
    {"    if (own_low.pages) bs->FreePages(own_low.at, own_low.pages);\n"
     "    if (own_block.pages) bs->FreePages(own_block.at, own_block.pages);\n", "a refusal gives its memory back"},
    {"    wait_for_key(system_table);\n    return EFI_ABORTED;\n}", "a refusal is no success for the boot manager"},
    {"    ip_idt_gate(ip_hv->idt, 2, (uint64_t)ip_end_gate, IpSelCode, 0);\n"
     "    ip_idt_gate(ip_hv->idt, 18, (uint64_t)ip_end_gate, IpSelCode, 0);\n"
     "    ip_idt_gate(ip_hv->idt, 30, (uint64_t)ip_end_sx_gate, IpSelCode, 0);\n",
     "an NMI, a machine check and an INIT return in the wait for the reset"},
    {"    if (vm_cr & 2) __writemsr(0xc0010114u, vm_cr & ~UINT64_C(2));\n    \n    __svm_stgi();\n"
     "    __lidt((void *)no_idt);\n", "no INIT is redirected at the shutdown, and GIF is 1"},
    {"    if (before == 2) {\n        ip_others_stop(c);\n        ip_end_gates();\n        ip_reset_all(0);\n    }\n",
     "the third fault resets the machine without a word"},
    {"    if (write && !ip_msr_find(msr)) {\n"
     "        const uint32_t n = (uint32_t)_InterlockedIncrement(&hv->unlisted);\n        if (ip_gets_line(n)) {",
     "a write of an MSR in no list is said, with one count for all processors"},
    {"ip_field(\":N=\", n); ip_out(\"\\r\\n\");\n            if (c->sx) return 0;",
     "an INIT taken in that line ends the exit before the instruction"},
    {"    if (c) {\n        c->ends = 1;\n        ++c->faults;\n    }\n", "the lines of a fault go out whole"},
    {"    if (!c->sx) c->init = __rdtsc();", "the first INIT of a leave gives its time"},
    {"const uint64_t closed = __rdtsc() - c->init;", "CLOSED counts from that INIT"},
    {"    if (hv->board.stop) ip_halt(c); \n    if (!c->index) ip_restart();\n", "the INIT of a stop ends in the halt"},
    {"if (!c->sx && c->exits >= 4096 && !(c->exits & (c->exits - 1))", "no line about exits goes out in front of a closing"},
    {"static int ip_gets_line(uint32_t n) { return n <= 32 || !(n & (n - 1)); }", "the lines that a guest can cause are bounded"},
    {"    ip_reset();\n    ip_stop(\"INIT OF PROCESSOR 0\");", "an INIT for processor 0 resets by the same ports"},
    {"    ip_others_stop(ip_cpu());\n    ip_out(\"HV:IP:INIT:FIRST\\r\\n\");", "but not a machine that another processor stops"},
    {"    ip_log_drain(&ip_log);\n#if HV_IP_PACKETS\n    if (c) ip_packets_last(c);\n#endif\n    if (ip_hv) {\n        ip_end_gates();\n",
     "the PC gets the text of a stop before the wait for the reset"},
    {"    ip_log_drain(&ip_log);\n#if HV_IP_PACKETS\n    ip_packets_last(ip_cpu());\n#endif\n}\n", "and the line of a reset before the reset"},
    {"    ip_log_drain(&ip_log);\n#if HV_IP_PACKETS\n    ip_packets_last(c);\n#endif\n    ip_end_gates();\n",
     "and the line of a machine that goes off before it does"},
    {"    if (left) { ip_out(\"HV:IP:PACKETS:LEFT=\"); ip_out(left); ip_out(\"\\r\\n\"); }\n    if (why) ip_stop(why);\n",
     "no guest runs without a network port and a PC that has the key"},
    {"    screen(\"HV:IP: taking over the machine\\r\\n\");\n#if HV_IP_PACKETS == 1\n    screen(link_wait_text);\n#endif\n",
     "what to do if no PC answers is on the screen before the entry"},
    {"    screen(\"HV:IP: looking for the screen\\r\\n\");\n    static IpScreen screens;\n    if (!why) why = screens_find(memory.pat, &screens, 1);\n",
     "the first look at the screen is behind the loader's first text"},
    {"    screen(link_wait_text);\n#endif\n#if HV_IP_SCREEN \n    static IpScreen now;\n    why = screens_find(memory.pat, &now, 0);\n"
     "    if (!why && !ip_screen_alike(&screens, &now)) why = \"SCREEN CHANGED\";\n    if (why) return why;\n#endif\n"
     "    ip_field(\"HV:IP:ENTER:RIP=\"",
     "and the second one behind its last, with a refusal before the entry"},
    {"#if HV_IP_LINK && HV_IP_LINK_START != 1\n    map_drop(bs, &memory_map);\n"
     "    (void)wait_for_key; (void)ip_card_back; (void)port_back; \n    link_stays(system_table, name);\n}\n#else\n",
     "a refusal with a closed port does not go back to the firmware, which would start the next entry"},
    {"hidden[2] = {{block, bytes, block + bytes}, {low, 0x1000, block + 2 * bytes}};",
     "the low page has a page of its own that is shown for it, behind those of the block"},
    {"        if (stock_memory_pat_index(view, ip_pci_page(h, at)) < 0) return \"PCI MCFG NOT MAPPED\";\n",
     "no configuration space is read by memory that the firmware has not mapped"},
    {"    const int file = why || ip_shut_names_file(&o);\n    options[kind].files += (uint32_t)file;\n",
     "FILES counts the options that name a file"},
    {"text(ip_boot_kind[k]); small(\"=\", options[k].files); small(\"/\", options[k].seen);\n",
     "FILES prints how many options name a file, and of how many"},
    {"    place[places++] = p->f->at;\n    for (uint32_t i = 0; i < p->bridges; ++i) place[places++] = functions.f[p->way[i]].at;\n",
     "HEST is asked about the port and about each bridge above it"},
    {"        if (entry) bs->FreePool(entry);\n", "the list of those who have the port open is given back"},
    {"    if (stand_in) text(\":STAND IN\");\n", "an answer about another controller says so"},
    {"    if (link_processors && ip_look_same(link_processors, \"CF8 TRAPS\")) return link_processors;\n",
     "I/O traps that the loader refuses are refused here"},
};
/** Does `first` stand in the text, and in front of the first `then`? */
static int before(const char *text, const char *first, const char *then)
{
    const char *a = strstr(text, first), *b = strstr(text, then);
    return a && b && a < b;
}
/** The questions to the file systems open one file for reading and close it again. */
static void check_ask(void)
{
    const char *ask = source("firmware/ip_ask.h", 1);
    CHECK(times(ask, "->Open(") == 1 && strstr(ask, "root->Open(root, &file, boot_path, EFI_FILE_MODE_READ, 0)"));
    CHECK(times(ask, "EFI_FILE_MODE_") == 1 && times(ask, "->OpenVolume(") == 1);
    CHECK(strstr(ask, "if (has) file->Close(file);") && strstr(ask, "root->Close(root);\n    return has;"));
    static const char *const writes[] = {"->Write", "->Delete", "->SetInfo", "->Flush", "->Read", "->Reset", "->SetPosition"};
    for (unsigned i = 0; i < sizeof writes / sizeof writes[0]; ++i) CHECK(!strstr(ask, writes[i]));
}
static void check_never(void)
{
    static const char *const holds[] = {"firmware/ip_look.c", "firmware/ip_log_card.h", "firmware/ip_firmware.h", "firmware/ip_ask.h",
                                        "firmware/ip_same.h", "firmware/ip_loader.c", "firmware/ip_host.h", "firmware/ip_processors.h",
                                        "firmware/ip_shut_ask.h", "firmware/ip_shut_host.h", "firmware/ip_look_screen.h"};
    enum { Holds = sizeof holds / sizeof holds[0] };
    for (unsigned i = 0; i < sizeof stays / sizeof stays[0]; ++i) {
        unsigned h = 0;
        while (h < Holds && !strstr(source(holds[h], 1), stays[i].code)) ++h;
        if (h < Holds) continue;
        printf("FAIL: %s: the code is gone\n", stays[i].what);
        ++failures;
    }
    /* All that can be asked is asked before memory is taken, which a refusal may not undo whole. */
    static const char *const asks[] = {"why = ask_hide(", "why = ask_state(", "why = look_steady(", "why = volumes_ask(", "why = ask_processors(",
                                       "why = unit_ask(", "why = unit_room(", "why = ask_unit(", "why = ivrs_ask(", "why = ask_leave("};
    const char *loader = source("firmware/ip_loader.c", 1);
    /* The mode of the APICs is changed behind all of them, and what was read in the old mode is read again. */
    for (unsigned i = 0; i < sizeof asks / sizeof asks[0]; ++i) CHECK(before(loader, asks[i], "why = x2_leave("));
    CHECK(before(loader, "why = x2_leave(", "AllocatePages("));
    /* A call to a processor that never returns leaves this as the last text on the screen. */
    CHECK(before(loader, "        screen(\"HV:IP: leaving x2APIC mode, one processor after the other ...\");", "why = x2_leave("));
    CHECK(strstr(loader, "        why = x2_leave(bs, &memory, ids, cpus);\n        if (!why) screen(\" done\\r\\n\");\n"
                         "        if (!why) why = look_at(&look_before, 1);\n"
                         "        if (!why) why = probe_begin(&probe);\n        if (!why) {\n            ip_msr_guest_init(&cpu, &guest);\n"
                         "            probe_end(&probe);\n            apic_base = __readmsr(0x1b);\n"));
    /* A refusal sets it back before anything else, and goes no further if that fails. */
    CHECK(strstr(loader, "static EFI_STATUS refuse(const char *name)\n{\n#if ASK_MODES\n"
                         "    if (x2_cpu) screen(\"\\r\\nHV:IP: setting back what was changed on the processors ...\");\n"
                         "    const char *worse = x2_back(bs);\n"));
    CHECK(before(loader, "        for (;;) bs->Stall(1000000);\n", "wait_for_key(system_table);"));
    CHECK(before(loader, "        (void)bs->SetWatchdogTimer(0, 0x10000, 0, 0);", "        for (;;) bs->Stall(1000000);\n"));
    /* Behind every driver that the loader has the firmware start, for each can install the table anew. */
    CHECK(before(loader, "    (void)connect_all();\n", "why = ivrs_out(") && before(loader, "why = ivrs_out(", "bs->StartImage("));
    /* The look program names the reason that the loader would meet first. */
    const char *look = source("firmware/ip_look.c", 1);
    CHECK(before(look, "why = ask_hide(", "would_state();") && before(look, "would_state();", "look_steady()") &&
          before(look, "look_steady()", "\"NO MEMORY BELOW 4 GIB\""));
    check_source("firmware/ip_look.c", 0);
    check_source("firmware/ip_look.h", 0);
    check_source("firmware/ip_look_screen.h", 0);
    check_source("firmware/ip_log_card.h", 0); /* shared with ip_loader.c, as the next three */
    check_source("firmware/ip_firmware.h", 0);
    check_source("firmware/ip_same.h", 0);
    check_source("firmware/ip_shut_ask.h", 0);
    check_source("firmware/ip_ask.h", 1);
    check_ask();
    /* The headers it takes code from: inline functions there write no register either. */
    static const char *const headers[] = {
        "firmware/amd_vi_ivrs.h", "firmware/ip_acpi.h", "firmware/ip_acpi_without.h", "firmware/ip_admit.h", "firmware/ip_alike.h", "firmware/ip_ask.h", "firmware/ip_clock.h",
        "firmware/ip_firmware.h", "firmware/ip_iommu_ask.h", "firmware/ip_iommu_map.h", "firmware/ip_iommu_walk.h", "firmware/ip_ivrs.h",
        "firmware/ip_log_pci.h", "firmware/ip_look_boot.h", "firmware/ip_look_iommu.h", "firmware/ip_look_link.h",
        "firmware/ip_look_net.h", "firmware/ip_look_page.h", "firmware/ip_look_screen.h", "firmware/ip_look_shut.h",
        "firmware/ip_look_smbios.h", "firmware/ip_map.h",
        "firmware/ip_msr.h", "firmware/ip_same.h", "firmware/ip_shut.h", "firmware/ip_shut_ask.h", "firmware/ip_shut_moves.h",
        "firmware/ip_shut_record.h", "firmware/ip_state.h", "firmware/ip_tables.h", "firmware/ip_volume.h", "firmware/stock_memory_type.h"};
    static const char *const writes[] = {"__writemsr", "__writecr", "__wbinvd", "__invd", "__svm_", "__out"};
    for (unsigned h = 0; h < sizeof headers / sizeof headers[0]; ++h) {
        const char *text = source(headers[h], 1);
        for (unsigned w = 0; w < sizeof writes / sizeof writes[0]; ++w)
            if (strstr(text, writes[w])) {
                printf("FAIL: %s holds %s\n", headers[h], writes[w]);
                ++failures;
            }
    }
    const char *c = source("firmware/ip_look.c", 1), *card = source("firmware/ip_log_card.h", 1);
    /* The one port written here is CF8h with the enable bit; the UART's are ip_log.h's. */
    CHECK(!strstr(c, "__out"));
    CHECK(times(card, "__outdword") == 1 && times(card, "__outdword(0xcf8, 0x80000000u | address);") == 1);
    CHECK(!strstr(source("firmware/ip_look.h", 1), "__out"));
    /* The one change of a PCI function: its I/O decode, switched on and off by the firmware. */
    CHECK(times(c, "Attributes(") == 1 && times(c, "io->GetBarAttributes(io, bar, 0, &list)") == 1 && times(card, "Attributes(") == 2 &&
          times(card, "Attributes(io, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_IO, 0)") == 1 &&
          times(card, "Attributes(switched, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_IO, 0)") == 1);
    /* The SMBIOS table goes to the walk and nowhere else, and that hands out four types
     * (ip_look_smbios_test.c). Of a load option the raw bytes go to ip_boot_option() only. */
    const char *names = strstr(c, "static void look_names(void)"), *entry = strstr(c, "static void see_option(");
    CHECK(names && times(c, "ip_smbios_walk(") == 1 && strstr(names, "ip_smbios_walk(table, bytes, see_named, 0, &count)"));
    CHECK(entry && times(c, "ip_boot_option(") == 1 && strstr(entry, "ip_boot_option(value, (uint32_t)size, &o)"));
    static char body[4000];
    const char *close = entry ? strstr(entry, "\n}\n") : 0;
    CHECK(close && close - entry < (ptrdiff_t)sizeof body);
    if (close && close - entry < (ptrdiff_t)sizeof body) {
        memcpy(body, entry, (size_t)(close - entry)); /* its size, its reading, its parsing: no fourth use */
        CHECK(times(body, "value") == 4 && strstr(body, "static uint8_t value[4096];") && strstr(body, "sizeof value;") &&
              strstr(body, "GetVariable(name, guid, 0, &size, value)"));
    }
    /* Nothing comes to the screen past the count of its rows but the questions and PART. */
    const char *shows = source("firmware/ip_look_screen.h", 1);
    CHECK(times(shows, "OutputString(") == 1 && times(shows, "screen(") == 5 && !strstr(c, "OutputString(") && times(c, "screen(") == 1);
    /* One way back to the firmware, so the text mode is set again on each. */
    const char *entered = strstr(c, "EFI_STATUS EFIAPI EfiMain(");
    CHECK(entered && times(entered, "return ") == 1 && times(shows, "SetMode(") == 2 && !strstr(c, "SetMode(") && times(c, "->Exit(") == 0);
    /* One place reads the IOMMU's registers, behind three questions about that very address: Enable, mapped
     * to itself, uncached. The other read is of the firmware's page tables. */
    CHECK(times(c, "(const volatile uint64_t *)") == 2 && times(c, "ip_iommu_registers(unit_read, ") == 1 &&
          strstr(c, "    if (!u->enabled) return \"NOT ENABLED\";\n    if (!u->base) return \"NOT MAPPED\";\n"
                    "    const uint64_t at = u->base + offset;\n    const char *why = device_closed(at);\n    if (why) return why;\n"
                    "    *value = *(const volatile uint64_t *)at;\n    return 0;\n}") &&
          strstr(c, "    if (!at || stock_memory_pat_index(&view, at) < 0) return \"NOT MAPPED\";\n"
                    "    return stock_mtrr_type(&memory.mtrr, at) & 7 ? \"NOT UNCACHED\" : 0;\n}"));
    /* Configuration space by memory: behind the same two questions and the comparison with the ports. */
    CHECK(times(c, "ip_mmcfg_read(") == 2 && times(c, "page_read") == 2 &&
          strstr(c, "        why = device_closed(page_at);\n    }\n"
                    "    if (!why && ip_mmcfg_read(page_at) != ip_card_read(0, at)) why = \"PCI MCFG DIFFERS\";\n") &&
          before(c, "if (why) { text(\":STOP=\"); text(why); end(); return; }\n    ip_iommu_extended(", "ip_iommu_extended("));
    /* The answer about `link` is the loader's: its rule for the place, and its two steps in its order. */
    CHECK(strstr(c, "why = ip_shut_way(l, link_port.at, link_port.visible, s);") && times(c, "shut_choose(") == 1 &&
          times(c, "shut_ask(") == 1 && before(c, "shut_choose(", "shut_ask(") && strstr(c, "if (!ask_have) return \"NOT ASKED\";"));
    /* MSVC's __cpuid and __readmsr read only; nothing else reaches the processor. */
    CHECK(strstr(c, "return EFI_ABORTED;") && !strstr(c, "return EFI_SUCCESS;"));
    /* The build links the access routines and nothing else. ip_pci_hide.h and ip_pci_way.h hold
     * writes as well: that none is used shows in the names above and in check_object(). */
    const char *build = source("firmware/build.cmd", 0);
    CHECK(strstr(build, ") else if defined IP_LOOK (\n  set \"SRC=ip_look\"\n  set \"EXTRA_ASM=ip_msr_access ip_selectors ip_pci_access\"\n"
                        "  set \"EXTRA_OBJ_PREFIX=build\\ipk_\"\n) else"));
}

/* ---- the built program ---- */
static uint8_t *file(const char *path, size_t *size)
{
    static uint8_t room[2][1 << 20];
    static unsigned next;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t *data = room[next++ & 1];
    *size = fread(data, 1, sizeof room[0], f);
    fclose(f);
    return data;
}
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/** What the object asks another one for: the two names of ip_msr_access.asm that read,
 * ip_selectors, the one name of ip_pci_access.asm that reads, and __ImageBase, which is the
 * linker's own and no code (jump tables). */
static void check_object(const uint8_t *obj, size_t size)
{
    const uint32_t symbols = le32(obj + 8), count = le32(obj + 12);
    CHECK(symbols && symbols + 18ull * count <= size);
    if (!symbols || symbols + 18ull * count > size) return;
    const char *strings = (const char *)obj + symbols + 18ull * count;
    unsigned imports = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *s = obj + symbols + 18ull * i;
        i += s[17];
        if (s[16] != 2 || s[12] || s[13] || le32(s + 8)) continue; /* external and undefined */
        char name[64] = {0};
        if (le32(s)) memcpy(name, s, 8);
        else snprintf(name, sizeof name, "%s", strings + le32(s + 4));
        if (!strcmp(name, "__ImageBase")) continue;
        ++imports;
        if (strcmp(name, "ip_msr_read") && strcmp(name, "ip_msr_gp_gate") && strcmp(name, "ip_selectors") &&
            strcmp(name, "ip_mmcfg_read")) {
            printf("FAIL: the object imports %s\n", name);
            ++failures;
        }
    }
    CHECK(imports == 4);
}

/** Are the bytes at `i` the distance of a near CALL or JMP (E8h, E9h) that ends in the same code? Such a
 * distance can look like an instruction: E8 0F 30 00 00 calls what is 300Fh further on. */
static int is_distance(const uint8_t *efi, uint32_t start, uint32_t length, uint32_t i)
{
    if (i == start || i + 4 > start + length || (efi[i - 1] != 0xe8 && efi[i - 1] != 0xe9)) return 0;
    const int64_t target = (int64_t)i + 4 + (int32_t)le32(efi + i);
    return target >= (int64_t)start && target < (int64_t)start + length;
}
/** The same for a 64-bit LEA of an address in the image: REX.W, 8Dh, and a ModRM byte with mod 0 and r/m 5, behind which
 * the distance from the next instruction stands. 48 8D 3D 0F 22 FF FF is no MOV to a control register.
 * @param rva of the byte at `i`. @param image SizeOfImage. */
static int is_address(const uint8_t *efi, uint32_t start, uint32_t length, uint32_t i, uint32_t rva, uint32_t image)
{
    if (i < start + 3 || i + 4 > start + length) return 0;
    if ((efi[i - 3] & 0xf8) != 0x48 || efi[i - 2] != 0x8d || (efi[i - 1] & 0xc7) != 5) return 0;
    const int64_t target = (int64_t)rva + 4 + (int32_t)le32(efi + i);
    return target >= 0 && target < (int64_t)image;
}
/** The assembly that is linked in, before any distance is in it: every WRMSR of the code counts here, also
 * one that is_distance() would take for a part of a CALL. Of C code the source is checked. */
static void check_access(void)
{
    static const struct { const char *path; unsigned wrmsr; } from[] = {
        {"build/ipk_ip_msr_access.obj", 1}, {"build/ipk_ip_selectors.obj", 0}, {"build/ipk_ip_pci_access.obj", 0}};
    for (unsigned f = 0; f < sizeof from / sizeof from[0]; ++f) {
        size_t size = 0;
        const uint8_t *obj = file(from[f].path, &size);
        unsigned code = 0, wrmsr = 0;
        for (unsigned s = 0; obj && s < (obj[2] | (unsigned)obj[3] << 8); ++s) {
            const uint8_t *h = obj + 20 + 40 * s; /* an object has no optional header */
            if (!(le32(h + 36) & 0x20000000u)) continue; /* executable */
            const uint32_t length = le32(h + 16), start = le32(h + 20);
            code += length != 0;
            for (uint32_t i = start; i + 2 <= start + length && i + 2 <= size; ++i) wrmsr += obj[i] == 0x0f && obj[i + 1] == 0x30;
        }
        if (code && wrmsr == from[f].wrmsr) continue;
        printf("FAIL: %s has %u sections of code and %u of WRMSR, %u expected\n", from[f].path, code, wrmsr, from[f].wrmsr);
        ++failures;
    }
}
/** Instructions that the image must not hold. WRMSR stands once: ip_msr_write(), which
 * is linked with ip_msr_read() and which the object above does not ask for. */
static void check_image(const uint8_t *efi, size_t size)
{
    const uint32_t pe = le32(efi + 0x3c);
    const unsigned sections = efi[pe + 6] | efi[pe + 7] << 8, optional = efi[pe + 20] | efi[pe + 21] << 8;
    static const struct { const char *name; uint8_t byte[3]; unsigned length, allowed; } op[] = {
        {"WRMSR", {0x0f, 0x30}, 2, 1}, {"WBINVD", {0x0f, 0x09}, 2, 0}, {"INVD", {0x0f, 0x08}, 2, 0},
        {"VMRUN", {0x0f, 0x01, 0xd8}, 3, 0}, {"VMMCALL", {0x0f, 0x01, 0xd9}, 3, 0},
        {"SKINIT", {0x0f, 0x01, 0xde}, 3, 0}, {"MOV to CRn", {0x0f, 0x22}, 2, 0}};
    unsigned counted[sizeof op / sizeof op[0]] = {0}, code = 0;
    for (unsigned s = 0; s < sections; ++s) {
        const uint8_t *h = efi + pe + 24 + optional + 40 * s;
        if (!(le32(h + 36) & 0x20000000u)) continue; /* executable */
        const uint32_t length = le32(h + 8) < le32(h + 16) ? le32(h + 8) : le32(h + 16), start = le32(h + 20);
        ++code;
        for (uint32_t i = start; i + 3 <= start + length && i + 3 <= size; ++i)
            for (unsigned o = 0; o < sizeof op / sizeof op[0]; ++o)
                counted[o] += !memcmp(efi + i, op[o].byte, op[o].length) && !is_distance(efi, start, length, i) &&
                              !is_address(efi, start, length, i, le32(h + 12) + (i - start), le32(efi + pe + 24 + 56));
    }
    CHECK(code);
    for (unsigned o = 0; o < sizeof op / sizeof op[0]; ++o)
        if (counted[o] != op[o].allowed) {
            printf("FAIL: the image holds %u of %s, %u expected\n", counted[o], op[o].name, op[o].allowed);
            ++failures;
        }
}

int main(void)
{
    check_cpuid();
    check_msrs();
    check_choice();
    check_lines();
    check_pci();
    check_acpi();
    check_never();
    size_t obj_size = 0, efi_size = 0;
    const uint8_t *obj = file("build/IPLOOK.obj", &obj_size), *efi = file("build/IPLOOK.EFI", &efi_size);
    if (obj && efi) {
        check_object(obj, obj_size);
        check_image(efi, efi_size);
        check_access(); /* last: file() has room for two */
    } else printf("not run: the object and image checks (no build\\IPLOOK.obj and .EFI)\n");
    size_t loader_size = 0;
    const uint8_t *loader = file("build/IPLOAD0.EFI", &loader_size); /* SizeOfImage is what the loader copies */
    if (loader) CHECK(le32(loader + le32(loader + 0x3c) + 24 + 56) <= IpLookImage);
    if (failures) { printf("ip_look_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_test: ok%s\n", obj && efi ? " with object and image" : "");
    return 0;
}
