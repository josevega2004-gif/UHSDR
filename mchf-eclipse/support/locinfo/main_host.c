/*
 * main_host.c -- host test for the Maidenhead helpers
 *
 * Runs on the development machine with plain make, no toolchain needed. Checked against
 * locators and positions whose pairing is a published fact, not against this unit's own
 * inverse, which would pass whatever it did as long as it was consistent.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "locinfo.h"

static int failures = 0;

#define CHECK(cond)                                                       \
    do                                                                    \
    {                                                                     \
        if (!(cond))                                                      \
        {                                                                 \
            printf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                   \
        }                                                                 \
    } while (0)

static void check_examples(void)
{
    // the pairing of each of these locators with its position is a published fact
    static const struct
    {
        const char* locator;
        double lat;
        double lon;
    } cases[] = {
        { "JO31", 51.0, 6.0 },      // J is the tenth field east of 180, so 0..20 deg: 6 deg
        { "AA00", -90.0, -180.0 },  // south west corner of the world
        { "RR99", 89.0, 178.0 },     // north east of the world, just short of the pole and dateline
        { "FN42", 42.0, -72.0 },     // the classic Boston example
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        double lat = 0.0;
        double lon = 0.0;

        CHECK(Locinfo_ToPosition(cases[i].locator, LOCINFO_CORNER, &lat, &lon));
        CHECK(fabs(lat - cases[i].lat) < 0.001);
        CHECK(fabs(lon - cases[i].lon) < 0.001);

        if ((fabs(lat - cases[i].lat) >= 0.001) || (fabs(lon - cases[i].lon) >= 0.001))
        {
            printf("    %s read back as %.4f %.4f\n", cases[i].locator, lat, lon);
        }
    }
}

static void check_centre(void)
{
    // the centre of a field is half a field east and north of its corner: 1 degree of
    // longitude and 30 minutes of latitude
    double lat = 0.0;
    double lon = 0.0;

    CHECK(Locinfo_ToPosition("JO31", LOCINFO_CENTRE, &lat, &lon));
    CHECK(fabs(lat - 51.5) < 0.001);
    CHECK(fabs(lon - 7.0) < 0.001);

    // a subsquare is 5 minutes of longitude and 2.5 of latitude, so its centre is 2.5 and
    // 1.25 minutes from the corner
    CHECK(Locinfo_ToPosition("JO31LA", LOCINFO_CENTRE, &lat, &lon));
    CHECK(fabs(lat - 51.02083) < 0.001);
    CHECK(fabs(lon - 6.95833) < 0.001);
}

static void check_round_trip(void)
{
    static const struct
    {
        double lat;
        double lon;
        LocinfoLength_t length;
        const char* expect;
    } cases[] = {
        { 51.0, 6.0, LOCINFO_LEN_4, "JO31" },
        { 51.0, 9.0, LOCINFO_LEN_4, "JO41" },
        { 51.0, 9.0, LOCINFO_LEN_6, "JO41MA" },   // 9 deg east is 5.4 subsquares into the square
        { -90.0, -180.0, LOCINFO_LEN_4, "AA00" },
        { 42.0, -72.0, LOCINFO_LEN_4, "FN42" },
        { 0.0, 0.0, LOCINFO_LEN_6, "JJ00AA" },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        char out[LOCINFO_MAX_CHARS + 1] = { 0 };
        double back_lat = 0.0;
        double back_lon = 0.0;

        CHECK(Locinfo_FromPosition(cases[i].lat, cases[i].lon, cases[i].length, out, sizeof(out)));

        if (strcmp(out, cases[i].expect) != 0)
        {
            printf("    %.2f %.2f gave %s, expected %s\n", cases[i].lat, cases[i].lon, out, cases[i].expect);
        }

        CHECK(strcmp(out, cases[i].expect) == 0);

        // formatting names the box the position falls in, so reading its corner back lands on
        // the corner, not necessarily on the position: 9 deg east is inside JO41MA, not on it
        // the box named by the locator must contain the position it was made from
        double box_lat = (cases[i].length == LOCINFO_LEN_4) ? 1.0 : (1.0 / 24.0);
        double box_lon = (cases[i].length == LOCINFO_LEN_4) ? 2.0 : (2.0 / 24.0);
        CHECK(Locinfo_ToPosition(out, LOCINFO_CORNER, &back_lat, &back_lon));
        CHECK((back_lat <= cases[i].lat + 1e-9) && ((cases[i].lat - back_lat) <= box_lat));
        CHECK((back_lon <= cases[i].lon + 1e-9) && ((cases[i].lon - back_lon) <= box_lon));
    }
}

static void check_distances(void)
{
    // 1 degree of latitude is 111.19 km on a 6371 km sphere
    CHECK(fabs(Locinfo_DistanceKm(0.0, 0.0, 1.0, 0.0) - 111.19) < 0.1);
    CHECK(fabs(Locinfo_DistanceKm(0.0, 0.0, 0.0, 1.0) - 111.19) < 0.1);

    // opposite sides of the globe: half the circumference, pi * 6371
    CHECK(fabs(Locinfo_DistanceKm(0.0, 0.0, 0.0, 180.0) - 20015.1) < 1.0);

    // the same point, and a distance that cannot be negative
    CHECK(fabs(Locinfo_DistanceKm(51.0, 9.0, 51.0, 9.0)) < 1e-6);

    // due north and due south are exact, a great circle along a meridian
    CHECK(fabs(Locinfo_BearingDeg(51.0, 9.0, 52.0, 9.0)) < 0.1);
    CHECK(fabs(Locinfo_BearingDeg(51.0, 9.0, 50.0, 9.0) - 180.0) < 0.1);

    // due east and west are not exactly 90 and 270: a great circle between two points on the
    // same parallel leaves the parallel, starting by heading slightly poleward
    CHECK(fabs(Locinfo_BearingDeg(51.0, 9.0, 51.0, 10.0) - 89.61) < 0.05);
    CHECK(fabs(Locinfo_BearingDeg(51.0, 9.0, 51.0, 8.0) - 270.39) < 0.05);

    // a bearing is always 0..360, never negative
    for (int deg = -180; deg <= 180; deg += 15)
    {
        double b = Locinfo_BearingDeg(10.0, 0.0, 20.0, (double)deg);
        CHECK((b >= 0.0) && (b < 360.0));
    }
}

static void check_rejections(void)
{
    char out[LOCINFO_MAX_CHARS + 1] = { 0 };
    double lat = 0.0;
    double lon = 0.0;

    CHECK(!Locinfo_IsValid(NULL, 0));
    CHECK(!Locinfo_IsValid("", 0));
    CHECK(!Locinfo_IsValid("JO3", 0));       // odd length
    CHECK(!Locinfo_IsValid("ZO31", 0));      // letters stop at R in the first pair
    CHECK(!Locinfo_IsValid("JJ3L", 0));      // digits in a letter position
    CHECK(!Locinfo_IsValid("JO31LA", 4));    // the wrong length for the caller

    CHECK(Locinfo_IsValid("JO31", 0));
    CHECK(Locinfo_IsValid("JO31LA", 0));
    CHECK(Locinfo_IsValid("JO31LA00", 0));

    // a position cannot be formatted from an out of range latitude
    CHECK(!Locinfo_FromPosition(90.5, 0.0, LOCINFO_LEN_4, out, sizeof(out)));
    CHECK(!Locinfo_FromPosition(0.0, 181.0, LOCINFO_LEN_4, out, sizeof(out)));
    CHECK(!Locinfo_FromPosition(NAN, 0.0, LOCINFO_LEN_4, out, sizeof(out)));

    // a length the enum cannot express
    CHECK(!Locinfo_FromPosition(0.0, 0.0, (LocinfoLength_t)5, out, sizeof(out)));

    // a buffer too small to hold the grid
    CHECK(!Locinfo_FromPosition(51.0, 9.0, LOCINFO_LEN_10, out, 5));

    // the edges of the world must format rather than index past the end
    CHECK(Locinfo_FromPosition(90.0, 180.0, LOCINFO_LEN_4, out, sizeof(out)));
    CHECK(strlen(out) == 4);
    CHECK(Locinfo_FromPosition(-90.0, -180.0, LOCINFO_LEN_4, out, sizeof(out)));
    CHECK(strcmp(out, "AA00") == 0);

    CHECK(!Locinfo_ToPosition("JO3", LOCINFO_CORNER, &lat, &lon));
    CHECK(!Locinfo_ToPosition(NULL, LOCINFO_CORNER, &lat, &lon));
    CHECK(!Locinfo_ToPosition("JO31", LOCINFO_CORNER, NULL, &lon));
}

int main(void)
{
    printf("Maidenhead helper host test\n");

    check_examples();
    check_centre();
    check_round_trip();
    check_distances();
    check_rejections();

    if (failures)
    {
        printf("%d check(s) failed\n", failures);

        return EXIT_FAILURE;
    }

    printf("all checks passed\n");

    return EXIT_SUCCESS;
}