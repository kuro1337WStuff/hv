/** @file Pure validation rules for the bounded first DXE image admission.
 * No guest execution, NPT edit or hardware access. The caller supplies the
 * stopped BSP observation and the current owned-table state. */
#ifndef HV_STOCK_DXE_STATE_H
#define HV_STOCK_DXE_STATE_H
#ifdef HV_DXE_STATE_HOST_TYPES
#include <stdint.h>
#include <stddef.h>
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
typedef int BOOLEAN;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
#endif

enum StockDxeState {
    StockDxeRefused = 0,
    StockDxeAdmitted = 1,
    StockDxeWriteDeferred = 2
};

typedef struct {
    UINT64 base;
    UINT64 size;
    UINT64 entry_rva;
    UINT64 text_rva;
    UINT64 text_size;
    UINT64 return_base;
    UINT64 return_limit;
    UINT64 hob_end;
    UINT64 fixed_hob_end;
} StockDxeManifest;

static inline BOOLEAN stock_dxe_manifest_ok(const StockDxeManifest *m)
{
    if (!m || !m->size || (m->base&0xfff) || (m->size&0xfff) ||
        m->entry_rva>=m->size || !m->text_size ||
        m->base>UINT64_MAX-m->size || m->text_rva>=m->size ||
        m->text_size>m->size-m->text_rva) return FALSE;
    if (m->hob_end!=m->fixed_hob_end) return FALSE;
    return m->return_limit>m->return_base;
}

static inline enum StockDxeState stock_dxe_state(
    const StockDxeManifest *m, UINT64 rip, UINT64 ret, UINT64 fault,
    BOOLEAN is_write, BOOLEAN npt_owned, BOOLEAN write_deferred)
{
    if (!stock_dxe_manifest_ok(m) || !npt_owned) return StockDxeRefused;
    if (ret<m->return_base || ret>=m->return_limit) return StockDxeRefused;
    if (is_write) {
        if (write_deferred) return StockDxeRefused;
        if (fault<m->base || fault>=m->base+m->size) return StockDxeRefused;
        return StockDxeWriteDeferred;
    }
    if (rip!=m->base+m->entry_rva || fault!=m->base+m->entry_rva) return StockDxeRefused;
    return StockDxeAdmitted;
}

static inline BOOLEAN stock_dxe_page_rights(
    const StockDxeManifest *m, UINT64 gpa, BOOLEAN *executable)
{
    if (!stock_dxe_manifest_ok(m) || !executable ||
        gpa<m->base || gpa>=m->base+m->size) return FALSE;
    *executable=(gpa>=m->base+m->text_rva &&
                 gpa<m->base+m->text_rva+m->text_size);
    return TRUE;
}

#endif
