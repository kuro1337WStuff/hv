/* Host test of firmware/hv_config.h: the defaults HV_BUILD_DEBUG selects,
 * the mask the image prints, and that the body of a switched-off
 * HV_LOG_<NAME>() never reaches the compiler.
 *
 * The expected masks are given on the command line, not derived from the
 * header. From the repository root in an x64 MSVC developer prompt, each of
 * these builds and prints PASS:
 *
 *   cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\hv_config_test.c
 *   cl ... /DHV_BUILD_DEBUG=0 /DEXPECT_MASK=0 /DEXPECT_DEF=0x100 lab\tests\hv_config_test.c
 *   cl ... /DHV_BUILD_DEBUG=0 /DHV_WITH_EXIT_PROFILE=1 /DEXPECT_MASK=0x80 /DEXPECT_DEF=0x100 lab\tests\hv_config_test.c
 *   cl ... /DHV_BUILD_DEBUG=0 /DHV_DBG_NPT=1 /DHV_DBG_BOOT=1 /DEXPECT_MASK=0x21 /DEXPECT_DEF=0x100 lab\tests\hv_config_test.c
 *   cl ... /DHV_DBG_CPU=0 /DHV_DBG_BOOT=0 /DEXPECT_MASK=0xdb /DEXPECT_DEF=0x1ff lab\tests\hv_config_test.c
 *   cl ... /DHV_BUILD_DEBUG=0 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x100 /DEXPECT_DEF=0x100 lab\tests\hv_config_test.c
 *   cl ... /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0x1ff lab\tests\hv_config_test.c
 *
 * and this one must fail to compile, on the header's own #error:
 *
 *   cl ... /DHV_DBG_NPT=2 lab\tests\hv_config_test.c
 *
 * lab\tests\stock_image_strings_test.py --matrix runs all eight. */
#include <stdio.h>
#include "../../firmware/hv_config.h"

#ifndef EXPECT_MASK
#define EXPECT_MASK 0xff /* nothing defined: every component on, no forced exit */
#define EXPECT_DEF 0x1ff /* what build.cmd would select for this board */
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

/* Bit assignment of the HV:CFG line: fixed, one bit per component. */
_Static_assert(HvCfgNpt == 0x01 && HvCfgEvent == 0x02 && HvCfgCpu == 0x04 && HvCfgFwcfg == 0x08 &&
               HvCfgDisk == 0x10 && HvCfgBoot == 0x20 && HvCfgCounters == 0x40 && HvCfgProfile == 0x80 &&
               HvCfgAll == 0xff, "component bits");
_Static_assert(HvCfgForcedExit == 0x100, "the forced exit's bit is above every component's and not in HvCfgAll");
_Static_assert(HvCfgGuestReset == 0x200 && HvCfgTripleFaultReset == 0x800, "so are those of the guest's reset");
_Static_assert(HvCfgDiskCache == 0x400, "and the disk cache's");
_Static_assert(HvCfgNoWire == 0x1000, "the bit of an image without the wire is no component's either");
#if HV_IP_PACKETS
_Static_assert(HvCfgPackets == 0x8000, "nor is that of an image with orders by packets");
#endif
#if HV_IP_LINK
_Static_assert(HvCfgLink == 0x2000 && HvCfgLinkShared == 0x4000, "nor are those of the closed device");
#endif
#if HV_TRAP_PARTS
_Static_assert(HvCfgTrapParts == 0x10000, "nor is that of the parts of a page trap");
#endif
#ifndef EXPECT_FIX
#define EXPECT_FIX 0 /* no fixture guest and no fault */
#endif
/* The board that starts at the reset vector, with or without a fault, resets
 * the machine for its guest; an image with a fixture guest does not, except the
 * reset fixture (B1h to B5h). */
#ifndef EXPECT_RESET
#define EXPECT_RESET (EXPECT_FIX == 0 || EXPECT_FIX == 0x10 || EXPECT_FIX == 0x11 || EXPECT_FIX == 0x20 || EXPECT_FIX == 0x70 || EXPECT_FIX == 0x80 || \
                      EXPECT_FIX > 0xb0)
#endif
_Static_assert(HV_GUEST_RESET == EXPECT_RESET, "whether the guest's reset is the machine's");
#ifndef EXPECT_FAULT_RESET
#define EXPECT_FAULT_RESET (EXPECT_FIX == 0xb4) /* reset-fixture-shutdown alone */
#endif
_Static_assert(HV_CFG_MASK == (EXPECT_MASK | EXPECT_RESET << 9 | EXPECT_FAULT_RESET << 11),
               "components compiled in, and the bits of the two resets");
_Static_assert(HV_CFG_DEFAULT_MASK == EXPECT_DEF, "what HV_BUILD_DEBUG selects, and the forced exit's default");
_Static_assert(HV_CFG_LINE_VERSION == 1 && HV_CFG_OPT == 0 && HV_CFG_FIXTURE == EXPECT_FIX,
               "fields the build did not state");

int main(void)
{
    /* A body runs exactly when its component is on. */
    unsigned ran = 0;
    HV_LOG_NPT( ran |= HvCfgNpt; );
    HV_LOG_EVENT( ran |= HvCfgEvent; );
    HV_LOG_CPU( ran |= HvCfgCpu; );
    HV_LOG_FWCFG( ran |= HvCfgFwcfg; );
    HV_LOG_DISK( ran |= HvCfgDisk; );
    HV_LOG_BOOT( ran |= HvCfgBoot; );
    CHECK(ran == (EXPECT_MASK & 0x3f));

    /* A body may declare locals, contain commas and return from the function. */
    HV_LOG_BOOT( static unsigned calls; int a = 1, b = 2; if (++calls > 1 || a + b != 3) return 1; );

    /* Off: the preprocessor removes the body. These are not C. */
#if !HV_DBG_NPT
    HV_LOG_NPT( a body that is off never reaches the compiler );
#endif
#if !HV_DBG_EVENT
    HV_LOG_EVENT( a body that is off never reaches the compiler );
#endif
#if !HV_DBG_CPU
    HV_LOG_CPU( a body that is off never reaches the compiler );
#endif
#if !HV_DBG_FWCFG
    HV_LOG_FWCFG( a body that is off never reaches the compiler );
#endif
#if !HV_DBG_DISK
    HV_LOG_DISK( a body that is off never reaches the compiler );
#endif
#if !HV_DBG_BOOT
    HV_LOG_BOOT( a body that is off never reaches the compiler );
#endif
#if !HV_TRAP_PARTS
    HV_LOG_PARTS( a body that is off never reaches the compiler );
#endif

    /* The marker name of a resumable outcome exists only with HV_DBG_CPU. */
    const char *volatile mark = HV_CPU_MARK("SVM:UD");
    const unsigned volatile mask = EXPECT_MASK;
    CHECK((mark != 0) == ((mask & 0x04) != 0));

    puts("hv_config: PASS");
    return 0;
}
