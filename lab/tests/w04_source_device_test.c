/* W04 host control: synthetic inputs to the same predicates as the L1.
 * The RVAs, stack displacements and GUIDs below were read independently from
 * the pinned EFI. No Windows bytes, guest memory, execution or status sample. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/w04_source_edge.h"
#include "../../firmware/w04_return_edge.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "W04 source control line %d: %s\n", __LINE__, #expr); \
    exit(EXIT_FAILURE); } } while (0)

static void setup_path(void)
{
    const unsigned pc[] = {0x31251, 0x31259, 0x3125e, 0x31265, 0x31269, 0x31270,
                           0x31273, 0x31279, 0x3127d, 0x31281, 0x31288};
    const unsigned long long rsp = 0x180012340ULL;
    for (unsigned i = 0; i < 10; ++i) {
        unsigned before = pc[i], after = pc[i + 1], len = after - before;
        CHECK(w04_source_step(i, before, len));
        CHECK(!w04_source_step(i, before, len + 1));
        CHECK(!w04_source_step(i, before + 1, len));
        CHECK(w04_source_edge(i, before, after, rsp, rsp));
        CHECK(!w04_source_edge(i, before, after + 1, rsp, rsp));
        CHECK(!w04_source_edge(i, before + 1, after, rsp, rsp));
        CHECK(!w04_source_edge(i, before, after, rsp, rsp ^ (1ULL << 32)));
        if (i < 9) CHECK(!w04_source_edge(i, before, 0x31288, rsp, rsp));
    }
    /* The caller must not skip setup, accept the first JNZ's nonzero arm, or
     * count a CALL as setup merely because its successor is a return site. */
    CHECK(!w04_source_step(0, 0x3144c, 8));
    CHECK(!w04_source_step(0, 0x31281, 7));
    CHECK(!w04_source_step(10, 0x31288, 2));
    CHECK(!w04_source_step(~0u, pc[0], 8));
    CHECK(!w04_source_edge(10, 0x31288, 0x3128a, rsp, rsp));
}

static void protocol_guids(void)
{
    /* In-memory EFI_GUID order (Data1/2/3 little endian). The third, tempting
     * substitute names a protocol on the *image* handle, not the source. */
    const unsigned char guid[][16] = {
        {0xa1,0x31,0x1b,0x5b,0x62,0x95,0xd2,0x11,0x8e,0x3f,0,0xa0,0xc9,0x69,0x72,0x3b},
        {0x91,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,0x8e,0x39,0,0xa0,0xc9,0x69,0x72,0x3b},
        {0x7e,0x15,0x62,0xbc,0x33,0x3e,0xec,0x4f,0x99,0x20,0x2d,0x3b,0x36,0xd7,0x50,0xdf}
    };
    for (unsigned second = 0; second <= 1; ++second) {
        CHECK(w04_source_guid(second, guid[second]));
        CHECK(!w04_source_guid(second, guid[1 - second]));
        CHECK(!w04_source_guid(second, guid[2]));
        CHECK(!w04_source_guid(second, NULL));
        for (unsigned i = 0; i < 16; ++i) {
            unsigned char altered[16];
            memcpy(altered, guid[second], sizeof(altered));
            altered[i] ^= 1;
            CHECK(!w04_source_guid(second, altered));
        }
    }
    CHECK(!w04_source_guid(2, guid[1]));
}

