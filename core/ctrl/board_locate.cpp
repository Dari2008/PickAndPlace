// Board position from its corners (board_locate.h)
#include "board_locate.h"
#include "settings/general_settings.h"
#include "mosfets.h"
#include "../octo/octopus.h"
#include "../vision/detect.h"
#include "../vision/vision.h"

#include <Arduino.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

BoardLocator boardLocator;

// A fitted rectangle may miss a measured corner by this much (mm): more = not a rectangle, wrong corner
static const float FIT_MAX = 1.0f;

BoardFit fitBoard(const float c[4][2])
{
    BoardFit f;
    auto len = [](const float *a, const float *b) { return hypotf(b[0] - a[0], b[1] - a[1]); };
    // board X from the bottom and top edge, board Y (turned back by 90 degrees) from the left and right edge
    float sx = 0, sy = 0;
    auto addDir = [&](const float *a, const float *b, bool turn) {
        const float l = std::max(len(a, b), 1e-6f);
        const float dx = (b[0] - a[0]) / l, dy = (b[1] - a[1]) / l;
        sx += turn ? dy : dx;
        sy += turn ? -dx : dy;
    };
    addDir(c[0], c[1], false);
    addDir(c[3], c[2], false);
    addDir(c[0], c[3], true);
    addDir(c[1], c[2], true);
    const float a = atan2f(sy, sx);
    f.w = (len(c[0], c[1]) + len(c[3], c[2])) / 2;
    f.h = (len(c[0], c[3]) + len(c[1], c[2])) / 2;
    if (f.w < 1 || f.h < 1)
    {
        f.error = "corners too close together";
        return f;
    }
    float mx = 0, my = 0;
    for (int i = 0; i < 4; i++)
        mx += c[i][0] / 4, my += c[i][1] / 4;
    const float ux = cosf(a), uy = sinf(a), vx = -uy, vy = ux;
    f.x = mx - ux * f.w / 2 - vx * f.h / 2;
    f.y = my - uy * f.w / 2 - vy * f.h / 2;
    f.angle = a * 180.0f / 3.14159265f;
    static const float S[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; i++)
    {
        const float px = f.x + ux * f.w * S[i][0] + vx * f.h * S[i][1];
        const float py = f.y + uy * f.w * S[i][0] + vy * f.h * S[i][1];
        f.err = std::max(f.err, hypotf(px - c[i][0], py - c[i][1]));
    }
    if (f.err > FIT_MAX)
    {
        char t[96];
        snprintf(t, sizeof(t), "the corners are no rectangle (%.2f mm off): photograph them again", f.err);
        f.error = t;
        return f;
    }
    f.ok = true;
    return f;
}

int BoardLocator::count() const
{
    int n = 0;
    for (int k = 0; k < 4; k++)
        n += (have_ >> k) & 1;
    return n;
}

void BoardLocator::add(int kind, float x, float y)
{
    if (kind < 0 || kind > 3)
        return;
    c_[kind][0] = x, c_[kind][1] = y;
    have_ |= 1 << kind;
}

std::string BoardLocator::names(int mask)
{
    std::string s;
    for (int k = 0; k < 4; k++)
        if ((mask >> k) & 1)
            s += (s.empty() ? "" : ",") + std::string(boardCornerName(k));
    return s.empty() ? "none" : s;
}

BoardFit BoardLocator::fit() const
{
    if (have_ != 15)
    {
        BoardFit f;
        f.error = "corners missing: " + names(15 & ~have_);
        return f;
    }
    return fitBoard(c_);
}

bool BoardLocator::shot(int &found, std::string &err)
{
    found = 0;
    // where the head really is (the joystick may still be braking)
    octo.call("WAIT", 60000);
    const OctoReply r = octo.call("POS");
    const Record *pos = r.first("pos");
    if (!pos)
        return err = "motion board: no position", false;
    const float camX = pos->num("x") + settings.camTopOffset[0], camY = pos->num("y") + settings.camTopOffset[1];
    mosfets.setLight(true, settings.lightTop / 100.0f);
    delay(settings.camSettleMs);
    std::vector<vision::BoardCorner> cs;
    const bool ok = vision::findBoardCorners(camX, camY, cs, err);
    mosfets.topLightIdle();
    if (!ok)
        return false;
    for (const vision::BoardCorner &c : cs)
    {
        add(c.kind, c.x, c.y);
        found |= 1 << c.kind;
    }
    return true;
}
