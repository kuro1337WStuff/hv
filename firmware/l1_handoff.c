/* BSP-only, x64 Gen2 lab image. The post-exit side receives no EFI pointers,
 * except the stock board's: it ends a run with the runtime services
 * (stock_machine_end.h). */
#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PciIo.h>
#ifdef HV_STOCK_UEFI
#include "hv_config.h"
#define HV_OUTER_NVME 1
#include "outer_nvme.h"
#include "stock_scanout.h"
#endif
#include <intrin.h>

#ifdef HV_STOCK_DRAM
#if (defined(HV_W01) == defined(HV_STOCK_UEFI)) || !defined(HV_STANDALONE_L2)
#error Select one standalone stock DRAM profile
#endif
#include "stock_dram.h"
static EFI_PHYSICAL_ADDRESS stock_dram_base;
static Q35LowRam stock_ram;
#if defined(HV_STOCK_UEFI) && HV_DBG_DISK
static EFI_BLOCK_IO_PROTOCOL *outer_disk;
static UINT32 outer_disk_media;
#endif
#endif

#ifdef HV_STANDALONE_L2
#include "standalone_l2.h"
#define ARENA_PAGES ((UINTN)StandaloneGuestPages)
#else
#define ARENA_PAGES 8u
#endif
#define STACK_PAGES 4u
#define TOTAL_PAGES (ARENA_PAGES + STACK_PAGES)
#define COM1 0x3f8

extern void L1PrepareIdt(void);
extern void L1DisableInterrupts(void);
__declspec(noreturn) extern void L1Enter(UINTN stack_top);
__declspec(noreturn) extern void L1Halt(void);

static EFI_PHYSICAL_ADDRESS owned_base;
static UINTN arena_used;
static __declspec(align(16)) UINT8 map_storage[128 * 1024];
static volatile UINT32 *pixels;
static UINT32 width, height, pitch;
static volatile UINT32 *guest_pixels;
static UINT32 guest_width, guest_height, guest_pitch;
static UINT64 guest_ram_base;
static BOOLEAN guest_frame_ready, outer_bgr;
/* UEFI base types: the plain l1-handoff profile includes no <stdint.h>. */
static UINT64 guest_ramfb_addr;
static UINT32 guest_ramfb_width, guest_ramfb_height;
static UINT64 guest_scan_ns;
#if defined(HV_STOCK_UEFI) && HV_DBG_FWCFG
static unsigned guest_scan_log;
#endif
#if defined(HV_W01) || defined(HV_STOCK_UEFI)
#define LOG_ROWS 26u
#define LOG_Y(i) (66u + 17u * (i))
#elif defined(HV_STANDALONE_CONTRACT) || defined(HV_RANGE_AUDIT)
#define LOG_ROWS 24u
#elif defined(HV_PACKAGE)
#define LOG_ROWS 42u
#define LOG_Y(i) (80u + 16u * (i))
#elif defined(HV_ENTRY_TEST) || defined(HV_ACPI_MAP)
#define LOG_ROWS 35u /* calibrated fetches, altered handoff controls and final NX exit */
#define LOG_Y(i) (80u + 16u * (i))
#elif defined(HV_INPUT_TEST)
#define LOG_ROWS 33u /* run 044 rows plus bad input ID and entry count for four arms */
#define LOG_Y(i) (80u + 16u * (i))
#elif defined(HV_LINUX_ADMISSION)
#define LOG_ROWS 25u /* handoff, three five-field controls, nine Linux observations */
#elif defined(HV_STANDALONE_L2) && defined(HV_NPT_WRITE)
#define LOG_ROWS 11u  /* HANDOFF and ten sampled values */
#define NPT_INFO_LABEL "EXITINFO1 "
#elif defined(HV_STANDALONE_L2) && defined(HV_NPT_REMAP)
#define LOG_ROWS 10u  /* HANDOFF, six arm observations, entries and two backing words */
#define REMAP_BACKING_LABEL "BACKING A "
#elif defined(HV_STANDALONE_L2) && defined(HV_CPUID_RESUME)
#define LOG_ROWS 10u  /* HANDOFF and nine sampled values */
#else
#define LOG_ROWS 4u
#endif
#ifndef LOG_Y
#define LOG_Y(i) (80u + 20u * (i))
#endif
static const char *log_lines[LOG_ROWS];
static unsigned logged;

/* Five-column alphabet used by firmware/cross/main.c. Drawing uses only
 * copied mode geometry and the framebuffer, never the GOP driver. */
static const UINT8 letters[][5] = {
    {126,17,17,17,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,34,28},
    {127,73,73,73,65},{127,9,9,9,1},{62,65,73,73,122},{127,8,8,8,127},
    {0,65,127,65,0},{32,64,65,63,1},{127,8,20,34,65},{127,64,64,64,64},
    {127,2,12,2,127},{127,4,8,16,127},{62,65,65,65,62},{127,9,9,9,6},
    {62,65,81,33,94},{127,9,25,41,70},{70,73,73,73,49},{1,1,127,1,1},
    {63,64,64,64,63},{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},
    {7,8,112,8,7},{97,81,73,69,67}
};

