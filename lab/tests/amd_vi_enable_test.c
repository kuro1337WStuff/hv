/* Host only. From the repository root (VS x64 developer prompt):
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\amd_vi_enable_test.c /Fobuild\amd_vi_enable_test.obj /Febuild\amd_vi_enable_test.exe && build\amd_vi_enable_test.exe
 *
 * The IOMMU here is a fake: a register file that records every write, runs
 * the command buffer when the tail register is written, and counts
 * violations of the rules in AMD IOMMU specification 48882 rev 3.11
 * sections 2.3.1, 2.4 and 3.4 with its own literal offsets and bit
 * positions. Passing shows the sequence the code issues, not that any
 * hardware accepts it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/amd_vi_enable.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(EXIT_FAILURE); \
} } while (0)

#define BIT(n) (UINT64_C(1) << (n))
enum { MAX_WRITES = 2048, MAX_COMMANDS = 70000, RING_ENTRIES = 256 };

static const uint64_t DEVTAB_SPA = UINT64_C(0x10000000);
static const uint64_t RING_SPA = UINT64_C(0x10200000);
static const uint64_t EVENT_SPA = UINT64_C(0x10300000);
static const uint64_t CELL_SPA = UINT64_C(0x10400008);

typedef struct { uint32_t offset; uint64_t value; } Write;
typedef struct { uint64_t q0, q1; } Command;

typedef struct {
    /* Register state. */
    uint64_t devtab, cmd_base, event_base, control, excl_base, excl_limit, efr;
    uint64_t cmd_head, cmd_tail, event_head, event_tail;
    /* Simulated system memory the IOMMU reaches. */
    uint64_t *ring;
    volatile uint64_t *cell;
    uint64_t cell_spa;
    /* Behaviour switches. */
    int ia_sup, command_stopped, event_stopped, stall, halted;
    uint64_t lingering;         /* Status Run bits still reported while Control has IommuEn clear */
    /* Observations. */
    uint64_t last_status;
    Write writes[MAX_WRITES];
    unsigned write_count, reads, status_reads, violations, enable_writes;
    int enable_prerequisites_met;
    unsigned written_mask;      /* bit per register written before the enable */
    Command commands[MAX_COMMANDS];
    unsigned command_count;
} Fake;

static Fake fake;
static uint64_t ring[32768 * 2];
static volatile uint64_t cell;

static int fake_running(const Fake *f)
{
    return (f->control & BIT(0)) && (f->control & BIT(12)) && !f->halted && !f->command_stopped;
}

static void fake_run_commands(Fake *f)
{
    const uint64_t bytes = UINT64_C(16) << ((f->cmd_base >> 56) & 15);
    if (!fake_running(f) || f->stall) return;
    while (f->cmd_head != f->cmd_tail) {
        const uint64_t q0 = f->ring[f->cmd_head / 8], q1 = f->ring[f->cmd_head / 8 + 1];
        const unsigned opcode = (unsigned)(q0 >> 60);
        CHECK(f->command_count < MAX_COMMANDS);
        f->commands[f->command_count].q0 = q0;
        f->commands[f->command_count].q1 = q1;
        ++f->command_count;
        if (opcode == 1) {                                   /* COMPLETION_WAIT, Figure 44 */
            if (q0 & UINT64_C(0x0ff0000000000000)) ++f->violations;   /* +04 bits 27:20 reserved */
            if (q0 & 1) {
                if ((q0 & UINT64_C(0x000ffffffffffff8)) != f->cell_spa) ++f->violations;
                else *f->cell = q1;
            }
        } else if (opcode == 2) {                            /* INVALIDATE_DEVTAB_ENTRY, Figure 45 */
            if ((q0 & UINT64_C(0x0fffffffffff0000)) || q1) ++f->violations;
        } else if (opcode == 3) {                            /* INVALIDATE_IOMMU_PAGES, Figure 46 */
            if ((q0 & UINT64_C(0x0fff0000ffffffff)) || (q1 & UINT64_C(0xff8))) ++f->violations;
        } else if (opcode == 8 && f->ia_sup) {               /* INVALIDATE_IOMMU_ALL, Figure 51 */
            if ((q0 & UINT64_C(0x0fffffffffffffff)) || q1) ++f->violations;
        } else {                                             /* ILLEGAL_COMMAND_ERROR: processing halts */
            f->halted = 1;
            return;
        }
        f->cmd_head = (f->cmd_head + 16) & (bytes - 1);
    }
}

