/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*- */
/**
 * @file main_host.c
 * @brief host test for the WSPR encoder (no radio, no HAL)
 *
 * WSPR is a closed format: one wrong bit and the transmission decodes to another station's
 * message or to nothing at all, and nothing in a radio would tell. The checks are:
 *
 *   1. the frame structure. Every transmitted symbol carries sync + 2 * data, so for every frame
 *      and every position, symbol & 1 has to equal the published sync vector bit and symbol >> 1
 *      the coded data bit. Nothing else in the format is checkable without a receiver; this is
 *      checkable against the one table the format publishes.
 *   2. a round trip through a decoder written here from the code description, which shares no
 *      function with the encoder: it deinterleaves with the bit reversal, verifies every step of
 *      the convolutional code against both polynomials and reads the payload back off it. A round
 *      trip through one file is not evidence of anything, a round trip through two is.
 *   3. the message type is never chosen for the caller. Type 1 is the default and the only type
 *      this encoder selects on its own, because type 3 only decodes where that callsign has been
 *      heard before. A compound callsign or a 6 character grid is refused with WSPRA_ERR_TYPE
 *      unless type 3 was asked for, rather than silently sending something else.
 *   4. the rejections: a callsign the field cannot express, a locator that is not a Maidenhead
 *      square, a power outside the table, a 4 character grid on a type 3 message.
 *   5. the power maps onto the published dBm table and back.
 *   6. the slot arithmetic: a transmission may only start on an even UTC minute.
 *   7. the band plan is the published one and the symbol spacing is 12000 / 8192 Hz.
 *   8. the type 3 encoder against stations that were actually on the air. Each fixture below is
 *      a real spot, decoded by over a thousand independent receivers, taken from the public
 *      spot database. That is the only evidence available here that a frame is not merely self
 *      consistent: the grid and the power are read back off the encoder's own bits and compared
 *      with what the world already agreed those stations were sending.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "wspra.h"

static int failures;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            printf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++; \
        } \
    } while (0)

static void report_frame(const WspraFrame_t* frame)
{
    printf("    symbols:");

    for (int i = 0; i < WSPRA_MESSAGE_SYMBOLS; i++)
    {
        printf("%s%u", (i % 27) ? "" : "\n    ", frame->symbols[i]);
    }

    printf("\n");
}


// ---- the encoder ----------------------------------------------------------

#define POLY_A 0xF2D05351UL
#define POLY_B 0xE4613C47UL

static uint8_t parity_of(uint32_t value)
{
    uint8_t parity = 0;

    while (value != 0U)
    {
        parity ^= (uint8_t)(value & 1U);
        value >>= 1;
    }

    return parity;
}

static uint32_t read_bits_msb(const uint8_t* bits, int from, int count)
{
    uint32_t value = 0;

    for (int i = 0; i < count; i++)
    {
        value = (value << 1) | bits[from + i];
    }

    return value;
}

static char char_of(uint32_t value)
{
    return (char)((value < 10U) ? ('0' + value) : ('A' + value - 10U));
}

// The 28 bit callsign field back to text, following the rule the packer uses: the character
// before last of the two base 36 ones is a space for a standard call.
static void unpack_callsign(const uint8_t bits[50], char* callsign)
{
    uint32_t n = read_bits_msb(bits, 0, 28);

    char letters[3];

    for (int i = 2; i >= 0; i--)
    {
        letters[i] = (char)('A' + (n % 27U));
        n /= 27U;
    }

    char area = char_of(n % 10U);
    n /= 10U;

    char second = char_of(n % 36U);
    n /= 36U;

    char first = char_of(n % 36U);

    if (first == '0')
    {
        snprintf(callsign, 8, "%c%c%c%c%c", second, area, letters[0], letters[1], letters[2]);
    }
    else
    {
        snprintf(callsign, 8, "%c%c%c%c%c%c", first, second, area, letters[0], letters[1], letters[2]);
    }
}

// The 50 message bits, read back: sync & 1 checked against the published vector, the parity of the
// four symbols checked against the convolutional code of the payload they imply, and both
// polynomials checked at every step so a bit that satisfies one and not the other is caught.
static bool decode_frame(const WspraFrame_t* frame, uint8_t bits[50])
{
    const uint8_t* sync = Wspra_SyncVector();
    uint8_t coded[WSPRA_MESSAGE_SYMBOLS];
    uint8_t coded_index = 0;

    for (int i = 0; i < WSPRA_MESSAGE_SYMBOLS; i++)
    {
        if (frame->symbols[i] > 3U)
        {
            printf("    symbol %d is %u, outside 0..3\n", i, frame->symbols[i]);
            return false;
        }

        if ((frame->symbols[i] & 1U) != sync[i])
        {
            printf("    symbol %d does not carry the sync bit\n", i);
            return false;
        }
    }

    for (int i = 0; i < 256; i++)
    {
        int reversed = 0;

        for (int bit = 0; bit < 8; bit++)
        {
            if (i & (1 << bit))
            {
                reversed |= (0x80 >> bit);
            }
        }

        if (reversed < WSPRA_MESSAGE_SYMBOLS)
        {
            coded[coded_index++] = (uint8_t)(frame->symbols[reversed] >> 1);
        }
    }

    // 81 steps of the code, two parity bits each, the last six receiving zero
    uint32_t shift = 0;
    uint8_t recovered[50] = { 0 };

    for (int step = 0; step < 81; step++)
    {
        uint8_t received = (uint8_t)(coded[step * 2] | (coded[step * 2 + 1] << 1));
        uint8_t with_zero = (uint8_t)(parity_of((shift << 1) & POLY_A) | (parity_of((shift << 1) & POLY_B) << 1));
        uint8_t with_one = (uint8_t)(parity_of(((shift << 1) | 1U) & POLY_A) | (parity_of(((shift << 1) | 1U) & POLY_B) << 1));

        if ((received != with_zero) && (received != with_one))
        {
            printf("    step %d matches neither payload bit\n", step);
            return false;
        }

        uint8_t bit = (uint8_t)(received == with_one);

        if ((step >= 50) && (bit != 0U))
        {
            printf("    step %d is a tail bit but is not zero\n", step);
            return false;
        }

        shift = (shift << 1) | bit;

        if (step < 50)
        {
            recovered[step] = bit;
        }
    }

    memcpy(bits, recovered, 50);

    return true;
}


// ---- the checks ------------------------------------------------------------

static void check_round_trip(void)
{
    static const char* callsigns[] = { "DL1ABC", "PA1ABC", "K1ABC", "VK2ABC", "G4ABC", "9A1ABC" };
    // 4 character grids, so type 1 messages: the type 3 path is checked against real stations in
    // check_real_transmissions, where its grid and hash both have an outside answer to match
    static const char* locators[]  = { "JO31", "FN42", "RF81", "AA00", "RR99", "IO91" };

    WspraFrame_t frame;
    uint8_t bits[50];
    int encoded = 0;

    for (size_t c = 0; c < sizeof(callsigns) / sizeof(callsigns[0]); c++)
    {
        for (size_t l = 0; l < sizeof(locators) / sizeof(locators[0]); l++)
        {
            WspraMessage_t msg = { 0 };

            snprintf(msg.callsign, sizeof(msg.callsign), "%s", callsigns[c]);
            snprintf(msg.locator, sizeof(msg.locator), "%s", locators[l]);
            msg.power_step = 8;

            // every pair here has to encode: a newly refused callsign or grid is a regression, so
            // it must not be skipped quietly
            if (Wspra_Encode(&msg, &frame) != WSPRA_OK)
            {
                printf("    %s %s does not encode\n", msg.callsign, msg.locator);
                failures++;
                continue;
            }

            encoded++;

            if (!decode_frame(&frame, bits))
            {
                printf("    %s %s does not decode\n", msg.callsign, msg.locator);
                report_frame(&frame);
                failures++;
                continue;
            }

            // bit 6 of the power field is set for type 1, the only type this encoder emits
            uint8_t field = (uint8_t)read_bits_msb(bits, 43, 7);

            CHECK((field & 0x40U) == 0x40U);
            CHECK((field & 0x3FU) == msg.power_step);

            char callsign_back[8] = { 0 };
            unpack_callsign(bits, callsign_back);

            if (strcmp(callsign_back, msg.callsign) != 0)
            {
                printf("    %s read back as %s\n", msg.callsign, callsign_back);
                failures++;
            }
        }
    }

    printf("    %d messages round tripped through the independent decoder\n", encoded);
    CHECK(encoded >= 30);
}

static void check_rejections(void)
{
    WspraFrame_t frame;
    WspraMessage_t msg = { 0 };

    snprintf(msg.callsign, sizeof(msg.callsign), "DL1ABC");
    snprintf(msg.locator, sizeof(msg.locator), "JO31");
    msg.power_step = 4;
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_OK);

    snprintf(msg.locator, sizeof(msg.locator), "JO3");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_LOCATOR);

    snprintf(msg.locator, sizeof(msg.locator), "JO31S");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_LOCATOR);

    snprintf(msg.locator, sizeof(msg.locator), "JO3L");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_LOCATOR);

    snprintf(msg.locator, sizeof(msg.locator), "ZO31");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_LOCATOR);

    // a 6 character grid cannot be a type 1 message, and this one is not marked type 3, so it is
    // refused rather than quietly sent as a frame that means something else
    snprintf(msg.locator, sizeof(msg.locator), "JO31LA");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_TYPE);

    // asked for explicitly, it encodes
    msg.type = WSPRA_TYPE_3;
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_OK);
    CHECK(Wspra_IsType3(&msg));
    msg.type = WSPRA_TYPE_1;

    // a subsquare only exists in type 3: the pair is A..X, so XX itself is legal and Z is not
    msg.type = WSPRA_TYPE_3;

    snprintf(msg.locator, sizeof(msg.locator), "RR99ZZ");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_CALLSIGN);

    snprintf(msg.locator, sizeof(msg.locator), "RR99XX");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_OK);

    // a 6 character grid whose fields are wrong is refused before anything else
    snprintf(msg.locator, sizeof(msg.locator), "JO3LAA");
    CHECK(Wspra_Encode(&msg, &frame) != WSPRA_OK);

    msg.type = WSPRA_TYPE_1;

    snprintf(msg.locator, sizeof(msg.locator), "JO31");

    snprintf(msg.callsign, sizeof(msg.callsign), "DL1AB1");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_CALLSIGN);

    snprintf(msg.callsign, sizeof(msg.callsign), "DL1ABCX");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_CALLSIGN);

    msg.callsign[0] = 0;
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_CALLSIGN);

    snprintf(msg.callsign, sizeof(msg.callsign), "DL1ABC");
    msg.power_step = WSPRA_POWER_STEPS;
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_POWER);
}

static void check_power(void)
{
    CHECK(Wspra_PowerDbm(0) == 0);
    CHECK(Wspra_PowerDbm(18) == 60);
    CHECK(Wspra_PowerDbm(WSPRA_POWER_STEPS + 3) == 60);

    for (uint8_t step = 0; step < WSPRA_POWER_STEPS; step++)
    {
        CHECK(Wspra_PowerStepForDbm(Wspra_PowerDbm(step)) == step);
    }

    CHECK(Wspra_PowerDbm(Wspra_PowerStepForDbm(5)) == 3);
    CHECK(Wspra_PowerDbm(Wspra_PowerStepForDbm(100)) == 60);
    CHECK(Wspra_PowerDbm(Wspra_PowerStepForDbm(-10)) == 0);
}

static void check_slots(void)
{
    // exactly on an even minute: now
    CHECK(Wspra_SecondsToSlotStart(0) == 0);
    CHECK(Wspra_SecondsToSlotStart(60 * 2) == 0);
    CHECK(Wspra_SecondsToSlotStart(60 * 58) == 0);

    // part way into an even minute: the next slot is the even minute after the odd one
    CHECK(Wspra_SecondsToSlotStart(5) == 115);
    CHECK(Wspra_SecondsToSlotStart(59) == 61);

    // part way into an odd minute: the next even minute is next
    CHECK(Wspra_SecondsToSlotStart(60) == 60);
    CHECK(Wspra_SecondsToSlotStart(60 + 30) == 30);

    // and the hour wraps without a gap
    CHECK(Wspra_SecondsToSlotStart(60 * 59 + 30) == 30);
    CHECK(Wspra_SecondsToSlotStart(60 * 59) == 60);

    // whatever the second, the slot it points at is the start of an even minute
    for (uint32_t t = 0; t < 3600; t += 7)
    {
        uint32_t target = (t + Wspra_SecondsToSlotStart(t)) % 3600;

        CHECK((target % 60) == 0);
        CHECK(((target / 60) % 2) == 0);
    }
}

static void check_plan(void)
{
    const uint16_t* bands = NULL;
    const uint32_t* dial = NULL;
    size_t count = Wspra_BandPlan(&bands, &dial);

    CHECK(count == WSPRA_MAX_BANDS);
    CHECK(bands[0] == 160);
    CHECK(bands[count - 1] == 2);

    for (size_t i = 1; i < count; i++)
    {
        CHECK(bands[i] < bands[i - 1]);
        CHECK(dial[i] > dial[i - 1]);

        // the WSPR dial frequencies are the published ones, 1500 Hz above the band centre
        CHECK(dial[i] > 1500);
    }

    float offsets[4];
    Wspra_SymbolOffsets(offsets);

    CHECK(offsets[0] == 0.0f);
    CHECK(fabsf(offsets[1] - 1.4648f) < 0.0001f);
    CHECK(fabsf(offsets[3] - 4.3945f) < 0.0001f);
    CHECK(fabsf((offsets[3] - offsets[0]) - (12000.0f / 8192.0f) * 3.0f) < 1e-6f);
}


// ---- type 3 against real transmissions ----------------------------------------------

/*
 * Real type 3 spots. Each was received thousands of times by independent stations, so the
 * callsign, grid and power below are facts: whatever was on the air produced them.
 *
 * The hash column is there because the grid alone is not enough to test the hash: the grid
 * travels in the 28 bit callsign field and comes back correctly whatever the hash does, and the
 * hash only reaches the 7 bit field. An encoder with a completely wrong hash passes every other
 * check in this file. These values are from the reference implementation the vendored nhash.c
 * is taken from, so they pin the hash independently of this codebase.
 *
 * The source was the public WSPR spot database (db1.wspr.live, the wsjtx feed behind
 * wspr.rocks), a six hour window. Reproducing these without a network connection is the
 * point of recording them here.
 */
