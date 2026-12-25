/** @file Host test of firmware/ip_udp.h: frames made by another program, every bit of one of them turned
 * round, every length, each reason to drop with all sums mended, the answer to ARP, and noise. Each frame
 * ends where a page ends that nobody may read, so a byte read too far stops the test.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_udp_test.c && ip_udp_test.exe */
#include <stdio.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../../firmware/ip_udp.h"

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)

static const IpUdpCable cable = {{2, 0, 0, 0, 0, 1}, {192, 168, 77, 1}, {192, 168, 77, 2}, 51000};
static const IpUdpPeer pc = {{2, 0, 0, 0, 0, 2}, 50000};
/* The same cable from the PC's end. */
static const IpUdpCable other = {{2, 0, 0, 0, 0, 2}, {192, 168, 77, 2}, {192, 168, 77, 1}, 50000};
static const IpUdpPeer hv = {{2, 0, 0, 0, 0, 1}, 51000};
static uint8_t *page_end;

static uint32_t bytes_of(const char *hex, uint8_t *to)
{
    uint32_t count = 0;
    for (unsigned value; sscanf_s(hex + 2 * count, "%2x", &value) == 1; ++count) to[count] = (uint8_t)value;
    return count;
}
/** The same bytes, right before the page that nobody may read. */
static uint8_t *at_end(const uint8_t *frame, uint32_t bytes)
{
    return memcpy(page_end - bytes, frame, bytes);
}
static const char *take(const uint8_t *frame, uint32_t bytes, const uint8_t **text, uint32_t *count, IpUdpPeer *from)
{
    return ip_udp_take(&cable, at_end(frame, bytes), bytes, text, count, from);
}
static int says(const char *why, const char *expected) { return why && !strcmp(why, expected); }

/* Made by Python's struct with sums of its own. The first has another identification, no DF and a time to
 * live of 128, as a PC may send it. The text of the third has the UDP sum 0, which goes out as FFFFh. */
static const char to_hv[] = "02000000000102000000000208004500002112340000" "80110d44c0a84d02c0a84d01c350c738000d141e"
                            "6f72646572" "00000000000000000000000000";
static const char from_hv[] = "02000000000202000000000108004500002300004000" "40111f76c0a84d01c0a84d02c738c350000ffe99"
                              "616e7377657221" "0000000000000000000000";
static const char no_sum[] = "02000000000202000000000108004500001e00004000" "40111f7bc0a84d01c0a84d02c738c350000affff"
                             "59fc" "00000000000000000000000000000000";

/** The sum once more, written another way. */
static uint32_t sum_of(const uint8_t *at, uint32_t bytes, uint32_t sum)
{
    for (uint32_t i = 0; i < bytes; ++i) sum += i & 1 ? at[i] : (uint32_t)at[i] << 8;
    return sum % 0xffff;
}
/** Make both sums right again for a datagram with `udp` bytes behind the IPv4 header. */
static void mend(uint8_t *frame, uint32_t udp)
{
    uint8_t *ip = frame + 14;
    ip[10] = ip[11] = ip[26] = ip[27] = 0;
    const uint32_t head = 0xffff - sum_of(ip, 20, 0), all = 0xffff - sum_of(ip + 20, udp, sum_of(ip + 12, 8, 17 + udp));
    ip[10] = (uint8_t)(head >> 8); ip[11] = (uint8_t)head;
    ip[26] = (uint8_t)(all >> 8); ip[27] = (uint8_t)all;
}

static void test_sum(void)
{
    static const uint8_t rfc1071[] = {0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7}; /* its section 3 */
    CHECK(ip_udp_sum(0, rfc1071, 8) == 0xddf2);
    CHECK(ip_udp_sum(ip_udp_sum(0, rfc1071, 4), rfc1071 + 4, 4) == 0xddf2);
    CHECK(ip_udp_sum(0, rfc1071, 3) == 0xf201);
    CHECK(ip_udp_sum(0, rfc1071, 0) == 0);
}

static void test_take(void)
{
    uint8_t frame[1600] = {0};
    const uint32_t bytes = bytes_of(to_hv, frame);
    const uint8_t *text = 0;
    uint32_t count = 0;
    IpUdpPeer from = {0};
    CHECK(bytes == 60);
    CHECK(!take(frame, bytes, &text, &count, &from));
    CHECK(count == 5 && text && !memcmp(text, "order", 5));
    CHECK(!memcmp(from.mac, pc.mac, 6) && from.port == pc.port);
    CHECK(!take(frame, IpUdpText + 5, &text, &count, &from) && count == 5); /* without what fills it up */

    /* Cut anywhere, it is dropped, and what the caller has stays as it was. */
    for (uint32_t cut = 0; cut < IpUdpText + 5; ++cut) {
        text = 0; count = 77; from.port = 7;
        CHECK(take(frame, cut, &text, &count, &from) && !text && count == 77 && from.port == 7);
    }
    /* Each bit turned round. Only the sender's hardware address has no sum over it. */
    for (uint32_t bit = 0; bit < 8 * (IpUdpText + 5); ++bit) {
        frame[bit / 8] ^= 1 << (bit & 7);
        const char *why = take(frame, bytes, &text, &count, &from);
        const int sender = bit / 8 >= 6 && bit / 8 < 12 && bit != 48; /* bit 48: a group */
        if (sender ? why != 0 : !why) printf("bit %u: %s\n", bit, why ? why : "taken"), failed = 1;
        frame[bit / 8] ^= 1 << (bit & 7);
    }
}

