/**
 * feeder_types.h - feeder designs and where their pockets are
 * -----------------------------------------------------------------------------
 * A feeder file names its design ("type = ws2812"). With the nozzle taught on
 * the feeder's reference dot ("dot = x, y", FEEDER DOT) the pockets are
 * calculated from the back of the opening (the end at the upright): the last
 * pocket's back edge on the opening's back edge, then one pitch forward each
 * while the pocket is still completely open; listed front first. Feeder coordinates (the CAD's): X from the feeder's
 * front tip back towards the upright, Y across. To machine X / Y:
 * feeder_mirror flips Y, then feeder_turn turns it (degrees, from machine +X
 * towards +Y). Without a type the pockets are taught one by one (as before).
 * -----------------------------------------------------------------------------
 */
#pragma once

#include <stdint.h>

struct Pocket;

struct FeederType
{
    const char *id;   // in the feeder file
    const char *name; // shown
    float dotX, dotY; // the reference dot the nozzle is taught on
    float line;       // pocket centre line (Y)
    float pitch;      // pocket to pocket along the tape
    float size;       // pocket length along the tape: it counts when it is completely open
    float win0, win1; // the opening (pick window), X
    uint8_t teethPerPocket; // feed wheel teeth (= sprocket holes, 4 mm) per pocket: an advance moves all the pockets on
};

namespace feederTypes
{
    uint8_t count();
    const FeederType &at(uint8_t i);
    const FeederType *find(const char *id); // nullptr: none / unknown
    // Pockets from the back of the opening, listed front first: their X in feeder coordinates. Count (max at most).
    uint8_t pocketsX(const FeederType &t, float *x, uint8_t max);
    // Machine X / Y of the pockets from the dot's machine position. Count.
    uint8_t pockets(const FeederType &t, float dotX, float dotY, Pocket *out, uint8_t max);
}
