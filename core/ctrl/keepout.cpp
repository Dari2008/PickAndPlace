#include "keepout.h"
#include <Arduino.h>
#include <SdFat.h>

#include "nozzles.h"
#include "settings/general_settings.h"
#include "../octo/octopus.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

Keepout keepout;

namespace
{
    const float EPS = 0.02f; // mm

    bool isWord(const std::string &line, const char *w)
    {
        const size_t n = strlen(w);
        return line.size() >= n && strncasecmp(line.c_str(), w, n) == 0 && (line.size() == n || line[n] == ' ');
    }

    bool key(const std::string &line, const char *k, float &v)
    {
        std::istringstream is(line);
        std::string w;
        while (is >> w)
        {
            const size_t eq = w.find('=');
            if (eq != std::string::npos && strcasecmp(w.substr(0, eq).c_str(), k) == 0)
            {
                v = strtof(w.c_str() + eq + 1, nullptr);
                return true;
            }
        }
        return false;
    }

    struct Tip
    {
        float x, y, h;
    };

    Tip tipAt(const float p[3], bool paste)
    {
        if (paste)
            return {p[0] + settings.head1Offset[0], p[1] + settings.head1Offset[1], settings.reach(0) - p[2]};
        return {p[0] + nozzles.offsetX(), p[1] + nozzles.offsetY(), settings.reach(1) + nozzles.offsetZ() + p[2]};
    }

    // The part t0 .. t1 (0 .. 1) of a-b inside the rectangle
    bool clip(const Tip &a, const Tip &b, float x1, float y1, float x2, float y2, float &t0, float &t1)
    {
        t0 = 0, t1 = 1;
        const float d[2] = {b.x - a.x, b.y - a.y}, p[2] = {a.x, a.y}, lo[2] = {x1, y1}, hi[2] = {x2, y2};
        for (int i = 0; i < 2; i++)
        {
            if (fabsf(d[i]) < 1e-6f)
            {
                if (p[i] <= lo[i] + EPS || p[i] >= hi[i] - EPS)
                    return false;
                continue;
            }
            float u = (lo[i] + EPS - p[i]) / d[i], v = (hi[i] - EPS - p[i]) / d[i];
            if (u > v)
                std::swap(u, v);
            t0 = std::max(t0, u), t1 = std::min(t1, v);
        }
        return t0 <= t1;
    }
}

bool Keepout::active() { return any_; }

std::vector<KeepoutZone> Keepout::zones()
{
    std::lock_guard<std::mutex> l(m_);
    return zones_;
}

void Keepout::set(const std::vector<KeepoutZone> &z)
{
    std::lock_guard<std::mutex> l(m_);
    zones_ = z;
    bool any = false;
    for (const KeepoutZone &k : zones_)
        any |= k.on && k.complete();
    any_ = any;
}

std::string Keepout::blockedBy()
{
    std::lock_guard<std::mutex> l(m_);
    return blockedBy_;
}

void Keepout::jogBlocked(const std::string &why)
{
    std::lock_guard<std::mutex> l(m_);
    blockedBy_ = why;
    blockedMs_ = millis() | 1;
}

float Keepout::clearHeight(bool paste)
{
    float h = KeepoutZone::OFF;
    for (const KeepoutZone &z : zones())
        if (z.on && z.complete())
            h = std::max(h, paste ? z.paste : z.nozzle);
    return h;
}