static void source_operands(void)
{
    const unsigned base = 0x04000000;
    const unsigned long long rsp = 0x07fc9cf0, image = 0x07fa8698, loaded = 0x07e03000;
    const unsigned long long first_slot = rsp + 0x98, second_slot = rsp + 0x50;
    const unsigned long long high = 1ULL << 32, device = 0x07db4410;
    const unsigned long long first_guid = base + 0xac80, second_guid = base + 0xac60;
    CHECK(w04_source_read(0, first_slot, loaded, first_slot));
    CHECK(!w04_source_read(0, first_slot, loaded, second_slot));
    CHECK(!w04_source_read(0, 0, loaded, 0));
    CHECK(w04_source_read(3, first_slot, loaded, loaded + 0x40));  /* ImageBase */
    CHECK(w04_source_read(5, first_slot, loaded, loaded + 0x48));  /* ImageSize */
    CHECK(w04_source_read(8, first_slot, loaded, loaded + 0x18));  /* DeviceHandle */
    CHECK(!w04_source_read(8, first_slot, loaded, loaded + 0x20)); /* FilePath */
    CHECK(!w04_source_read(8, first_slot, loaded, loaded + 0x08)); /* ParentHandle */
    CHECK(!w04_source_read(8, first_slot, loaded ^ high, loaded + 0x18));
    CHECK(!w04_source_read(8, first_slot, 0, 0x18));
    CHECK(!w04_source_read(8, first_slot, ~0ULL - 0x17, 0));
    CHECK(!w04_source_read(7, first_slot, loaded, loaded + 0x18));

    CHECK(w04_source_args(0, base, rsp, image, image, first_guid, first_slot));
    CHECK(!w04_source_args(0, base, rsp, image, device, first_guid, first_slot));
    CHECK(!w04_source_args(0, base, rsp, image, image, second_guid, first_slot));
    CHECK(!w04_source_args(0, base, rsp, image, image, first_guid, second_slot));
    CHECK(w04_source_args(1, base, rsp, device, device, second_guid, second_slot));
    CHECK(w04_source_args(1, base, rsp, 0, 0, second_guid, second_slot));
    CHECK(!w04_source_args(1, base, rsp, 0, image, second_guid, second_slot));
    CHECK(!w04_source_args(1, base, rsp, device, 0, second_guid, second_slot));
    CHECK(!w04_source_args(1, base, rsp, device, device ^ high, second_guid, second_slot));
    CHECK(!w04_source_args(1, base, rsp, device, device, first_guid, second_slot));
    CHECK(!w04_source_args(1, base, rsp, device, device, second_guid ^ high, second_slot));
    CHECK(!w04_source_args(1, base, rsp, device, device, second_guid, first_slot));
    CHECK(!w04_source_args(1, base, rsp, device, device, second_guid, second_slot ^ high));
    CHECK(!w04_source_args(1, base, ~0ULL - 0x4f, device, device, second_guid, 0));
    CHECK(!w04_source_args(2, base, rsp, device, device, second_guid, second_slot));
}

static void service_edges(void)
{
    const unsigned long long target = 0x07fca000 + 0x5822, high = 1ULL << 32;
    const unsigned long long image_base = 0x04000000, pre_rsp = 0x07fc9cf0;
    const unsigned long long frame = pre_rsp - 8, pc = image_base + 0x3128a;
    CHECK(w04_source_target(target, target, target));
    CHECK(!w04_source_target(target, 0, target));
    CHECK(!w04_source_target(target, target ^ high, target));
    CHECK(!w04_source_target(target, target, target ^ high));
    CHECK(!w04_source_target(target, target + 8, target + 8));
    CHECK(!w04_source_target(0, 0, 0));

    /* No recognition by RIP/status alone: both calls can use the same stack
     * address and same DXE routine. The *second* continuation must be popped. */
    CHECK(w04_handle_return_edge(frame, pc, frame, pc, 1, pc, pre_rsp));
    CHECK(!w04_handle_return_edge(frame, pc, frame, image_base + 0x31245, 1, pc, pre_rsp));
    CHECK(!w04_handle_return_edge(frame, pc, frame, pc, 0, pc, pre_rsp));
    CHECK(!w04_handle_return_edge(frame, pc, frame ^ high, pc, 1, pc, pre_rsp));
    CHECK(!w04_handle_return_edge(frame, pc, frame, pc, 1, pc ^ high, pre_rsp));
    CHECK(!w04_handle_return_edge(frame, pc, frame, pc, 1, pc, pre_rsp ^ high));

    /* These classifications apply only after a witnessed RET. Nonzero status
     * is a sample, not a missing return and not a successful protocol query. */
    CHECK(w04_source_result(0) == W04SourceSuccess);
    CHECK(w04_source_result(1) == W04SourceWarning);
    CHECK(w04_source_result(high) == W04SourceWarning);
    CHECK(w04_source_result(0x8000000000000002ULL) == W04SourceError); /* INVALID_PARAMETER */
    CHECK(w04_source_result(1ULL << 63) == W04SourceError);
}

int main(void)
{
    setup_path();
    protocol_guids();
    source_operands();
    service_edges();
    return EXIT_SUCCESS;
}
