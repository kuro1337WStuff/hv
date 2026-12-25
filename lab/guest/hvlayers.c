/* hvlayers.c - a small packed program that knows nothing of a hypervisor: again and again it unpacks two
 * layers of code, runs them and wipes them. lab\hvorder.py on the analyst's PC tracks it and fetches both.
 *
 * Usage: hvlayers.exe [--seconds N] [--every MS] [--seed N] [--at ADDRESS]
 *        hvlayers.exe [--seed N] --write PREFIX
 *   --seconds N   how long it runs, 1 to 86400; 600 without it
 *   --every MS    from one round to the next, 1 to 60000; 5000 without it
 *   --seed N      0 to 255; 1 without it. Programs with different seeds have different layers
 *   --at ADDRESS  where the two pages of the layers are to be, so that two copies have them at the same
 *                 address; without it Windows chooses
 *   --write       runs nothing: writes the layers to PREFIX1.bin and PREFIX2.bin, for a comparison
 *
 * A round: the program unpacks layer 1 into the first page and calls it. Layer 1 unpacks layer 2 into the
 * second page and jumps there. Layer 2 wipes the first page and returns, and the program wipes the second.
 * Between two rounds no layer is anywhere in memory as it runs, only packed.
 *
 * Lines: `hvlayers begin pid= seed= at=`, one `hvlayers rounds=` every ten seconds, and at the end
 * `hvlayers-v1 result=DONE rounds= first= second=`, where the last two count how often each layer has run.
 * Exit code: 0; 1 for a bad argument, no memory, a file that cannot be written, or a layer that did not run
 * once in each round (result=WRONG). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { Page = 0x1000 };
/** What the layers get in RCX. Their code has the offsets. */
typedef struct { const unsigned char *packed; unsigned char *second, *first; volatile LONG64 ran[2]; } Layers;
C_ASSERT(offsetof(Layers, second) == 8 && offsetof(Layers, first) == 16 && offsetof(Layers, ran) == 24);

static unsigned char packed[2][Page];
static unsigned char key(int layer, long seed) { return (unsigned char)(0xa5 ^ (layer * 0x3b + seed)); }

/** One byte of a layer: its code, and behind it bytes that depend on the layer and the seed. */
static unsigned char layer_byte(int layer, long seed, unsigned i)
{
    static const unsigned char one[] = {
        0x48, 0xff, 0x41, 0x18,             /* inc qword [rcx+18h] */
        0x56, 0x57,                         /* push rsi; push rdi */
        0x48, 0x89, 0xca,                   /* mov rdx, rcx */
        0x48, 0x8b, 0x32,                   /* mov rsi, [rdx] */
        0x48, 0x8b, 0x7a, 0x08,             /* mov rdi, [rdx+8] */
        0xb9, 0x00, 0x10, 0x00, 0x00,       /* mov ecx, 1000h */
        0xac, 0x34, 0x00, 0xaa, 0xe2, 0xfa, /* again: lodsb; xor al, key; stosb; loop again */
        0x48, 0x8b, 0x42, 0x08,             /* mov rax, [rdx+8] */
        0x5f, 0x5e,                         /* pop rdi; pop rsi */
        0x48, 0x89, 0xd1,                   /* mov rcx, rdx */
        0xff, 0xe0};                        /* jmp rax */
    static const unsigned char two[] = {
        0x48, 0xff, 0x41, 0x20,             /* inc qword [rcx+20h] */
        0x57,                               /* push rdi */
        0x48, 0x8b, 0x79, 0x10,             /* mov rdi, [rcx+10h] */
        0xb9, 0x00, 0x10, 0x00, 0x00,       /* mov ecx, 1000h */
        0x31, 0xc0, 0xf3, 0xaa,             /* xor eax, eax; rep stosb */
        0x5f, 0xc3};                        /* pop rdi; ret */
    enum { KeyAt = 23 }; /* the operand of xor al */
    if (!layer && i == KeyAt) return key(1, seed);
    if (!layer && i < sizeof one) return one[i];
    if (layer && i < sizeof two) return two[i];
    return (unsigned char)(i * 7 + (i >> 8) * 3 + layer * 91 + seed * 29 + 1);
}