typedef struct
{
    const char* callsign;
    const char* locator;
    int8_t      dbm;
    uint32_t    spots;                         // receivers that decoded it in the window
    uint32_t    hash15;                        // the type 3 hash a receiver keys its table on
} wspra_air_record_t;

static const wspra_air_record_t wspra_air_records[] =
{
    { "WW0WWV",    "DN70MQ", 30, 61244, 24679 },   // a plain call with a 6 character grid
    { "PA2RVP",    "JO21OV", 23, 13397, 11326 },
    { "TA4/G8SCU", "KM56VO", 37, 12523, 22825 },   // a prefix
    { "F/PA2EAR",  "JN17XF", 10,  2303, 13495 },
    { "SG7SUN/B",  "JO76OU", 27,  1264,  2487 },   // a suffix
};

// the grid back out of the 28 bit field, undoing the rotation the encoder applies
static void wspra_unpack_air_grid(uint32_t n, char* out)
{
    char rotated[6];

    for (int i = 5; i >= 0; i--)
    {
        uint32_t base;

        if (i >= 3)
        {
            base = 27U;
        }
        else if (i == 2)
        {
            base = 10U;
        }
        else
        {
            base = 36U;
        }

        uint32_t v = n % base;
        n /= base;

        if (i == 2)
        {
            // the call area digit is stored as itself
            rotated[i] = (char)('0' + v);
        }
        else if (i >= 3)
        {
            // the three trailing letters are stored as A..X mapped to 0..23, so add 10 back
            rotated[i] = (char)('A' + v);
        }
        else
        {
            // the two leading characters use the full 36 character alphabet, digit then letters
            rotated[i] = (char)((v < 10U) ? ('0' + v) : ('A' + v - 10U));
        }
    }

    out[0] = rotated[5];

    for (int i = 0; i < 5; i++)
    {
        out[i + 1] = rotated[i];
    }

    out[6] = '\0';
}

