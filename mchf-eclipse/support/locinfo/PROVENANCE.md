# Provenance of the Maidenhead helper

* Source: <https://github.com/rogerclarkmelbourne/pico-WSPR-tx-enhanced>,
  `WSPRbeacon/thirdparty/maidenhead.c`, by Roman Piksaykin R2BDY with the Maidenhead routines
  credited to VK3KYY. Upstream: <https://github.com/RPiks/pico-WSPR-tx>.
* Licence: the repository is MIT for the files written by R2BDY, but its README states that
  several files are GPLv3 so the project as a whole is not MIT. Treated here as GPLv3, which
  is compatible with UHSDR.

## Why this is a rewrite rather than a copy

`locinfo.c` was written fresh in the same spirit. The original could not be used as-is:

* it returns pointers to `static` buffers, which is unusable from the interrupt context this
  would be needed in and is not reentrant;
* it handles only up to 10 characters and its reverse conversion does not round trip;
* it has no validation, so a bad locator silently produces coordinates.

What was taken is the grid definition, which is a published convention, and the 6371 km earth
radius the WSPR tools share.

## Layout, for the next reader

A locator names a box. Its characters run in pairs: two letters, two digits, two letters, two
digits, and so on, so `JO31` is `J O 3 1` and `JO31LA` is `J O 3 1 L A`. The first pair is the
field, the second the square, the third the subsquare. Letters reach `R` in the first pair and
`X` in later ones.

The first pair counts from 180 deg west, 90 deg south, so `AA` is the south west corner of the
world and `JO` is 9 fields east and 5 north of it.

UHSDR specific edits are marked `// UHSDR:`. The host test is UHSDR's own.
