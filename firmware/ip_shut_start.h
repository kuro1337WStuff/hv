/** @file What the loader does in an image with HV_IP_LINK beside the checks of ip_shut_ask.h: it asks
 * whether anything else on this machine can start an operating system, takes the closed device away from
 * the firmware's driver, and stays after a refusal. Included by ip_loader.c only, because unlike the
 * headers that the look program shares it changes the machine.
 *
 * The rule behind all three: while the device is open to it, no operating system may run here.
 *   alone_ask()      behind connect_all(), so that every disk has its volumes: LINK WINDOWS ALONE
 *   port_release()   behind the choice of the device: LINK IN USE
 *   link_stays()     in the place of the return to the firmware, which would start the next boot option
 *                    (p. 153)
 *
 * Not done here: the reset of the device's own chip and its rings. They belong to the driver of that chip,
 * which is not written yet. It comes behind port_release(), and has to stop them before refuse() in
 * ip_loader.c gives the memory back.
 *
 * Two more refusals will hook in behind shut_ask(), before anything is allocated: LINK GAP, the bridges
 * that stay visible are not as in a recording of this machine with the device switched off in the
 * firmware's setup (ip_shut_gap()), and LINK TABLES, the ACPI tables are not. The recording is a file on our
 * medium, of text, made by a tool on the second PC from the lines of the look program, without the lines
 * of what is hidden, one file for each machine and number of processors:
 *   one line for each bridge: its place and the registers 18h to 1Ah, 1Ch, 1Dh and 20h to 33h, from the
 *     fields BUSES, IO, MEMORY, PREFETCH, PREFETCHBASE, PREFETCHLIMIT and IOUPPER of HV:LOOK:PCI:BRIDGE.
 *     The upper half of IO is a status register and is left out, as in ip_shut_same_bridge()
 *   one line for each ACPI table: its signature, its OEM table ID, its SHA-256, and the offsets of the
 *     fields that count as 0 because they hold an address or follow from one
 * Both are compared in both directions, and a missing file or a line that cannot be read refuses too.
 *
 * Lines:
 *   HV:IP:ALONE:OTHER=   another way that was found, or something that was not seen, the first 16 of them:
 *                          FILE       with the name, the number of the volume and the firmware's answer
 *                          VOLUME     one that is not on our medium, empty or not, or that did not open
 *                          OPTION     with the kind and the number. The screen has its name too (alone_show())
 *                          PARTITION  with the disk and the number in its table: an EFI system partition, or a
 *                                     bootable one of an MBR. ENTRY=0: the tables were not looked through,
 *                                     STATUS says why
 *                          DISKS      no disk but ours was seen. STATUS is the answer to the question for all
 *                          VOLUMES, OPTIONS  that list did not come, or not to its end
 *   HV:IP:ALONE:VOLUMES= once. OWN=1: our loader is the default file of its volume. END=1: the list of
 *                        variables was read to its end. DISKS: with a medium in, ours among them.
 *                        READONLY of our own volume: 1 the firmware calls it so, 0 not, 2 it does not say.
 *                        Nothing is refused for it, because the field is only sure behind a write (p. 591)
 *   HV:IP:LINK:RELEASED= once: the device, the answers to the disconnection and to the question who still
 *                        holds it, how many drivers do, and its command register before and behind it.
 *                        Behind it bit 1 is on and bit 2 off: it answers, and starts no transfer
 *   HV:IP:LINK:WATCHDOG= once behind a refusal: what the firmware answered when its watchdog was switched
 *                        off. 0, or EFI_UNSUPPORTED: there is none. After another answer (p. 290) the
 *                        machine may reset itself 5 minutes after our start, and our loader comes again
 *   HV:IP:LINK:WAITS     once, 25 seconds or more after a refusal: the machine still waits
 *   HV:IP:LINK:OFF KEY   P was pressed
 *
 * "p." is a physical page of UEFI 2.11. Host test on a made-up firmware: lab/tests/ip_shut_start_test.c. */