bool Keepout::segment(const float a[3], const float b[3], std::string &err)
{
    if (!any_)
        return true;
    const bool xyMove = hypotf(b[0] - a[0], b[1] - a[1]) > 0.005f;
    for (const KeepoutZone &z : zones())
    {
        if (!z.on || !z.complete())
            continue;
        const float x1 = std::min(z.x1, z.x2), x2 = std::max(z.x1, z.x2), y1 = std::min(z.y1, z.y2), y2 = std::max(z.y1, z.y2);
        for (int paste = 0; paste < 2; paste++)
        {
            const float limit = paste ? z.paste : z.nozzle;
            if (limit <= KeepoutZone::OFF + 0.1f)
                continue;
            const Tip ta = tipAt(a, paste), tb = tipAt(b, paste);
            float t0, t1;
            if (!clip(ta, tb, x1, y1, x2, y2, t0, t1))
                continue;
            const float h0 = ta.h + t0 * (tb.h - ta.h), h1 = ta.h + t1 * (tb.h - ta.h);
            if (std::min(h0, h1) >= limit - EPS)
                continue;
            // Already in there too low (zone just switched on, carried over it by hand): up is always allowed;
            // at level it can't go higher, then the way out is
            const bool inside = t0 <= 0 && ta.h < limit - EPS;
            if (inside && !xyMove && tb.h > ta.h)
                continue;
            if (inside && fabsf(a[2]) < 0.1f && fabsf(b[2]) < 0.1f && t1 < 1)
                continue;
            char t[128];
            snprintf(t, sizeof(t), "keep-out zone %s: %s must stay %.1f mm above the worktop", z.name.c_str(), paste ? "paste tip" : "nozzle", (double)limit);
            err = t;
            return false;
        }
    }
    return true;
}

// Line on its way to the Octopus. False + err: refused.
bool Keepout::guard(std::string &line, std::string &err, bool jog)
{
    if (isWord(line, "POS"))
        return true; // asked by the guard itself, too
    const bool move = isWord(line, "MOVE"), rel = isWord(line, "JOG"), probe = isWord(line, "PROBE");
    float pz;
    if (isWord(line, "JOGV"))
    {
        {
            std::lock_guard<std::mutex> l(pm_);
            plannedOk_ = false;
        }
        if (any_)
            guardJogV(line);
        return true;
    }
    if (!move && !rel && !(probe && key(line, "z", pz)))
    {
        // Everything that moves or sets X / Y / Z in another way
        for (const char *w : {"HOME", "HALT", "ESTOP", "SETPOS", "PROBE", "SGTEST", "FINDLEN", "CLEAR", "MOTORS", "MOTOR", "DEFAULTS", "DFU"})
            if (isWord(line, w))
            {
                std::lock_guard<std::mutex> l(pm_);
                plannedOk_ = false;
            }
        return true;
    }
    const OctoStatus s = octo.status();
    if (!any_ || !s.valid || !s.homed)
    {
        std::lock_guard<std::mutex> l(pm_);
        plannedOk_ = false;
        return true;
    }
    bool known;
    float a[3];
    {
        std::lock_guard<std::mutex> l(pm_);
        known = plannedOk_;
        memcpy(a, planned_, sizeof(a));
    }
    if (!known)
    {
        a[0] = s.pos[OX], a[1] = s.pos[OY], a[2] = s.pos[OZ];
        if (!jog)
        {
            octo.call("WAIT", 120000);            // POS is where it is now, not the end of the queue
            const OctoReply r = octo.call("POS"); // the status may be 50 ms old
            if (const Record *p = r.first("pos"))
                a[0] = p->num("x", a[0]), a[1] = p->num("y", a[1]), a[2] = p->num("z", a[2]);
        }
    }
    float b[3] = {a[0], a[1], a[2]}, v;
    static const char *const K[3] = {"x", "y", "z"};
    for (int i = 0; i < 3; i++)
        if (key(line, K[i], v))
            b[i] = rel ? a[i] + v : v;
    if (rel) // the board stops a jog at the end of travel
        for (int i = 0; i < 2; i++)
        {
            const float end = octo.valueNum(i ? "travel_y" : "travel_x", 0);
            if (end > 0)
                b[i] = std::min(std::max(b[i], 0.0f), end);
        }
    const bool local = pass_ > 0 && hypotf(b[0] - a[0], b[1] - a[1]) <= pass_;
    if (!local && !segment(a, b, err))
        return false;
    std::lock_guard<std::mutex> l(pm_);
    memcpy(planned_, b, sizeof(b));
    plannedOk_ = !probe; // a probe stops somewhere on the way
    return true;
}

