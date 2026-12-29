/** @file Host test that executes ip_q_rdmsr, ip_q_wrmsr, ip_q_xgetbv and the gate of #GP of firmware/ip_ask_cpu.asm.
 *
 * A program may not execute RDMSR, WRMSR and MOV from CR2. The handler here stands in for the processor: it carries them
 * out on made values, or delivers a #GP to the gate with a frame as the processor pushes it (24593 Rev. 3.46, physical
 * pp. 746-748). The gate's IRET returns to this same program. It shows that all 64 bits of RDMSR and WRMSR arrive, that a
 * fault leaves the value alone and gives vector, error code and CR2, and that the next question begins without the last
 * one's answer. XGETBV is executed by the PC itself, so a loss of bits 63:32 shows only where XCR0 has one of them set;
 * only bit 62, LWP, can be (p. 820). It says nothing about ip_q_run, the other gates and the other instructions.
 *
 * ml64 /nologo /c /Fobuild\ip_ask_cpu_gates.obj firmware\ip_ask_cpu.asm
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_ask_cpu_asm_test.c /link build\ip_ask_cpu_gates.obj */
#include <windows.h>
#include <intrin.h>
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern volatile uint32_t ip_q_vector, ip_q_error;
extern volatile uint64_t ip_q_cr2;
extern const uint8_t ip_q_gates[];
uint32_t ip_q_rdmsr(uint32_t msr, uint64_t *value), ip_q_wrmsr(uint32_t msr, uint64_t value);
uint32_t ip_q_xgetbv(uint32_t index, uint64_t *value);
void ip_q_questions(void *world) { (void)world; }

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

enum { Error = 0x1230 };
#define CR2 UINT64_C(0xfedcba9876543210)
static struct { int refuse; uint32_t msr; uint64_t value; unsigned msrs, cr2s; } hw;
/** The gate's stack. Windows puts its own frame there too when the gate reads CR2. */
static __declspec(align(16)) uint64_t stack[0x4000];

static LONG CALLBACK processor(EXCEPTION_POINTERS *e)
{
    CONTEXT *c = e->ContextRecord;
    const uint8_t *at = (const uint8_t *)c->Rip;
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_PRIV_INSTRUCTION || at[0] != 0x0f) return EXCEPTION_CONTINUE_SEARCH;
    if (at[1] == 0x20 && at[2] == 0xd0) { /* mov rax, cr2 */
        ++hw.cr2s;
        c->Rax = CR2;
        c->Rip += 3;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (at[1] != 0x32 && at[1] != 0x30) return EXCEPTION_CONTINUE_SEARCH;
    ++hw.msrs;
    hw.msr = (uint32_t)c->Rcx;
    if (hw.refuse) {
        uint64_t *frame = stack + sizeof stack / sizeof *stack - 6;
        frame[0] = Error; frame[1] = c->Rip; frame[2] = c->SegCs; frame[3] = c->EFlags; frame[4] = c->Rsp; frame[5] = c->SegSs;
        c->Rsp = (uint64_t)frame;
        c->Rip = (uint64_t)(ip_q_gates + 16 * 13);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (at[1] == 0x32) { c->Rax = (uint32_t)hw.value; c->Rdx = hw.value >> 32; }
    else hw.value = c->Rdx << 32 | (uint32_t)c->Rax;
    c->Rip += 2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

int main(void)
{
    uint64_t out = 1;
    AddVectoredExceptionHandler(1, processor);
    hw.value = UINT64_C(0x8877665544332211);
    CHECK(!ip_q_rdmsr(0xc0000082, &out) && out == UINT64_C(0x8877665544332211) && hw.msr == 0xc0000082);
    CHECK(!ip_q_wrmsr(0xc0000102, UINT64_C(0xf1e2d3c4b5a69788)) && hw.value == UINT64_C(0xf1e2d3c4b5a69788) && hw.msr == 0xc0000102);
    CHECK(hw.msrs == 2 && !hw.cr2s);
    hw.refuse = 1;
    out = 5;
    CHECK(ip_q_rdmsr(0x40000000, &out) == 13 && out == 5 && hw.msr == 0x40000000);
    CHECK(ip_q_vector == 13 && ip_q_error == Error && ip_q_cr2 == CR2 && hw.cr2s == 1);
    CHECK(ip_q_wrmsr(0x174, 7) == 13 && hw.msr == 0x174 && hw.value == UINT64_C(0xf1e2d3c4b5a69788) && hw.cr2s == 2);
    hw.refuse = 0;
    CHECK(!ip_q_rdmsr(0x10, &out) && out == UINT64_C(0xf1e2d3c4b5a69788));
    out = 0;
    CHECK(!ip_q_xgetbv(0, &out) && out == _xgetbv(0) && (out & 1));
    if (failures) printf("%d failure(s)\n", failures);
    else puts("OK: ip_ask_cpu.asm, RDMSR, WRMSR, XGETBV and the gate of #GP");
    return failures != 0;
}