static uint64_t fake_read(void *context, uint32_t offset)
{
    Fake *f = context;
    ++f->reads;
    if (offset & 7) ++f->violations;
    switch (offset) {
    case 0x0000: return f->devtab;
    case 0x0008: return f->cmd_base;
    case 0x0010: return f->event_base;
    case 0x0018: return f->control;
    case 0x0020: return f->excl_base;
    case 0x0028: return f->excl_limit;
    case 0x0030: return f->efr;
    case 0x2000: return f->cmd_head;
    case 0x2008: return f->cmd_tail;
    case 0x2010: return f->event_head;
    case 0x2018: return f->event_tail;
    case 0x2020:
        ++f->status_reads;
        f->last_status = (fake_running(f) ? BIT(4) : 0) |
                         ((f->control & BIT(0)) && (f->control & BIT(2)) && !f->event_stopped ? BIT(3) : 0) |
                         ((f->control & BIT(0)) ? 0 : f->lingering);
        return f->last_status;
    default: ++f->violations; return 0;
    }
}

static void fake_write(void *context, uint32_t offset, uint64_t value)
{
    Fake *f = context;
    const int enabled = (f->control & BIT(0)) != 0;
    /* What Status would report now, whatever Control says: the command
     * buffer registers may not change while CmdBufRun = 1 (section 2.4,
     * MMIO 2000h), nor the event log base and tail while EventLogRun = 1
     * (MMIO 0010h, MMIO 2018h). */
    const int cmd_run = fake_running(f) || (!enabled && (f->lingering & BIT(4)));
    const int event_run = !enabled && (f->lingering & BIT(3));
    CHECK(f->write_count < MAX_WRITES);
    f->writes[f->write_count].offset = offset;
    f->writes[f->write_count].value = value;
    ++f->write_count;
    if (offset & 7) ++f->violations;
    switch (offset) {
    case 0x0000:   /* bits 63:52 and 11:9 reserved; not while enabled */
        if (enabled || (value & UINT64_C(0xfff0000000000e00))) ++f->violations;
        f->devtab = value; f->written_mask |= 1u << 0; break;
    case 0x0008:   /* bits 63:60, 55:52, 11:0 reserved; ComLen >= 1000b; resets head and tail */
        if (enabled || cmd_run || (value & UINT64_C(0xf0f0000000000fff)) || ((value >> 56) & 15) < 8) ++f->violations;
        f->cmd_base = value; f->cmd_head = f->cmd_tail = 0; f->written_mask |= 1u << 1; break;
    case 0x0010:
        if (enabled || event_run || (value & UINT64_C(0xf0f0000000000fff)) || ((value >> 56) & 15) < 8) ++f->violations;
        f->event_base = value; f->event_head = f->event_tail = 0; f->written_mask |= 1u << 2; break;
    case 0x0018:
        if (value & BIT(0)) {
            ++f->enable_writes;
            /* Section 2.3.1: all three bases and all four pointers first. */
            f->enable_prerequisites_met = (f->written_mask & 0x7f) == 0x7f;
            /* One write carries EventLogEn, CmdBufEn and IommuEn. */
            if (!(value & BIT(2)) || !(value & BIT(12))) ++f->violations;
            /* No translation bypass may be armed when translation starts. */
            if (f->excl_base & 3) ++f->violations;
        }
        f->control = value; break;
    case 0x0020: f->excl_base = value; break;
    case 0x0028: f->excl_limit = value; break;
    case 0x2000:
        if (cmd_run || (value & ~UINT64_C(0x7fff0))) ++f->violations;
        f->cmd_head = value; f->written_mask |= 1u << 3; break;
    case 0x2008: {
        const uint64_t bytes = UINT64_C(16) << ((f->cmd_base >> 56) & 15);
        if ((value & ~UINT64_C(0x7fff0)) || value >= bytes) ++f->violations;
        /* The tail may not be advanced onto the head (MMIO 2008h). */
        if (enabled && value == f->cmd_head && value != f->cmd_tail) ++f->violations;
        f->cmd_tail = value; f->written_mask |= 1u << 4;
        fake_run_commands(f);
        break;
    }
    case 0x2010: if (value & ~UINT64_C(0x7fff0)) ++f->violations;
        f->event_head = value; f->written_mask |= 1u << 5; break;
    case 0x2018: if (enabled || event_run || (value & ~UINT64_C(0x7fff0))) ++f->violations;
        f->event_tail = value; f->written_mask |= 1u << 6; break;
    default: ++f->violations; break;
    }
}

static AmdViIommu iommu;
static const uint16_t domains[] = { 7, 8 };