#ifndef HV_IP_SHUT_START_H
#define HV_IP_SHUT_START_H
#include <Guid/GlobalVariable.h>
#include <Protocol/BlockIo.h>
#include "ip_shut_alone.h"

/* ---- LINK WINDOWS ALONE ---- */
enum {
    AloneNames = 4096, /**< variables that are looked at; a list that goes round ends as well */
    AloneLines = 16    /**< other ways that get a line; all are counted */
};
static uint32_t alone_others;
/** Count one more way. @return 1: it gets a line, whose beginning is written. */
static int alone_line(const char *kind)
{
    if (alone_others++ >= AloneLines) return 0;
    ip_out("HV:IP:ALONE:OTHER="); ip_out(kind);
    return 1;
}

/** Bytes of a device path with its end, 0 if none comes within 4 KiB. */
static uint32_t alone_bytes(const uint8_t *path)
{
    for (uint32_t at = 0, node; path && at <= 4096; at += node) {
        node = ip_le16(path + at + 2);
        if (node < 4) return 0;
        if (path[at] == 0x7f) return at + node;
    }
    return 0;
}

/** Ask one volume for one file. Absent is only what the firmware calls so: another answer than these
 * two (p. 556) says that nobody has looked, and counts as another way. */
static void alone_file(EFI_FILE_PROTOCOL *root, CHAR16 *path, const char *name, UINTN volume)
{
    EFI_FILE_PROTOCOL *file = 0;
    const EFI_STATUS status = root->Open(root, &file, path, EFI_FILE_MODE_READ, 0);
    if (status == EFI_SUCCESS && file) file->Close(file);
    if (status == EFI_NOT_FOUND || status == EFI_NO_MEDIA || !alone_line("FILE:NAME=")) return;
    ip_out(name); ip_field(":VOLUME=", volume); ip_field(":STATUS=", status); ip_out("\r\n");
}
/** Look on every volume for the two names under which a firmware or a Windows entry starts a system. One that
 * is not on our own medium counts by itself.
 * @param handle our volume.
 * @param own    with `medium`, from alone_disks().
 * @param usual  1: our loader is the default file there, so that this one is ours.
 * @return how many volumes there are. */
static UINTN alone_volumes(EFI_HANDLE handle, const IpAloneOwn *own, int usual)
{
    static EFI_GUID guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, path_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    static CHAR16 windows[] = L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", standard[] = L"\\EFI\\BOOT\\BOOTX64.EFI"; /* p. 169 */
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    EFI_STATUS status = bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles);
    if (status != EFI_SUCCESS) {
        if (alone_line("VOLUMES")) { ip_field(":STATUS=", status); ip_out("\r\n"); }
        return 0;
    }
    for (UINTN i = 0; i < count; ++i) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
        EFI_FILE_PROTOCOL *root = 0;
        const uint8_t *path = 0;
        status = bs->HandleProtocol(handles[i], &guid, (void **)&fs);
        if (status == EFI_SUCCESS && fs) status = fs->OpenVolume(fs, &root);
        if (status == EFI_NO_MEDIA) continue;
        if (bs->HandleProtocol(handles[i], &path_guid, (void **)&path) != EFI_SUCCESS) path = 0;
        const uint32_t bytes = alone_bytes(path);
        const int ours = handles[i] == handle || (bytes && ip_alone_on(own, path, bytes - 4));
        const int open = status == EFI_SUCCESS && root;
        if ((!ours || !open) && alone_line("VOLUME:VOLUME=")) { ip_field("", i); ip_field(":STATUS=", status); ip_out("\r\n"); }
        if (!open) continue;
        alone_file(root, windows, "BOOTMGFW", i);
        if (!usual || handles[i] != handle) alone_file(root, standard, "BOOTX64", i);
        root->Close(root);
    }
    bs->FreePool(handles);
    return count;
}

/** Look through the partition tables of one disk for an EFI system partition or a bootable one. Reads only.
 * @param entry receives its number in the table, counted from 1, or 0.
 * @return the firmware's answer to the last read, or EFI_UNSUPPORTED: blocks or a table of another form. */