static void draw_line(UINTN y, const char *s, UINT32 color)
{
    static const UINT8 digits[][5] = {
        {62,81,73,69,62},{0,66,127,64,0},{66,97,81,73,70},{33,65,69,75,49},
        {24,20,18,127,16},{39,69,69,69,57},{60,74,73,73,48},{1,113,9,5,3},
        {54,73,73,73,54},{6,73,73,41,30}
    };
    static const UINT8 colon[] = {0,0,36,0,0};
    static const UINT8 underscore[] = {64,64,64,64,64};
    for (UINTN x = 20; *s && x + 10 <= width; ++s, x += 12) {
        const UINT8 *glyph = *s >= 'A' && *s <= 'Z' ? letters[*s - 'A'] :
            *s >= '0' && *s <= '9' ? digits[*s - '0'] :
            *s == ':' ? colon : *s == '_' ? underscore : NULL;
        if (!glyph) continue;
        for (unsigned col = 0; col < 5; ++col) {
            for (unsigned row = 0; row < 7; ++row) {
                if (glyph[col] & (1u << row)) {
                    volatile UINT32 *p = pixels + (y + 2 * row) * pitch + x + 2 * col;
                    p[0] = p[1] = p[pitch] = p[pitch + 1] = color;
                }
            }
        }
    }
}

static void screen(const char *title, const char *reason, UINT32 color)
{
    if (!pixels) return;
    for (UINTN y = 0; y < height; ++y) {
        volatile UINT32 *row = pixels + y * pitch;
        for (UINTN x = 0; x < width; ++x) row[x] = 0;
    }
    draw_line(20, title, color);
    if (reason) draw_line(48, reason, 0xffffff);
    for (unsigned i = 0; i < logged; ++i) draw_line(LOG_Y(i), log_lines[i], 0xffffff);
    _mm_sfence();
}

/** Publish a latched guest framebuffer to the outer GOP at most once per
 * display period (stock_scanout.h). The guest owns the bytes; L1 only clips,
 * translates BGRX for a blue-green-red outer surface, and writes L1's
 * private outer scanout. */
#ifdef HV_STOCK_UEFI
/** Bind the board-private latched guest framebuffer to L1's scanout state.
 * The guest address is a GPA; L1 translates only through its owned low-RAM
 * backing, never through a guest pointer or host mapping. */
static void stock_ramfb_bind(StockPeiPorts *board)
{
    if (!board || !board->ramfb_ready || !board->ramfb_ram ||
        !board->ramfb_width || !board->ramfb_height) return;
    guest_ram_base = board->ramfb_ram->backing_pa;
    guest_ramfb_addr = board->ramfb_addr;
    guest_ramfb_width = board->ramfb_width;
    guest_ramfb_height = board->ramfb_height;
    guest_pixels = (volatile UINT32 *)(UINTN)(guest_ram_base + guest_ramfb_addr);
    guest_frame_ready = TRUE;
}

/** Copy the bound guest frame to the outer surface when a copy is due.
 * @param now_ns board reference time of the caller's clock sample
 *        (`stock_elapsed_ns`), the clock `stock_scanout_due` compares.
 * Called from the exit path after every clock sample, so the whole copy
 * (width x height pixel loads and stores, then SFENCE) is L1 time between
 * two guest entries; the limit keeps it to one copy per display period.
 * Copies at most min(guest, outer) columns and rows and clears the outer
 * rows below; columns right of a narrower guest frame are left as they were.
 * Does nothing before a frame is bound or without an outer surface. A run
 * that ends in a stop replaces the picture with L1's own stop screen
 * (`screen`). A guest that stops exiting keeps the last copied picture, as
 * before; it can now lack what the guest drew in the last period before its
 * final exit, where the earlier limit bounded that to 333,333 ns. */
static void stock_scanout(uint64_t now_ns)
{
    if (!guest_frame_ready || !pixels || !guest_pixels || !guest_ram_base ||
        !guest_ramfb_width || !guest_ramfb_height ||
        !stock_scanout_due(guest_scan_ns, now_ns))
        return;
    guest_scan_ns = now_ns;
#if STOCK_HOLD_LINES
    const UINT64 from = __rdtsc();
#endif
    uint32_t gw = guest_ramfb_width, gh = guest_ramfb_height;
    UINTN rows = gh < height ? gh : height;
    UINTN cols = gw < width ? gw : width;
    const volatile UINT32 *src = guest_pixels;
    for (UINTN y = 0; y < rows; ++y) {
        volatile UINT32 *dst = pixels + y * pitch;
        const volatile UINT32 *s = src + y * gw;
        for (UINTN x = 0; x < cols; ++x) {
            UINT32 v = s[x];
            if (!outer_bgr) v = (v & 0xff00ff00u) | ((v & 0xffu) << 16) | ((v >> 16) & 0xffu);
            dst[x] = v;
        }
    }
    for (UINTN y = rows; y < height; ++y) {
        volatile UINT32 *dst = pixels + y * pitch;
        for (UINTN x = 0; x < width; ++x) dst[x] = 0;
    }
    _mm_sfence();
#if STOCK_HOLD_LINES
    stock_hold_picture += __rdtsc() - from;
#endif
    HV_LOG_FWCFG( if (guest_scan_log < 2) {
        ++guest_scan_log;
        stock_uart("HV:RAMFB:SCAN="); stock_uart_hex(guest_ramfb_addr);
        stock_uart(":W="); stock_uart_hex(guest_ramfb_width);
        stock_uart(":H="); stock_uart_hex(guest_ramfb_height);
        stock_uart("\r\n");
    } );
}
#endif

static int use_gop(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
    if (!gop || !gop->Mode || !gop->Mode->Info ||
        gop->Mode->SizeOfInfo < sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION)) return 0;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *m = gop->Mode;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *i = m->Info;
    if (i->Version != 0 || (i->PixelFormat != PixelBlueGreenRedReserved8BitPerColor &&
        i->PixelFormat != PixelRedGreenBlueReserved8BitPerColor)) return 0;
#if defined(HV_PACKAGE) || defined(HV_LINUX_ADMISSION) || defined(HV_W01) || defined(HV_STOCK_UEFI)
    if (i->HorizontalResolution < 20u + 12u * 32u) return 0;