static void reset(AmdViEnableConfig *c)
{
    memset(&fake, 0, sizeof(fake));
    memset(ring, 0, sizeof(ring));
    cell = 0;
    fake.ring = ring;
    fake.cell = &cell;
    fake.cell_spa = CELL_SPA;
    fake.ia_sup = 1;
    fake.efr = BIT(6);                 /* IASup, HATS=00b (4 levels) */
    fake.control = BIT(10);            /* Coherent resets to 1 */

    memset(&iommu, 0, sizeof(iommu));
    iommu.ivhd_type = 0x11;
    iommu.efr_valid = 1;
    iommu.efr = BIT(6);
    iommu.flags = 0x30;                /* Coherent, IotlbSup */
    iommu.mmio_base = UINT64_C(0xfd200000);

    memset(c, 0, sizeof(*c));
    c->iommu = &iommu;
    c->mmio.read64 = fake_read;
    c->mmio.write64 = fake_write;
    c->mmio.context = &fake;
    c->device_table_spa = DEVTAB_SPA;
    c->device_table_entries = 65536;
    c->command_ring = ring;
    c->command_ring_spa = RING_SPA;
    c->command_entries = RING_ENTRIES;
    c->event_log_spa = EVENT_SPA;
    c->event_entries = 512;
    c->wait_cell = &cell;
    c->wait_cell_spa = CELL_SPA;
    c->poll_budget = 100;
    c->domains = domains;
    c->domain_count = 2;
    c->root_level = 4;
    c->spa_bits = 48;
}

static void expect_write(unsigned index, uint32_t offset, uint64_t value)
{
    CHECK(index < fake.write_count);
    CHECK(fake.writes[index].offset == offset);
    CHECK(fake.writes[index].value == value);
}

/* Section 2.3.1, write for write. */
static void start_order(void)
{
    AmdViEnableConfig c;
    AmdViUnit unit;
    reset(&c);
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK);
    CHECK(unit.enabled == 1 && fake.violations == 0);
    CHECK(fake.last_status == (BIT(4) | BIT(3)));
    CHECK(fake.write_count == 11);
    expect_write(0, 0x0000, DEVTAB_SPA | 0x1ff);              /* Device Table Base, Size = 2 MB */
    expect_write(1, 0x0008, RING_SPA | (UINT64_C(8) << 56));  /* Command Buffer Base, 256 entries */
    expect_write(2, 0x2000, 0);                               /* command head */
    expect_write(3, 0x2008, 0);                               /* command tail */
    expect_write(4, 0x0020, 0);                               /* exclusion base: ExEn=0, Allow=0 */
    expect_write(5, 0x0028, 0);                               /* exclusion limit */
    expect_write(6, 0x0010, EVENT_SPA | (UINT64_C(9) << 56)); /* Event Log Base, 512 entries */
    expect_write(7, 0x2010, 0);                               /* event head */
    expect_write(8, 0x2018, 0);                               /* event tail */
    expect_write(9, 0x0018, BIT(0) | BIT(2) | BIT(10) | BIT(12)); /* IommuEn, EventLogEn, Coherent, CmdBufEn */
    expect_write(10, 0x2008, 0x20);                           /* two commands published at once */
    CHECK(fake.enable_writes == 1 && fake.enable_prerequisites_met);
    /* Start-up flush with IASup: INVALIDATE_IOMMU_ALL, then COMPLETION_WAIT
     * storing 1 into the completion cell. */
    CHECK(fake.command_count == 2);
    CHECK(fake.commands[0].q0 == (UINT64_C(8) << 60) && fake.commands[0].q1 == 0);
    CHECK(fake.commands[1].q0 == ((UINT64_C(1) << 60) | CELL_SPA | 1) && fake.commands[1].q1 == 1);
    CHECK(cell == 1 && unit.control_before == BIT(10) && unit.ia_sup == 1);

    /* The IVHD Flags pick the link settings (Table 97); BlkStopMrkEn, which
     * resets to 1, is kept. IotlbSup (10h) is not a control bit. */
    reset(&c);
    iommu.flags = 0x1f;                /* HtTunEn, PassPW, ResPassPW, Isoc, IotlbSup; Coherent clear */
    fake.control = BIT(10) | BIT(41);
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0);
    expect_write(9, 0x0018, BIT(0) | BIT(1) | BIT(2) | BIT(8) | BIT(9) | BIT(11) | BIT(12) | BIT(41));
    reset(&c);
    iommu.flags = 0;
    fake.control = BIT(1) | BIT(8) | BIT(9) | BIT(10) | BIT(11);
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0);
    expect_write(9, 0x0018, BIT(0) | BIT(2) | BIT(12));
    /* CRW, bits 21:18 (page 220): the value read is to be ignored, and 0
     * is what software may write. */
    reset(&c);
    fake.control = BIT(10) | BIT(18) | BIT(19) | BIT(20) | BIT(21);
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0);
    expect_write(9, 0x0018, BIT(0) | BIT(2) | BIT(10) | BIT(12));

    /* Smaller table, larger rings, five levels where HATS says so. */
    reset(&c);
    iommu.efr = fake.efr = BIT(6) | (UINT64_C(1) << 10);
    c.root_level = 5;
    c.device_table_entries = 128;
    c.command_entries = 32768;
    c.event_entries = 256;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0);
    expect_write(0, 0x0000, DEVTAB_SPA);
    expect_write(1, 0x0008, RING_SPA | (UINT64_C(15) << 56));
    expect_write(6, 0x0010, EVENT_SPA | (UINT64_C(8) << 56));
}