static EFI_STATUS alone_tables(EFI_BLOCK_IO_PROTOCOL *io, uint32_t *entry)
{
    static __declspec(align(4096)) uint8_t block[4096];
    const EFI_BLOCK_IO_MEDIA *media = io->Media;
    const uint32_t bytes = media->BlockSize;
    const EFI_LBA head[2] = {1, media->LastBlock}; /* the primary header and its backup (pp. 202, 203) */
    *entry = 0;
    if (bytes < 512 || bytes > sizeof block || bytes & (bytes - 1) || media->IoAlign > sizeof block) return EFI_UNSUPPORTED;
    EFI_STATUS status = io->ReadBlocks(io, media->MediaId, 0, bytes, block);
    if (status != EFI_SUCCESS || (*entry = ip_alone_mbr(block)) != 0) return status;
    for (unsigned h = 0; h < 2 && head[h] && head[h] <= media->LastBlock; ++h) {
        IpAloneGpt gpt;
        status = io->ReadBlocks(io, media->MediaId, head[h], bytes, block);
        if (status != EFI_SUCCESS) return status;
        const int form = ip_alone_gpt(block, &gpt);
        if (form < 0) return EFI_UNSUPPORTED;
        for (uint32_t i = 0; form && i < gpt.entries; ++i) {
            const uint32_t at = i * gpt.size; /* at most 16 MiB */
            if (!(at % bytes)) status = io->ReadBlocks(io, media->MediaId, gpt.lba + at / bytes, bytes, block);
            if (status != EFI_SUCCESS) return status;
            if (ip_alone_system(block + at % bytes)) { *entry = i + 1; return status; }
        }
    }
    return status;
}
/** Look on every disk but our own medium for an EFI system partition, empty or not. There has to be such a
 * disk: Windows is on it, and if the firmware does not show it, nobody has looked. Without a medium in it a
 * drive is empty only if the medium can be taken out (p. 591). Another one is a disk that is not ready.
 * @param own receives `medium`.
 * @return how many disks have a medium, ours among them. */
static UINTN alone_disks(IpAloneOwn *own)
{
    static EFI_GUID guid = EFI_BLOCK_IO_PROTOCOL_GUID, path_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_HANDLE *handles = 0;
    UINTN count = 0, disks = 0, others = 0;
    own->medium = 0;
    const EFI_STATUS listed = bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles);
    if (listed != EFI_SUCCESS) count = 0;
    for (UINTN i = 0; i < count; ++i) {
        EFI_BLOCK_IO_PROTOCOL *io = 0;
        const uint8_t *path = 0;
        uint32_t entry = 0;
        EFI_STATUS status = bs->HandleProtocol(handles[i], &guid, (void **)&io);
        if (status == EFI_SUCCESS && io && io->Media) {
            const int present = io->Media->MediaPresent, removable = io->Media->RemovableMedia;
            if (io->Media->LogicalPartition || (removable && !present)) continue; /* p. 591 */
            disks += present ? 1 : 0;
            if (bs->HandleProtocol(handles[i], &path_guid, (void **)&path) != EFI_SUCCESS) path = 0;
            const uint32_t bytes = alone_bytes(path);
            if (bytes && ip_alone_medium(own, path, bytes - 4)) {
                if (own->medium < bytes - 4) own->medium = bytes - 4;
                continue;
            }
            status = present ? alone_tables(io, &entry) : EFI_NO_MEDIA;
            if (status == EFI_NO_MEDIA && removable) continue;
            ++others;
            if (status == EFI_SUCCESS && !entry) continue;
        }
        if (!alone_line("PARTITION:DISK=")) continue;
        ip_field("", i); ip_field(":ENTRY=", entry); ip_field(":STATUS=", status); ip_out("\r\n");
    }
    if (listed == EFI_SUCCESS) bs->FreePool(handles);
    if (!others && alone_line("DISKS")) { ip_field(":STATUS=", listed); ip_out("\r\n"); }
    return disks;
}
/** @return READONLY of the line HV:IP:ALONE:VOLUMES. */
static uint64_t alone_read_only(EFI_HANDLE own)
{
    static EFI_GUID guid = EFI_BLOCK_IO_PROTOCOL_GUID;
    EFI_BLOCK_IO_PROTOCOL *io = 0;
    if (bs->HandleProtocol(own, &guid, (void **)&io) != EFI_SUCCESS || !io || !io->Media) return 2;
    return io->Media->ReadOnly ? 1 : 0;
}

