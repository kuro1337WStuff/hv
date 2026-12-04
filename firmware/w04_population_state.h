/** @file w04_population_state.h Monitor-private state for one authenticated filled map retry, zeroed before boot. */
#ifndef HV_W04_POPULATION_STATE_H
#define HV_W04_POPULATION_STATE_H
#include "w04_population.h"
#include "w04_population_owner.h"
#include "w04_population_windows.h"
typedef struct {
    W04PopOwner owner; W04PopWindows win; W04PopBytes provenance;
    unsigned cross,cross_end,fetch_mask,walk_error,walk_va,head_pc,head_after;
    unsigned scalar_stores,copy_bytes,clear_bytes,formed,missing,bad,other,range_ok;
    unsigned store_pc,store_off,store_n,read_pc,read_width;
    unsigned failure,cursor_reads;
    unsigned long long head_cell,head_value,store_value,read_ea;
} W04Population;
#endif
