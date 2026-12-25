/** @file Host test of firmware/ip_net_guest.h with the real exchange of ip_link_port.h: the guest learns the key
 * from the frame that waits for it, sends an order and gets the answer, all by the calls it has in the fixture.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_net_guest_test.c && ip_net_guest_test.exe */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_net_guest.h"
#define IP_LINK_PORT_WINDOW() ((void)0)
#include "../../firmware/ip_link_port.h"

#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); return 1; } } while (0)

static IpNetRings rings;
static IpLinkPort port;
static const IpUdpCable back = {{2, 0, 0, 0, 0, 2}, {192, 168, 77, 2}, {192, 168, 77, 1}, 50000};
static const IpUdpPeer hypervisor = {{2, 0, 0, 0, 0, 1}, 51000};
static uint64_t frame[IpNetWords + 1];

static uint64_t call(uint64_t what, uint64_t at, uint64_t one, uint64_t two) { return ip_net_call(&port.net, what, at, one, two); }
/** @return the bytes of the next frame, which is in `frame` then. */
static uint32_t guest_takes(void)
{
    const uint32_t bytes = (uint32_t)call(IpFrameBytes, 0, 0, 0);
    for (uint32_t i = 0; 8 * i < bytes; ++i) frame[i] = call(IpFrameWord, i, 0, 0);
    if (bytes) (void)call(IpFrameTaken, 0, 0, 0);
    return bytes;
}
static uint64_t guest_sends(uint32_t bytes)
{
    for (uint32_t i = 0; 8 * i < bytes; i += 2) if (!call(IpFrameWrite, i, frame[i], frame[i + 1])) return 0;
    return call(IpFrameSend, bytes, 0, 0);
}
/** The key anywhere in what the port keeps. */
static int kept(const uint8_t *key)
{
    for (size_t i = 0; i + 8 <= sizeof rings; ++i) if (!memcmp((const uint8_t *)&rings + i, key + 8, 8)) return 1;
    return 0;
}

int main(void)
{
    static const IpClock clock = {.hz = UINT64_C(4000000000)};
    static IpHmacWork work;
    uint8_t key[IpHmacKey], *bytes_of = (uint8_t *)frame, *text = bytes_of + IpUdpText;
    IpSerialOrder order;
    const char *why = 0;
    const uint8_t *in;
    uint32_t count;
    IpUdpPeer from;

    CHECK(!ip_net_room(&port.net) && !call(IpFrameBytes, 0, 0, 0)); /* before the start */
    CHECK(!ip_net_start(&port.net, &rings));
    ip_udp_copy(port.cable.mac, port.net.mac, 6);
    memcpy(port.cable.ip, back.pc, 4);
    memcpy(port.cable.pc, back.ip, 4);
    port.cable.port = 51000;
    memcpy(port.link.peer.mac, back.mac, 6);
    port.link.peer.port = 50000;
    port.link.piece = IpLinkPiece;
    for (unsigned i = 0; i < IpHmacKey; ++i) port.link.key[i] = (uint8_t)(0x91 + 7 * i);
    const char *left;
    CHECK(!ip_link_port_key(&port, &clock, &left) && port.link.ready && !port.link.forged && !port.link.shape);

    /* The frame with the key waits for the guest, and nothing of it stays behind. */
    CHECK(kept(port.link.key));
    count = guest_takes();
    CHECK(count == IpUdpText + IpLinkHead + IpHmacKey && text[33] == IpLinkKey && !memcmp(text + IpLinkHead, port.link.key, IpHmacKey));
    memcpy(key, text + IpLinkHead, sizeof key);
    CHECK(!kept(port.link.key) && !call(IpFrameBytes, 0, 0, 0) && !call(IpFrameTaken, 0, 0, 0));

    /* An order, and its answer in frames of the full length. */
    static uint8_t answer[3000];
    for (unsigned i = 0; i < sizeof answer; ++i) answer[i] = (uint8_t)(11 * i + i / 256);
    memset(text, 0, IpLinkHead);
    text[32] = IpLinkToHv;
    text[33] = IpLinkOrder;
    text[36] = 1;
    text[38] = IpLinkVersion;
    text[40] = 1;
    memset(text + IpLinkHead, 0, 8);
    text[IpLinkHead] = IpSerialState;
    ip_hmac(&work, key, text + IpHmacBytes, IpLinkHead + 8 - IpHmacBytes);
    memcpy(text, work.mac, IpHmacBytes);
    CHECK(guest_sends(ip_udp_send(&back, &hypervisor, bytes_of, IpLinkHead + 8)) == 1);
    CHECK(ip_link_port_take(&port, &order, &why) == IpLinkDo && order.kind == IpSerialState);
    CHECK(ip_link_port_take(&port, &order, &why) == IpLinkNone && !port.link.shape);
    ip_link_answer(&port.link, sizeof answer);
    CHECK(ip_link_port_answer(&port, answer, 8) == 3 && !ip_link_waits(&port.link));
    for (unsigned i = 0, at = 0; i < 3; ++i, at += IpLinkPiece) {
        const uint32_t got = guest_takes();
        CHECK(!ip_udp_take(&back, bytes_of, got, &in, &count, &from) && in[33] == IpLinkAnswer && in[34] == i && in[36] == 3);
        CHECK(!memcmp(in + IpLinkHead, answer + at, count - IpLinkHead) && at + count - IpLinkHead <= sizeof answer);
    }

    /* Both ways end at their last place, and nothing is written over. */
    ip_link_answer(&port.link, sizeof answer);
    port.link.piece = 100;
    CHECK(ip_link_port_answer(&port, answer, ~0u) == IpNetPlaces && !ip_net_room(&port.net) && ip_link_waits(&port.link));
    CHECK(guest_takes() && ip_link_port_answer(&port, answer, ~0u) == 1);
    for (unsigned i = 0; i < IpNetPlaces; ++i) { frame[0] = i; CHECK(guest_sends(60) == 1); }
    CHECK(!guest_sends(60) && (in = ip_net_take(&port.net, &count)) != 0 && !in[0] && count == 60);
    ip_net_taken(&port.net);
    CHECK((in = ip_net_take(&port.net, &count)) != 0 && in[0] == 1);
    /* What the guest may not ask for. */
    CHECK(!call(IpFrameWrite, IpNetWords - 1, 1, 1) && !call(IpFrameWrite, ~0ull, 1, 1) && !call(IpFrameWord, IpNetWords, 0, 0));
    CHECK(!call(IpFrameSend, 0, 0, 0) && !call(IpFrameSend, IpUdpFrame + 1, 0, 0) && !call(99, 0, 0, 0));
    CHECK(!ip_net_stop(&port.net));
    CHECK(!ip_net_room(&port.net) && !ip_net_take(&port.net, &count) && !call(IpFrameBytes, 0, 0, 0));
    puts("ip_net_guest: the guest is the cable, and has the key from its frame");
    return 0;
}
