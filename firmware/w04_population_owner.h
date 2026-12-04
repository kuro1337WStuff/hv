/** @file w04_population_owner.h Source operands in the pinned native CoreGetMemoryMap.
 * RVAs and widths are static DxeCore evidence, not observations of an invocation. */
#ifndef HV_W04_POPULATION_OWNER_H
#define HV_W04_POPULATION_OWNER_H
#include "w04_boot_map.h"

enum { W04PopMmapHead=0x17450, W04PopGcdHead=0x17750, W04PopStats=0x17080,
       W04PopNodeLimit=256, W04PopMmapBytes=0x40, W04PopGcdBytes=0x50 };
/* One cursor is enough: 2edf (GCD count), 2f4f (mmap count), 2ffa (mmap
 * emit), 339c (GCD emit). A closed sentinel is never a descriptor. */
typedef struct {
    /* Initial count-pass order. Emission cannot enroll a different list. */
    unsigned nodes[2][W04PopNodeLimit],count[2];
    unsigned call,frame,ordinal,base,buffer,capacity;
    unsigned phase,head,link,visits;
} W04PopOwner;
/* The first traversal records each disjoint object once. On the second the
 * order and terminal length must still match, even for an empty list. */
static inline int w04_pop_visit(W04PopOwner *o,unsigned link)
{
    unsigned gcd=o->phase==1 || o->phase==4;
    if (!o->phase || o->phase>4 || o->visits>W04PopNodeLimit) return 0;
    if (link==o->head) return o->phase<=2 || o->visits==o->count[gcd];
    if (link<8 || (link&7) || o->visits==W04PopNodeLimit) return 0;
    if (o->phase<=2) {
        unsigned size=gcd?W04PopGcdBytes:W04PopMmapBytes;
        for (unsigned i=0;i<o->visits;++i)
            if (w04_map_overlap(link-8,size,o->nodes[gcd][i]-8,size)) return 0;
        o->nodes[gcd][o->visits]=link;
        o->count[gcd]=o->visits+1;
    } else if (o->visits>=o->count[gcd] || o->nodes[gcd][o->visits]!=link) return 0;
    ++o->visits;
    return 1;
}
/* Both lock helpers are reached by tail call; the sole saved return address
 * distinguishes the actual lock instance. Offsets are of the read fields. */
static inline unsigned w04_pop_lock_cell(unsigned depth,unsigned ret,unsigned offset)
{
    if (depth!=1 || (offset!=0 && offset!=8)) return 0;
    if (ret==(offset?0x3610u:0x2edfu)) return 0x176b0+offset;
    if (ret==(offset?0x360bu:0x2f4bu)) return 0x174b0+offset;
    return 0;
}
static inline unsigned w04_pop_head_phase(unsigned r)
{ return r==0x2edf?1:r==0x2f4f?2:r==0x2ffa?3:r==0x339c?4:0; }
static inline int w04_pop_gcd(unsigned phase) { return phase==1 || phase==4; }
static inline unsigned w04_pop_head_rva(unsigned phase)
{ return w04_pop_gcd(phase)?W04PopGcdHead:W04PopMmapHead; }
static inline int w04_pop_next_head(const W04PopOwner *o,unsigned phase)
{ return phase>=1 && phase<=4 && phase==o->phase+1 && (!o->phase || o->link==o->head); }
static inline int w04_pop_signed_node(unsigned phase,unsigned long long signature,unsigned long long backlink,unsigned prev)
{ return phase>=1 && phase<=4 && backlink==prev && signature==(w04_pop_gcd(phase)?0x6d646367u:0x70616d6du); }
/* Class is fixed by instruction, not by which address range happens to match.
 * Offsets are relative to LIST_ENTRY, entry RSP, RBP, or a 48-byte row. */
enum W04PopKind { W04PoDeny, W04PoLink, W04PoCell, W04PoStat, W04PoBuffer, W04PoFrame, W04PoHome,
                  W04PoHelper, W04PoArg, W04PoLock, W04PoCopy };
