#include "feeder_types.h"
#include "feeder_store.h"
#include "general_settings.h"

#include <cmath>
#include <cstring>

// The WS2812B feeder (models/feeder): 12 mm tape, 8 mm pitch, pockets ~5.6 mm, pick window X 40..70; the front
// camera dot at X 4 / Y 16.25, the pocket line at Y 7.25. Pockets from the back of the window (user, 30 Nov 2026):
// X 67.2, 59.2, 51.2, 43.2 -> 4 open. 1 LED = 2 sprocket holes (= 2 feed wheel teeth; 4 teeth of the 15T input gear).
// The tape's standard is unknown: the type is named after the part.
static const FeederType TYPES[] = {
    {"ws2812", "WS2812 LED strip", 4.0f, 16.25f, 7.25f, 8.0f, 5.6f, 40.0f, 70.0f, 2},
};

namespace feederTypes
{
    uint8_t count() { return sizeof(TYPES) / sizeof(TYPES[0]); }
    const FeederType &at(uint8_t i) { return TYPES[i]; }

    const FeederType *find(const char *id)
    {
        if (!id || !*id)
            return nullptr;
        for (auto &t : TYPES)
            if (!strcasecmp(t.id, id))
                return &t;
        return nullptr;
    }

    uint8_t pocketsX(const FeederType &t, float *x, uint8_t max)
    {
        // how many fit, counted from the back edge; then listed front first
        const float back = t.win1 - t.size / 2;
        int n = 0;
        while (back - n * t.pitch - t.size / 2 >= t.win0 - 1e-4f)
            n++;
        if (n > max)
            n = max;
        for (int i = 0; i < n; i++)
            x[i] = back - (n - 1 - i) * t.pitch;
        return (uint8_t)n;
    }

    uint8_t pockets(const FeederType &t, float dotX, float dotY, Pocket *out, uint8_t max)
    {
        float x[MAX_POCKETS];
        const uint8_t n = pocketsX(t, x, max < MAX_POCKETS ? max : MAX_POCKETS);
        const float a = settings.feederTurn * (float)M_PI / 180.0f;
        const float c = cosf(a), s = sinf(a);
        for (uint8_t i = 0; i < n; i++)
        {
            const float dx = x[i] - t.dotX;
            float dy = t.line - t.dotY;
            if (settings.feederMirror)
                dy = -dy;
            out[i].x = dotX + dx * c - dy * s;
            out[i].y = dotY + dx * s + dy * c;
        }
        return n;
    }
}
