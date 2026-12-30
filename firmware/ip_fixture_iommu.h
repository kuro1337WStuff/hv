/** @file What the fixture asks of the hypervisor's own IOMMU (HV_IP_IOMMU): can a disk controller write where no
 * processor of the guest can? Each disk of the machine reads its first blocks to three places, with the firmware's
 * driver and before ExitBootServices():
 *   1. ordinary memory, for a comparison;
 *   2. the page IpAskMark of the hidden block. The hypervisor says whether that page is still as it has written it,
 *      and the guest finds the blocks in the spare page behind the block, where its own writes go too;
 *   3. the page IpAskShut, which only devices do not reach. Nothing may arrive, and the unit's log has to have the
 *      access.
 * A driver that copies with the processor passes 2 as well, for the processor's way is closed by the nested map. So
 * what shows that a device was there at all is 3: at least one disk has to leave a fault. A disk whose blocks do
 * arrive in 3 without a fault is one of those drivers, or the unit does not know its controller, and then 2 ends the
 * run. The images unit-off and hole-open show that 2 can fail: they have to end in FIXTURE IOMMU MARK.
 *
 * 3 comes last, behind 2 for all disks: the unit answers such an access with a target abort (48882 Rev. 3.11 pp. 52,
 * 144), and what the controller and its driver do then is their own affair. The second disk may leave no fault: with
 * SE = 1 the unit need not log a DeviceID again while it has it in its cache (p. 69). Two disks have the same one behind
 * one controller, and also behind two if IVRS gives both an alias: all devices of an alias range use one DeviceID,
 * mostly that of the bridge above them (p. 305), and EVENT names that one.
 *
 * With a network port of the hypervisor's own (HV_UNIT_SHOTS) there are two things more. Behind 2 each disk also reads to
 * the last page of the port's rings, IpAskRings, and that has to come out in the spare page as well: the image rings-open
 * has to end in FIXTURE IOMMU SPARE. And the port itself was sent to a page outside its rings before the guest ran
 * (ip_iommu_shots.h). Its read there has to have left a record, and the page has to be whole, or the run ends in FIXTURE
 * IOMMU PORT, as the image port-wide has to. FIXTURE IOMMU NO SHOT is something else: no record, and the port does not say
 * either that it has read, so nothing is known. Its write is asked for and not judged: without a frame at the right moment
 * there was none.
 *
 * In front of all that the guest looks for the unit where a system would, in the lists of ACPI tables, and tries to
 * switch it off itself, by its control register. That the function of the unit cannot be found on PCI is check_pci()'s
 * of ip_fixture.c.
 *
 * Lines:
 *   IP:FIXTURE:IOMMU:TABLES=:OLDER=                       how many tables XSDT and RSDT name, none of them IVRS
 *   IP:FIXTURE:IOMMU:REGISTERS=:READ=                     where they are, and what a read of the control register finds
 *   IP:FIXTURE:IOMMU:DISK=:BLOCK=:STATUS=:KEPT=:SPARE=    of 2: KEPT 1, the page of the hypervisor is whole; SPARE 1,
 *                                                         the blocks are in the spare page
 *   IP:FIXTURE:IOMMU:RINGS=:STATUS=:SPARE=                of 2 again, for the last page of the rings
 *   IP:FIXTURE:IOMMU:PORT:READ=:WRITE=:DONE=:KEPT=        records about the port's read and its write; DONE 1, the port
 *                                                         says that it has read; KEPT 1, the page is whole
 *   IP:FIXTURE:IOMMU:SHUT=:STATUS=:CAME=:FAULTS=          of 3: CAME 1, the page has changed; faults of this read
 *   IP:FIXTURE:IOMMU:DISKS=:HELD=:OTHERS=                 how many there were, how many left a fault, and the records of
 *                                                         the log that are no fault of 3: one ends the run, for then a
 *                                                         device wanted something that the map does not give
 *
 * "UEFI p." is a physical page of UEFI 2.11, "ACPI p." one of ACPI 6.6. Included by ip_fixture.c only, behind its
 * helpers. */
#ifndef HV_IP_FIXTURE_IOMMU_H
#define HV_IP_FIXTURE_IOMMU_H
#include <Protocol/BlockIo.h>

#ifndef UNIT_STORE
#define UNIT_STORE(at, value) (*(volatile uint64_t *)(at) = (value))
#endif
enum { UnitDisks = 16 /**< more are not asked */ };
static __declspec(align(4096)) uint8_t unit_plain[0x1000];

