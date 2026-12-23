/** @file One board clock for all vCPUs: a value handed out on any processor is
 * never below one handed out earlier on any processor.
 *
 * Source. In this header only stock_clock_read() reads it and only
 * stock_clock_available() asks whether it is there. Every other function sees
 * a 64-bit count in units of 100 ns, so another source changes those two and
 * no user of this header. The processor start and the disk wait do not use
 * this header yet and read the source themselves.
 *
 * What the source promises. Microsoft Hypervisor Top Level Functional
 * Specification 6.0b (TLFS), physical p. 144: "successive accesses to it
 * return strictly monotonically increasing (time) values as seen by any and
 * all virtual processors of a partition", at a constant rate. Under a
 * hypervisor that keeps this no reading lags. The floor and the lag count
 * below stay: they show a departure from it, and another source may promise
 * less.
 *
 * Rules of one sample (stock_clock_sample):
 *  - the epoch is one board value, taken once by stock_clock_start();
 *  - a processor's reading below its own previous one is the stop
 *    "REFERENCE CLOCK";
 *  - the value handed out is the larger of the reading and the floor, the
 *    largest value handed out so far; it becomes the floor;
 *  - a reading below the floor is a lag: it is counted and the largest one is
 *    kept. No lag stops the board: no bound of it has been measured;
 *  - a value more than UINT64_MAX / 100 ticks past the epoch is the stop
 *    "REFERENCE CLOCK", so the nanosecond conversion cannot wrap.
 *
 * Board time and the guest TSC are derived from the floor. A processor that
 * samples and then converts while it holds the board lock converts its own
 * sample.
 *
 * Ownership. StockBoardClock is board state: it is written and read inside
 * the board lock only (stock_board_lock.h), which also puts all samples into
 * one order. StockCpuClock belongs to one processor. stock_clock_read() and
 * stock_clock_available() touch neither and need no lock.
 */
#ifndef HV_STOCK_CLOCK_H
#define HV_STOCK_CLOCK_H
#include <stdint.h>
#include <intrin.h>

/** The board's side of the clock. All values are in 100 ns ticks except
 * `clamped`. Cold value: what stock_clock_start() writes. */
typedef struct {
    uint64_t epoch;   /* the source's count at board time zero */
    uint64_t floor;   /* largest value handed out, in the source's count */
    uint64_t clamped; /* samples whose reading was below the floor */
    uint64_t max_lag; /* largest `floor - reading` of those */
} StockBoardClock;

/** One processor's side. All zero is the cold value of a processor that has
 * not sampled; the one that starts the clock gets its first reading there. */
typedef struct {
    uint64_t last_raw; /* this processor's latest accepted reading of the source */
} StockCpuClock;

/** Is the source present? The hypervisor's CPUID range reaches leaf
 * 4000_0003h, its interface is "Hv#1", and leaf 4000_0003h EAX bit 1 grants
 * the partition the counter. Call, and require non-zero, before anything else
 * here touches the source. AMD APM vol. 3 (24594 Rev. 3.39) §E.3.14 only
 * reserves the functions 4000_0000h-4000_00FFh for the virtual machine
 * monitor; what these leaves hold is in the TLFS: physical pp. 15-16 (the leaf
 * range and leaf 4000_0001h), p. 17 (its value 31237648h is "Hv#1"; leaf
 * 4000_0003h EAX holds the partition privilege bits) and p. 42
 * (AccessPartitionReferenceCounter is bit 1 of them). */
static inline int stock_clock_available(void)
{
    int r[4]; __cpuid(r, 0x40000000);
    if ((uint32_t)r[0] < 0x40000003u) return 0;
    __cpuid(r, 0x40000001); if ((uint32_t)r[0] != 0x31237648u) return 0;
    __cpuid(r, 0x40000003); return (r[0] & 2) != 0;
}

/** The source's count as the calling processor reads it now, in 100 ns ticks.
 * The source is the partition reference counter of the hypervisor underneath,
 * a read-only MSR (TLFS physical p. 146). Raw: no floor is applied and no
 * board state changes.
 * For bounded waits and for stock_clock_sample(); what the guest can see as
 * time comes from a sample. Requires stock_clock_available(). */
static inline uint64_t stock_clock_read(void)
{
    return __readmsr(0x40000020);
}

/** Start the board's clock: one reading is the epoch, the floor and the
 * calling processor's last reading, so board time is zero on return. Call
 * once, on one processor, before the first sample of any.
 * @param board written completely.
 * @param cpu   the calling processor's record. */
static inline void stock_clock_start(StockBoardClock *board, StockCpuClock *cpu)
{
    const uint64_t raw = stock_clock_read();
    board->epoch = board->floor = cpu->last_raw = raw;
    board->clamped = board->max_lag = 0;
}

/** Take one sample on the calling processor, inside the board lock. The value
 * handed out is board->floor afterwards.
 * @param board the started clock.
 * @param cpu   the calling processor's record.
 * @return 0, or "REFERENCE CLOCK" (the rules in the file comment); then
 *         neither record has changed and the board must stop. */
static inline const char *stock_clock_sample(StockBoardClock *board, StockCpuClock *cpu)
{
    const uint64_t raw = stock_clock_read();
    const uint64_t value = raw > board->floor ? raw : board->floor;
    if (raw < cpu->last_raw || value - board->epoch > ~UINT64_C(0) / 100) return "REFERENCE CLOCK";
    cpu->last_raw = raw;
    if (value != raw) {
        ++board->clamped;
        if (value - raw > board->max_lag) board->max_lag = value - raw;
    }
    board->floor = value;
    return 0;
}

/** Board time in ns since the epoch, from the latest value handed out. The
 * signature is that of StockPeiPorts.elapsed_ns.
 * @param context the StockBoardClock. */
static inline uint64_t stock_clock_elapsed_ns(void *context)
{
    const StockBoardClock *board = context;
    return (board->floor - board->epoch) * 100;
}

/** Guest TSC before the vCPU's write bias: 25 ticks per 100 ns of board time,
 * from the latest value handed out. */
static inline uint64_t stock_clock_tsc_base(const StockBoardClock *board)
{
    return (board->floor - board->epoch) * 25;
}
#endif
