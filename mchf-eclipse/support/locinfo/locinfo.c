/*
 * locinfo.c -- Maidenhead locator and great circle arithmetic, host testable
 *
 * UHSDR: ported from pico-WSPR-tx (see locinfo.h and PROVENANCE.md).
 *
 * A locator names a box on the globe. The first pair divides the world into 18 by 18 fields
 * of 20 and 10 degrees, the second into 10 by 10 squares of 2 and 1 degrees, the third into
 * 24 by 24 subsquares of 5 minutes of longitude and 2.5 minutes of latitude, the fourth into
 * 10 by 10 extended squares, the fifth into 24 by 24 more. Odd pairs are letters, even pairs
 * are digits. Working in whole minutes of arc keeps every step exact.
 */

#include "locinfo.h"

#include <math.h>
#include <string.h>

#define LOCINFO_PI                 3.14159265358979323846
#define LOCINFO_DEG_TO_RAD         (LOCINFO_PI / 180.0)

// the earth radius the WSPR tools use, in kilometres
#define LOCINFO_EARTH_KM           6371.0

// minutes of arc the first pair covers
#define LOCINFO_FIELD_LON_MINS     1200.0      // 20 degrees
#define LOCINFO_FIELD_LAT_MINS     600.0       // 10 degrees

// how many subdivisions each further pair applies to the box before it
static const double locinfo_steps[] = { 10.0, 24.0, 10.0, 24.0 };

/*
 * the width of one box of each pair, in minutes of arc, so that a caller can place a position
 * inside the box rather than on its south west corner
 */
static void locinfo_pair_size(size_t pair, double* lon_mins, double* lat_mins)
{
    double lon = LOCINFO_FIELD_LON_MINS;
    double lat = LOCINFO_FIELD_LAT_MINS;

    for (size_t i = 0; i < pair; i++)
    {
        lon /= locinfo_steps[i];
        lat /= locinfo_steps[i];
    }

    *lon_mins = lon;
    *lat_mins = lat;
}

bool Locinfo_IsValid(const char* locator, size_t length)
{
    size_t len;

    if (locator == NULL)
    {
        return false;
    }

    len = strlen(locator);

    if ((len == 0) || ((len % 2) != 0) || (len > LOCINFO_MAX_CHARS))
    {
        return false;
    }

    if ((length != 0) && (len != length))
    {
        return false;
    }

    // the characters alternate in runs of two: "AA" letters, "00" digits, "AA" letters, and so
    // on, so JO31 is J O 3 1 and JO31LA is J O 3 1 L A. The first two are the field
    for (size_t i = 0; i < len; i++)
    {
        if (((i / 2) % 2) == 0)
        {
            char highest = (i < 2) ? 'R' : 'X';

            if ((locator[i] < 'A') || (locator[i] > highest))
            {
                return false;
            }
        }
        else if ((locator[i] < '0') || (locator[i] > '9'))
        {
            return false;
        }
    }

    return true;
}

bool Locinfo_FromPosition(double latitude, double longitude, LocinfoLength_t length, char* out, size_t out_size)
{
    size_t pairs;

    if (out == NULL)
    {
        return false;
    }

    if (!(latitude >= -90.0) || !(latitude <= 90.0) || !(longitude >= -180.0) || !(longitude <= 180.0))
    {
        return false;
    }

    switch (length)
    {
        case LOCINFO_LEN_4:
        case LOCINFO_LEN_6:
        case LOCINFO_LEN_8:
        case LOCINFO_LEN_10:
            pairs = ((size_t)length) / 2;
            break;

        default:
            return false;
    }

    if (out_size < ((pairs * 2) + 1))
    {
        return false;
    }

    // shift into positive degrees, then into whole minutes of arc
    double lon = (longitude + 180.0) * 60.0;
    double lat = (latitude + 90.0) * 60.0;

    // a position exactly on the edge would index one box past the end
    if (lon >= (360.0 * 60.0))
    {
        lon = (360.0 * 60.0) - 0.001;
    }

    if (lat >= (180.0 * 60.0))
    {
        lat = (180.0 * 60.0) - 0.001;
    }

    double lon_width = LOCINFO_FIELD_LON_MINS;
    double lat_width = LOCINFO_FIELD_LAT_MINS;

    for (size_t pair = 0; pair < pairs; pair++)
    {
        // the first pair has its own width, every later one divides the previous box
        if (pair > 0)
        {
            lon_width /= locinfo_steps[pair - 1];
            lat_width /= locinfo_steps[pair - 1];
        }

        double lon_index = floor(lon / lon_width);
        double lat_index = floor(lat / lat_width);

        // the pairs alternate letters, digits, letters: AA00AA
        if ((pair % 2) == 0)
        {
            out[pair * 2]       = (char)('A' + (int)lon_index);
            out[(pair * 2) + 1] = (char)('A' + (int)lat_index);
        }
        else
        {
            out[pair * 2]       = (char)('0' + (int)lon_index);
            out[(pair * 2) + 1] = (char)('0' + (int)lat_index);
        }

        lon -= lon_index * lon_width;
        lat -= lat_index * lat_width;
    }

    out[pairs * 2] = '\0';

    return true;
}

