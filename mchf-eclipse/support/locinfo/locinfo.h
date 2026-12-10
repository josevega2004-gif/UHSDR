/*
 * locinfo.h -- Maidenhead locator and great circle arithmetic, host testable
 *
 * UHSDR: ported from the Maidenhead helpers in pico-WSPR-tx (Roman Piksaykin, R2BDY;
 * Maidenhead routines by VK3KYY), GPLv3. Rewritten rather than copied: the original returns
 * static buffers, which is unusable from an interrupt context, and its reverse conversion
 * constants do not round trip. See PROVENANCE.md.
 */

#ifndef LOCINFO_H
#define LOCINFO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// a locator is at most 4 pairs of characters, AA00AA00AA
#define LOCINFO_MAX_CHARS           10

// the two positions a locator pair can name: its south west corner, or its centre. The centre
// is the honest place for a station, the corner is what a receiver assumes when only a
// 4 character grid is sent, so both are offered and callers say which they mean
typedef enum
{
    LOCINFO_CORNER = 0,
    LOCINFO_CENTRE,
} LocinfoPoint_t;

// the length of the grid a position is expressed in, 4 or 6 being the ones WSPR uses
typedef enum
{
    LOCINFO_LEN_4 = 4,
    LOCINFO_LEN_6 = 6,
    LOCINFO_LEN_8 = 8,
    LOCINFO_LEN_10 = 10,
} LocinfoLength_t;

/*
 * @brief is this a well formed locator of the given length, or of any length when length is 0
 * @param locator NUL terminated, uppercase
 * @param length required number of characters, or 0 to accept 2, 4, 6, 8 or 10
 */
bool Locinfo_IsValid(const char* locator, size_t length);

/*
 * @brief format a position as a locator
 * @param latitude degrees, -90..90
 * @param longitude degrees, -180..180
 * @param length LOCINFO_LEN_4, 6, 8 or 10
 * @param out receives up to LOCINFO_MAX_CHARS characters and a terminator
 * @return false on a bad argument or an out of range position
 */
bool Locinfo_FromPosition(double latitude, double longitude, LocinfoLength_t length, char* out, size_t out_size);

/*
 * @brief the position a locator names
 * @param point LOCINFO_CORNER for its south west corner, LOCINFO_CENTRE for its centre
 * @param latitude receives degrees north
 * @param longitude receives degrees east
 * @return false if the locator is not well formed
 */
bool Locinfo_ToPosition(const char* locator, LocinfoPoint_t point, double* latitude, double* longitude);

/*
 * @brief great circle distance and initial bearing between two positions
 * @param bearing receives degrees clockwise from true north, 0..360
 * @return distance in kilometres
 */
double Locinfo_DistanceKm(double lat1, double lon1, double lat2, double lon2);
double Locinfo_BearingDeg(double lat1, double lon1, double lat2, double lon2);

#endif