#elif defined(HV_STANDALONE_L2) && defined(HV_NPT_WRITE)
    if (i->HorizontalResolution < 20u + 12u * (sizeof(NPT_INFO_LABEL) - 1u + 16u)) return 0;
#elif defined(HV_STANDALONE_L2) && defined(HV_NPT_REMAP)
    if (i->HorizontalResolution < 20u + 12u * (sizeof(REMAP_BACKING_LABEL) - 1u + 16u)) return 0;
#endif
    if (i->HorizontalResolution < 320 || i->VerticalResolution < 200 ||
        i->VerticalResolution < LOG_Y(LOG_ROWS - 1) + 14 ||
        i->PixelsPerScanLine < i->HorizontalResolution || !m->FrameBufferBase ||
        (m->FrameBufferBase & 3) || m->FrameBufferSize > MAX_UINTN - m->FrameBufferBase ||
        (UINT64)i->PixelsPerScanLine * i->VerticalResolution > m->FrameBufferSize / 4) return 0;
    width = i->HorizontalResolution;
    height = i->VerticalResolution;
    pitch = i->PixelsPerScanLine;
    pixels = (volatile UINT32 *)(UINTN)m->FrameBufferBase;
    outer_bgr = i->PixelFormat == PixelBlueGreenRedReserved8BitPerColor;
    return 1;
}

static int find_screen(EFI_BOOT_SERVICES *bs, EFI_HANDLE console)
{
    EFI_GUID guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
    if (bs->HandleProtocol(console, &guid, (void **)&gop) == EFI_SUCCESS && use_gop(gop)) return 1;
    /* Some console splitters expose Blt only. Try the backing adapter. */
    EFI_HANDLE *handles;
    UINTN count;
    if (bs->LocateHandleBuffer(ByProtocol, &guid, NULL, &count, &handles) != EFI_SUCCESS) return 0;
    for (UINTN n = 0; n < count; ++n) {
        if (bs->HandleProtocol(handles[n], &guid, (void **)&gop) == EFI_SUCCESS && use_gop(gop)) break;
    }
    bs->FreePool(handles);
    return pixels != NULL;
}

#ifndef HV_STANDALONE_L2
static void uart_init(void)
{
    __outbyte(COM1 + 3, 3);    /* DLAB clear, 8N1 */
    __outbyte(COM1 + 1, 0);    /* polling only */
    __outbyte(COM1 + 3, 0x83);
    __outbyte(COM1, 1);        /* 115200 */
    __outbyte(COM1 + 1, 0);
    __outbyte(COM1 + 3, 3);
    __outbyte(COM1 + 2, 7);    /* enable FIFO, discard firmware traffic */
    __outbyte(COM1 + 4, 3);    /* DTR, RTS */
}

static void wait_request(void)
{
    for (;;) {
        UINT8 lsr = __inbyte(COM1 + 5);
        if (lsr != 0xff && (lsr & 1)) {
            UINT8 c = __inbyte(COM1);
            if (!(lsr & 0x1e) && c == '?') return;
        }
        for (unsigned i = 0; i < 256; ++i) _mm_pause();
    }
}

static int uart_ready(UINT8 mask)
{
    for (unsigned tries = 0; tries < 1000000; ++tries) {
        UINT8 lsr = __inbyte(COM1 + 5);
        if (lsr == 0xff) return 0;
        if (lsr & mask) return 1;
        _mm_pause();
    }
    return 0;
}

static int send_text(const char *s)
{
    while (*s) {
        if (!uart_ready(0x20)) return 0;
        __outbyte(COM1, (UINT8)*s++);
    }
    return 1;
}
#else
/* Callers reserve space for the label, 16 hex digits and the terminator. */
static void log_hex(char *line, const char *label, UINT64 value)
{
    static const char hex[] = "0123456789ABCDEF";
    log_lines[logged++] = line;
    while (*label) *line++ = *label++;
    for (unsigned i = 16; i; value >>= 4) line[--i] = hex[value & 15];
    line[16] = '\0';
}
#endif

#if defined(HV_STOCK_UEFI)
static void stock_uart(const char *s)
{
    while (*s) {
        for (unsigned n=0; n<1000000 && !(__inbyte(COM1+5)&0x20); ++n) _mm_pause();
        __outbyte(COM1, (UINT8)*s++);
    }
}
static void stock_uart_hex(UINT64 v)
{
    static const char h[]="0123456789ABCDEF";
    char b[17]; b[16]=0;
    for (unsigned i=16;i; ) b[--i]=h[v&15],v>>=4;
    stock_uart(b);
}
/** The first serial line of the image, in every build: its configuration
 * (hv_config.h), every value as 16 hexadecimal digits.
 *   HV:CFG:V=<line layout, 1>:DEBUG=<HV_BUILD_DEBUG>:MASK=<components
 *   compiled in, HvCfg* bits>:DEF=<the default, HV_CFG_DEFAULT_MASK>:OPT=<1 /O1,
 *   2 /O2, 0 not stated>:FIX=<0 board at the reset vector; 1-5 fixture guest;
 *   10h clock fault, 11h that of one of several vCPUs; 20h disk fault; 31h,
 *   32h TSC probe and its negative;
 *   41h-43h multiprocessor fixture with a table-protocol fault; 51h-53h
 *   forced-exit guest, its negative and the one with the board's own timer
 *   dead; 70h observation of the processor start; 71h-74h multiprocessor
 *   fixture with start pages the board refuses; 80h changed DXE core
 *   (HV_CFG_FIXTURE)>:SMP=<HV_STOCK_SMP>
 * Bench has MASK=180h, DEF=100h: it adds profiling to release. The image
 * name states the same switches (firmware\build.cmd). Nothing reads this
 * line back; it is never gated. */
