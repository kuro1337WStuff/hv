/** @file How a program that is read from the screen prints: the text mode with the most characters, a stop wherever
 * the screen is full, and each line to the serial port as well. For the look program (ip_look.c) and aq-look
 * (ip_net_echo.c with HV_IP_NET = 4).
 *
 * The program has in front of the #include:
 *   SCREEN_HEAD                      what its lines begin with, a string;
 *   system_table, bs                 the firmware's, set before the first call;
 *   IpLog port                       the serial port; ports 0, as before it is opened: screen only;
 *   IpLookLine line, brief           the line that is being built, and the screen's in place of a long one;
 *   IpLookPage page                  what is on the screen; the program begins its groups itself.
 * Every function is static, and one that a program does not call has to be named there.
 *
 * "p." is a physical page of UEFI 2.11. */
#ifndef HV_IP_LOOK_SCREEN_H
#define HV_IP_LOOK_SCREEN_H
#include "ip_firmware.h" /* wait_for_key */
#include "ip_log.h"
#include "ip_look.h"
#include "ip_look_page.h"

static void screen(const char *text)
{
    static CHAR16 wide[IpLookLineMost + 3];
    unsigned n = 0;
    if (!system_table->ConOut) return;
    for (; text[n]; ++n) wide[n] = (CHAR16)(uint8_t)text[n];
    wide[n] = 0;
    system_table->ConOut->OutputString(system_table->ConOut, wide);
}
enum { LookModes = 64 /**< text modes that are asked for */ };
static INT32 mode_before = -1; /* the console's text mode at the start; -1: it was in none (p. 497) */
/** Take the text mode with the most characters; one that cannot be set is passed over, and if none
 * can, the present one stays. SetMode() clears the screen (p. 503). */
static void console_open(void)
{
    static uint32_t size[LookModes];
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = system_table->ConOut;
    UINTN columns = 0, rows = 0;
    ip_look_page_size(&page, 0, 0);
    if (!out) return;
    mode_before = out->Mode->Mode;
    const INT32 count = out->Mode->MaxMode < LookModes ? out->Mode->MaxMode : LookModes;
    for (INT32 i = 0; i < count; ++i)
        if (out->QueryMode(out, (UINTN)i, &columns, &rows) == EFI_SUCCESS && columns <= 0xffff && rows <= 0xffff)
            size[i] = (uint32_t)(columns * rows);
    INT32 best;
    while ((best = ip_look_page_largest(size, count, mode_before)) != mode_before) {
        if (out->SetMode(out, (UINTN)best) == EFI_SUCCESS) break;
        size[best] = 0;
    }
    if (out->Mode->Mode >= 0 && out->QueryMode(out, (UINTN)out->Mode->Mode, &columns, &rows) == EFI_SUCCESS)
        ip_look_page_size(&page, columns, rows);
}
/** Set the old text mode again, where there was one. */
static void console_back(void)
{
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = system_table->ConOut;
    if (out && mode_before >= 0 && out->Mode->Mode != mode_before) (void)out->SetMode(out, (UINTN)mode_before);
}
/** The watchdog that the boot manager armed for 5 minutes (UEFI 2.11 p. 289), armed
 * again from here; the codes up to FFFFh are the firmware's own. */
static void watchdog(void) { (void)bs->SetWatchdogTimer(300, 0x10000, 0, 0); }
/** Stop until the screen has been read, whatever takes the log: a port sends with nobody on its
 * wire. The question has no LF, which would take one row more. */
static void pause(const char *question)
{
    screen(question);
    watchdog();
    wait_for_key(system_table);
    screen("\r\n");
}
/** Every line comes to the screen through here. @param length without CR and LF. */
static void show(const char *t, uint32_t length)
{
    static char shorter[IpLookLineMost + 3];
    length = ip_look_page_short(t, length, shorter);
    if (ip_look_page_full(&page, length)) {
        static IpLookLine head;
        pause("Screen full. A key, or 20 seconds, for more of this group.");
        ip_look_page_stop(&page);
        const uint8_t part = page.part > 0xff ? 0xff : (uint8_t)page.part;
        ip_look_text(&head, SCREEN_HEAD "PART=");
        ip_look_bytes(&head, &part, 1);
        ip_look_page_line(&page, head.used);
        screen(ip_look_end(&head));
    }
    ip_look_page_line(&page, length);
    screen(shorter);
}
static void text(const char *s) { ip_look_text(&line, s); }
static void field(const char *name, uint64_t value) { ip_look_field(&line, name, value); }
/** A name and a small number, two hexadecimal digits. */
static void small(const char *name, uint32_t value)
{
    const uint8_t byte = value > 0xff ? 0xff : (uint8_t)value;
    text(name);
    ip_look_bytes(&line, &byte, 1);
}
static void end(void)
{
    const uint32_t length = line.used;
    const char *t = ip_look_end(&line);
    show(t, length);
    ip_log_text(&port, t);
}
/** End the line, which goes to the serial port only; the screen gets `brief`. */
static void end_brief(void)
{
    const uint32_t length = brief.used;
    show(ip_look_end(&brief), length);
    ip_log_text(&port, ip_look_end(&line));
}
/** A whole line: a head and a name. */
static void said(const char *head, const char *name)
{
    text(head);
    text(name ? name : "OK");
    end();
}
#endif