/** Show a load option on the screen, under the name that the firmware's setup has for it, so that a person
 * finds it there. The log has the number only: a name can say whose disk it is.
 * @param size of `v`, 0: it could not be read. */
static void alone_show(const char *kind, uint32_t number, const uint8_t *v, uint32_t size)
{
    char text[64];
    uint32_t n = 0;
    for (uint32_t shift = 16; shift; shift -= 4) text[n++] = "0123456789ABCDEF"[number >> (shift - 4) & 15];
    text[n++] = ' ';
    for (uint32_t at = 6; at + 1 < size && n < sizeof text - 1 && (v[at] || v[at + 1]); at += 2) /* p. 155 */
        text[n++] = v[at + 1] || v[at] < 0x20 || v[at] > 0x7e ? '?' : (char)v[at];
    text[n] = 0;
    screen("Entry of the firmware: "); screen(kind); screen(text); screen("\r\n");
}
/** Judge every load option by ip_shut_alone.h.
 * @param names receives how many variables there are.
 * @return 0: the list was not read to its end. */
static int alone_options(EFI_RUNTIME_SERVICES *rs, const IpAloneOwn *own, uint32_t *names)
{
    static EFI_GUID global = EFI_GLOBAL_VARIABLE;
    static CHAR16 name[512];
    static uint8_t value[4096];
    EFI_GUID guid = {0, 0, 0, {0}};
    EFI_STATUS status = EFI_SUCCESS;
    name[0] = 0; /* the first call asks with an empty name (p. 301) */
    for (*names = 0; *names < AloneNames; ++*names) {
        UINTN size = sizeof name;
        uint32_t kind = 0;
        status = rs->GetNextVariableName(&size, name, &guid);
        if (status != EFI_SUCCESS) break;
        const int number = ip_boot_name(name, &kind);
        if (number < 0 || (kind != IpBootOsRecovery && !same_guid(&guid, &global))) continue;
        if (!ip_alone_counts(kind)) continue;
        size = sizeof value;
        const EFI_STATUS read = rs->GetVariable(name, &guid, 0, &size, value);
        if (read == EFI_SUCCESS && !ip_alone_other(value, (uint32_t)size, own)) continue;
        if (!alone_line("OPTION:KIND=")) continue;
        ip_out(ip_boot_kind[kind]); ip_field(":N=", (uint64_t)number); ip_field(":STATUS=", read); ip_out("\r\n");
        alone_show(ip_boot_kind[kind], (uint32_t)number, value, read == EFI_SUCCESS ? (uint32_t)size : 0);
    }
    if (status == EFI_NOT_FOUND) return 1; /* there is no next one (p. 301) */
    if (alone_line("OPTIONS:AFTER=")) { ip_field("", *names); ip_field(":STATUS=", status); ip_out("\r\n"); }
    return 0;
}

/** Can anything but our loader start a system here?
 * @param st     its firmware has connected every disk.
 * @param loaded our own image.
 * @return NULL, or "LINK WINDOWS ALONE": something can, or the firmware did not let us see whether. */