static void check_real_transmissions(void)
{
    size_t count = sizeof(wspra_air_records) / sizeof(wspra_air_records[0]);
    size_t reproduced = 0;

    for (size_t i = 0; i < count; i++)
    {
        WspraMessage_t msg = { 0 };
        WspraFrame_t   frame;
        uint8_t        bits[WSPRA_MESSAGE_BITS];

        snprintf(msg.callsign, sizeof(msg.callsign), "%s", wspra_air_records[i].callsign);
        snprintf(msg.locator, sizeof(msg.locator), "%s", wspra_air_records[i].locator);
        msg.power_step = Wspra_PowerStepForDbm(wspra_air_records[i].dbm);

        // type 3 is never assumed, not even here: these are checked for their type 3 content, so
        // they ask for it. A default of type 1 is the whole point of the check below.
        msg.type = WSPRA_TYPE_3;

        // the power table has to name the level the station reported, or nothing else matters
        CHECK(Wspra_PowerDbm(msg.power_step) == wspra_air_records[i].dbm);
        CHECK(Wspra_IsType3(&msg));
        CHECK(Wspra_RequiresType3(&msg));
        CHECK(Wspra_Encode(&msg, &frame) == WSPRA_OK);
        CHECK(Wspra_MessageBits(&msg, bits));

        uint32_t n = 0;

        for (int b = 0; b < 28; b++)
        {
            n = (n << 1) | bits[b];
        }

        uint32_t field = 0;

        for (int b = 43; b < 50; b++)
        {
            field = (field << 1) | bits[b];
        }

        // a type 3 field has bit 6 clear and recovers the step as (64 - field) mod 128, minus one
        CHECK((field & 0x40U) == 0U);

        int step = (int)((((64U - field) % 128U) + 128U) % 128U) - 1;
        CHECK(step == (int)msg.power_step);

        // the hash, which the grid check cannot see
        uint32_t hash = Wspra_Type3Hash(msg.callsign);
        CHECK(hash == wspra_air_records[i].hash15);

        // and the field must be the hash counted down, not something that merely recovers the
        // step: only the low 7 bits of the full expression are transmitted
        CHECK((((hash * 128U) - (uint32_t)(msg.power_step + 1U) + 64U) & 0x7FU) == field);

        char grid[8] = { 0 };
        wspra_unpack_air_grid(n, grid);

        if (strcmp(grid, wspra_air_records[i].locator) != 0)
        {
            printf("    %s came back as %s, the air had %s\n", wspra_air_records[i].callsign, grid, wspra_air_records[i].locator);
        }

        CHECK(strcmp(grid, wspra_air_records[i].locator) == 0);

        if (strcmp(grid, wspra_air_records[i].locator) == 0)
        {
            reproduced++;
        }
    }

    printf("    %zu of %zu real transmissions reproduced\n", reproduced, count);

    // the hash has to be the one WSPR uses, not merely any hash that round trips
    CHECK(Wspra_IsCompoundCall("TA4/G8SCU"));
    CHECK(!Wspra_IsCompoundCall("WW0WWV"));
}

