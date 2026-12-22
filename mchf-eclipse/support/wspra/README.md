# WSPR encoder host test

A transmit only encoder for the WSPR mode, and a host test that checks it. Nothing here
transmits, keys a transmitter or touches a radio: it turns a callsign, a grid and a power
level into 162 four level symbols and stops.

## Principle

A WSPR message is 50 bits: a 28 bit callsign, a 15 bit grid and a 7 bit field carrying the power
level. The message is extended with six zeros, convolutionally encoded at rate 1/2 into 162
bits, interleaved, then merged with a fixed 162 bit sync vector as

    symbol = sync + 2 * data

so that a received tone tells a receiver both where it is in the frame and what it carries.
Each symbol lasts 8192 samples, and the four tones are spaced 12000/8192 Hz apart.

## Files

* `wspra.h`, `wspra.c` the encoder, no dependencies beyond `string.h`
* `main_host.c` the test, including an independent decoder written from the protocol rather
  than from the encoder, so that a mistake in one is not hidden by the same mistake in the
  other
* `PROVENANCE.md` where the protocol facts came from, and what is deliberately not supported

## Building the test

On the development machine, with no toolchain needed:

    make test

It compiles with `-O2 -Wall -Wextra -Werror` and needs nothing but a C11 compiler.

## Using it from firmware

    WspraMessage_t msg = { 0 };
    WspraFrame_t frame;

    snprintf(msg.callsign, sizeof(msg.callsign), "DL1ABC");
    snprintf(msg.locator, sizeof(msg.locator), "JO31");
    msg.power_step = Wspra_PowerStepForDbm(10);

    if (Wspra_Encode(&msg, &frame) == WSPRA_OK)
    {
        // frame.symbols[0..161], values 0..3, two blocks of WSPRA_SYMBOL_BLOCKS each
    }

`Wspra_SymbolOffsets` gives the tone offsets in Hz, `Wspra_SecondsToSlotStart` the next even
minute, `Wspra_BandPlan` the dial frequencies.

Measured on the host build: about 6 kB of code across wspra.c and nhash.c, and no static
variables at all, so the only RAM it uses is the caller's frame (173 bytes). It is plain C11.

Floating point: `Wspra_SymbolOffsets` is the one routine that needs a `float` division, and only
if it is called. The coding itself is integer throughout.

## Message types

**Type 1 is the default, and the only type this encoder picks on its own.** A zeroed
`WspraMessage_t` is a type 1 message, so a caller that forgets the field still sends the type
that works everywhere.

**Type 3 is never chosen for you.** Set `msg.type = WSPRA_TYPE_3` to ask for it.

| type | what it carries | decodes for |
|---|---|---|
| **1** | plain callsign, 4 character grid | any receiver |
| **3** | 15 bit callsign hash, 6 character grid | receiver that has already heard that callsign |

A type 3 receiver does not get the callsign back. It gets a 15 bit hash and looks it up in a
table of callsigns it has heard before, so a station nobody has logged yet is not decoded at
all, and two callsigns sharing a hash stay ambiguous while only one of them has been heard.
That is why it is opt in rather than automatic.

Type 3 exists because some things cannot be said any other way: a compound callsign
(TA4/G8SCU, SG7SUN/B) is type 3 or nothing, and only type 3 has room for the sixth character of
a Maidenhead grid. When a message *needs* type 3 and was not marked as such, the encoder returns
`WSPRA_ERR_TYPE` rather than quietly sending something the operator did not ask for.

`Wspra_IsType3` says which type will be sent; `Wspra_RequiresType3` says whether the format
leaves a choice.

## What it refuses

* a callsign the format cannot express
* a grid that is not Maidenhead: field letters A..R, square digits, subsquare letters A..X
* a power step outside the table
* a message that needs type 3 but was not marked as type 3 (`WSPRA_ERR_TYPE`)
* a 4 character grid on a type 3 message, which has no sixth character to carry

## How this was verified

The unit tests round trip through a decoder written independently, but a self consistent encoder
and decoder can agree on the wrong thing. So the type 3 path is also checked against five real
stations from the public WSPR spot database, each decoded by hundreds to thousands of independent
receivers. The encoder reproduces every one of their grids and power levels exactly. Those
fixtures are compiled in, so `make test` needs no network.

See PROVENANCE.md for the callsigns and where the records came from.
## Before anyone wires this to a transmitter

The encoder is the easy half. A transmitter also needs an accurate clock, because a WSPR slot
starts on an even UTC minute and a station transmitting out of step is not decoded; and it needs
the power to be in the table, or the reported level is a lie. Both belong to the caller.

Transmitting is a licensed activity. Whatever is built on this must be off by default, must be
switched on deliberately, and must not be left running unattended.

### The seam a firmware TX would use, and what is still missing

Assessed with this port in mind; written down so it is not derived twice. What the tree already
has: this encoder compiles for the target untouched (`wspra.c`/`nhash.c` are dependency-free C,
see the file header); `softdds_setFreqDDS()` carries a `smooth` path that deliberately does not
reset the phase accumulator across a frequency change - its own comment names WSPR - so per-symbol
tone steps are phase-continuous by construction, at a resolution of rate/2^32 = 2.8e-6 Hz at 12 kHz
against the 1.4648 Hz symbol spacing; and `CwGen_ProcessIambic()` is the template for generating an
IQ carrier in the TX audio path, WSPR differing only in never unkeying between symbols.

What is missing, in order of weight: symbol timing (one symbol per two WSPR 12 kHz blocks, started
on an even UTC minute, 162 of them - the RTC and the audio ISR's block counter between them); an
operator config, because a callsign, a grid and a power level are per-station and the firmware
stores none of them today, so this is a config-layout change with the migration discipline the
guard in CI enforces; and a deliberate, defaulted-off switch to reach it from the panel. None of
that is hard alone; all of it belongs together, and none of it should ship without a radio to hear
that it keys and unkeys exactly on the minute.