/* Without IASup the flush is spelled out: every INVALIDATE_DEVTAB_ENTRY,
 * then INVALIDATE_IOMMU_PAGES per domain, then COMPLETION_WAIT; the ring is
 * smaller than the batch, so it is published in pieces, each ended by its
 * own COMPLETION_WAIT. */
static void start_flush_without_ia_sup(unsigned entries)
{
    AmdViEnableConfig c;
    AmdViUnit unit;
    unsigned next_device = 0, pages = 0;
    uint64_t waits = 0;
    reset(&c);
    fake.ia_sup = 0;
    fake.efr = iommu.efr = 0;
    c.device_table_entries = entries;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK);
    CHECK(unit.enabled == 1 && unit.ia_sup == 0 && fake.violations == 0 && !fake.halted);
    for (unsigned i = 0; i < fake.command_count; ++i) {
        const uint64_t q0 = fake.commands[i].q0, q1 = fake.commands[i].q1;
        switch ((unsigned)(q0 >> 60)) {
        case 2:   /* in DeviceID order, and none after the first page invalidation */
            CHECK(pages == 0 && q0 == ((UINT64_C(2) << 60) | next_device) && q1 == 0);
            ++next_device;
            break;
        case 3:   /* only after every Device Table index; whole domain: S=1, PDE=1, all-ones address */
            CHECK(next_device == entries && pages < 2);
            CHECK(q0 == ((UINT64_C(3) << 60) | ((uint64_t)domains[pages] << 32)));
            CHECK(q1 == UINT64_C(0x7ffffffffffff003));
            ++pages;
            break;
        case 1:
            CHECK(q0 == ((UINT64_C(1) << 60) | CELL_SPA | 1) && q1 == ++waits);
            break;
        default: CHECK(0);
        }
    }
    CHECK(next_device == entries && pages == 2 && waits >= 1);
    CHECK((fake.commands[fake.command_count - 1].q0 >> 60) == 1);     /* the batch ends in a wait */
    CHECK(cell == waits && fake.cmd_head == fake.cmd_tail);
    /* 254 commands and a wait fit a 256-entry ring at a time. */
    CHECK(waits == (entries + 2 + 253) / 254);
}

static void refuse(AmdViEnableConfig *c, AmdViEnableStatus why, const char *name, unsigned reads)
{
    AmdViUnit unit;
    memset(&unit, 0xa5, sizeof(unit));
    CHECK(amd_vi_enable(&unit, c) == why);
    CHECK(strcmp(amd_vi_enable_status_name(why), name) == 0);
    CHECK(unit.enabled == 0);
    CHECK(fake.write_count == 0 && fake.reads == reads && fake.command_count == 0 && fake.control == BIT(10));
    CHECK(amd_vi_sync_device(&unit, 0x0400, 7) == AMD_VI_ENABLE_NOT_ENABLED);
    CHECK(amd_vi_sync_pages(&unit, 7, 0x1000, 0x1000) == AMD_VI_ENABLE_NOT_ENABLED);
    CHECK(fake.write_count == 0);
}
/* A refusal before any register access, and one after the two reads. */
#define REFUSE(c, why) refuse(&(c), AMD_VI_ENABLE_##why, #why, 0)