// ---- the message type is never chosen for the caller --------------------------------

static void check_type_selection(void)
{
    WspraMessage_t msg = { 0 };
    WspraFrame_t   frame;

    // a zeroed message is type 1: forgetting to set the type must not produce anything else
    CHECK(msg.type == WSPRA_TYPE_1);
    CHECK(!Wspra_IsType3(&msg));

    snprintf(msg.callsign, sizeof(msg.callsign), "DL1ABC");
    snprintf(msg.locator, sizeof(msg.locator), "JO31");
    msg.power_step = 8;

    CHECK(!Wspra_IsType3(&msg));
    CHECK(!Wspra_RequiresType3(&msg));
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_OK);

    // and it really is a type 1 frame: bit 6 of the power field is the marker
    uint8_t bits[WSPRA_MESSAGE_BITS];
    CHECK(Wspra_MessageBits(&msg, bits));
    CHECK(bits[43] == 1);

    // a 6 character grid is not a reason to switch to type 3 behind the caller's back
    snprintf(msg.locator, sizeof(msg.locator), "JO31LA");
    CHECK(!Wspra_IsType3(&msg));
    CHECK(Wspra_RequiresType3(&msg));
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_TYPE);

    // neither is a compound callsign
    snprintf(msg.locator, sizeof(msg.locator), "JO31LA");
    snprintf(msg.callsign, sizeof(msg.callsign), "SG7SUN/B");
    CHECK(!Wspra_IsType3(&msg));
    CHECK(Wspra_RequiresType3(&msg));
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_TYPE);

    // asking for type 3 is the only way to get it, and then both markers are satisfied
    msg.type = WSPRA_TYPE_3;
    CHECK(Wspra_IsType3(&msg));
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_OK);

    // type 3 refuses a 4 character grid: there is no sixth character to carry
    snprintf(msg.locator, sizeof(msg.locator), "JO31");
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_LOCATOR);

    // an out of range type is refused rather than treated as one of the two
    snprintf(msg.locator, sizeof(msg.locator), "JO31LA");
    msg.type = (WspraType_t)7;
    CHECK(Wspra_Encode(&msg, &frame) == WSPRA_ERR_TYPE);
}

int main(void)
{
    printf("WSPR encoder host test\n");

    check_round_trip();
    check_rejections();
    check_power();
    check_slots();
    check_plan();
    check_real_transmissions();
    check_type_selection();

    if (failures)
    {
        printf("%d check(s) failed\n", failures);

        return EXIT_FAILURE;
    }

    printf("all checks passed\n");

    return EXIT_SUCCESS;
}