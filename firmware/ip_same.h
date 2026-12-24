/** @file What the processor shows to whoever runs on it: CPUID, some MSRs, its registers. The
 * loader (ip_loader.c) looks before the entry and behind it, and stops if they differ. A value
 * that moves by itself would be such a stop, with the machine already taken, so the loader and
 * the look program (ip_look.c) first look twice without a hypervisor.
 *
 * The includer defines ASK_HEAD, ASK_TEXT, ASK_FIELD and ASK_END, as for ip_ask.h.
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_SAME_H
#define HV_IP_SAME_H
#include <intrin.h>
#include "ip_firmware.h"

typedef enum { LookCpuid, LookMsr, LookFault, LookRegister, LookKinds } LookKind;
static const char *const look_name[LookKinds] = {"CPUID", "MSR", "MSR FAULT", "REGISTER"};
enum { LookMost = 640 };
typedef struct {
    uint64_t value[LookMost];
    uint32_t id[LookMost];
    uint8_t kind[LookMost], part[LookMost];
    uint32_t count, of[LookKinds];
} Look;
static Look look_before, look_after;

static void look_add(Look *l, LookKind kind, uint32_t id, unsigned part, uint64_t value)
{
    ++l->of[kind];
    if (l->count == LookMost) return;
    l->value[l->count] = value;
    l->id[l->count] = id;
    l->kind[l->count] = (uint8_t)kind;
    l->part[l->count++] = (uint8_t)part;
}
static void look_leaves(Look *l, uint32_t first, uint32_t most, unsigned subleaves)
{
    int r[4];
    __cpuid(r, (int)first);
    uint32_t last = (uint32_t)r[0];
    if (last < first || last > first + most) last = last < first ? first : first + most;
    for (uint32_t leaf = first; leaf <= last; ++leaf)
        for (unsigned sub = 0; sub < subleaves; ++sub) {
            __cpuidex(r, (int)leaf, (int)sub);
            look_add(l, LookCpuid, leaf, 2 * sub, (uint64_t)(uint32_t)r[1] << 32 | (uint32_t)r[0]);
            look_add(l, LookCpuid, leaf, 2 * sub + 1, (uint64_t)(uint32_t)r[3] << 32 | (uint32_t)r[2]);
        }
}
/** A sum of bytes that moves with each of them and with their order (FNV-1a). */
static uint64_t look_sum(uint64_t at, uint32_t bytes)
{
    uint64_t sum = UINT64_C(0xcbf29ce484222325);
    for (uint32_t i = 0; i < bytes; ++i) sum = (sum ^ ((const volatile uint8_t *)at)[i]) * UINT64_C(0x100000001b3);
    return sum;
}
/** Record what this processor shows, in place of an older record.
 * @param before no hypervisor runs. VM_CR is the one register that is meant to change: SVM reads
 *               as switched off behind the entry (pp. 1070-1071), and is recorded so here.
 * @return NULL, or a name of probe_begin(); nothing was recorded then. */
static const char *look_at(Look *l, int before)
{
    static const struct { uint32_t first, last; } msr[] = {
        {0x1b, 0x1b}, {0x3b, 0x3b}, {0x48, 0x48}, {0x8b, 0x8b}, {0xfe, 0xfe}, {0x174, 0x176}, {0x1d9, 0x1d9}, {0x200, 0x23f},
        {0x250, 0x250}, {0x258, 0x259}, {0x268, 0x26f}, {0x277, 0x277}, {0x2ff, 0x2ff}, {0x830, 0x830}, {0xc0000080u, 0xc0000084u},
        {0xc0000100u, 0xc0000104u}, {0xc0010010u, 0xc0010010u}, {0xc0010015u, 0xc001001au}, {0xc001001du, 0xc001001du},
        {0xc0010064u, 0xc0010064u}, {0xc0010112u, 0xc0010114u}, {0xc0010117u, 0xc0010118u}, {0xc0010130u, 0xc0010130u}};
    uint16_t selector[8];
    uint8_t gdtr[16];
    Probe probe;
    const char *why = probe_begin(&probe);
    if (why) return why;
    const uint8_t *idtr = probe.firmware; /* the loaded one is the probe's */
    l->count = 0;
    for (unsigned i = 0; i < LookKinds; ++i) l->of[i] = 0;
    look_leaves(l, 0, 0x1f, 2);
    look_leaves(l, 0x80000000u, 0x3f, 1);
    for (unsigned r = 0; r < sizeof msr / sizeof msr[0]; ++r)
        for (uint32_t n = msr[r].first; n <= msr[r].last; ++n) {
            uint64_t value = 0;
            const int faulted = ip_msr_read(n, &value);
            if (n == 0xc0010114u && before && !faulted) value = (value & 7) | 0x18;
            look_add(l, faulted ? LookFault : LookMsr, n, 0, faulted ? 0 : value);
        }
    _sgdt(gdtr);
    ip_selectors(selector);
    look_add(l, LookRegister, 0, 0, __readcr0());
    look_add(l, LookRegister, 3, 0, __readcr3());
    look_add(l, LookRegister, 4, 0, __readcr4());
    look_add(l, LookRegister, 8, 0, __readcr8());
    look_add(l, LookRegister, 0xd6, 0, __readdr(6));
    look_add(l, LookRegister, 0xd7, 0, __readdr(7));
    look_add(l, LookRegister, 0x60, 0, ip_le64(gdtr + 2));
    look_add(l, LookRegister, 0x61, 0, ip_le16(gdtr));
    look_add(l, LookRegister, 0x62, 0, ip_le64(idtr + 2));
    look_add(l, LookRegister, 0x63, 0, ip_le16(idtr));
    look_add(l, LookRegister, 0x64, 0, look_sum(ip_le64(gdtr + 2), ip_le16(gdtr) + 1u));
    look_add(l, LookRegister, 0x65, 0, look_sum(ip_le64(idtr + 2), ip_le16(idtr) + 1u));
    for (unsigned i = 0; i < 8; ++i) look_add(l, LookRegister, 0x70 + i, 0, selector[i]);
    probe_end(&probe);
    return 0;
}
/** Hold `look_after` against `look_before`.
 * @param name what a difference is called.
 * @return NULL; `name` behind the lines of the first eight differences. */
static const char *look_compare(const char *name)
{
    const Look *a = &look_before, *b = &look_after;
    const char *why = a->count != b->count || a->count == LookMost ? name : 0;
    unsigned shown = 0;
    for (uint32_t i = 0; i < a->count && i < b->count && shown < 8; ++i) {
        if (a->value[i] == b->value[i] && a->id[i] == b->id[i] && a->kind[i] == b->kind[i]) continue;
        ASK_TEXT(ASK_HEAD "DIFFERS:WHAT="); ASK_TEXT(look_name[a->kind[i]]);
        ASK_FIELD(":ID=", a->id[i]); ASK_FIELD(":PART=", a->part[i]);
        ASK_FIELD(":BEFORE=", a->value[i]); ASK_TEXT(":AFTER:WHAT="); ASK_TEXT(look_name[b->kind[i]]);
        ASK_FIELD(":VALUE=", b->value[i]); ASK_END();
        why = name;
        ++shown;
    }
    return why;
}
/** The second look without a hypervisor, some time after the first one of look_at().
 * @return NULL; a name of probe_begin(); "VALUE MOVES BY ITSELF". */
static const char *look_steady(void)
{
    const char *why = look_at(&look_after, 1);
    if (why) return why;
#if HV_IP_REFUSE == 4
    ++look_after.value[0];
#endif
    return look_compare("VALUE MOVES BY ITSELF");
}
#endif
