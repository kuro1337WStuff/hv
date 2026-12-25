/** @file Host test of firmware/ip_shut_alone.h: which variables count, entries that name our own loader
 * in each form that the firmware may use, and entries that name something else, are cut off or broken;
 * which disk is our medium, and what a partition table holds. Reading the tables: ip_shut_start_test.c.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_shut_alone_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_shut_alone.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* ---- paths, put together node by node ---- */
typedef struct { uint8_t at[2048]; uint32_t bytes; } Path;
static void node(Path *p, uint8_t type, uint8_t sub, const void *body, uint32_t bytes)
{
    uint8_t *n = p->at + p->bytes;
    n[0] = type; n[1] = sub; n[2] = (uint8_t)(bytes + 4); n[3] = (uint8_t)((bytes + 4) >> 8);
    if (bytes) memcpy(n + 4, body, bytes);
    p->bytes += bytes + 4;
}
static void file(Path *p, const char *name)
{
    uint8_t wide[1024];
    uint32_t bytes = 0;
    do { wide[bytes++] = (uint8_t)*name; wide[bytes++] = 0; } while (*name++);
    node(p, 4, 4, wide, bytes);
}
static void end(Path *p) { node(p, 0x7f, 0xff, 0, 0); }
static const uint8_t root[8] = {0xd0, 0x41, 3, 10}, slot[2] = {0, 0x11}, port[6] = {1}, other_port[6] = {2};
/** A partition: the Hard Drive node with `mark` in its signature (p. 379). */
static void partition(Path *p, uint8_t mark)
{
    uint8_t body[38] = {1};
    body[20] = mark;
    body[36] = body[37] = 2;
    node(p, 4, 1, body, sizeof body);
}
static void disk(Path *p, const uint8_t *where, uint8_t mark)
{
    node(p, 2, 1, root, sizeof root);
    node(p, 1, 1, slot, sizeof slot);
    node(p, 3, 18, where, 6);
    partition(p, mark);
}
#define OWN "\\EFI\\BOOT\\BOOTX64.EFI"

/** The load option with this path, of an entry that is not active. */
static int other(const Path *path, const IpAloneOwn *own)
{
    static uint8_t v[4096];
    memset(v, 0, sizeof v);
    v[4] = (uint8_t)path->bytes; v[5] = (uint8_t)(path->bytes >> 8);
    v[6] = 'W'; v[8] = 'i';
    memcpy(v + 12, path->at, path->bytes);
    return ip_alone_other(v, 12 + path->bytes, own);
}

static Path volume;
static IpAloneOwn ours(const char *name)
{
    IpAloneOwn own;
    Path f = {{0}, 0};
    memset(&volume, 0, sizeof volume);
    disk(&volume, port, 7);
    own.volume = volume.at;
    own.bytes = volume.bytes;
    own.medium = 0;
    file(&f, name);
    end(&f);
    CHECK(ip_alone_path(f.at, f.bytes, &own.file) && own.file.length && !own.file.device);
    return own;
}

static void check_own(void)
{
    const IpAloneOwn own = ours(OWN);
    /* whole, short, in another case, the name in pieces with every kind of separator between them */
    for (unsigned form = 0; form < 8; ++form) {
        Path p = {{0}, 0};
        if (form & 1) partition(&p, 7);
        else disk(&p, port, 7);
        switch (form >> 1) {
        case 0: file(&p, OWN); break;
        case 1: file(&p, "\\efi\\Boot\\bootx64.efi"); break;
        case 2: file(&p, "\\EFI"); file(&p, "BOOT\\"); file(&p, "\\BOOTX64.EFI"); break;
        default: file(&p, "EFI\\\\BOOT"); file(&p, "BOOTX64.EFI"); break;
        }
        end(&p);
        CHECK(!other(&p, &own));
        IpAloneOwn unknown = own;
        unknown.file.length = 0;
        CHECK(other(&p, &unknown));
    }
}

