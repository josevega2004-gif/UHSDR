/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*- */
/************************************************************************************
 **                                                                                 **
 **                                        UHSDR                                    **
 **               a powerful firmware for STM32 based SDR transceivers              **
 **                                                                                 **
 **---------------------------------------------------------------------------------**
 **                                                                                 **
 **  Description:   Kenwood-family ASCII CAT backend (TS-2000 / TS-590 / K3 command **
 **                 subsets over one framing parser).                               **
 **  Licence:       GNU GPLv3                                                       **
 **                                                                                 **
 ************************************************************************************/

#ifndef DRIVERS_CAT_CAT_KENWOOD_H_
#define DRIVERS_CAT_CAT_KENWOOD_H_

#include "uhsdr_types.h"

/*
 * The wire: plain ASCII commands terminated by ';', responses the same way.  No addressing, no
 * fixed-length blocks, no BCD - a command is letters, then optional digits, then the terminator,
 * and a command without digits is a query.  This is the framing half the hobby SDR world emulates
 * (Flex, PowerSDR, QUISK, and every rig in this file), which is why it is the second CAT backend:
 * the FT-817 block protocol stays the default identity, and this one is selected when a master
 * wants the commands the FT-817 wire does not have - AGC and AF gain first among them.
 *
 * Every command maps onto a knob that already exists in the firmware, so nothing here is an ACK
 * that pretends: GT is the WDSP AGC's mode switch (OFF/FAST/SLOW), NB and NR are the DSP switches
 * the panel uses, SM is the S-meter steps the display already computes for CAT, TX/RX/FA/MD are the
 * same internals the FT-817 backend calls.  Unknown commands get no reply, which is what a real
 * Kenwood does.
 */

typedef enum
{
    CAT_PROTOCOL_FT817 = 0,             // the FT-817 block protocol, the default and the identity the
                                        // RS-918/928 world already runs
    CAT_PROTOCOL_K3,                    // Elecraft K3: answers ID020
    CAT_PROTOCOL_TS590,                 // Kenwood TS-590: answers ID021
    CAT_PROTOCOL_TS2000,                // Kenwood TS-2000: answers ID020, and "TX;" with no argument
                                        // keys the rig instead of reading it, as the manual says
} CatProtocol_t;

#define CAT_PROTOCOL_NUM                (CAT_PROTOCOL_TS2000 + 1)

/* true when the selected identity speaks this protocol rather than the FT-817 block one */
bool CatKenwood_IsActive(void);

/* Pull bytes from the CAT ring buffer (the same one the FT-817 parser consumes), assemble commands
 * up to the terminator, and answer.  Runs once per CAT service pass, next to the FT-817 state
 * machine it replaces when the identity above selects it. */
void CatKenwood_HandleCommands(void);

/* One byte through the framing parser.  HandleCommands() feeds it from the ring; a host bench feeds
 * it directly, which is the point - the framing is graded where no ring can hide it. */
void CatKenwood_ProcessByte(uint8_t c);

#endif /* DRIVERS_CAT_CAT_KENWOOD_H_ */