/* The negative case of the milestone: a required capability is absent. */
static void capability_gate(void)
{
    AmdViEnableConfig c;
    AmdViUnit unit;

    reset(&c); iommu.efr_valid = 0; REFUSE(c, NO_EFR);                 /* type 10h IVHD / IVinfo[EFRSup]=0 */
    reset(&c); iommu.attributes = 1; REFUSE(c, HAT_DISABLED);          /* Attributes[HATDis] */
    reset(&c); iommu.efr = BIT(6) | (UINT64_C(3) << 10); REFUSE(c, HATS_RESERVED);
    reset(&c); c.root_level = 5; REFUSE(c, LEVEL_UNSUPPORTED);         /* HATS=00b: four levels */
    reset(&c); c.root_level = 6; iommu.efr = BIT(6) | (UINT64_C(1) << 10); REFUSE(c, LEVEL_UNSUPPORTED);
    reset(&c); c.root_level = 7; iommu.efr = BIT(6) | (UINT64_C(2) << 10); REFUSE(c, LEVEL_UNSUPPORTED);
    reset(&c); c.root_level = 0; REFUSE(c, LEVEL_UNSUPPORTED);
    reset(&c); c.iommu = NULL; REFUSE(c, NULL_ARGUMENT);
    CHECK(amd_vi_check_capability(&iommu, 4) == AMD_VI_ENABLE_OK);
    CHECK(amd_vi_check_capability(&iommu, 1) == AMD_VI_ENABLE_OK);
    iommu.efr = UINT64_C(2) << 10;
    CHECK(amd_vi_check_capability(&iommu, 6) == AMD_VI_ENABLE_OK);
    CHECK(amd_vi_check_capability(NULL, 4) == AMD_VI_ENABLE_NULL_ARGUMENT);

    /* The registers disagree with the IVHD image about HATS: not the unit
     * that was described. Two reads at most, no write. */
    reset(&c); fake.efr = BIT(6) | (UINT64_C(1) << 10);
    refuse(&c, AMD_VI_ENABLE_EFR_MISMATCH, "EFR_MISMATCH", 1);
    /* Other EFR differences do not refuse (the IVHD image overrides). */
    reset(&c); fake.efr = BIT(6) | BIT(0) | BIT(9);
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0);
}

static void configuration_gate(void)
{
    AmdViEnableConfig c;
    AmdViUnit unit;

    reset(&c); c.device_table_entries = 100; REFUSE(c, DEVICE_TABLE);
    reset(&c); c.device_table_entries = 0; REFUSE(c, DEVICE_TABLE);
    reset(&c); c.device_table_spa |= 0x800; REFUSE(c, DEVICE_TABLE);
    reset(&c); c.device_table_spa = 0; REFUSE(c, DEVICE_TABLE);
    reset(&c); c.device_table_spa = BIT(48) - 0x1000; REFUSE(c, DEVICE_TABLE);   /* 2 MB does not fit below 2^48 */
    reset(&c); c.spa_bits = 12; REFUSE(c, DEVICE_TABLE);
    reset(&c); c.spa_bits = 53; REFUSE(c, DEVICE_TABLE);
    reset(&c); c.command_entries = 128; REFUSE(c, COMMAND_BUFFER);
    reset(&c); c.command_entries = 300; REFUSE(c, COMMAND_BUFFER);
    reset(&c); c.command_entries = 65536; REFUSE(c, COMMAND_BUFFER);
    reset(&c); c.command_ring = NULL; REFUSE(c, COMMAND_BUFFER);
    reset(&c); c.command_ring_spa |= 0x10; REFUSE(c, COMMAND_BUFFER);
    reset(&c); c.command_ring_spa = BIT(48); REFUSE(c, COMMAND_BUFFER);
    reset(&c); c.event_entries = 255; REFUSE(c, EVENT_LOG);
    reset(&c); c.event_entries = 0; REFUSE(c, EVENT_LOG);
    reset(&c); c.event_log_spa |= 0x8; REFUSE(c, EVENT_LOG);
    reset(&c); c.event_log_spa = 0; REFUSE(c, EVENT_LOG);
    reset(&c); c.wait_cell = NULL; REFUSE(c, WAIT_CELL);
    reset(&c); c.wait_cell_spa |= 4; REFUSE(c, WAIT_CELL);
    reset(&c); c.wait_cell_spa = 0; REFUSE(c, WAIT_CELL);
    reset(&c); c.wait_cell_spa = BIT(48); REFUSE(c, WAIT_CELL);
    /* Each pair of the four areas. */
    reset(&c); c.command_ring_spa = DEVTAB_SPA + 0x1ff000; REFUSE(c, OVERLAP);
    reset(&c); c.event_log_spa = DEVTAB_SPA; REFUSE(c, OVERLAP);
    reset(&c); c.event_log_spa = RING_SPA; REFUSE(c, OVERLAP);
    reset(&c); c.event_log_spa = RING_SPA + 0x1000; c.command_entries = 512; REFUSE(c, OVERLAP); /* ring grows into the log */
    reset(&c); c.wait_cell_spa = DEVTAB_SPA + 0x1ffff8; REFUSE(c, OVERLAP);
    reset(&c); c.wait_cell_spa = RING_SPA + 0xff8; REFUSE(c, OVERLAP);
    reset(&c); c.wait_cell_spa = EVENT_SPA + 0x1ff8; REFUSE(c, OVERLAP);
    reset(&c); c.poll_budget = 0; REFUSE(c, POLL_BUDGET);
    reset(&c); c.domains = NULL; REFUSE(c, NULL_ARGUMENT);
    reset(&c); c.mmio.read64 = NULL; REFUSE(c, NULL_ARGUMENT);
    reset(&c); c.mmio.write64 = NULL; REFUSE(c, NULL_ARGUMENT);
    reset(&c); CHECK(amd_vi_enable(NULL, &c) == AMD_VI_ENABLE_NULL_ARGUMENT && fake.reads == 0);
    CHECK(amd_vi_enable(&unit, NULL) == AMD_VI_ENABLE_NULL_ARGUMENT && unit.enabled == 0);
    /* The areas may touch without sharing a byte. */
    reset(&c); c.event_log_spa = RING_SPA + 0x1000; c.wait_cell_spa = fake.cell_spa = RING_SPA + 0x3000;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0 && cell == 1);
    reset(&c); c.command_ring_spa = DEVTAB_SPA + 0x200000; c.wait_cell_spa = fake.cell_spa = DEVTAB_SPA - 8;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0 && cell == 1);
    reset(&c); c.domain_count = 0; c.domains = NULL;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0);
}