static void stock_config_line(void)
{
    stock_uart("HV:CFG:V="); stock_uart_hex(HV_CFG_LINE_VERSION);
    stock_uart(":DEBUG="); stock_uart_hex(HV_BUILD_DEBUG);
    stock_uart(":MASK="); stock_uart_hex(HV_CFG_MASK);
    stock_uart(":DEF="); stock_uart_hex(HV_CFG_DEFAULT_MASK);
    stock_uart(":OPT="); stock_uart_hex(HV_CFG_OPT);
    stock_uart(":FIX="); stock_uart_hex(HV_CFG_FIXTURE);
    stock_uart(":SMP="); stock_uart_hex(HV_STOCK_SMP);
    stock_uart("\r\n");
}
/** Clock of the disk backend (outer_nvme.h: onvme_clock): the Hv#1 partition
 * reference counter, 100 ns ticks. Bound only after
 * stock_ref_clock_available(), which admits the MSR. */
static UINT64 stock_disk_clock(void) { return __readmsr(0x40000020); }
#endif

__declspec(noreturn) static void fail(const char *reason)
{
    L1DisableInterrupts();
#if defined(HV_STOCK_UEFI)
    screen("L1 STOCK UEFI STOP", reason, 0xff00ff);
    stock_uart("HV:STOCK:FAIL:");
    stock_uart(reason);
    stock_uart("\r\n");
    for (volatile unsigned spin=0; spin<200000000u; ++spin) _mm_pause();
#elif defined(HV_STOCK_DRAM)
    screen("L1 STOCK DRAM FAIL", reason, 0xff00ff);
#elif defined(HV_W01)
    screen("L1 W01 FAIL", reason, 0xff00ff);
#elif defined(HV_FLOOR_CONTRACT)
    screen("L1 CPU FLOOR FAIL", reason, 0xff00ff);
#elif defined(HV_PAGE_PAIR)
    screen("L1 PAGE PAIR FAIL", reason, 0xff00ff);
#elif defined(HV_PAGE_TRANSITION)
    screen("L1 PAGE TRANSITION FAIL", reason, 0xff00ff);
#elif defined(HV_CR4_GUARD)
    screen("L1 CR4 GUARD FAIL", reason, 0xff00ff);
#elif defined(HV_CR4_GP)
    screen("L1 CR4 GP FAIL", reason, 0xff00ff);
#elif defined(HV_CPU_CONTRACT)
    screen("L1 CPU CONTRACT FAIL", reason, 0xff00ff);
#elif defined(HV_SERIAL_CONTRACT)
    screen("L1 SERIAL CONTRACT FAIL", reason, 0xff00ff);
#elif defined(HV_TICK_CONTRACT)
    screen("L1 PIT IRQ0 FAIL", reason, 0xff00ff);
#elif defined(HV_TX_CONTRACT)
    screen("L1 CONSOLE TX FAIL", reason, 0xff00ff);
#elif defined(HV_POWER_CONTRACT)
    screen("L1 POWER S5 FAIL", reason, 0xff00ff);
#elif defined(HV_PACKAGE)
    screen("L1 PACKAGE FAIL", reason, 0xff00ff);
#elif defined(HV_RANGE_AUDIT)
    screen("L1 RANGE AUDIT FAIL", reason, 0xff00ff);
#elif defined(HV_ACPI_MAP)
    screen("L1 ACPI MAP FAIL", reason, 0xff00ff);
#elif defined(HV_ENTRY_TEST)
    screen("L1 ENTRY GUARD FAIL", reason, 0xff00ff);
#elif defined(HV_INPUT_TEST)
    screen("L1 STAGED INPUT FAIL", reason, 0xff00ff);
#elif defined(HV_LINUX_ADMISSION)
    screen("L1 LINUX ADMISSION FAIL", reason, 0xff00ff);
#elif defined(HV_STANDALONE_L2) && defined(HV_NPT_WRITE)
    screen("L1 NPT WRITE FAIL", reason, 0xff00ff);
#elif defined(HV_STANDALONE_L2) && defined(HV_NPT_REMAP)
    screen("L1 NPT REMAP FAIL", reason, 0xff00ff);
#elif defined(HV_STANDALONE_L2) && defined(HV_CPUID_RESUME)
    screen("L1 CPUID FAIL", reason, 0xff00ff);
#elif defined(HV_STANDALONE_L2)
    screen("L1 L2 FAIL", reason, 0xff00ff);
#else
    screen("L1 HANDOFF FAIL", reason, 0xff00ff);
    wait_request();
    if (send_text("HV:FAIL:") && send_text(reason) && send_text("\r\n")) (void)uart_ready(0x40);
#endif
    L1Halt();
}

#if defined(HV_PACKAGE) || defined(HV_LINUX_ADMISSION) || defined(HV_W01) || defined(HV_STOCK_UEFI)
static void pkg_observe(const char *label, UINT64 value)
{
    static char lines[LOG_ROWS][12 + 16 + 1];
    UINTN len=0;
    while (label[len] && len<12) ++len;
    if (label[len] || logged>=LOG_ROWS) fail("OBSERVATION LIMIT");
    log_hex(lines[logged],label,value);
}
#ifdef HV_STOCK_UEFI
/* Publish each new stage sample before re-entry. A capture of an L2 that
 * stops exiting must not lose the preceding observation. No EFI protocol. */
static void stock_observe(const char *label, UINT64 value)
{
    pkg_observe(label,value);
    draw_line(LOG_Y(logged-1),log_lines[logged-1],0xffffff);
    _mm_sfence();
}
#endif