static void check_other(void)
{
    const IpAloneOwn own = ours(OWN);
    static const char *const names[] = {"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", "\\EFI\\BOOT\\BOOTX64.EF", "\\EFI\\BOOT\\BOOTX64.EFI2",
                                        "\\EFI\\BOOT\\BOOTX65.EFI", ""};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
        Path p = {{0}, 0};
        partition(&p, 7);
        file(&p, names[i]);
        end(&p);
        CHECK(other(&p, &own));
    }
    Path p = {{0}, 0};
    partition(&p, 8); file(&p, OWN); end(&p); /* another partition */
    CHECK(other(&p, &own));
    memset(&p, 0, sizeof p);
    disk(&p, other_port, 7); file(&p, OWN); end(&p); /* a copy of the disk at another port */
    CHECK(other(&p, &own));
    memset(&p, 0, sizeof p);
    file(&p, OWN); end(&p); /* no volume: the firmware tries it on all of them (p. 155) */
    CHECK(other(&p, &own));
    IpAloneOwn nowhere = own; /* the firmware has no path for our volume */
    nowhere.bytes = 0;
    CHECK(other(&p, &nowhere));
    memset(&p, 0, sizeof p);
    node(&p, 1, 1, slot, sizeof slot); disk(&p, port, 7); file(&p, OWN); end(&p); /* longer than ours */
    CHECK(other(&p, &own));
    memset(&p, 0, sizeof p);
    disk(&p, port, 7); file(&p, OWN); node(&p, 1, 1, slot, sizeof slot); end(&p); /* something behind the file */
    CHECK(other(&p, &own));

    /* a short form that does not begin with the Hard Drive node: here our volume is a CD */
    IpAloneOwn cd = own;
    Path whole = {{0}, 0};
    static const uint8_t entry[20] = {0};
    node(&whole, 3, 18, port, 6); node(&whole, 4, 2, entry, sizeof entry);
    cd.volume = whole.at;
    cd.bytes = whole.bytes;
    memset(&p, 0, sizeof p);
    node(&p, 4, 2, entry, sizeof entry); file(&p, OWN); end(&p);
    CHECK(other(&p, &cd));
    memset(&p, 0, sizeof p);
    node(&p, 3, 18, port, 6); node(&p, 4, 2, entry, sizeof entry); file(&p, OWN); end(&p);
    CHECK(!other(&p, &cd));

    /* the end of our path has the same bytes, but no node of ours begins there */
    uint8_t body[42 + 8] = {0};
    Path inside = {{0}, 0}, tail = {{0}, 0};
    partition(&tail, 7);
    memcpy(body + 8, tail.at, tail.bytes);
    node(&inside, 1, 4, body, sizeof body);
    cd.volume = inside.at;
    cd.bytes = inside.bytes;
    file(&tail, OWN); end(&tail);
    CHECK(other(&tail, &cd));
}

