/** @file w02_clock.h Existing W02 synthetic clock. No wall clock, calibration, or host counter input. */
#ifndef HV_W02_CLOCK_H
#define HV_W02_CLOCK_H
/** Sample once, modulo 2^64. In 64-bit guest mode the two 32-bit results zero-extend into RDX:RAX. */
static inline unsigned long long w02_clock_read(unsigned long long *counter, unsigned long long *rdx)
{
    unsigned long long sample=(*counter+=1024ull);
    *rdx=sample>>32;
    return sample&0xffffffffull;
}
#endif