/** Status 2020h (section 3.4.16): without both Run bits, exhaust only the
 * configured startup polls. IommuEn stays set, but neither sync API
 * may access the unit or publish a command after that refusal. */
static void incomplete_start(int command_stopped, int event_stopped, uint64_t expected_status, unsigned polls)
{
    AmdViEnableConfig c;
    AmdViUnit unit;
    reset(&c);
    fake.command_stopped = command_stopped;
    fake.event_stopped = event_stopped;
    c.poll_budget = polls;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_NOT_RUNNING);
    CHECK(fake.status_reads == 1 + polls && fake.last_status == expected_status);   /* quiescence read, then polls */
    CHECK(unit.enabled == 0 && (fake.control & BIT(0)) && fake.write_count == 10);
    const unsigned reads = fake.reads;
    CHECK(amd_vi_sync_device(&unit, 0x0400, 7) == AMD_VI_ENABLE_NOT_ENABLED);
    CHECK(amd_vi_sync_pages(&unit, 7, 0x1000, 0x1000) == AMD_VI_ENABLE_NOT_ENABLED);
    CHECK(fake.reads == reads && fake.write_count == 10 && fake.violations == 0);
    CHECK(fake.command_count == 0 && fake.cmd_tail == 0 && ring[0] == 0 && cell == 0);
}

static void register_state_gate(void)
{
    AmdViEnableConfig c;
    AmdViUnit unit;
    static const unsigned enables[] = { 0, 2, 12 };       /* IommuEn, EventLogEn, CmdBufEn */
    static const unsigned unknown[] = { 3, 4, 13, 15, 16, 17, 22, 24, 50, 53, 63 };

    for (unsigned i = 0; i < 3; ++i) {
        reset(&c); fake.control = BIT(10) | BIT(enables[i]);
        memset(&unit, 0xa5, sizeof(unit));
        CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_ALREADY_ENABLED);
        CHECK(unit.enabled == 0 && fake.write_count == 0 && fake.reads == 2);
    }
    for (unsigned i = 0; i < sizeof(unknown) / sizeof(unknown[0]); ++i) {
        reset(&c); fake.control = BIT(10) | BIT(unknown[i]);
        CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_CONTROL_UNEXPECTED);
        CHECK(unit.enabled == 0 && fake.write_count == 0 && fake.reads == 2);
    }
    CHECK(strcmp(amd_vi_enable_status_name(AMD_VI_ENABLE_ALREADY_ENABLED), "ALREADY_ENABLED") == 0);
    CHECK(strcmp(amd_vi_enable_status_name(AMD_VI_ENABLE_CONTROL_UNEXPECTED), "CONTROL_UNEXPECTED") == 0);

    /* Control shows the unit disabled, yet Status still reports an engine
     * running (commands fetched before CmdBufEn was cleared are completed,
     * MMIO 0018h). Rewriting the bases and pointers then is undefined, so
     * the start is refused after three reads and no write; the same unit
     * starts once Status is quiet. Without the check the fake counts the
     * writes of step 3 as violations. */
    {
        static const uint64_t still_running[] = { BIT(4), BIT(3), BIT(4) | BIT(3) };
        for (unsigned i = 0; i < 3; ++i) {
            reset(&c); fake.lingering = still_running[i];
            memset(&unit, 0xa5, sizeof(unit));
            CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_NOT_QUIESCENT);
            CHECK(unit.enabled == 0 && fake.write_count == 0 && fake.violations == 0);
            CHECK(fake.reads == 3 && fake.status_reads == 1 && fake.last_status == still_running[i]);
            CHECK(fake.control == BIT(10) && fake.command_count == 0);
            CHECK(amd_vi_sync_device(&unit, 0x0400, 7) == AMD_VI_ENABLE_NOT_ENABLED && fake.reads == 3);
            fake.lingering = 0;
            CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && unit.enabled == 1 && fake.violations == 0);
        }
        /* Status bits that do not say an engine is running do not refuse:
         * EventOverflow, EventLogInt, ComWaitInt, and the PPR and GA log
         * bits this file leaves alone. */
        reset(&c); fake.lingering = BIT(0) | BIT(1) | BIT(2) | BIT(7) | BIT(8);
        CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK && fake.violations == 0);
        /* Control decides first: an enabled unit is ALREADY_ENABLED without
         * Status being consulted. */
        reset(&c); fake.control = BIT(10) | BIT(12); fake.lingering = BIT(4);
        CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_ALREADY_ENABLED && fake.reads == 2 && fake.status_reads == 0);
        CHECK(strcmp(amd_vi_enable_status_name(AMD_VI_ENABLE_NOT_QUIESCENT), "NOT_QUIESCENT") == 0);
    }

    incomplete_start(1, 1, 0, 7);       /* neither engine running */
    incomplete_start(1, 0, BIT(3), 1);  /* EventLogRun alone */
    incomplete_start(0, 1, BIT(4), 3);  /* CmdBufRun alone */

    /* The IOMMU never executes the batch: bounded wait, named result. */
    reset(&c); fake.stall = 1; c.poll_budget = 9;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_COMPLETION_TIMEOUT);
    CHECK(unit.enabled == 0 && fake.write_count == 11 && fake.status_reads == 1 + 1 + 9 && cell == 0);

    /* The IVHD image claims IASup but the unit rejects the command: command
     * processing halts and CmdBufRun drops (section 2.4). */
    reset(&c); fake.ia_sup = 0;
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_COMMAND_HALTED);
    CHECK(unit.enabled == 0 && fake.halted && fake.command_count == 1 && fake.status_reads == 3);
    CHECK(strcmp(amd_vi_enable_status_name(AMD_VI_ENABLE_COMMAND_HALTED), "COMMAND_HALTED") == 0);
    CHECK(strcmp(amd_vi_enable_status_name(AMD_VI_ENABLE_COMPLETION_TIMEOUT), "COMPLETION_TIMEOUT") == 0);
    CHECK(strcmp(amd_vi_enable_status_name(AMD_VI_ENABLE_NOT_RUNNING), "NOT_RUNNING") == 0);
}

