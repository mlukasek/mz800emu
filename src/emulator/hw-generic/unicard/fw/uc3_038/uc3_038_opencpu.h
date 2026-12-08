/*
 * uc3_038_opencpu.h - OpenCPU of the Unicard mk3b fw 0.38 (CDh): the ARM code from the MZ runs in a Cortex-M4
 * interpreter (armcm4.c), along the emulated time.
 *
 * Copyright (C) 2026 Martin Lukasek
 * GPL-3.0-or-later, see LICENSE.
 *
 * The memory commands (CAh address, CBh byte, CCh and CEh read) and SRAM3 stay in uc3_038_repo.c; this part runs
 * what CDh calls. See uc3_038_opencpu.c.
 */

#ifndef UC3_038_OPENCPU_H
#define UC3_038_OPENCPU_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/** @brief SRAM3 of the card (opencpu.c OPENCPU_BASE): the code from the MZ. */
#define UC3_038_OPENCPU_SRAM3       0x20020000u
/** @brief Its size. */
#define UC3_038_OPENCPU_SRAM3_SIZE  0x10000u

    /** @brief SRAM3 of the module (the buffer of uc3_038_repo.c, UC3_038_OPENCPU_SRAM3_SIZE bytes). */
    extern void uc3_038_opencpu_bind ( uint8_t *sram3 );

    /**
     * @brief CDh: starts the code at addr (Thumb, bit 0 set) in SRAM3. A call while one runs runs that one to its
     * end first (the card takes no second one meanwhile).
     */
    extern void uc3_038_opencpu_call ( uint32_t addr );

    /** @brief The called code still runs on the card: port 51h reads CDh (its bus interrupt); runs it on to now. */
    extern int uc3_038_opencpu_busy ( void );

    /**
     * @brief CPU T states an access the firmware's main loop serves waits for the called code (0 = none): the
     * interpreter runs the code to its end.
     */
    extern uint32_t uc3_038_opencpu_busy_cpu ( void );

    /** @brief A reset of the MZ and the card's power on: no call, the CCM scratch cleared. */
    extern void uc3_038_opencpu_reset ( void );

    /** @brief A loaded state (snapshot, a step back): a call that ran is dropped (its state is not saved). */
    extern void uc3_038_opencpu_drop ( void );

    /** @brief The registers the last call did not keep (AAPCS): bit n = rn, 13 SP, 31 s16-s31. */
    extern uint32_t uc3_038_opencpu_abi_errors ( void );

#ifdef __cplusplus
}
#endif

#endif /* UC3_038_OPENCPU_H */
