/** @file
 * What the parts of inventory.exe share. The program and the format of its output are described in inventory.c.
 */
#ifndef HV_INVENTORY_H
#define HV_INVENTORY_H

#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>

/** The registers inv_run() loads and stores. inventory.asm uses these offsets. */
typedef struct {
    UINT64 rax, rbx, rcx, rdx, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15;
    UINT64 rsp; /**< out: the stack pointer to resume with at inv_run_back */
} InvRegs;

void inv_run(const void *code, InvRegs *r);
extern const BYTE inv_run_back[];

/** One value of one processor in one pass, as text. The longest is that of eight traps and an exception: nothing is cut. */
typedef struct {
    char text[400];
} InvText;

/** Room for any text of inv_utf8(). */
enum { InvUtf8Room = 1152 };

/** Number of logical processors in all groups. */
extern unsigned inv_cpus;

/** Binds the calling thread to processor @p cpu, counted through all groups. Ends the program if it does not run there
 * afterwards: values of the wrong processor would look like facts. */
void inv_pin(unsigned cpu);

/** Writes one line: class, key, value. Spaces and '=' in the key and control characters in the value are replaced.
 * @param kind "fact", "cpu", "vary", "time" or "meta", see inventory.c. */
void inv_line(const char *kind, const char *key, const char *format, ...);

/** Writes the bytes as one hexadecimal value. More than @p most bytes become their length and SHA-256. */
void inv_bytes(const char *key, const void *data, size_t size, size_t most);

/** Writes the values of all processors as one line. @p v holds @p passes rows of inv_cpus values. The line is
 * "fact" if all are equal, "cpu" if they differ by processor only, "vary" if one processor gave two values. */
void inv_emit(const char *key, const InvText *v, unsigned passes);

/** UTF-8 of @p wide in one of a few static buffers. Of a text longer than 340 units the first 340 are followed by
 * `:cut:<units>:sha256:<of the whole>`. */
const char *inv_utf8(const wchar_t *wide);

/** calloc() that ends the program when there is no memory. */
void *inv_zalloc(size_t count, size_t size);

/** Says on stderr what is asked now: the last such line names the probe if the machine stops in it. */
void inv_at(const char *what);

void inv_cpu_facts(void);
/** Puts at most 16 bytes of machine code and a RET into an executable page. @return their address, valid until 127
 * later calls have been made. Not safe for several threads. */
const void *inv_code(const BYTE *bytes, unsigned size);
/** Runs code of inv_code() with the registers @p r. @return the exception it raised as Windows numbers it, or 0. */
DWORD inv_try(const void *code, InvRegs *r);
/** @param serial ask WMI for the serial ports too: its provider opens each of them. */
void inv_windows_facts(int serial);
/** Asks the serial port @p name for its state. Opening a port can move its modem lines, so this is only done on request. */
void inv_com_facts(const wchar_t *name);
void inv_times(void);

#endif
