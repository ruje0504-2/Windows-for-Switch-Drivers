/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef T214_PMC_H
#define T214_PMC_H

/* The prepared page begins at RTC (0x7000e000), PMC at 0x7000e400. */
#define T214_PMC_REG(o) (0x400u + (o))
#define T214_PMC_NO_IOPOWER  T214_PMC_REG(0x44u)
#define T214_PMC_PWR_DET_VAL T214_PMC_REG(0xe4u)

/* Translate a regular register number only. Secure scratch, bank holes
 * and power registers are not part of this numbering. */
#define T214_PMC_SCRATCH_REG(n) T214_PMC_REG( \
    (n) <= 23 ? 0x50u + 4u * (n) : \
    (n) <= 42 ? 0xfcu + 4u * ((n) - 24u) : \
    (n) <= 55 ? 0x22cu + 4u * ((n) - 43u) : \
                0x600u + 4u * ((n) - 56u))

#ifdef NV_T214_DUMP_STAGE_SCRATCH
#if NV_T214_DUMP_STAGE_SCRATCH < 0 || NV_T214_DUMP_STAGE_SCRATCH > 299
#error "Invalid Tegra210 PMC_SCRATCH register number"
#endif
/* Fence the low BootROM/RCM, ODM, warmboot/LP0 and bootloader handoff
 * registers (including 0, 1, 20, 188, 190 and 191), and the high firmware
 * bank from SCRATCH200. These are conservative exclusions. A remaining
 * number still needs a matching assignment from the board boot chain. */
#if NV_T214_DUMP_STAGE_SCRATCH < 192 || NV_T214_DUMP_STAGE_SCRATCH >= 200
#error "PMC_SCRATCH number reserved for boot firmware"
#endif
#if !defined(NV_T214_BOARD_DUMP_SCRATCH) || NV_T214_BOARD_DUMP_SCRATCH != NV_T214_DUMP_STAGE_SCRATCH
#error "PMC_SCRATCH must match the dump mailbox assigned in the board profile"
#endif
#define T214_SCRATCH_OFFSET T214_PMC_SCRATCH_REG(NV_T214_DUMP_STAGE_SCRATCH)
C_ASSERT(T214_SCRATCH_OFFSET >= 0x450 && T214_SCRATCH_OFFSET + 4 <= 0x1000);
#endif
#endif
