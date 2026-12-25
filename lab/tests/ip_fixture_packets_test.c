/** @file Host test of firmware/ip_fixture_packets.h: the fixture's PC against the hypervisor's own end (ip_link_port.h
 * on ip_net_guest.h), and the search for the key.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_packets_test.c && ip_fixture_packets_test.exe */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_fixture_packets.h"
#define IP_LINK_PORT_WINDOW() ((void)0)
#include "../../firmware/ip_link_port.h"

#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); return 1; } } while (0)

static IpNetRings rings;
static IpLinkPort port;
static SfpPc pc;
static SfpSearch search;
static SfHeard heard;
static uint64_t frame[IpNetWords + 1];
static uint8_t *const bytes_of = (uint8_t *)frame;

static uint32_t takes(void)
{
    const uint32_t bytes = (uint32_t)ip_net_call(&port.net, IpFrameBytes, 0, 0, 0);
    for (uint32_t i = 0; 8 * i < bytes; ++i) frame[i] = ip_net_call(&port.net, IpFrameWord, i, 0, 0);
    if (bytes) (void)ip_net_call(&port.net, IpFrameTaken, 0, 0, 0);
    return bytes;
}
static int gives(uint32_t count)
{
    const uint32_t bytes = ip_udp_send(&pc.cable, &pc.to, bytes_of, count);
    for (uint32_t i = 0; 8 * i < bytes; i += 2) (void)ip_net_call(&port.net, IpFrameWrite, i, frame[i], frame[i + 1]);
    return (int)ip_net_call(&port.net, IpFrameSend, bytes, 0, 0);
}

static int check_packets(void)
{
    static const IpClock clock = {.hz = UINT64_C(4000000000)};
    static uint8_t answer[4 + 3000];
    static char ring[4096];
    const uint64_t word[3] = {7, 8, 9};
    IpSerialOrder order;
    const char *why = 0;
    CHECK(!ip_net_start(&port.net, &rings));
    ip_udp_copy(port.cable.mac, port.net.mac, 6);
    port.cable.ip[0] = port.cable.pc[0] = 10;
    port.cable.ip[3] = 1;
    port.cable.pc[3] = 2;
    port.cable.port = 51000;
    port.link.peer.mac[0] = 2;
    port.link.peer.port = 50000;
    port.link.piece = IpLinkPiece;
    for (unsigned i = 0; i < IpHmacKey; ++i) port.link.key[i] = (uint8_t)(0xc5 + 31 * i);
    const char *left;
    CHECK(!ip_link_port_key(&port, &clock, &left));
    uint32_t bytes = takes();
    CHECK(!sfp_key(&pc, bytes_of, bytes - 1) && sfp_key(&pc, bytes_of, bytes));
    for (unsigned i = 0; i < bytes; ++i) CHECK(!bytes_of[i]);

    /* An order arrives as it is, and one with a wrong bit does not. */
    uint32_t count = sfp_order(&pc, bytes_of, IpSerialMemory, word, 3);
    bytes_of[IpUdpText + IpLinkHead + 8] ^= 1;
    CHECK(gives(count) && ip_link_port_take(&port, &order, &why) == IpLinkDrop && port.link.forged == 1);
    bytes_of[IpUdpText + IpLinkHead + 8] ^= 1;
    sfp_asks(&pc, bytes_of);
    CHECK(gives(count) && ip_link_port_take(&port, &order, &why) == IpLinkDo && order.kind == IpSerialMemory);
    CHECK(order.word[0] == 7 && order.word[1] == 8 && order.word[2] == 9 && !port.link.shape && port.link.forged == 1);

    /* Its answer in three pieces, with text of the log before the last one. */
    for (unsigned i = 0; i < sizeof answer; ++i) answer[i] = (uint8_t)(13 * i + i / 256);
    answer[0] = IpSerialMemory | 0x80;
    answer[1] = 0;
    ip_serial_put(answer + 2, sizeof answer - 4, 2);
    ip_link_answer(&port.link, sizeof answer);
    CHECK(ip_link_port_answer(&port, answer, 2) == 2);
    memcpy(ring, "HV:CFG:V=1\r\n", 12);
    CHECK(ip_link_port_log(&port, ring, sizeof ring, 12, 1) == 1 && ip_link_port_answer(&port, answer, 2) == 1);
    CHECK(sfp_take(&pc, bytes_of, takes(), &heard) == SfpPiece && sfp_take(&pc, bytes_of, takes(), &heard) == SfpPiece);
    CHECK(sfp_take(&pc, bytes_of, takes(), &heard) == SfpText && pc.begins && pc.text == 12 && !pc.gaps && !heard.whole);
    CHECK(sfp_take(&pc, bytes_of, bytes = takes(), &heard) == SfpWhole);
    CHECK(sf_body(&heard) == 3000 && !memcmp(heard.byte, answer, sizeof answer));
    /* That piece again: it still answers this order, and with a wrong bit or for another order it is none. */
    CHECK(sfp_take(&pc, bytes_of, bytes, &heard) == SfpWhole);
    ++pc.asked;
    CHECK(sfp_take(&pc, bytes_of, bytes, &heard) == SfpWrong);
    --pc.asked;
    bytes_of[bytes - 1] ^= 1;
    CHECK(sfp_take(&pc, bytes_of, bytes, &heard) == SfpWrong);
    /* Also with the sums of IP and UDP right, which anybody on the cable can make. */
    CHECK(ip_udp_send(&port.cable, &port.link.peer, bytes_of, bytes - IpUdpText) == bytes);
    CHECK(sfp_take(&pc, bytes_of, bytes, &heard) == SfpWrong);
    /* A gap in the text is counted. */
    CHECK(ip_link_port_log(&port, ring, sizeof ring, 12 + 2 * sizeof ring, 1) == 1);
    CHECK(sfp_take(&pc, bytes_of, takes(), &heard) == SfpText && pc.gaps == 1 && pc.text == sizeof ring + 12 + IpLinkPiece);
    return 0;
}