// Joystick: where it would be when it stops from this speed (status age, queue, braking); the axes that lead into
// a zone are left out
void Keepout::guardJogV(std::string &line)
{
    const OctoStatus s = octo.status();
    if (!s.valid || !s.homed)
        return;
    float v[3] = {0, 0, 0};
    static const char *const K[3] = {"x", "y", "z"};
    bool any = false;
    for (int i = 0; i < 3; i++)
        any |= key(line, K[i], v[i]) && v[i] != 0;
    if (!any)
        return;
    const float a[3] = {s.pos[OX], s.pos[OY], s.pos[OZ]};
    std::string why, first;
    auto fine = [&](bool x, bool y, bool z) {
        const bool use[3] = {x, y, z};
        float b[3];
        for (int i = 0; i < 3; i++)
        {
            const float acc = std::max(1.0f, octo.valueNum(std::string("accel_") + K[i], 500));
            b[i] = a[i] + (use[i] ? v[i] * (0.25f + 1.3f * fabsf(v[i]) / (2 * acc)) : 0);
            if (use[i] && v[i] != 0) // at least a little ahead, also when creeping
                b[i] += copysignf(0.1f, v[i]);
        }
        return segment(a, b, why);
    };
    if (fine(true, true, true))
        return;
    first = why;
    char t[96];
    bool use[3] = {false, false, false};
    if (v[0] != 0 && fine(true, false, false))
        use[0] = true;
    else if (v[1] != 0 && fine(false, true, false))
        use[1] = true;
    // Same axis words as before, zero where it may not go
    t[0] = '\0';
    size_t n = snprintf(t, sizeof(t), "JOGV");
    for (int i = 0; i < 3; i++)
    {
        float dummy;
        if (key(line, K[i], dummy))
            n += snprintf(t + n, sizeof(t) - n, " %s=%.2f", K[i], (double)(use[i] ? v[i] : 0.0f));
    }
    line = t;
    jogBlocked(first);
}

void Keepout::rejected(const std::string &line)
{
    if (!isWord(line, "MOVE") && !isWord(line, "JOG"))
        return;
    std::lock_guard<std::mutex> l(pm_);
    plannedOk_ = false;
}

void Keepout::load()
{
    std::vector<KeepoutZone> list;
    std::ifstream f(sdfs_path("/keepout.txt"));
    std::string line;
    while (std::getline(f, line) && list.size() < MAX_ZONES)
    {
        KeepoutZone z;
        char name[32] = "";
        int on = 0;
        if (sscanf(line.c_str(), "zone %31s %f %f %f %f nozzle %f paste %f on %d", name, &z.x1, &z.y1, &z.x2, &z.y2, &z.nozzle, &z.paste, &on) != 8)
            continue;
        z.name = name, z.on = on;
        list.push_back(z);
    }
    set(list);
    octo.setGuard([this](std::string &l, std::string &err, bool jog) { return guard(l, err, jog); },
                  [this](const std::string &l) { rejected(l); });
}

bool Keepout::save()
{
    const std::string path = sdfs_path("/keepout.txt");
    {
        std::ofstream f(path + ".tmp");
        if (!f)
            return false;
        f << "# Keep-out zones: name x1 y1 x2 y2, lowest nozzle / paste tip height above the worktop (-50 = off)\n";
        for (const KeepoutZone &z : zones())
        {
            char t[160];
            snprintf(t, sizeof(t), "zone %s %.3f %.3f %.3f %.3f nozzle %.3f paste %.3f on %d\n", z.name.c_str(), (double)z.x1, (double)z.y1,
                     (double)z.x2, (double)z.y2, (double)z.nozzle, (double)z.paste, z.on);
            f << t;
        }
        if (!f.flush())
            return false;
    }
    return std::rename((path + ".tmp").c_str(), path.c_str()) == 0;
}