/* After a table change on a running unit. */
static void change_order(void)
{
    AmdViEnableConfig c;
    AmdViUnit unit;
    unsigned n;
    reset(&c);
    CHECK(amd_vi_enable(&unit, &c) == AMD_VI_ENABLE_OK);
    n = fake.command_count;

    /* Device Table entry change: INVALIDATE_DEVTAB_ENTRY, then
     * INVALIDATE_IOMMU_PAGES for the domain, then COMPLETION_WAIT. */
    CHECK(amd_vi_sync_device(&unit, 0x0400, 7) == AMD_VI_ENABLE_OK);
    CHECK(fake.command_count == n + 3);
    CHECK(fake.commands[n].q0 == ((UINT64_C(2) << 60) | 0x0400) && fake.commands[n].q1 == 0);
    CHECK(fake.commands[n + 1].q0 == ((UINT64_C(3) << 60) | (UINT64_C(7) << 32)));
    CHECK(fake.commands[n + 1].q1 == UINT64_C(0x7ffffffffffff003));
    CHECK(fake.commands[n + 2].q0 == ((UINT64_C(1) << 60) | CELL_SPA | 1) && fake.commands[n + 2].q1 == 2);
    CHECK(cell == 2);
    /* One tail write published all three. */
    CHECK(fake.writes[fake.write_count - 1].offset == 0x2008 && fake.writes[fake.write_count - 1].value == 0x50);
    CHECK(fake.write_count == 12);
    CHECK(amd_vi_sync_device(&unit, 0xffff, 0xffff) == AMD_VI_ENABLE_OK);
    CHECK(fake.commands[n + 3].q0 == ((UINT64_C(2) << 60) | 0xffff));
    CHECK(fake.commands[n + 4].q0 == ((UINT64_C(3) << 60) | (UINT64_C(0xffff) << 32)));
    n = fake.command_count;

    /* One 4K page: by address, S=0, PDE=0. Anything else: whole domain. */
    CHECK(amd_vi_sync_pages(&unit, 8, UINT64_C(0xffff800012345000), 0x1000) == AMD_VI_ENABLE_OK);
    CHECK(fake.command_count == n + 2);
    CHECK(fake.commands[n].q0 == ((UINT64_C(3) << 60) | (UINT64_C(8) << 32)));
    CHECK(fake.commands[n].q1 == UINT64_C(0xffff800012345000));
    CHECK((fake.commands[n + 1].q0 >> 60) == 1 && fake.commands[n + 1].q1 == 4 && cell == 4);
    CHECK(amd_vi_sync_pages(&unit, 8, 0x12345000, 0x2000) == AMD_VI_ENABLE_OK);
    CHECK(fake.commands[n + 2].q0 == ((UINT64_C(3) << 60) | (UINT64_C(8) << 32)));
    CHECK(fake.commands[n + 2].q1 == UINT64_C(0x7ffffffffffff003));
    CHECK(amd_vi_sync_pages(&unit, 8, 0x12345800, 0x1000) == AMD_VI_ENABLE_OK);
    CHECK(fake.commands[n + 4].q1 == UINT64_C(0x7ffffffffffff003));
    CHECK(amd_vi_sync_pages(NULL, 8, 0x1000, 0x1000) == AMD_VI_ENABLE_NULL_ARGUMENT);
    CHECK(amd_vi_sync_device(NULL, 8, 8) == AMD_VI_ENABLE_NULL_ARGUMENT);

    /* Far more batches than ring slots: the tail wraps, never lands on the
     * head, and every wait is answered. */
    for (unsigned i = 0; i < 1000; ++i)
        CHECK(amd_vi_sync_device(&unit, (uint16_t)i, 7) == AMD_VI_ENABLE_OK);
    CHECK(fake.violations == 0 && fake.cmd_head == fake.cmd_tail && cell == unit.wait_value);
    for (unsigned i = 0; i < fake.command_count; ++i)
        if ((fake.commands[i].q0 >> 60) == 1) CHECK(fake.commands[i].q0 == ((UINT64_C(1) << 60) | CELL_SPA | 1));

    /* The unit stops answering: each call is bounded, and when the ring has
     * no slot left the refusal is RING_FULL, without touching the tail. */
    fake.stall = 1;
    {
        AmdViEnableStatus status = AMD_VI_ENABLE_OK;
        unsigned calls = 0, writes_at_full;
        while (status != AMD_VI_ENABLE_RING_FULL) {
            status = amd_vi_sync_device(&unit, 0x0400, 7);
            CHECK(status == AMD_VI_ENABLE_COMPLETION_TIMEOUT || status == AMD_VI_ENABLE_RING_FULL);
            CHECK(++calls < 400);
        }
        writes_at_full = fake.write_count;
        CHECK(amd_vi_sync_pages(&unit, 7, 0x1000, 0x1000) == AMD_VI_ENABLE_RING_FULL);
        CHECK(fake.write_count == writes_at_full && fake.violations == 0);
        CHECK(strcmp(amd_vi_enable_status_name(AMD_VI_ENABLE_RING_FULL), "RING_FULL") == 0);
    }
}

