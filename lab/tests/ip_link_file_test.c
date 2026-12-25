/** @file Host test of firmware/ip_link_file.h: what an owner may write, and which line is named for what he may not.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_link_file_test.c && ip_link_file_test.exe */
#define _CRT_SECURE_NO_WARNINGS /* strcat */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_link_file.h"

#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); return 1; } } while (0)

static IpUdpCable cable;
static IpUdpPeer peer;
/** The text ends at the last byte of `room`, so a read behind it is outside of the array. */
static uint32_t read(const char *text)
{
    static uint8_t room[IpLinkFileMost];
    const size_t bytes = strlen(text);
    memset(room, '7', sizeof room);
    memcpy(room + sizeof room - bytes, text, bytes);
    memset(&cable, 0xee, sizeof cable);
    memset(&peer, 0xee, sizeof peer);
    return ip_link_file(room + sizeof room - bytes, (uint32_t)bytes, &cable, &peer);
}
static int right(void)
{
    static const uint8_t ours[4] = {192, 168, 77, 1}, pc[4] = {192, 168, 77, 2}, mac[6] = {2, 0, 0, 0xab, 0xcd, 0x0e};
    return !memcmp(cable.ip, ours, 4) && !memcmp(cable.pc, pc, 4) && !memcmp(peer.mac, mac, 6) && cable.port == 51000 &&
           peer.port == 50000 && cable.mac[0] == 0xee && cable.mac[5] == 0xee;
}

int main(void)
{
    static const char *const lines[5] = {"hypervisor 192.168.77.1\n", "port 51000\n", "pc 192.168.77.2\n", "pc-port 50000\n",
                                         "pc-mac 02:00:00:AB:cd:0e\n"};
    char text[512];
    CHECK(!read("# cable\r\n\r\nhypervisor\t192.168.77.1\r\n  pc   192.168.77.2  \r\nport 51000\r\npc-port 50000\r\npc-mac 02:00:00:ab:cd:0e\r\n") && right());
    /* In any order, and without an end of the last line; each one missing, and each one twice. */
    for (unsigned first = 0; first < 5; ++first) {
        text[0] = 0;
        for (unsigned i = 0; i < 5; ++i) strcat(text, lines[(first + i) % 5]);
        CHECK(!read(text) && right());
        strcat(text, lines[first]);
        CHECK(read(text) == 6);
        text[strlen(text) - strlen(lines[first]) - 1] = 0;
        CHECK(!read(text) && right());
        text[0] = 0;
        for (unsigned i = 1; i < 5; ++i) strcat(text, lines[(first + i) % 5]);
        CHECK(read(text) == 5);
    }
    CHECK(read("") == 1 && read("# nothing\n") == 2);
    /* Values that are none, each in the third line. */
    static const char *const wrong[] = {
        "hypervisor", "hypervisor ", "hypervisor 192.168.77", "hypervisor 192.168.77.", "hypervisor 192.168.77.256", "hypervisor 192.168.77.1.1",
        "hypervisor 192.168.77.1 x", "hypervisor 192.168.7a.1", "hypervisor 0.168.77.1", "hypervisor 127.0.0.1", "hypervisor 224.0.0.1",
        "hypervisor 255.255.255.255", "hypervisor 10.0.0.9", "hypervisors 192.168.77.1", "Hypervisor 192.168.77.1", "hyper 192.168.77.1",
        "port 0", "port 65536", "port 510000", "port -1", "port 0x10", "pc-port", "pc-mac 02:00:00:ab:cd", "pc-mac 02:00:00:ab:cd:0g",
        "pc-mac 02-00-00-ab-cd-0e", "pc-mac 02:00:00:ab:cd:0e:01", "pc-mac 03:00:00:ab:cd:0e", "pc-mac 00:00:00:00:00:00",
        "pc-mac ff:ff:ff:ff:ff:ff", "\xef\xbb\xbfport 51000"};
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; ++i) {
        (void)snprintf(text, sizeof text, "# one\npc 10.0.0.9\n%s\n", wrong[i]);
        if (read(text) != 3) { printf("failed: taken, or another line: %s\n", wrong[i]); return 1; }
        (void)snprintf(text, sizeof text, "# one\npc 10.0.0.9\n%s", wrong[i]); /* the file ends in the middle of it */
        if (read(text) != 3) { printf("failed: taken at the end, or another line: %s\n", wrong[i]); return 1; }
    }
    /* Addresses that differ in one half only are two. */
    CHECK(read("pc 10.0.0.9\nhypervisor 10.0.0.8\n") == 3 && read("pc 10.0.0.9\nhypervisor 10.1.0.9\n") == 3);
    puts("ip_link_file: five names, each once, and the line that is wrong");
    return 0;
}
