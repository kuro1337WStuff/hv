/** @file w02_walk.h One four-level W02 guest walk step. Neither an address translator nor a host pointer API. */
#ifndef HV_W02_WALK_H
#define HV_W02_WALK_H
enum W02Walk { W02WalkTable, W02WalkIdentity, W02WalkAbsent, W02WalkPermission, W02WalkFormat, W02WalkAlias };
/** Only an identity leaf can succeed. Bit 12 in a large leaf is PAT, not part of the frame address. */
static inline enum W02Walk w02_walk_entry(unsigned long long p,unsigned level,unsigned long long va,
    int write_protected_access,int execute,int nxe,unsigned long long *table)
{
    if (!(p&1)) return W02WalkAbsent;
    if ((write_protected_access && !(p&2)) || (execute && (p>>63))) return W02WalkPermission;
    if ((p&0x7ff0000000000000ull) || ((p>>63) && !nxe)) return W02WalkFormat;
    *table=p&0xffffffffff000ull;
    if (level && !(p&128)) return W02WalkTable;
    if (level==3) return W02WalkFormat;
    unsigned long long mask=(1ull<<(12+9*level))-1;
    if (level && (*table&mask&~0x1000ull)) return W02WalkFormat;
    return (*table&~mask)==(va&~mask)?W02WalkIdentity:W02WalkAlias;
}
#endif