typedef struct { enum W04PopKind kind; int offset; unsigned width; } W04PopOperand;
static inline W04PopOperand w04_pop_operand(unsigned r)
{
#define W04_PO(k,o,n) return (W04PopOperand){W04Po##k,(o),(n)}
    switch (r) {
    case 0x2ef2: case 0x3006: case 0x33af: W04_PO(Link,-8,8);
    case 0x2f24: case 0x2f6f: case 0x3072: case 0x357d: W04_PO(Link,0,8);
    case 0x304e: W04_PO(Link,0x14,4);
    case 0x3014: case 0x302f: case 0x33ed: W04_PO(Link,0x18,8);
    case 0x3028: case 0x33be: W04_PO(Link,0x20,8);
    case 0x2f1a: case 0x33ce: W04_PO(Link,0x28,8);
    case 0x3046: W04_PO(Link,0x30,8);
    case 0x2f00: case 0x33dc: W04_PO(Link,0x30,4);
    case 0x33e3: W04_PO(Link,0x34,4);
    case 0x35f8: W04_PO(Cell,0x18768,8); /* native map key */
    case 0xa814: W04_PO(Cell,0x17820,8); /* current TPL */
    case 0xec16: W04_PO(Cell,0x201e0,8); /* pending events; dispatch not admitted */
    case 0xa7ba: W04_PO(Cell,0x19648,8); /* CPU protocol pointer value only */
    case 0xa7db: case 0xa7f6: W04_PO(Cell,0x201e8,8); /* interrupt enable nesting */
    case 0x1b37: W04_PO(Lock,0,8);
    case 0x1b61: W04_PO(Lock,8,8);
    case 0x30ab: W04_PO(Stat,0,8);
    case 0x30be: W04_PO(Stat,8,8);
    case 0x2fab: case 0x3096: W04_PO(Stat,0x18,8);
    case 0x2fa5: case 0x30a1: W04_PO(Stat,0x28,1);
    case 0x133f: W04_PO(Stat,0x29,1);
    case 0x12c2: case 0x12c4: case 0x2e55: case 0x2e59: case 0x312c: W04_PO(Buffer,0,4);
    case 0x12d6: case 0x12da: case 0x2e73: case 0x2e77: case 0x313c: W04_PO(Buffer,8,8);
    case 0x1306: W04_PO(Buffer,0x10,8);
    case 0x12d2: case 0x12de: case 0x130e: case 0x2e68: case 0x2e7e: case 0x3137: W04_PO(Buffer,0x18,8);
    case 0x12c8: case 0x12cc: case 0x1337: case 0x2e5d: case 0x2e62: case 0x359b: W04_PO(Buffer,0x20,8);
    case 0x145a5: case 0x145b6: W04_PO(Copy,0,0); /* caller selects source object */
    case 0x2ec0: W04_PO(Home,40,8); /* actual fifth argument pointer */
    case 0x2f29: case 0x2f30: case 0x35c8: W04_PO(Home,32,8);
    case 0x35f1: case 0x35ff: W04_PO(Home,24,8);
    case 0x2fd1: case 0x3068: case 0x31ee: case 0x327e: case 0x3313:
    case 0x3496: case 0x34f3: case 0x354d: W04_PO(Arg,0,8);
    case 0x35cc: W04_PO(Arg,3,8);
    case 0x2e48: W04_PO(Helper,-0x38,8); /* CompactMemoryMap local */
    case 0x1b4e: W04_PO(Helper,-8,8); /* acquired lock's saved RBX */
    case 0x308f: case 0x30b7: case 0x336a: W04_PO(Frame,-0xb8,8);
    case 0x30d3: case 0x3141: case 0x318b: case 0x3198: case 0x31f8: case 0x3216: case 0x3568: W04_PO(Frame,-0xa8,8);
    case 0x30f8: W04_PO(Frame,-0xf0,8);
    case 0x2e24: case 0x3119: case 0x35cf: case 0x3610: W04_PO(Frame,-0x98,8);
    case 0x315a: case 0x316c: case 0x3239: case 0x328f: case 0x32b7: case 0x3324: W04_PO(Frame,-0xb0,8);
    case 0x3175: case 0x3201: case 0x32cb: case 0x3364: case 0x3372: W04_PO(Frame,-0xbc,4);
    case 0x31ce: case 0x325e: W04_PO(Frame,-0xd0,8);
    case 0x3207: case 0x3268: W04_PO(Frame,-0xd8,8);
    case 0x3246: W04_PO(Frame,-0xe8,8);
    case 0x324d: W04_PO(Frame,-0xe0,8);
    case 0x3288: case 0x32c4: case 0x331d: W04_PO(Frame,-0xc8,8);
    case 0x33c8: case 0x3439: case 0x34cd: case 0x352a: W04_PO(Frame,-0x68,8);
    case 0x33d3: case 0x340c: case 0x3447: case 0x3475: case 0x34d6: case 0x3533: W04_PO(Frame,-0x60,8);
    case 0x33d9: case 0x33fb: case 0x3458: case 0x34a0: case 0x34fd: W04_PO(Frame,-0x58,4);
    case 0x33e8: W04_PO(Frame,-0x54,4);
    case 0x3417: case 0x342d: case 0x34a6: case 0x34c1: case 0x3503: case 0x351e: W04_PO(Frame,-0x78,8);
    case 0x3426: case 0x34ba: case 0x3517: W04_PO(Frame,-0x70,8);
    default: W04_PO(Deny,0,0);
    }
#undef W04_PO
}
static inline int w04_pop_row(unsigned long long ea,unsigned long long n,unsigned long long base,unsigned len,unsigned off)
{ return w04_map_span(ea,n,base,len) && (ea-base)%0x30==off; }
static inline unsigned w04_pop_list_phase(unsigned r)
{ return r<=0x2f24?1:r==0x2f6f?2:r<=0x3072?3:4; }
static inline int w04_pop_link_field(const W04PopOwner *o,unsigned r,unsigned long long ea,unsigned long long n)
{
    W04PopOperand k=w04_pop_operand(r);
    return k.kind==W04PoLink && o->phase==w04_pop_list_phase(r) && o->link!=o->head && o->link>=8 &&
        n==k.width && ea==(unsigned long long)o->link+k.offset;
}
/* 3578 copies the full GCD entry, starting at signature (link-8), onto the
 * checked main frame. REP single-stepping can present any remaining suffix. */
static inline int w04_pop_copy(const W04PopOwner *o,unsigned ret,unsigned r,unsigned long long ea,unsigned long long n)
{
    if ((r!=0x145a5 && r!=0x145b6) || !n || (r==0x145a5 && (n&7))) return 0;
    if (ret==0x357d) return r==0x145a5 && o->phase==4 && o->link!=o->head && o->link>=8 &&
        w04_map_span(ea,n,o->link-8,W04PopGcdBytes) && ea+n==(unsigned long long)o->link-8+W04PopGcdBytes;
    if (o->link!=o->head || (o->phase!=3 && !(o->phase==4 && ret==0x2e48)) ||
        (ret!=0x2e48 && ret!=0x31e4 && ret!=0x3274 && ret!=0x3309) ||
        !w04_map_span(ea,n,o->buffer,o->capacity)) return 0;
    /* Compact copies a single 48-byte row forward; the three insertions
     * shift by one row. A forward (non-overlapping) shift is at most a row.
     * For the overlapping STD/REP MOVSB, the remaining low end stays fixed. */
    if (r==0x145a5) return n<=0x30 && (ea+n-o->buffer)%0x30==0;
    return ret!=0x2e48 && (ea-o->buffer)%0x30==0;
}
#endif
