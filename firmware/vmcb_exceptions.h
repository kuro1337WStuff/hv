/** @file Exception intercept word of a VMCB (offset 008h, one bit per vector).
 *
 * Bits 2 and 9 are not implemented: "The effect of setting this bit is
 * undefined" (AMD APM vol. 2, 24593 Rev. 3.46, 15.12.3, physical p. 1004, and
 * 15.12.10, physical p. 1005). No VMCB of this project sets them. Vector 2 is
 * the NMI, which has an intercept of its own (15.13.2, physical p. 1006:
 * offset 00Ch bit 1). Constants only, no dependency. */
#ifndef HV_VMCB_EXCEPTIONS_H
#define HV_VMCB_EXCEPTIONS_H
#define VMCB_EXCEPTIONS_UNDEFINED ((1u<<2)|(1u<<9))
/** Every exception intercept that exists. */
#define VMCB_EXCEPTIONS_ALL (0xffffffffu&~VMCB_EXCEPTIONS_UNDEFINED)
#endif