static const char *alone_ask(EFI_SYSTEM_TABLE *st, EFI_LOADED_IMAGE_PROTOCOL *loaded)
{
    static EFI_GUID guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    static const char standard[] = "\\EFI\\BOOT\\BOOTX64.EFI";
    static IpAloneOwn own; /* `length` 0 */
    const uint8_t *volume = 0, *file = (const uint8_t *)loaded->FilePath;
    uint32_t bytes = alone_bytes(file), names = 0;
    if (!bytes || !ip_alone_path(file, bytes, &own.file) || own.file.device) own.file.length = 0;
    if (st->BootServices->HandleProtocol(loaded->DeviceHandle, &guid, (void **)&volume) != EFI_SUCCESS) volume = 0;
    bytes = alone_bytes(volume);
    if (bytes) { own.volume = volume; own.bytes = bytes - 4; }
    int usual = own.file.length == sizeof standard - 1;
    for (uint32_t i = 0; usual && i < own.file.length; ++i) usual = own.file.name[i] == (uint8_t)standard[i];
    const UINTN disks = alone_disks(&own), volumes = alone_volumes(loaded->DeviceHandle, &own, usual);
    const int whole = alone_options(st->RuntimeServices, &own, &names);
    ip_field("HV:IP:ALONE:VOLUMES=", volumes); ip_field(":VARIABLES=", names); ip_field(":OTHERS=", alone_others);
    ip_field(":OWN=", (uint64_t)usual); ip_field(":END=", (uint64_t)whole); ip_field(":DISKS=", disks);
    ip_field(":READONLY=", alone_read_only(loaded->DeviceHandle)); ip_out("\r\n");
    return alone_others ? "LINK WINDOWS ALONE" : 0;
}

/* ---- the firmware's driver ---- */
enum { /* the command register */
    PortMemory = 2, /**< bit 1: the function answers in its memory ranges */
    PortMaster = 4  /**< bit 2: it may start transfers */
};
static uint32_t port_command(uint32_t at) { return ip_card_read(0, at << 8 | 4) & 0xffff; }

/** Take the device away from the firmware's driver, and let it start no transfer any more. Whatever that
 * driver gave the device to write to is free memory behind the disconnection, and soon the guest's.
 * The driver's children, such as a network interface, go first (p. 272).
 * It answers in its memory ranges afterwards, also if the driver has switched that off (observed on VMware
 * nested SVM: the register was 0). The hypervisor's own driver needs its registers. And only a device that
 * answers shows whether its ranges are closed: another one reads as ones for everybody. So the register is
 * judged and not the firmware's two answers, for EFI_UNSUPPORTED is an allowed one (p. 732).
 * Nothing here is taken back behind a later refusal: the memory that the driver gave the device is free, and
 * the machine waits with it until it is switched off.
 * @param at bus << 8 | device << 3 | function.
 * @return NULL, or "LINK IN USE": a driver or a program still holds it (BY_DRIVER, EXCLUSIVE; p. 261), the
 *         firmware does not say so or has no interface for it, or the command register does not end with
 *         bit 1 on and bit 2 off. */
static const char *port_release(uint32_t at)
{
    static EFI_GUID guid = EFI_PCI_IO_PROTOCOL_GUID;
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *entry = 0;
    EFI_PCI_IO_PROTOCOL *io = 0;
    EFI_HANDLE *handles = 0, handle = 0;
    UINTN count = 0;
    uint32_t drivers = 0;
    if (bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles) != EFI_SUCCESS) return "LINK IN USE";
    for (UINTN i = 0; i < count && !handle; ++i) {
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        if (bs->HandleProtocol(handles[i], &guid, (void **)&io) == EFI_SUCCESS && io &&
            io->GetLocation(io, &segment, &bus, &device, &function) == EFI_SUCCESS && !segment &&
            (bus << 8 | device << 3 | function) == at) handle = handles[i];
    }
    bs->FreePool(handles);
    if (!handle) return "LINK IN USE";
    const uint32_t before = port_command(at);
#if HV_IP_LINK_START == 2
    const EFI_STATUS gone = EFI_SUCCESS; /* the negative: nobody asks the driver to go */
#else
    const EFI_STATUS gone = bs->DisconnectController(handle, 0, 0);
#endif
    count = 0;
    const EFI_STATUS told = bs->OpenProtocolInformation(handle, &guid, &entry, &count);
    if (told == EFI_SUCCESS) {
        for (UINTN i = 0; i < count; ++i)
            drivers += entry[i].Attributes & (EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_EXCLUSIVE) ? 1 : 0;
        if (entry) bs->FreePool(entry);
    }
    const int held = gone != EFI_SUCCESS || told != EFI_SUCCESS || drivers;
    if (!held) {
        (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0); /* p. 732 */
        (void)io->Attributes(io, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_MEMORY, 0); /* p. 714 */
    }
    const uint32_t now = port_command(at);
    ip_field("HV:IP:LINK:RELEASED=", at); ip_field(":GONE=", gone); ip_field(":TOLD=", told); ip_field(":DRIVERS=", drivers);
    ip_field(":BEFORE=", before); ip_field(":COMMAND=", now); ip_out("\r\n");
    return held || (now & (PortMemory | PortMaster)) != PortMemory ? "LINK IN USE" : 0;
}