static int write_layers(const char *prefix, long seed)
{
    for (int layer = 0; layer < 2; ++layer) {
        char path[MAX_PATH];
        FILE *file;
        int good = snprintf(path, sizeof path, "%s%d.bin", prefix, layer + 1) < (int)sizeof path;
        if (!good || !(file = fopen(path, "wb"))) { fprintf(stderr, "hvlayers: cannot open %s\n", path); return 1; }
        for (unsigned i = 0; i < Page; ++i) good = good && fputc(layer_byte(layer, seed, i), file) != EOF;
        if (fclose(file) || !good) { fprintf(stderr, "hvlayers: cannot write %s\n", path); return 1; }
    }
    return 0;
}
static LONG64 now_ms(LONG64 each)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart / each;
}

int main(int argc, char **argv)
{
    const char *prefix = 0;
    long seconds = 600, every = 5000, seed = 1;
    unsigned long long at = 0;
    LARGE_INTEGER hz;
    for (int a = 1; a < argc; ++a) {
        char *end = "?";
        if (a + 1 < argc) {
            if (!strcmp(argv[a], "--seconds")) seconds = strtol(argv[++a], &end, 10);
            else if (!strcmp(argv[a], "--every")) every = strtol(argv[++a], &end, 10);
            else if (!strcmp(argv[a], "--seed")) seed = strtol(argv[++a], &end, 10);
            else if (!strcmp(argv[a], "--at")) at = strtoull(argv[++a], &end, 0);
            else if (!strcmp(argv[a], "--write")) { prefix = argv[++a]; end = ""; }
        }
        if (*end || seconds < 1 || seconds > 86400 || every < 1 || every > 60000 || seed < 0 || seed > 255) {
            fprintf(stderr, "hvlayers: bad argument %s\n", argv[a]);
            return 1;
        }
    }
    if (prefix) return write_layers(prefix, seed);
    unsigned char *pages = VirtualAlloc((void *)at, 2 * Page, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!pages || (at && pages != (unsigned char *)at)) {
        fprintf(stderr, "hvlayers: no memory at %#llx: %lu\n", at, GetLastError());
        return 1;
    }
    for (int layer = 0; layer < 2; ++layer)
        for (unsigned i = 0; i < Page; ++i) packed[layer][i] = layer_byte(layer, seed, i) ^ key(layer, seed);
    Layers layers = {packed[1], pages + Page, pages, {0, 0}};
    QueryPerformanceFrequency(&hz);
    const LONG64 each = hz.QuadPart / 1000, begin = now_ms(each);
    LONG64 rounds = 0, told = 0;
    printf("hvlayers begin pid=%lu seed=%ld at=%p\n", GetCurrentProcessId(), seed, (void *)pages);
    fflush(stdout);
    for (LONG64 now = 0; now < 1000 * (LONG64)seconds; now = now_ms(each) - begin) {
        if (now >= rounds * every) {
            for (unsigned i = 0; i < Page; ++i) pages[i] = packed[0][i] ^ key(0, seed);
            FlushInstructionCache(GetCurrentProcess(), pages, 2 * Page);
            ((void (*)(Layers *))pages)(&layers);
            SecureZeroMemory(pages + Page, Page);
            ++rounds;
        }
        if (now >= told + 10000) { told = now; printf("hvlayers rounds=%lld\n", rounds); fflush(stdout); }
        for (int i = 0; i < 100000; ++i) _mm_pause(); /* it stays on a processor, where `find` meets it */
    }
    const int good = layers.ran[0] == rounds && layers.ran[1] == rounds;
    printf("hvlayers-v1 result=%s rounds=%lld first=%lld second=%lld\n", good ? "DONE" : "WRONG", rounds, layers.ran[0], layers.ran[1]);
    return !good;
}