#endif
#if defined(HV_PACKAGE) && !defined(HV_STANDALONE_CONTRACT)
static void pkg_text(const char *text)
{
    if (logged>=LOG_ROWS) fail("OBSERVATION LIMIT");
    log_lines[logged++]=text;
}
#endif

/* Only whole pages from the reserved arena; the adjacent stack is excluded.
 * A rejected request cannot change the cursor, including for huge counts. */
__declspec(noinline) static void *take_pages(UINTN count)
{
    if (!count || arena_used > ARENA_PAGES || count > ARENA_PAGES - arena_used) return NULL;
    UINTN start = (UINTN)owned_base + arena_used * EFI_PAGE_SIZE;
    arena_used += count;
    return (void *)start;
}

#if defined(HV_STOCK_UEFI) && HV_GUEST_RESET
#include "stock_machine_end.h"
#endif

__declspec(noreturn) void L1OwnedMain(void)
{
    volatile UINTN stack_probe = 0;
    UINTN bottom = (UINTN)owned_base + ARENA_PAGES * EFI_PAGE_SIZE;
    log_lines[logged++] = "HV:HANDOFF";
    if ((UINTN)&stack_probe < bottom || (UINTN)&stack_probe >= bottom + STACK_PAGES * EFI_PAGE_SIZE)
        fail("STACK");
#ifdef HV_STOCK_DRAM
    const EFI_PHYSICAL_ADDRESS backing = stock_guest_base(stock_dram_base);
    if (!backing) fail("DRAM RECEIPT");
    __stosb((UINT8 *)(UINTN)backing, 0, (UINTN)Q35_LOW_DRAM_BYTES);
    if (!q35_low_ram_bind(&stock_ram, backing, Q35_LOW_DRAM_BYTES)) fail("DRAM WINDOW");
#endif
#ifdef HV_STANDALONE_L2
    void *reservation = take_pages(StandaloneGuestPages);
    if (!reservation || (UINTN)reservation != owned_base || arena_used != ARENA_PAGES) fail("ARENA");
#if defined(HV_STOCK_UEFI)
    screen("L1 STOCK UEFI","DISKLESS: NO BOOT VERDICT",0xffffff);
    stock_observe("DRAM BYTES ",Q35_LOW_DRAM_BYTES);
    /* Even a stopped HLT is not evidence of PEI, DXE, or a boot. */
    if (outer_nvme_bar) {
        HV_LOG_DISK(
        stock_uart("HV:NVME:CAP="); stock_uart_hex(onvme_r64(0));
        stock_uart(":VS="); stock_uart_hex(onvme_r32(8)); stock_uart(":CSTS="); stock_uart_hex(onvme_r32(0x1c)); stock_uart("\r\n");
        );
        /* Before the first I/O command, the probe reads below included. With
         * no reference clock the backend submits nothing, and
         * run_standalone_l2 refuses the machine (NO REFERENCE CLOCK). */
        if (stock_ref_clock_available()) onvme_clock=stock_disk_clock;
        BOOLEAN ok=onvme_init();
        (void)ok;
        /* With HV_DBG_DISK: the first sector and two probe reads, for the line only. */
        HV_LOG_DISK(
        stock_uart("HV:NVME:INIT="); stock_uart_hex(ok);
        if (ok) {
            { volatile UINT8 *dd=onvme_data; for (UINTN i=0;i<512;++i) dd[i]=0; }
            UINT16 st=0; BOOLEAN rd=onvme_io_rw(FALSE,0,1,(UINT64)(UINTN)onvme_data,0,&st);
            stock_uart(":RD="); stock_uart_hex(rd); stock_uart(":ST="); stock_uart_hex(st);
            stock_uart(":D=");
            for (unsigned k=0;k<16;++k) { stock_uart(":"); stock_uart_hex(onvme_data[k]); }
            stock_uart(":SIG="); stock_uart_hex(((UINT16)onvme_data[510])|((UINT16)onvme_data[511]<<8));
            stock_uart(":NSZE="); stock_uart_hex(onvme_nsze);
            stock_uart(":VWC="); stock_uart_hex(onvme_vwc); /* 1: the drive has a volatile write cache */
            stock_uart(":MCHK="); stock_uart_hex((UINT32)onvme_check_multi());
            stock_uart(":BCHK="); stock_uart_hex((UINT32)onvme_check_big());
        }
        stock_uart("\r\n");
        );
    }
    stock_uart("HV:STOCK:RUN\r\n");
#if HV_GUEST_RESET
    const char *stock_end=stock_run_to_the_end(reservation);
#else
    const char *stock_end=run_standalone_l2(reservation);
#endif
    screen("L1 STOCK UEFI STOP",stock_end,0xff00ff);
    stock_uart("HV:STOCK:STOP:");
    stock_uart(stock_end);
    stock_uart("\r\n");
#elif defined(HV_W01)
    const char *reason = run_standalone_l2(reservation);
    if (reason) fail(reason);
#ifdef HV_STOCK_DRAM
    screen("L1 STOCK DRAM PASS", "RESET TO SEC FETCH ONLY", 0x00ff00);
#else
    screen("L1 W01 PASS", "RESET TO SEC FETCH ONLY", 0x00ff00);
#endif
#elif defined(HV_LINUX_ADMISSION)
    const char *reason=run_standalone_l2(reservation);
    if (reason) fail(reason);
#ifdef HV_INPUT_TEST
    screen("L1 STAGED INPUT PASS", "FETCH DENIED: NO LINUX BOOT", 0x00ff00);
#elif defined(HV_ENTRY_TEST)
    screen("L1 ENTRY GUARD PASS", "FETCH DENIED: NO LINUX BOOT", 0x00ff00);
#elif defined(HV_RANGE_AUDIT)
    screen("L1 RANGE AUDIT PASS", "COPY AUDITED: STILL NX", 0x00ff00);
#elif defined(HV_ACPI_MAP)
    screen("L1 ACPI MAP PASS", "OWNED TABLES: NO LINUX BOOT", 0x00ff00);
#else
    screen("L1 LINUX ADMISSION PASS", "FETCH DENIED: NO LINUX BOOT", 0x00ff00);
#endif
#elif defined(HV_STANDALONE_CONTRACT)
    const char *reason=run_standalone_l2(reservation);
    if (reason) fail(reason);
#ifdef HV_SERIAL_CONTRACT
    screen("L1 SERIAL CONTRACT PASS", "POLLED COM1: FIXED GUEST", 0x00ff00);
#elif defined(HV_TICK_CONTRACT)
    screen("L1 PIT IRQ0 PASS", "TWO IRQ0: SPECIFIC PIC EOI", 0x00ff00);
#elif defined(HV_TX_CONTRACT)
    screen("L1 CONSOLE TX PASS", "TWO PHASES: BOUNDED CAPTURE", 0x00ff00);
#elif defined(HV_POWER_CONTRACT)
    screen("L1 POWER S5 PASS", "FIXED GUEST: VIRTUAL POWER", 0x00ff00);
#elif defined(HV_FLOOR_CONTRACT)
    screen("L1 CPU FLOOR PASS", "FIXED GUEST: FEATURE FLOOR", 0x00ff00);
#elif defined(HV_PAGE_PAIR)
    screen("L1 PAGE PAIR PASS", "GUEST PF AND NESTED FAULT", 0x00ff00);
#elif defined(HV_PAGE_TRANSITION)
    screen("L1 PAGE TRANSITION PASS", "FIXED PAGE: WRITE SEAL EXECUTE", 0x00ff00);
#elif defined(HV_CR4_GUARD)
    screen("L1 CR4 GUARD PASS", "WRITE REFUSED BEFORE EFFECT", 0x00ff00);
#elif defined(HV_CR4_GP)
    screen("L1 CR4 GP PASS", "FAULT FRAME AND IRETQ", 0x00ff00);
#else
    screen("L1 CPU CONTRACT PASS", "ONE VIRTUAL CPU: FIXED GUEST", 0x00ff00);
#endif
#else
    StandaloneSample sample;
    const char *reason = run_standalone_l2(reservation, &sample);
#ifdef HV_PACKAGE
    pkg_observe("COMPLETED ", sample.completed);
    if (reason) fail(reason);
    screen("L1 PACKAGE PASS", NULL, 0x00ff00);
#elif defined(HV_NPT_WRITE)
    static char lines[LOG_ROWS - 1][sizeof(NPT_INFO_LABEL) + 16];
    unsigned n = 0;
    log_hex(lines[n++], "RW EXIT ", sample.rw_exit);
    log_hex(lines[n++], "RW RIP ", sample.rw_rip);
    log_hex(lines[n++], "RW BYTE ", sample.rw_byte);
    log_hex(lines[n++], "RO EXIT ", sample.ro_exit);
    log_hex(lines[n++], "RO RIP ", sample.ro_rip);
    log_hex(lines[n++], NPT_INFO_LABEL, sample.info1);
    log_hex(lines[n++], "GPA ", sample.gpa);
    log_hex(lines[n++], "BEFORE ", sample.before);
    log_hex(lines[n++], "AFTER ", sample.after);
    log_hex(lines[n++], "ENTRIES ", sample.entries);
    if (reason) fail(reason);
    screen("L1 NPT WRITE PASS", NULL, 0x00ff00);
#elif defined(HV_NPT_REMAP)
    static char lines[LOG_ROWS - 1][sizeof(REMAP_BACKING_LABEL) + 16];
    unsigned n = 0;
    log_hex(lines[n++], "A EXIT ", sample.arm[0].exit);
    log_hex(lines[n++], "A RIP ", sample.arm[0].ip);
    log_hex(lines[n++], "A RAX ", sample.arm[0].ax);
    log_hex(lines[n++], "B EXIT ", sample.arm[1].exit);
    log_hex(lines[n++], "B RIP ", sample.arm[1].ip);
    log_hex(lines[n++], "B RAX ", sample.arm[1].ax);
    log_hex(lines[n++], "ENTRIES ", sample.entries);
    log_hex(lines[n++], REMAP_BACKING_LABEL, sample.backing_a);
    log_hex(lines[n++], "BACKING B ", sample.backing_b);
    if (reason) fail(reason);
    screen("L1 NPT REMAP PASS", NULL, 0x00ff00);
#else
    static char lines[LOG_ROWS - 1][sizeof("EXITCODE ") + 16];
    unsigned n = 0;
#ifdef HV_CPUID_RESUME
    log_hex(lines[n++], "1ST EXIT ", sample.first_exit);
    log_hex(lines[n++], "1ST RIP ", sample.first_rip);
    log_hex(lines[n++], "LEAF ", sample.leaf);
    log_hex(lines[n++], "SUBLEAF ", sample.subleaf);
    log_hex(lines[n++], sample.nrips ? "TO NRIP " : "TO FIXED ", sample.resume_rip);
    log_hex(lines[n++], "ENTRIES ", sample.entries);
#endif
    log_hex(lines[n++], "EXITCODE ", sample.exitcode);
    log_hex(lines[n++], "RIP ", sample.rip);
    log_hex(lines[n++], "RAX ", sample.rax);
    if (reason) fail(reason);
#ifdef HV_CPUID_RESUME
    screen("L1 CPUID PASS", NULL, 0x00ff00);
#else
    screen("L1 L2 PASS", NULL, 0x00ff00);
#endif
#endif
#endif
    L1Halt();
#else
    volatile UINT32 *page = take_pages(1);
    if ((UINTN)page != owned_base || arena_used != 1) fail("ARENA");
    page[0] = 0x13579bdf;
    page[EFI_PAGE_SIZE / sizeof(*page) - 1] = 0x2468ace0;
    if (page[0] != 0x13579bdf || page[EFI_PAGE_SIZE / sizeof(*page) - 1] != 0x2468ace0) fail("MEMORY");
    log_lines[logged++] = "HV:OWNED";
    UINTN before = arena_used;
    if (take_pages(ARENA_PAGES + 1) || arena_used != before) fail("OOM CURSOR");
    if ((UINTN)take_pages(1) != owned_base + EFI_PAGE_SIZE || arena_used != before + 1) fail("OOM RECOVERY");
    log_lines[logged++] = "HV:EXPECTED_OOM";
    screen("L1 HANDOFF WAIT", "SERIAL CAPTURE", 0xffffff);
    wait_request();
    log_lines[logged++] = "HV:HALT";
    for (unsigned i = 0; i < logged; ++i) {
        if (!send_text(log_lines[i]) || !send_text("\r\n")) goto tx_failed;
    }
    if (!uart_ready(0x40)) goto tx_failed;  /* transmitter, not just FIFO, empty */
    screen("L1 HANDOFF PASS", NULL, 0x00ff00);
    L1Halt();
tx_failed:
    screen("L1 HANDOFF FAIL", "SERIAL TX", 0xff00ff);
    L1Halt();
#endif
}