/** Each rule alone: whatever a sum would find is mended first. */
static void test_drop(void)
{
    static const struct { uint32_t at; uint8_t value; int mended; const char *why; } wrong[] = {
        {5, 9, 1, "UDP OTHER"},          /* another machine's frame */
        {6, 3, 1, "UDP OTHER"},          /* sent by a group */
        {12, 0x86, 1, "UDP TYPE"},
        {14, 0x65, 1, "UDP HEADER"},     /* version 6 */
        {14, 0x46, 1, "UDP HEADER"},     /* options */
        {14, 0x44, 1, "UDP HEADER"},
        {17, 27, 1, "UDP HEADER"},       /* no room for a UDP header */
        {17, 47, 1, "UDP HEADER"},       /* one byte more than the frame has */
        {16, 0xff, 1, "UDP HEADER"},
        {25, 1, 0, "UDP HEADER"},        /* the header's sum */
        {20, 0x20, 1, "UDP FRAGMENT"},   /* more fragments */
        {20, 0x10, 1, "UDP FRAGMENT"},   /* an offset, its highest bit */
        {21, 1, 1, "UDP FRAGMENT"},
        {23, 6, 1, "UDP PROTOCOL"},
        {29, 3, 1, "UDP OTHER"},         /* from another address */
        {33, 3, 1, "UDP OTHER"},         /* to another one */
        {33, 255, 1, "UDP OTHER"},
        {39, 7, 1, "UDP LENGTH"},
        {39, 12, 1, "UDP LENGTH"},
        {39, 14, 1, "UDP LENGTH"},
        {38, 0xff, 1, "UDP LENGTH"},
        {42, 'O', 0, "UDP SUM"},
        {37, 0x39, 1, "UDP OTHER"},      /* to another port */
    };
    uint8_t good[64] = {0}, frame[64];
    const uint32_t bytes = bytes_of(to_hv, good);
    const uint8_t *text = 0;
    uint32_t count = 0;
    IpUdpPeer from = {0};
    memcpy(frame, good, sizeof frame);
    mend(frame, 13);
    CHECK(!memcmp(frame, good, sizeof frame)); /* mend() agrees with Python */
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; ++i) {
        memcpy(frame, good, sizeof frame);
        frame[wrong[i].at] = wrong[i].value;
        if (wrong[i].mended) mend(frame, 13);
        const char *why = take(frame, bytes, &text, &count, &from);
        if (!says(why, wrong[i].why)) printf("drop %u: %s, not %s\n", i, why ? why : "taken", wrong[i].why), failed = 1;
    }
    CHECK(!text && !count && !from.port);

    memcpy(frame, good, sizeof frame);
    memset(frame, 0xff, 6); /* to all */
    CHECK(says(take(frame, bytes, &text, &count, &from), "UDP OTHER"));
    memcpy(frame, good, sizeof frame);
    frame[40] = frame[41] = 0; /* no sum */
    CHECK(says(take(frame, bytes, &text, &count, &from), "UDP SUM"));
    memcpy(frame + IpUdpText, "\x59\xfc", 2); /* and where all adds up without one: the text of no_sum */
    const uint32_t zero = ip_udp_send(&other, &hv, frame, 2);
    CHECK(frame[40] == 0xff && frame[41] == 0xff && !take(frame, zero, &text, &count, &from));
    frame[40] = frame[41] = 0;
    CHECK(says(take(frame, zero, &text, &count, &from), "UDP SUM"));
    memcpy(frame, good, sizeof frame);
    frame[34] = frame[35] = 0; /* no port to answer to */
    mend(frame, 13);
    CHECK(says(take(frame, bytes, &text, &count, &from), "UDP OTHER"));
    for (unsigned ttl = 0; ttl < 256; ++ttl) { /* never a reason: RFC 1122 section 3.2.1.7 */
        memcpy(frame, good, sizeof frame);
        frame[22] = (uint8_t)ttl;
        mend(frame, 13);
        CHECK(!take(frame, bytes, &text, &count, &from));
    }
}

