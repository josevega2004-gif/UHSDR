# Maidenhead helper host test

Converting between Maidenhead locators and latitude and longitude, and the great circle
distance and bearing between two positions. Pure arithmetic, no hardware, no floating point
beyond `libm`.

## Files

* `locinfo.h`, `locinfo.c` the helper
* `main_host.c` the test
* `PROVENANCE.md` where the grid layout came from

## Building the test

    make test

## Using it

    double lat, lon;
    char grid[LOCINFO_MAX_CHARS + 1];

    // the corner a locator names, or its centre
    Locinfo_ToPosition("JO31", LOCINFO_CENTRE, &lat, &lon);

    // a position as a grid, 4 or 6 characters for WSPR
    Locinfo_FromPosition(51.0, 6.0, LOCINFO_LEN_4, grid, sizeof(grid));

    double km = Locinfo_DistanceKm(51.0, 6.0, 42.0, -72.0);
    double brg = Locinfo_BearingDeg(51.0, 6.0, 42.0, -72.0);

## Two things worth knowing

A locator names a **box**, not a point. `LOCINFO_CORNER` is what a receiver assumes when only a
4 character grid is sent; `LOCINFO_CENTRE` is the honest place for a station. Formatting a
position and reading it back lands on the box corner, not on the original position, which is
correct and is what the test asserts.

A great circle between two points on the same parallel does not run due east. The bearing from
51N 9E to 51N 10E is 89.61 degrees, not 90. If such matters, that is the section to read.

## Platform notes

`double` throughout. On the F4 that means software floating point; it is fine for a menu page or
a beacon setup, not for anything in an audio callback. `locinfo.c` is reentrant and uses no
static state, unlike the upstream version it replaces.
