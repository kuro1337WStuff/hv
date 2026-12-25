/** @file Host test of firmware/ip_hmac.h: the vectors of RFC 4231, every length around the ends of a
 * block, the comparison, and what is left of the key in the working memory and on the stack.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_hmac_test.c && ip_hmac_test.exe */
#include <stdio.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include "../../firmware/ip_hmac.h"

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)

static IpHmacWork work;

static uint32_t bytes_of(const char *hex, uint8_t *to)
{
    uint32_t count = 0;
    for (unsigned value; sscanf_s(hex + 2 * count, "%2x", &value) == 1; ++count) to[count] = (uint8_t)value;
    return count;
}
/** A key as RFC 2104 section 2 wants it: one longer than a block of 64 bytes is hashed first. */
static void key_of(const uint8_t *from, uint32_t bytes, uint8_t key[IpHmacKey])
{
    memset(key, 0, IpHmacKey);
    if (bytes > 64) hv_sha256(from, bytes, key);
    else memcpy(key, from, bytes);
}

/* RFC 4231 sections 4.2 to 4.8. Case 5 gives the first 16 bytes only. */
static const struct { const char *key; unsigned repeat; const char *text, *mac; } vector[] = {
    {"0b", 20, "4869205468657265", "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"},
    {"4a656665", 1, "7768617420646f2079612077616e7420666f72206e6f7468696e673f",
     "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"},
    {"aa", 20, "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd"
               "dddddddddddddddddddddddddddddddddddd",
     "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"},
    {"0102030405060708090a0b0c0d0e0f10111213141516171819", 1,
     "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd"
     "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd",
     "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"},
    {"0c", 20, "546573742057697468205472756e636174696f6e", "a3b6167473100ee06e0c796c2955552b"},
    {"aa", 131, "54657374205573696e67204c6172676572205468616e20426c6f636b2d53697a"
                "65204b6579202d2048617368204b6579204669727374",
     "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"},
    {"aa", 131, "5468697320697320612074657374207573696e672061206c6172676572207468"
                "616e20626c6f636b2d73697a65206b657920616e642061206c61726765722074"
                "68616e20626c6f636b2d73697a6520646174612e20546865206b6579206e6565"
                "647320746f20626520686173686564206265666f7265206265696e6720757365"
                "642062792074686520484d414320616c676f726974686d2e",
     "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"},
};
static void test_vectors(void)
{
    for (unsigned i = 0; i < sizeof vector / sizeof vector[0]; ++i) {
        uint8_t raw[160], key[IpHmacKey], text[200], mac[IpHmacBytes];
        const uint32_t one = bytes_of(vector[i].key, raw);
        for (unsigned at = one; at < one * vector[i].repeat; ++at) raw[at] = raw[at - one];
        key_of(raw, one * vector[i].repeat, key);
        const uint32_t bytes = bytes_of(vector[i].text, text), known = bytes_of(vector[i].mac, mac);
        ip_hmac(&work, key, text, bytes);
        CHECK(known >= 16 && !memcmp(work.mac, mac, known) && "RFC 4231");
        if (memcmp(work.mac, mac, known)) printf("  test case %u\n", i + 1);
    }
}

/** Each length up to three blocks against the definition, written out with hv_sha256(). */
static void test_lengths(void)
{
    uint8_t key[IpHmacKey], text[200], in[64 + sizeof text], out[64 + 32], want[32];
    for (unsigned i = 0; i < sizeof key; ++i) key[i] = (uint8_t)(7 * i + 3);
    for (unsigned i = 0; i < sizeof text; ++i) text[i] = (uint8_t)(i * i + 1);
    for (uint32_t bytes = 0; bytes <= sizeof text; ++bytes) {
        for (unsigned i = 0; i < 64; ++i) {
            const uint8_t k = i < sizeof key ? key[i] : 0;
            in[i] = k ^ 0x36;
            out[i] = k ^ 0x5c;
        }
        memcpy(in + 64, text, bytes);
        hv_sha256(in, 64 + (size_t)bytes, out + 64);
        hv_sha256(out, sizeof out, want);
        memset(&work, 0xee, sizeof work); /* what it held before does not matter */
        ip_hmac(&work, key, text, bytes);
        CHECK(!memcmp(work.mac, want, sizeof want) && "each length");
    }
}

