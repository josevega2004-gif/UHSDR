# Provenance of the WSPR encoder

`wspra.c` and `wspra.h` are a new implementation for UHSDR, written against the published WSPR
protocol and checked against the two open implementations below. No code was copied verbatim
from either; what was taken is the protocol layout, the constant tables and the sync vector,
all of which are protocol facts rather than authorship.

## Sources consulted

### UA3REO Wolf DDC/DUC Transceiver

* Repository: <https://github.com/UA3REO/Wolf-DDC-Transceiver>
* File: `STM32/Src/wspr.c`
* Licence: GNU General Public License v3
* Taken: the order of the three message fields, the convolutional polynomials
  (`0xF2D05351`, `0xE4613C47`), the interleaving by bit-reversed index, the 162 bit sync
  vector, the band plan and the power table.
* Note: upstream supports 4 character locators only, always adding 64 to the power field.

### pico-WSPR-tx (Roman Piksaykin, R2BDY; modifications by VK3KYY)

* Repository: <https://github.com/rogerclarkmelbourne/pico-WSPR-tx-enhanced>
* Upstream: <https://github.com/RPiks/pico-WSPR-tx>
* Files: `WSPRbeacon/thirdparty/WSPRutility.c`, `WSPRbeacon/WSPRbeacon.c`
* Licence: MIT for the files written by R2BDY, but the repository README states that several
  files are GPLv3 and that the project as a whole therefore cannot be considered MIT.
  `WSPRbeacon/thirdparty/nhash.c` is explicitly GPLv3, K1JT. Treat the lot as GPLv3,
  which is compatible with UHSDR.
* Taken: the confirmation of the type 1 field layout, and the finding recorded below.

## Verifying type 3 against the air

The claim that a type 3 packet layout is right is not checkable by reasoning about the source,
and a decoder written here would only agree with the encoder's own assumption. So it was checked
against five stations that were actually transmitting:

| callsign | grid | dBm | spots in six hours |
|---|---|---|---|
| WW0WWV | DN70MQ | 30 | 61244 |
| PA2RVP | JO21OV | 23 | 13397 |
| TA4/G8SCU | KM56VO | 37 | 12523 |
| F/PA2EAR | JN17XF | 10 | 2303 |
| SG7SUN/B | JO76OU | 27 | 1264 |

Source: the public WSPR spot database at <https://db1.wspr.live> (the wsjtx feed behind
<https://wspr.rocks>), a six hour window on 2026-12-10. The callsign, grid and power in that
table are what thousands of independent receivers agreed those stations sent, so they are facts
about the air, not assumptions about a source file.

The encoder reproduces all five exactly: the 6 character grid comes back out of the 28 bit
field after undoing the rotation, and the power level comes back out of the 7 bit field.
`main_host.c` holds these as fixtures, so the check runs with no network connection. This is what
turned this encoder from a plausible guess into a verified one.

## What this encoder does, and what it does not

It produces type 1 and type 3 messages.

* **Type 1**: a 28 bit callsign, a 15 bit grid for a 4 character locator and a 7 bit field whose
  bit 6 is set and whose low 6 bits are the power index.
* **Type 3**: 15 bits of hashed callsign, the 6 character grid in the 28 bit callsign field with
  its first character rotated to the end, and a 7 bit field of
  `(hash * 128) - (power_step + 1) + 64` with bit 6 clear.

  It is **never chosen automatically**. The caller asks for it with `WSPRA_TYPE_3`, because a
  receiver can only decode it if it has already heard that callsign, and a message that needs it
  without asking gets `WSPRA_ERR_TYPE` rather than a quiet substitution.

A **6 character locator is not a type 1 message.** This deserves stating plainly because it is
easy to get wrong, and an earlier draft of this file did get it wrong: it assumed a 6 character
grid went into the type 1 15 bit field with bit 6 cleared. That encoding round trips against
itself, and against Wolf, which makes the same assumption, so a self consistent test suite
passes it happily.

What the pico implementation actually does is different (`WSPRbeacon.c`, used when
`sendLongLocator` is set and the grid is 6 characters):

    sprintf(callsignBuf, "<%s>", callsign);
    wspr_encode(callsignBuf, locator, txpower, outbuf);

a callsign in angle brackets selects a **type 3** message: the callsign is hashed into 15 bits
and the 6 character grid is packed into the 28 bit callsign field, with the first grid
character moved to the end. The grid never reaches the 15 bit locator field.

UHSDR's `wspra_pack_type3` does the same, keyed off the message type rather than off an angle
bracket in the callsign: the caller sets `WSPRA_TYPE_3`. A 6 character grid is never packed into
the type 1 field, which is the mistake an earlier draft made, and it is never silently promoted to
type 3 either.

## Not implemented

* Type 2 messages: a callsign whose suffix is written without a slash. Compound calls with a
  slash are handled as type 3.
* A callsign longer than 12 characters, which no type 3 field can carry.

## Licence of the vendored hash

`nhash.c` is Joseph Taylor K1JT's, GPL-3, taken from the WSPR reference decoder via
pico-WSPR-tx. It is vendored rather than reimplemented on purpose: a hash that is merely self
consistent produces frames that no receiver decodes, which is exactly the failure this unit was
created to avoid. Only the boilerplate changed; the algorithm is untouched.

## Local conventions

UHSDR specific edits are marked `// UHSDR:`. The host test in `main_host.c` is UHSDR's own and
shares no code with either upstream.