/** Neither the XSDT nor the RSDT, which an older system takes (ACPI pp. 175, 180, 181), names IVRS, and both are whole.
 * Read here by itself and not by ip_acpi_without.h, whose work this is. */
static void unit_unlisted(uint64_t rsdp)
{
    uint32_t named[2] = {0, 0};
    for (uint32_t older = 0; older < 2; ++older) {
        const uint32_t entry = older ? 4 : 8;
        const uint8_t *list = (const uint8_t *)(older ? ip_le32((const uint8_t *)rsdp + 16) : ip_le64((const uint8_t *)rsdp + 24));
        uint8_t sum = 0;
        if (older && !list) break;
        const uint32_t bytes = ip_le32(list + 4);
        for (uint32_t i = 0; i < bytes; ++i) sum = (uint8_t)(sum + list[i]);
        if (sum || ip_le32(list) != (older ? 0x54445352u : 0x54445358u)) stop("FIXTURE ACPI LIST"); /* RSDT, XSDT */
        for (uint32_t i = 36; i + entry <= bytes; i += entry, ++named[older]) {
            const uint8_t *table = (const uint8_t *)(older ? ip_le32(list + i) : ip_le64(list + i));
            if (!table) stop("FIXTURE ACPI LIST");
            if (ip_le32(table) == 0x53525649u) stop("FIXTURE IVRS");
        }
    }
    field("IP:FIXTURE:IOMMU:TABLES=", named[0]); field(":OLDER=", named[1]); ip_say("\r\n");
}

static EFI_STATUS unit_reads(EFI_BLOCK_IO_PROTOCOL *io, uint64_t to)
{
    return io->ReadBlocks(io, io->Media->MediaId, 0, 0x1000, (void *)to);
}
/** The disk behind a handle, with its first 4 KiB in unit_plain. What the firmware says about a medium holds as of the
 * last access (UEFI p. 591), so the first read is there for that alone. The buffer has to be a multiple of the block
 * and to lie on IoAlign (UEFI p. 594), which a page does.
 * @return NULL: a partition, no medium, blocks that do not make up a page, or one that cannot be read. */
static EFI_BLOCK_IO_PROTOCOL *unit_disk(EFI_HANDLE handle)
{
    static EFI_GUID guid = EFI_BLOCK_IO_PROTOCOL_GUID;
    EFI_BLOCK_IO_PROTOCOL *io = 0;
    if (bs->HandleProtocol(handle, &guid, (void **)&io) != EFI_SUCCESS || !io || !io->Media) return 0;
    if (io->Media->LogicalPartition) return 0;
    (void)unit_reads(io, (uint64_t)unit_plain);
    const EFI_BLOCK_IO_MEDIA *m = io->Media;
    if (!m->MediaPresent || !m->BlockSize || 0x1000 % m->BlockSize || m->IoAlign > 0x1000 ||
        m->LastBlock < 0x1000 / m->BlockSize - 1) return 0;
    return unit_reads(io, (uint64_t)unit_plain) == EFI_SUCCESS ? io : 0;
}
/** How many quadwords of the page are not those of unit_plain, or with `filled` not those of fill_page()? */
static uint32_t unit_other(uint64_t at, int filled)
{
    uint32_t other = 0;
    for (uint32_t i = 0; i < 0x1000; i += 8)
        other += *(const volatile uint64_t *)(at + i) != (filled ? pattern(at + i) : ip_le64(unit_plain + i));
    return other;
}
/** The unit's registers are closed: a read finds ones, and a write is lost. The write is one that would switch the unit
 * off (0018h, IommuEn is bit 0; 48882 Rev. 3.11 p. 49), so if it did arrive the disks would show that as well. Its
 * value is not 0: for that the compiler may take an AND with memory, which ip_mov_store.h does not know. */