#ifndef HV_STOCK_DRAM
/* AllocatePages returned one contiguous reservation. Its backing descriptor
 * may also cover neighboring loader pages. Do not claim any of those. */
static int map_covers_reservation(UINTN bytes, UINTN stride, UINT32 version)
{
    if (bytes > sizeof(map_storage) || version != EFI_MEMORY_DESCRIPTOR_VERSION ||
        stride < sizeof(EFI_MEMORY_DESCRIPTOR) || (stride & 7) || bytes % stride) return 0;
    for (UINTN n = 0; n < bytes; n += stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map_storage + n);
        if (d->Type == EfiLoaderData && !(d->Attribute & EFI_MEMORY_RUNTIME) &&
            !(d->PhysicalStart & (EFI_PAGE_SIZE - 1)) && d->PhysicalStart <= owned_base &&
            d->NumberOfPages >= TOTAL_PAGES + (owned_base - d->PhysicalStart) / EFI_PAGE_SIZE) return 1;
    }
    return 0;
}
#else
static int map_covers_reservation(UINTN bytes, UINTN stride, UINT32 version)
{
#ifdef HV_STOCK_SMP_H
    /* HOOK: records SMP coverage only; never changes this function's verdict. */
    if (bytes <= sizeof(map_storage)) stock_smp_map_check(map_storage, bytes, stride, version);
#endif
    return bytes <= sizeof(map_storage) &&
           stock_reservations_covered(map_storage, bytes, stride, version,
                                      owned_base, TOTAL_PAGES, stock_dram_base);
}
#endif