/* The unit's own structures are private memory in a domain policy. */
static void own_memory_is_private(void)
{
    static uint64_t pool[8 * 512];
    AmdViEnableConfig c;
    AmdViPtPolicy policy;
    AmdViPt pt;
    reset(&c);
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK);
    CHECK(amd_vi_enable_add_private(&c, &policy) == AMD_VI_PT_OK && policy.count == 4);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, UINT64_C(0x40000000), 8, 4, 4) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x10000, DEVTAB_SPA, 0x1000, 3) == AMD_VI_PT_PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x10000, DEVTAB_SPA + 0x1ff000, 0x1000, 3) == AMD_VI_PT_PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x10000, RING_SPA, 0x1000, 1) == AMD_VI_PT_PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x10000, EVENT_SPA + 0x1000, 0x1000, 2) == AMD_VI_PT_PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x10000, CELL_SPA & ~UINT64_C(0xfff), 0x1000, 3) == AMD_VI_PT_PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x10000, DEVTAB_SPA - 0x1000, 0x1000, 3) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x11000, CELL_SPA + 0xff8, 0x1000, 3) == AMD_VI_PT_OK);
    /* Once a tree exists the areas can no longer be added: a caller that
     * forgot them finds out by name instead of running unprotected. */
    CHECK(amd_vi_enable_add_private(&c, &policy) == AMD_VI_PT_POLICY_SEALED && policy.count == 4);
    CHECK(amd_vi_enable_add_private(NULL, &policy) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_enable_add_private(&c, NULL) == AMD_VI_PT_NULL_ARGUMENT);
}

int main(void)
{
    start_order();
    start_flush_without_ia_sup(256);
    start_flush_without_ia_sup(65536);
    capability_gate();
    configuration_gate();
    register_state_gate();
    change_order();
    own_memory_is_private();
    puts("PASS: fake IOMMU saw the section 2.3.1 start order and DEVTAB, PAGES, COMPLETION_WAIT order; absent capability refused before any write.");
    return 0;
}