static void test_send(void)
{
    uint8_t known[64], frame[1600], before[1600];
    memset(frame, 0xee, sizeof frame);
    memcpy(frame + IpUdpText, "answer!", 7);
    CHECK(bytes_of(from_hv, known) == 60);
    CHECK(ip_udp_send(&cable, &pc, frame, 7) == 60 && !memcmp(frame, known, 60) && frame[60] == 0xee);

    memcpy(frame + IpUdpText, "\x59\xfc", 2);
    CHECK(bytes_of(no_sum, known) == 60);
    CHECK(ip_udp_send(&cable, &pc, frame, 2) == 60 && !memcmp(frame, known, 60));

    memset(frame, 0xee, sizeof frame);
    memcpy(before, frame, sizeof frame);
    CHECK(!ip_udp_send(&cable, &pc, frame, IpUdpMost + 1) && !memcmp(frame, before, sizeof frame));

    /* What one end sends the other end takes, for every length. */
    for (uint32_t count = 0; count <= IpUdpMost; ++count) {
        const uint8_t *text = 0;
        uint32_t got = 0;
        IpUdpPeer from;
        for (uint32_t i = 0; i < count; ++i) frame[IpUdpText + i] = (uint8_t)(i * 7 + count);
        const uint32_t bytes = ip_udp_send(&other, &hv, frame, count);
        CHECK(bytes == (IpUdpText + count < 60 ? 60 : IpUdpText + count));
        CHECK(!take(frame, bytes, &text, &got, &from) && got == count && !memcmp(text, frame + IpUdpText, count));
    }
    CHECK(IpUdpMost == 1472);
    const uint8_t *text = 0;
    uint32_t got = 0;
    IpUdpPeer from;
    CHECK(says(take(frame, IpUdpFrame + 1, &text, &got, &from), "UDP FRAME"));
}

static void test_arp(void)
{
    /* RFC 826: to all; hardware 1, protocol 0800h, lengths 6 and 4, request; sender; target */
    static const char asked[] = "ffffffffffff0200000000020806" "0001080006040001" "020000000002c0a84d02" "000000000000c0a84d01"
                                "000000000000000000000000000000000000";
    static const char told[] = "0200000000020200000000010806" "0001080006040002" "020000000001c0a84d01" "020000000002c0a84d02"
                               "000000000000000000000000000000000000";
    static const struct { uint32_t at; uint8_t value; } wrong[] = {
        {0, 2}, {6, 4}, {11, 3}, {13, 0}, {15, 6}, {16, 0x86}, {18, 8}, {19, 16}, {21, 2}, {21, 0}, {22, 3}, {27, 3}, {31, 9}, {41, 2},
    };
    uint8_t frame[64] = {0}, good[64] = {0}, known[64] = {0}, out[64];
    CHECK(bytes_of(asked, good) == 60 && bytes_of(told, known) == 60);
    memset(out, 0xee, sizeof out);
    CHECK(ip_udp_arp(&cable, at_end(good, 60), 60, out) == 60 && !memcmp(out, known, 60) && out[60] == 0xee);
    CHECK(ip_udp_arp(&cable, at_end(good, 42), 42, out) == 60);
    memcpy(frame, good, sizeof frame);
    memcpy(frame, cable.mac, 6); /* to us alone, as a PC asks again */
    CHECK(ip_udp_arp(&cable, at_end(frame, 60), 60, out) == 60 && !memcmp(out, known, 60));
    memcpy(frame, good, sizeof frame);
    memset(frame + 28, 0, 4); /* a probe */
    memset(known + 38, 0, 4);
    CHECK(ip_udp_arp(&cable, at_end(frame, 60), 60, out) == 60 && !memcmp(out, known, 60));

    memset(out, 0xee, sizeof out);
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; ++i) {
        memcpy(frame, good, sizeof frame);
        frame[wrong[i].at] = wrong[i].value;
        if (ip_udp_arp(&cable, at_end(frame, 60), 60, out)) printf("arp %u: answered\n", i), failed = 1;
    }
    for (uint32_t cut = 0; cut < 42; ++cut) CHECK(!ip_udp_arp(&cable, at_end(good, cut), cut, out));
    for (unsigned i = 0; i < sizeof out; ++i) CHECK(out[i] == 0xee);
}

/** Noise of every length, and good frames with a few bytes of noise in them: nothing of it is taken with a
 * text that lies outside the frame. */
static void test_noise(void)
{
    uint32_t seed = 1;
    uint8_t frame[1600], out[64], good[64] = {0};
    bytes_of(to_hv, good);
    for (unsigned round = 0; round < 200000; ++round) {
        const uint32_t bytes = round & 1 ? 60 : (seed >> 8) % 1520;
        for (uint32_t i = 0; i < bytes; ++i) {
            seed = seed * 1103515245 + 12345;
            frame[i] = (uint8_t)(seed >> 16);
        }
        if (round & 1) {
            const uint32_t at = frame[0] % 60, noise = frame[1];
            memcpy(frame, good, 60);
            frame[at] = (uint8_t)noise;
            if (round & 2) mend(frame, 13);
        }
        const uint8_t *text = 0, *here = at_end(frame, bytes);
        uint32_t count = 0;
        IpUdpPeer from;
        if (!ip_udp_take(&cable, here, bytes, &text, &count, &from))
            CHECK(text == here + IpUdpText && count <= bytes - IpUdpText);
        ip_udp_arp(&cable, here, bytes, out);
    }
}

int main(void)
{
    uint8_t *pages = VirtualAlloc(0, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    if (!pages || !VirtualProtect(pages + 0x1000, 0x1000, PAGE_NOACCESS, &old)) return puts("no memory"), 1;
    page_end = pages + 0x1000;
    test_sum();
    test_take();
    test_drop();
    test_send();
    test_arp();
    test_noise();
    if (!failed) puts("ip_udp_test: ok");
    return failed;
}