#ifdef HV_STOCK_UEFI
#if HV_DBG_DISK
/** List the outer firmware's fixed 512-byte block devices (`HV:DISK:`).
 * Nothing on the board uses the result: the disk backend is the NVMe
 * controller stock_probe_pci() finds. Boot services only. */
static void stock_find_outer_disk(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st)
{
    (void)st;
    EFI_GUID guid=EFI_BLOCK_IO_PROTOCOL_GUID;
    UINTN count=0; EFI_HANDLE *handles=NULL;
    if (bs->LocateHandleBuffer(ByProtocol,&guid,NULL,&count,&handles)!=EFI_SUCCESS) { stock_uart("HV:DISK:NOHANDLES\r\n"); return; }
    for (UINTN i=0;i<count;++i) {
        EFI_BLOCK_IO_PROTOCOL *bio=NULL;
        if (bs->HandleProtocol(handles[i],&guid,(void **)&bio)!=EFI_SUCCESS || !bio || !bio->Media) continue;
        if (bio->Media->MediaPresent && bio->Media->BlockSize==512 && !bio->Media->RemovableMedia) {
            stock_uart("HV:DISK:FOUND:size="); stock_uart_hex(bio->Media->BlockSize);
            stock_uart(":last="); stock_uart_hex(bio->Media->LastBlock); stock_uart("\r\n");
            if (!outer_disk || bio->Media->LastBlock>outer_disk->Media->LastBlock) { outer_disk=bio; outer_disk_media=bio->Media->MediaId; }
        }
    }
}
#endif
static void stock_probe_pci(EFI_BOOT_SERVICES *bs)
{
    EFI_GUID guid=EFI_PCI_IO_PROTOCOL_GUID;
    UINTN count=0; EFI_HANDLE *handles=NULL;
    if (bs->LocateHandleBuffer(ByProtocol,&guid,NULL,&count,&handles)!=EFI_SUCCESS) { HV_LOG_DISK( stock_uart("HV:PCI:NOHANDLES\r\n"); ); return; }
    for (UINTN i=0;i<count;++i) {
        EFI_PCI_IO_PROTOCOL *io=NULL;
        if (bs->HandleProtocol(handles[i],&guid,(void **)&io)!=EFI_SUCCESS || !io) continue;
        UINT32 cc=0; UINT32 bars[2]={0,0};
        io->Pci.Read(io,EfiPciIoWidthUint32,0x08,1,&cc);
#if HV_DBG_DISK
        UINT32 ids[2]={0,0};
        io->Pci.Read(io,EfiPciIoWidthUint32,0x00,2,ids);
#endif
        if ((cc>>24)==1 && ((cc>>16)&0xff)==8 && ((cc>>8)&0xff)==2) {
            io->Pci.Read(io,EfiPciIoWidthUint32,0x10,2,bars);
            outer_nvme_bar=(UINT64)bars[0]&~0xfull;
            HV_LOG_DISK(
            stock_uart("HV:NVME:VID="); stock_uart_hex(ids[0]&0xffff);
            stock_uart(":DID="); stock_uart_hex((ids[0]>>16)&0xffff);
            stock_uart(":CC="); stock_uart_hex(cc);
            stock_uart(":B0="); stock_uart_hex(bars[0]);
            stock_uart(":B1="); stock_uart_hex(bars[1]);
            stock_uart("\r\n");
            );
        }
    }
}
#endif
EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    EFI_BOOT_SERVICES *bs = st->BootServices;
    int regs[4];
    __cpuid(regs, 0x40000000);
    /* No hardware bring-up on physical machines or other hypervisors. */
    if ((regs[1] != 0x7263694d || regs[2] != 0x666f736f || regs[3] != 0x76482074) &&
        (regs[1] != 0x61774d56 || regs[2] != 0x4d566572 || regs[3] != 0x65726177)) return EFI_UNSUPPORTED;