/* ---- behind a refusal ---- */
/** What a person can do about a refusal, in plain words. */
static const char *link_advice(const char *name)
{
    if (ip_look_same(name, "LINK WINDOWS ALONE"))
        return "Something else on this PC could start Windows without the hypervisor: an entry of the\r\n"
               "firmware, also one for the network or for a device that is not there now, or a partition\r\n"
               "that the firmware can read or start, even an empty one. A USB drive that is still\r\n"
               "connected counts as well. Or the firmware did not show the PC's disk. The log names it.\r\n"
               "What to do with an entry shown above: delete it in the firmware's setup, where the boot\r\n"
               "options are. To switch it off there is not enough. With one for the network, switch\r\n"
               "network boot off first, or the firmware may write it again.\r\n"
               "Everything else: remove it, or restore it to a normal PC, as the guide describes.\r\n";
    if (ip_look_same(name, "LINK IN USE"))
        return "The PC's firmware still uses the network port that belongs to the hypervisor.\r\n"
               "What to do: switch the firmware's network support off in its setup.\r\n";
    if (ip_look_same(name, "LINK NO DEVICE"))
        return "The hypervisor's network port was not found.\r\n"
               "What to do: look whether it is switched off in the firmware's setup.\r\n";
    return "What to do: write down the name above, and look it up on the second PC.\r\n";
}
/** Stay. A return is an Exit() with our status (p. 286), and no status keeps the firmware from going on: it
 * tries the next boot option, or after EFI_SUCCESS it may stop at its menu (p. 153). Its watchdog would
 * reset the machine 5 minutes after our start (p. 154), so that is switched off (p. 289). Not earlier: a
 * check that hangs may still end in a reset, which leads to our loader again.
 * This wait has no end on purpose. HV:IP:LINK:WAITS says that it was reached.
 * A key into the firmware's setup is not offered in this version.
 * @param st   boot services are there, and what the loader had allocated is given back.
 * @param name of the refusal, which is on the screen and in the log already. */
__declspec(noreturn) static void link_stays(EFI_SYSTEM_TABLE *st, const char *name)
{
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in = st->ConIn;
    EFI_INPUT_KEY key;
    /* 0 seconds switch it off. The codes up to FFFFh are the firmware's own (p. 289). */
    const EFI_STATUS quiet = st->BootServices->SetWatchdogTimer(0, 0x10000, 0, 0);
    ip_field("HV:IP:LINK:WATCHDOG=", quiet); ip_out("\r\n");
    screen("The hypervisor did not start. Windows was NOT started: without the hypervisor it would\r\n"
           "have the network port that belongs to the hypervisor alone.\r\n");
    screen(link_advice(name));
    screen("This PC waits here and starts nothing by itself. P switches it off.\r\n");
    for (unsigned i = 0; in && i < 64 && in->ReadKeyStroke(in, &key) == EFI_SUCCESS; ++i) {} /* pressed before */
    for (uint32_t tenths = 0;; tenths += tenths < 251) {
        if (tenths == 250) {
            ip_out("HV:IP:LINK:WAITS\r\n");
            ip_log_drain(&ip_log);
        }
        if (in && in->ReadKeyStroke(in, &key) == EFI_SUCCESS && (key.UnicodeChar | 0x20) == 'p') {
            ip_out("HV:IP:LINK:OFF KEY\r\n");
            ip_log_drain(&ip_log);
            st->RuntimeServices->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, 0); /* p. 324 */
            screen("The firmware did not switch the PC off. Use its power button.\r\n");
        }
        st->BootServices->Stall(100000);
    }
}
#endif