bool Locinfo_ToPosition(const char* locator, LocinfoPoint_t point, double* latitude, double* longitude)
{
    if ((latitude == NULL) || (longitude == NULL) || !Locinfo_IsValid(locator, 0))
    {
        return false;
    }

    size_t pairs = strlen(locator) / 2;

    double lon_mins = 0.0;
    double lat_mins = 0.0;
    double lon_width = LOCINFO_FIELD_LON_MINS;
    double lat_width = LOCINFO_FIELD_LAT_MINS;

    for (size_t pair = 0; pair < pairs; pair++)
    {
        if (pair > 0)
        {
            lon_width /= locinfo_steps[pair - 1];
            lat_width /= locinfo_steps[pair - 1];
        }

        char lon_c = locator[pair * 2];
        char lat_c = locator[(pair * 2) + 1];

        bool letters = ((pair % 2) == 0);

        int lon_index = letters ? (lon_c - 'A') : (lon_c - '0');
        int lat_index = letters ? (lat_c - 'A') : (lat_c - '0');

        lon_mins += lon_index * lon_width;
        lat_mins += lat_index * lat_width;
    }

    if (point == LOCINFO_CENTRE)
    {
        double half_lon;
        double half_lat;

        locinfo_pair_size(pairs - 1, &half_lon, &half_lat);

        lon_mins += half_lon / 2.0;
        lat_mins += half_lat / 2.0;
    }

    *longitude = (lon_mins / 60.0) - 180.0;
    *latitude = (lat_mins / 60.0) - 90.0;

    return true;
}

double Locinfo_DistanceKm(double lat1, double lon1, double lat2, double lon2)
{
    // haversine, which stays exact for the short distances two locators usually span
    double dlat = (lat2 - lat1) * LOCINFO_DEG_TO_RAD;
    double dlon = (lon2 - lon1) * LOCINFO_DEG_TO_RAD;

    double s1 = sin(dlat / 2.0);
    double s2 = sin(dlon / 2.0);

    double a = (s1 * s1) + (cos(lat1 * LOCINFO_DEG_TO_RAD) * cos(lat2 * LOCINFO_DEG_TO_RAD) * s2 * s2);

    if (a < 0.0)
    {
        a = 0.0;
    }

    if (a > 1.0)
    {
        a = 1.0;
    }

    return 2.0 * LOCINFO_EARTH_KM * asin(sqrt(a));
}

double Locinfo_BearingDeg(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * LOCINFO_DEG_TO_RAD;
    double p2 = lat2 * LOCINFO_DEG_TO_RAD;
    double dl = (lon2 - lon1) * LOCINFO_DEG_TO_RAD;

    double y = sin(dl) * cos(p2);
    double x = (cos(p1) * sin(p2)) - (sin(p1) * cos(p2) * cos(dl));

    double bearing = atan2(y, x) / LOCINFO_DEG_TO_RAD;

    bearing = fmod(bearing + 360.0, 360.0);

    return bearing;
}