#if defined(HV_STOCK_UEFI)
    stock_config_line();
#endif
    EFI_STATUS watchdog = bs->SetWatchdogTimer(0, 0, 0, NULL);
#ifndef HV_STANDALONE_L2
    uart_init();
#endif
    if (!find_screen(bs, st->ConsoleOutHandle)) {
#if defined(HV_STOCK_UEFI)
        if (st->ConOut) st->ConOut->OutputString(st->ConOut, L"L1 STOCK UEFI STOP: NO DIRECT FRAMEBUFFER\r\n");
#elif defined(HV_STOCK_DRAM)
        if (st->ConOut) st->ConOut->OutputString(st->ConOut, L"L1 STOCK DRAM FAIL: NO DIRECT FRAMEBUFFER\r\n");
#elif defined(HV_W01)
        if (st->ConOut) st->ConOut->OutputString(st->ConOut, L"L1 W01 FAIL: NO DIRECT FRAMEBUFFER\r\n");
#elif defined(HV_STANDALONE_L2) && defined(HV_NPT_WRITE)
        if (st->ConOut) st->ConOut->OutputString(st->ConOut, L"L1 NPT WRITE FAIL: NO DIRECT FRAMEBUFFER\r\n");
#elif defined(HV_STANDALONE_L2) && defined(HV_CPUID_RESUME)
        if (st->ConOut) st->ConOut->OutputString(st->ConOut, L"L1 CPUID FAIL: NO DIRECT FRAMEBUFFER\r\n");
#elif defined(HV_STANDALONE_L2)
        if (st->ConOut) st->ConOut->OutputString(st->ConOut, L"L1 L2 FAIL: NO DIRECT FRAMEBUFFER\r\n");
#else
        if (st->ConOut) st->ConOut->OutputString(st->ConOut, L"L1 HANDOFF FAIL: NO DIRECT FRAMEBUFFER\r\n");
#endif
        fail("FRAMEBUFFER");
    }
    if (watchdog != EFI_SUCCESS) fail("WATCHDOG");
#ifdef HV_STOCK_DRAM
    if (!stock_reserve(bs->AllocatePages, TOTAL_PAGES, &owned_base, &stock_dram_base))
        fail("RESERVATION");
#else
    if (bs->AllocatePages(AllocateAnyPages, EfiLoaderData, TOTAL_PAGES, &owned_base) != EFI_SUCCESS ||
        !owned_base || (owned_base & (EFI_PAGE_SIZE - 1)) || owned_base > MAX_UINTN - TOTAL_PAGES * EFI_PAGE_SIZE)
        fail("RESERVATION");
#endif
#if defined(HV_W01) || defined(HV_STOCK_UEFI)
    /* The one conversion of the reservation's address into the control arena. */
    const char *media_error=w01_read_media(image,st,(StockArena *)(UINTN)owned_base);
    if (media_error) fail(media_error);
#if defined(HV_STANDALONE_L2) && defined(HV_STOCK_UEFI)
    HV_LOG_DISK( stock_find_outer_disk(bs,st); );
    stock_probe_pci(bs);
    stock_smp_reserve(bs,st); /* HOOK: processor roster + AP pages; no-op unless HV_STOCK_SMP */
#endif
#elif defined(HV_LINUX_ADMISSION)
    const char *media_error=linux_read_media(image,st,linux_stage((UINT8 *)(UINTN)owned_base));
    if (media_error) fail(media_error);
#endif
#if defined(HV_STOCK_UEFI) && HV_GUEST_RESET
    stock_machine_keep(st->RuntimeServices);
#endif
    L1PrepareIdt();
    /* Nothing below this point calls EFI except GetMemoryMap/ExitBootServices,
     * and the runtime services at the end of a run (stock_machine_end.h).
     * The fixed map buffer also survives a partially completed EFI shutdown. */
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        UINTN bytes = sizeof(map_storage), key, stride;
        UINT32 version;
        EFI_STATUS s = bs->GetMemoryMap(&bytes, (EFI_MEMORY_DESCRIPTOR *)map_storage, &key, &stride, &version);
        if (s != EFI_SUCCESS || !map_covers_reservation(bytes, stride, version)) fail("MEMORY MAP");
        s = bs->ExitBootServices(image, key);
        if (s == EFI_SUCCESS) L1Enter((UINTN)owned_base + TOTAL_PAGES * EFI_PAGE_SIZE);
        if (s != EFI_INVALID_PARAMETER) fail("EXIT SERVICES");
    }
    fail("STALE MAP KEY");
}
