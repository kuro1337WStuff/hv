/** @file The CR4 bits of the stock virtual CPU (AMD APM vol. 2, 24593
 * Rev. 3.46, §3.1.3, physical pp. 509-513): TSD, DE, PSE, PAE, MCE, PGE,
 * PCE, OSFXSR, OSXMMEXCPT. The MOV CR4 handler stores no other bit, and the
 * entry gates and the guest-memory walks accept no other. Constant only. */
#ifndef HV_STOCK_CR4_H
#define HV_STOCK_CR4_H
#define STOCK_CPU_CR4 0x7fcu
#endif