static void test_same(void)
{
    uint8_t a[IpHmacBytes], b[IpHmacBytes];
    for (unsigned i = 0; i < sizeof a; ++i) a[i] = b[i] = (uint8_t)(0x91 * i);
    CHECK(ip_hmac_same(a, b));
    for (unsigned bit = 0; bit < 8 * sizeof a; ++bit) {
        b[bit / 8] ^= (uint8_t)(1u << (bit & 7));
        CHECK(!ip_hmac_same(a, b) && "one bit differs");
        b[bit / 8] ^= (uint8_t)(1u << (bit & 7));
    }
}

/** @return 1: the comparison came to its end; 0: it read where nobody may. */
static __declspec(noinline) int ends(const uint8_t *a, const uint8_t *b)
{
    __try {
        (void)ip_hmac_same(a, b);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
/** It does not stop at a difference: all bytes differ, only the first `n` can be read, and it reads on. */
static void test_same_reads_all(void)
{
    uint8_t *page = VirtualAlloc(0, 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), full[IpHmacBytes];
    DWORD old;
    if (!page || !VirtualProtect(page + 4096, 4096, PAGE_NOACCESS, &old)) {
        puts("failed: no memory for the test");
        failed = 1;
        return;
    }
    memset(page, 0x55, 4096);
    memset(full, 0xaa, sizeof full);
    for (unsigned n = 1; n < IpHmacBytes; ++n) {
        CHECK(!ends(page + 4096 - n, full) && "the first is read to its end");
        CHECK(!ends(full, page + 4096 - n) && "the second is read to its end");
    }
    CHECK(ends(page + 4096 - IpHmacBytes, full) && ends(full, page + 4096 - IpHmacBytes));
}

/* What is left of the key. The same computation runs with two keys, on a stack that was painted alike.
 * A byte that differs behind it depends on the key, in whatever form. Nothing else may differ between the
 * two runs, or a register that is saved on the stack would show it: so both copy to the same place, and
 * the number of the run is in memory only. */
enum { Below = 4096 };
static uint8_t key_now[IpHmacKey], text_now[100], now[Below], left[2][Below];
static volatile unsigned run;

static __declspec(noinline) void paint(void)
{
    volatile uint8_t old[Below];
    for (unsigned i = 0; i < sizeof old; ++i) old[i] = 0xa5;
}
/** Copies the stack below its own frame, with that frame, as the computation has left it. */
static __declspec(noinline) void leave(int swept)
{
    paint();
    if (swept) ip_hmac(&work, key_now, text_now, sizeof text_now);
    else ip_hmac_run(&work, key_now, text_now, sizeof text_now);
    __movsb(now, (const uint8_t *)_AddressOfReturnAddress() - Below, Below); /* no call: it would write there */
}
static unsigned differs(int swept)
{
    unsigned count = 0;
    for (run = 0; run < 2; ++run) {
        for (unsigned i = 0; i < sizeof key_now; ++i) key_now[i] = (uint8_t)(run ? 0xc3 - 5 * i : 0x11 + 9 * i);
        leave(swept);
        memcpy(left[run], now, sizeof now);
    }
    for (unsigned i = 0; i < Below; ++i) count += left[0][i] != left[1][i];
    return count;
}
static void test_nothing_left(void)
{
    static const uint8_t none[sizeof work.block] = {0}; /* the largest of the three */
    CHECK(differs(0) > 0 && "the test sees what a computation leaves on the stack");
    CHECK(differs(1) == 0 && "nothing on the stack depends on the key");
    CHECK(!memcmp(work.state, none, sizeof work.state) && "the state is wiped");
    CHECK(!memcmp(work.block, none, sizeof work.block) && "the block is wiped");
    CHECK(!memcmp(work.inner, none, sizeof work.inner) && "the inner hash is wiped");
}

int main(void)
{
    test_vectors();
    test_lengths();
    test_same();
    test_same_reads_all();
    test_nothing_left();
    if (!failed) puts("ip_hmac_test: ok");
    return failed;
}