/** Each form is found wherever it lies, also a piece of 15 bytes, and neither what is left of the PC's own work nor
 * other memory is taken for one. */
static int check_search(void)
{
    static uint64_t memory[64];
    static uint8_t form[10][64];
    static IpHmacWork work;
    uint8_t *at = (uint8_t *)memory;
    const uint8_t *key = port.link.key;
    CHECK(sfp_find(&search, (uint64_t)memory, sizeof memory) == SFP_NONE && sfp_search(&search, &pc) && search.count == SfpValues);
    for (unsigned i = 0; i < 32; ++i) {
        form[0][i] = key[i]; form[1][i] = key[i] ^ 0x36; form[2][i] = key[i] ^ 0x5c;
        form[3][i] = key[i ^ 3]; form[4][i] = key[i ^ 3] ^ 0x36; form[5][i] = key[i ^ 3] ^ 0x5c;
    }
    for (unsigned k = 0; k < 2; ++k) {
        ip_hmac_pad(&work, key, k ? 0x5c5c5c5cu : 0x36363636u);
        memcpy(form[6 + k], work.state, 32);
        memcpy(form[8 + k], work.block, 64);
    }
    for (unsigned f = 0; f < 10; ++f) for (unsigned shift = 0; shift < 8; ++shift) for (unsigned from = 0; from + 15 <= (f < 8 ? 32u : 64u); ++from) {
        for (unsigned i = 0; i < sizeof memory; ++i) at[i] = (uint8_t)(i * 167 + shift);
        CHECK(sfp_find(&search, (uint64_t)memory, sizeof memory) == SFP_NONE);
        memcpy(at + 200 + shift, form[f] + from, 15);
        const uint64_t found = sfp_find(&search, (uint64_t)memory, sizeof memory);
        CHECK(found >= (uint64_t)memory + 200 && found <= (uint64_t)memory + 208);
    }
    CHECK(sfp_find(&search, (uint64_t)&pc, sizeof pc & ~(size_t)7) == SFP_NONE && sfp_find(&search, (uint64_t)&search, sizeof search & ~(size_t)7) == SFP_NONE);
    CHECK(sfp_find(&search, (uint64_t)frame, sizeof frame) == SFP_NONE && sfp_find(&search, (uint64_t)&heard, sizeof heard & ~(size_t)7) == SFP_NONE);
    return 0;
}

int main(void)
{
    if (check_packets() || check_search()) return 1;
    puts("ip_fixture_packets: the PC and the hypervisor understand each other, and the key is found in each form");
    return 0;
}