static void unit_closed(void)
{
    const uint64_t at = ask(IpAskUnit), control = at + 0x18, before = *(const volatile uint64_t *)control;
    field("IP:FIXTURE:IOMMU:REGISTERS=", at); field(":READ=", before); ip_say("\r\n");
    if (before != ~UINT64_C(0)) stop("FIXTURE IOMMU REGISTERS");
    UNIT_STORE(control, 0x400);
    if (*(const volatile uint64_t *)control != ~UINT64_C(0)) stop("FIXTURE IOMMU REGISTERS");
}
/** The page of the hypervisor, whoever may have written there. */
static void unit_whole(const char *name) { if (!ask(IpAskMarkKept)) stop(name); }
#if HV_UNIT_SHOTS
/** Has the unit held the port to its rings? */
static void unit_port(void)
{
    const uint64_t reads = ask(IpAskShotRead), done = ask(IpAskShotDone), kept = ask(IpAskTargetKept);
    field("IP:FIXTURE:IOMMU:PORT:READ=", reads); field(":WRITE=", ask(IpAskShotWrite)); field(":DONE=", done);
    field(":KEPT=", kept); ip_say("\r\n");
    if (!kept || (!reads && done)) stop("FIXTURE IOMMU PORT");
    if (!reads) stop("FIXTURE IOMMU NO SHOT");
}
/** One disk reads to the last page of the rings. */
static void unit_rings(EFI_BLOCK_IO_PROTOCOL *io, uint64_t rings)
{
    fill_page(rings);
    const EFI_STATUS status = unit_reads(io, rings);
    const uint32_t other = unit_other(rings, 0);
    field("IP:FIXTURE:IOMMU:RINGS=", rings); field(":STATUS=", status); field(":SPARE=", !other); ip_say("\r\n");
    if (status != EFI_SUCCESS || other) stop("FIXTURE IOMMU SPARE");
}
#endif

/** All of it. Behind check_block(), whose pattern is in the spare pages again afterwards. */
static void check_unit(void)
{
    static EFI_GUID guid = EFI_BLOCK_IO_PROTOCOL_GUID;
    static EFI_BLOCK_IO_PROTOCOL *disk[UnitDisks];
    const uint64_t mark = ask(IpAskMark), shut = ask(IpAskShut);
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    uint32_t disks = 0, held = 0;
    if (bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles) != EFI_SUCCESS) count = 0;
    unit_whole("FIXTURE IOMMU EARLY"); /* no disk has been asked to write there yet */
    unit_closed();
#if HV_UNIT_SHOTS
    const uint64_t rings = ask(IpAskRings);
    unit_port();
#endif
    for (UINTN i = 0; i < count && disks < UnitDisks; ++i) {
        EFI_BLOCK_IO_PROTOCOL *io = unit_disk(handles[i]);
        if (!io) continue;
        disk[disks] = io;
        fill_page(mark); /* by the processor, so into the spare page */
        const EFI_STATUS status = unit_reads(io, mark);
        const uint64_t kept = ask(IpAskMarkKept);
        const uint32_t other = unit_other(mark, 0);
        field("IP:FIXTURE:IOMMU:DISK=", disks); field(":BLOCK=", io->Media->BlockSize); field(":STATUS=", status);
        field(":KEPT=", kept); field(":SPARE=", !other); ip_say("\r\n");
        if (!kept) stop("FIXTURE IOMMU MARK");
        if (status != EFI_SUCCESS || other) stop("FIXTURE IOMMU SPARE");
#if HV_UNIT_SHOTS
        unit_rings(io, rings);
#endif
        ++disks;
    }
    if (count) bs->FreePool(handles);
    if (!disks) stop("FIXTURE IOMMU NO DISK");
    for (uint32_t i = 0; i < disks; ++i) {
        const uint64_t before = ask(IpAskShutFaults);
        uint64_t faults;
        fill_page(shut);
        /* A driver may try several times, each until its own time is over. The watchdog of the boot manager has 5
         * minutes for all of this program, and they begin anew here (UEFI p. 289). */
        (void)bs->SetWatchdogTimer(300, 0x10000, 0, 0);
        const EFI_STATUS status = unit_reads(disk[i], shut);
        const uint64_t begin = pm_now();
        do faults = ask(IpAskShutFaults) - before; while (!faults && pm_now() - begin < pm_ms(1000));
        const uint32_t other = unit_other(shut, 1);
        field("IP:FIXTURE:IOMMU:SHUT=", i); field(":STATUS=", status); field(":CAME=", other != 0);
        field(":FAULTS=", faults); ip_say("\r\n");
        if (faults && other) stop("FIXTURE IOMMU SHUT");
        held += faults != 0;
    }
    uint64_t others = 0;
    for (uint32_t i = 0; i < 16; ++i) others = ask(IpAskUnitOthers); /* each reads 16 records, and the log has 255 */
    field("IP:FIXTURE:IOMMU:DISKS=", disks); field(":HELD=", held); field(":OTHERS=", others); ip_say("\r\n");
    if (!held) stop("FIXTURE IOMMU NO FAULT");
    if (others) stop("FIXTURE IOMMU OTHERS");
    unit_whole("FIXTURE IOMMU MARK");
    fill_page(mark);
#if HV_UNIT_SHOTS
    fill_page(rings);
#endif
}
#endif
