/** Host-only tests for bounded first DXE image admission state rules.
 * cl /nologo /std:c11 /W4 /WX /O2 lab\tests\stock_dxe_state_test.c */
#include <stdio.h>
#define HV_DXE_STATE_HOST_TYPES 1
#include "../../firmware/stock_dxe_state.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static int one(void)
{
    StockDxeManifest m = {
        .base=0x7f5f5000ull, .size=0xc000ull, .entry_rva=0x780dull,
        .text_rva=0x1000ull, .text_size=0x9000ull,
        .return_base=0x7fc1e000ull, .return_limit=0x7fc1e000ull+0x10000ull,
        .hob_end=0x7bfd7540ull, .fixed_hob_end=0x7bfd7540ull
    };
    BOOLEAN ex=TRUE;
    CHECK(stock_dxe_manifest_ok(&m));
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva, 0x7fc1e560ull,
        m.base+m.entry_rva, FALSE, TRUE, FALSE)==StockDxeAdmitted);
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva, 0x7fc1e560ull,
        0x7f5fc000ull, TRUE, TRUE, FALSE)==StockDxeWriteDeferred);
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva, 0x7fc1e560ull,
        m.base+m.entry_rva, FALSE, TRUE, TRUE)==StockDxeAdmitted);
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva+1, 0x7fc1e560ull,
        m.base+m.entry_rva+1, FALSE, TRUE, FALSE)==StockDxeRefused);
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva, 0x7f000000ull,
        m.base+m.entry_rva, FALSE, TRUE, FALSE)==StockDxeRefused);
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva, 0x7fc1e560ull,
        m.base+m.entry_rva, FALSE, FALSE, FALSE)==StockDxeRefused);
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva, 0x7fc1e560ull,
        m.base+m.entry_rva, TRUE, TRUE, TRUE)==StockDxeRefused);
    CHECK(stock_dxe_page_rights(&m, m.base+0x1000, &ex) && ex);
    CHECK(stock_dxe_page_rights(&m, m.base+0xa000, &ex) && !ex);
    CHECK(!stock_dxe_page_rights(&m, m.base+m.size, &ex));
    m.hob_end++;
    CHECK(stock_dxe_state(&m, m.base+m.entry_rva, 0x7fc1e560ull,
        m.base+m.entry_rva, FALSE, TRUE, FALSE)==StockDxeRefused);
    return 0;
}
int main(void) { return one(); }