static void check_no_file(void)
{
    const IpAloneOwn own = ours(OWN);
    static const uint8_t guid[16] = {1};
    Path p = {{0}, 0};
    disk(&p, other_port, 9); end(&p); /* a device alone */
    CHECK(!other(&p, &own));
    memset(&p, 0, sizeof p);
    node(&p, 4, 7, guid, 16); node(&p, 4, 6, guid, 16); end(&p); /* a program inside the firmware */
    CHECK(!other(&p, &own));
    /* no file has to be on a volume for these: MAC, IPv4, IPv6, URI, and the old kind */
    static const uint8_t ways[][2] = {{3, 11}, {3, 12}, {3, 13}, {3, 24}, {5, 1}}, body[33] = {2};
    for (unsigned i = 0; i < sizeof ways / sizeof ways[0]; ++i) {
        memset(&p, 0, sizeof p);
        node(&p, 1, 1, slot, sizeof slot); node(&p, ways[i][0], ways[i][1], body, sizeof body); end(&p);
        CHECK(other(&p, &own));
    }
    /* our own file or a bare disk in front, and another instance or path behind it */
    for (unsigned i = 0; i < 4; ++i) {
        memset(&p, 0, sizeof p);
        disk(&p, port, 7);
        if (i & 1) file(&p, OWN);
        node(&p, 0x7f, i & 2 ? 1 : 0xff, 0, 0);
        disk(&p, other_port, 9); file(&p, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi"); end(&p);
        CHECK(other(&p, &own));
    }
}

static void check_broken(void)
{
    const IpAloneOwn own = ours(OWN);
    static uint8_t v[1024];
    Path p = {{0}, 0};
    disk(&p, port, 7); file(&p, OWN); end(&p);
    v[4] = (uint8_t)p.bytes;
    memcpy(v + 8, p.at, p.bytes);
    CHECK(!ip_alone_other(v, 8 + p.bytes, &own));
    for (uint32_t size = 0; size < 8 + p.bytes; ++size) CHECK(ip_alone_other(v, size, &own)); /* cut off */
    p.bytes -= 4;
    CHECK(other(&p, &own)); /* no end */

    /* the longest name that fits, and one more. The first character is the separator that is put there */
    static char name[IpAloneName + 1];
    IpAlonePath parts;
    for (uint32_t more = 0; more < 2; ++more) {
        Path f = {{0}, 0};
        memset(name, 'n', sizeof name);
        name[IpAloneName - 1 + more] = 0;
        file(&f, name); end(&f);
        CHECK(ip_alone_path(f.at, f.bytes, &parts) == !more && (more || parts.length == IpAloneName));
    }
    /* a name without its zero ends with its node */
    static const uint8_t bare[] = {4, 4, 6, 0, 'a', 0, 0x7f, 0xff, 4, 0};
    CHECK(ip_alone_path(bare, sizeof bare, &parts) && parts.length == 2 && parts.name[0] == '\\' && parts.name[1] == 'A');
    /* a node that is longer than what is left of its path, with an end where it would lead to */
    static const uint8_t over[24] = {4, 4, 20, 0, 'a', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x7f, 0xff, 4, 0};
    CHECK(ip_alone_path(over, sizeof over, &parts) && !ip_alone_path(over, 10, &parts));
}

static void check_counts(void)
{
    static const uint16_t recovery[] = {'O', 's', 'R', 'e', 'c', 'o', 'v', 'e', 'r', 'y', '0', '0', '0', '1', 0};
    static const uint16_t platform[] = {'P', 'l', 'a', 't', 'f', 'o', 'r', 'm', 'R', 'e', 'c', 'o', 'v', 'e', 'r', 'y', '0', '0', '0', '0', 0};
    static const uint16_t boot[] = {'B', 'o', 'o', 't', '0', '0', '0', '4', 0}, driver[] = {'D', 'r', 'i', 'v', 'e', 'r', '0', '0', '0', '0', 0};
    static const uint16_t prepare[] = {'S', 'y', 's', 'P', 'r', 'e', 'p', '0', '0', '0', '0', 0};
    uint32_t kind = 9;
    CHECK(ip_boot_name(boot, &kind) == 4 && ip_alone_counts(kind));
    CHECK(!ip_boot_name(driver, &kind) && ip_alone_counts(kind));
    CHECK(!ip_boot_name(prepare, &kind) && ip_alone_counts(kind));
    CHECK(ip_boot_name(recovery, &kind) == 1 && ip_alone_counts(kind));
    CHECK(!ip_boot_name(platform, &kind) && !ip_alone_counts(kind));
}

static void check_medium(void)
{
    const IpAloneOwn own = ours(OWN);
    Path p = {{0}, 0};
    node(&p, 2, 1, root, sizeof root);
    node(&p, 1, 1, slot, sizeof slot);
    const uint32_t bridge = p.bytes;
    node(&p, 3, 18, port, 6);
    CHECK(ip_alone_medium(&own, p.at, p.bytes));
    CHECK(!ip_alone_medium(&own, p.at, 0)); /* the disk has no path */
    for (uint32_t i = 0; i < p.bytes; ++i) {
        Path q = p;
        q.at[i] ^= 1;
        CHECK(!ip_alone_medium(&own, q.at, q.bytes));
    }
    p.bytes = bridge;
    disk(&p, port, 7); /* longer than ours */
    CHECK(!ip_alone_medium(&own, p.at, p.bytes));
    IpAloneOwn nowhere = own;
    nowhere.bytes = 0;
    CHECK(!ip_alone_medium(&nowhere, own.volume, own.bytes));
    /* a volume is on our medium if its path begins with the disk's */
    IpAloneOwn known = own;
    Path there = {{0}, 0};
    disk(&there, port, 9); /* another partition */
    CHECK(!ip_alone_on(&known, there.at, there.bytes)); /* nobody knows the disk */
    known.medium = bridge + 10;
    CHECK(ip_alone_on(&known, there.at, there.bytes) && ip_alone_on(&known, own.volume, own.bytes));
    CHECK(!ip_alone_on(&known, there.at, known.medium - 1) && !ip_alone_on(&known, there.at, 0));
    for (uint32_t i = 0; i < known.medium; ++i) {
        Path changed = there;
        changed.at[i] ^= 1;
        CHECK(!ip_alone_on(&known, changed.at, changed.bytes));
    }
}

static void wide(uint8_t *to, uint64_t value, uint32_t bytes)
{
    for (uint32_t i = 0; i < bytes; ++i) to[i] = (uint8_t)(value >> 8 * i);
}
static void check_tables(void)
{
    uint8_t block[512] = {0};
    static const uint8_t type[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};
    CHECK(ip_alone_system(type));
    for (uint32_t i = 0; i < 16; ++i) {
        memcpy(block, type, 16);
        block[i] ^= 0x80;
        CHECK(!ip_alone_system(block));
    }
    /* {number of entries, bytes of one}: what is looked through, and what is not */
    static const struct { uint32_t entries, size; int form; } forms[] = {
        {128, 128, 1}, {0, 128, 1}, {IpAloneEntries, 4096, 1}, {IpAloneEntries + 1, 128, -1}, {UINT32_MAX, 128, -1},
        {128, 0, -1}, {128, 64, -1}, {128, 129, -1}, {128, 384, -1}, {128, 8192, -1}};
    for (uint32_t i = 0; i < sizeof forms / sizeof forms[0]; ++i) {
        IpAloneGpt g;
        memset(block, 0, sizeof block);
        wide(block + 72, UINT64_C(0x123456789), 8);
        wide(block + 80, forms[i].entries, 4);
        wide(block + 84, forms[i].size, 4);
        CHECK(!ip_alone_gpt(block, &g));
        memcpy(block, "EFI PART", 8);
        CHECK(ip_alone_gpt(block, &g) == forms[i].form && g.lba == UINT64_C(0x123456789));
        CHECK(g.entries == forms[i].entries && g.size == forms[i].size);
    }
    /* the first record counts that is a system partition and has blocks */
    memset(block, 0, sizeof block);
    block[510] = 0x55; block[511] = 0xaa;
    CHECK(!ip_alone_mbr(block));
    block[446 + 4] = 0xef; /* without blocks */
    block[446 + 16 + 4] = 0x0c; wide(block + 446 + 16 + 12, 9, 4);
    CHECK(!ip_alone_mbr(block));
    block[446 + 48 + 4] = 0xef; wide(block + 446 + 48 + 12, UINT32_C(0x1000000), 4);
    CHECK(ip_alone_mbr(block) == 4);
    block[446 + 32 + 4] = 0xef; wide(block + 446 + 32 + 12, 1, 4);
    CHECK(ip_alone_mbr(block) == 3);
    block[446] = 0x80; /* bootable, but without blocks */
    CHECK(ip_alone_mbr(block) == 3);
    block[446 + 16] = 0x80;
    CHECK(ip_alone_mbr(block) == 2);
    block[511] = 0;
    CHECK(!ip_alone_mbr(block));
}

int main(void)
{
    check_own();
    check_other();
    check_no_file();
    check_broken();
    check_counts();
    check_medium();
    check_tables();
    if (failures) return 1;
    puts("ip_shut_alone: all checks passed");
    return 0;
}
