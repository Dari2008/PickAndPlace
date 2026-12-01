#include "nozzles.h"
#include "protocol/commands.h"
#include "keepout.h"
#include "settings/general_settings.h"
#include "../octo/octopus.h"
#include "../vision/vision.h"
#include "mosfets.h"
#include <motion.h>
#include "../link/record.h"
#include <SdFat.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

Nozzles nozzles;

int Nozzles::count() const { return std::max(0, std::min((int)settings.nozzleCount, MAX_NOZZLES)); }

bool Nozzles::slotXY(int n, float &x, float &y) const
{
    const int c = count();
    if (n < 1 || n > c)
        return false;
    x = settings.nozzleX[n - 1];
    y = settings.nozzleY;
    return x != 0; // nozzle_x_n 0 = not set
}

bool Nozzles::positionsSet(int target, std::string &err) const
{
    float x, y;
    for (int n : {mounted_, target})
        if (n > 0 && !slotXY(n, x, y))
        {
            err = "slot " + std::to_string(n) + " has no position (Nozzles > Slot " + std::to_string(n) + " X, Rack Y)";
            return false;
        }
    return true;
}

int Nozzles::find(const std::string &key) const
{
    if (key.empty())
        return 0;
    char *end = nullptr;
    const long n = strtol(key.c_str(), &end, 10);
    if (end && !*end)
        return n >= 0 && n <= count() ? (int)n : 0; // "0" = none
    for (int i = 0; i < count(); i++)
        if (!slots_[i].name.empty() && strcasecmp(slots_[i].name.c_str(), key.c_str()) == 0)
            return i + 1;
    return 0;
}

// <data>/nozzles.txt
//   mounted = 2
//   slot 1 name="CN040" dx=0 dy=0 dz=0
void Nozzles::load()
{
    loaded_ = true;
    for (auto &s : slots_)
        s = NozzleSlot();
    mounted_ = 0;
    std::ifstream f(sdfs_path("/nozzles.txt"));
    std::string line;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("mounted", 0) == 0)
        {
            const size_t eq = line.find('=');
            if (eq != std::string::npos)
                mounted_ = atoi(line.c_str() + eq + 1);
            continue;
        }
        int n = 0;
        if (sscanf(line.c_str(), "slot %d", &n) != 1 || n < 1 || n > MAX_NOZZLES)
            continue;
        NozzleSlot &s = slots_[n - 1];
        const size_t q1 = line.find("name=\"");
        if (q1 != std::string::npos)
        {
            const size_t q2 = line.find('"', q1 + 6);
            s.name = line.substr(q1 + 6, q2 == std::string::npos ? std::string::npos : q2 - q1 - 6);
        }
        const size_t dx = line.find(" dx="), dy = line.find(" dy="), dz = line.find(" dz=");
        if (dz != std::string::npos)
            s.dz = strtof(line.c_str() + dz + 4, nullptr);
        if (dx != std::string::npos)
            s.dx = strtof(line.c_str() + dx + 4, nullptr);
        if (dy != std::string::npos)
            s.dy = strtof(line.c_str() + dy + 4, nullptr);
    }
    if (mounted_ < 0 || mounted_ > MAX_NOZZLES)
        mounted_ = 0;
    // Simulation: the mounted nozzle is not in its slot
    simMask_ = 0xFF;
    if (mounted_)
        simMask_ &= ~(1u << (mounted_ - 1));
}

bool Nozzles::save()
{
    const std::string path = sdfs_path("/nozzles.txt");
    {
        std::ofstream f(path + ".tmp");
        if (!f)
            return false;
        f << "# Nozzle rack: names and tip offsets per slot, the nozzle on the head (written by pap-core)\n";
        f << "mounted = " << mounted_ << "\n";
        for (int i = 0; i < MAX_NOZZLES; i++)
        {
            char d[80];
            snprintf(d, sizeof(d), " dx=%.3f dy=%.3f dz=%.3f", slots_[i].dx, slots_[i].dy, slots_[i].dz);
            f << "slot " << (i + 1) << " name=\"" << slots_[i].name << "\"" << d << "\n";
        }
    }
    return std::rename((path + ".tmp").c_str(), path.c_str()) == 0;
}

void Nozzles::setMounted(int n)
{
    mounted_ = n < 0 || n > MAX_NOZZLES ? 0 : n;
    save();
}

bool Nozzles::readRaw(unsigned &raw)
{
    if (octo.simulated())
    {
        raw = simRaw_;
        return true;
    }
    const OctoReply r = octo.call("SENSORS", 2000);
    if (!r.ok || r.records.empty() || !r.records[0].integer("noz_ok"))
        return false;
    raw = 0;
    for (int i = 0; i < MAX_NOZZLES; i++)
    {
        char k[8];
        snprintf(k, sizeof(k), "noz%d", i + 1);
        if (r.records[0].integer(k))
            raw |= 1u << i;
    }
    return true;
}

bool Nozzles::readPresent(unsigned &mask)
{
    if (octo.simulated())
    {
        mask = simMask_;
        return true;
    }
    unsigned raw;
    if (!readRaw(raw))
        return false;
    // nozzle_sensor_invert = 0: bit set = nozzle in the slot
    if (settings.nozzleSensorInvert)
        raw = ~raw & 0xFF;
    mask = 0;
    for (int i = 0; i < MAX_NOZZLES; i++)
        if ((raw >> settings.nozzleBit[i]) & 1)
            mask |= 1u << i;
    return true;
}

bool Nozzles::slotShows(int slot, bool want, bool &there)
{
    const uint32_t t0 = millis();
    for (;;)
    {
        unsigned mask;
        if (!readPresent(mask))
            return false;
        there = (mask >> (slot - 1)) & 1;
        if (there == want || octo.simulated() || millis() - t0 >= SENSOR_SETTLE_MS)
            return true;
        delay(100);
    }
}

void NozzleLearn::start(unsigned raw, int slots)
{
    active_ = slots > 0;
    slots_ = slots > MAX_NOZZLES ? MAX_NOZZLES : slots;
    next_ = 1;
    base_ = last_ = raw & 0xFF;
    used_ = changed_ = 0;
    quiet_ = 0;
    for (int i = 0; i < 8; i++)
        held_[i] = flips_[i] = 0;
}

unsigned NozzleLearn::noisy() const
{
    unsigned m = 0;
    for (int i = 0; i < 8; i++)
        if (flips_[i] >= NOISY && !((used_ >> i) & 1))
            m |= 1u << i;
    return m;
}

NozzleLearn::Step NozzleLearn::feed(unsigned raw)
{
    if (!active_)
        return WAITING;
    raw &= 0xFF;
    const unsigned flipped = raw ^ last_;
    last_ = raw;
    unsigned lasting = 0, starting = 0;
    for (int i = 0; i < 8; i++)
    {
        const unsigned m = 1u << i;
        if (used_ & m)
            continue;
        if (flipped & m)
            flips_[i]++;
        held_[i] = ((raw ^ base_) & m) ? held_[i] + 1 : 0;
        if (held_[i] >= HOLD)
            lasting |= m;
        else if (held_[i] && flips_[i] < NOISY)
            starting |= m; // may become a second one: wait for it
    }
    if (quiet_ > 0)
    {
        // Let go, nozzle back, anything: go on from wherever it comes to rest
        for (int i = 0; i < 8; i++)
            if ((lasting >> i) & 1)
                held_[i] = 0;
        base_ = (base_ & ~lasting) | (raw & lasting);
        if (lasting)
            quiet_ = QUIET;
        else if (!starting)
            quiet_--;
        if (quiet_ > 0)
            return TWO_AT_ONCE;
        changed_ = 0;
        for (int &f : flips_)
            f = 0;
        return WAITING;
    }
    if (!lasting || starting)
        return WAITING;
    if (lasting & (lasting - 1))
    {
        changed_ = lasting;
        base_ = (base_ & ~lasting) | (raw & lasting);
        for (int &h : held_)
            h = 0;
        quiet_ = QUIET;
        return TWO_AT_ONCE;
    }
    int b = 0;
    while (!((lasting >> b) & 1))
        b++;
    bit_[next_ - 1] = b;
    used_ |= lasting;
    for (int i = 0; i < 8; i++)
        held_[i] = flips_[i] = 0;
    if (++next_ > slots_)
    {
        active_ = false;
        return FINISHED;
    }
    return ASSIGNED;
}

bool NozzleCurrent::set(int mA, std::string &err)
{
    if (mA > 0)
        raised_ = true; // even if it fails: switch back
    const bool normalCurrent = mA == 1;
    if (normalCurrent)
        mA = (int)octo.valueNum("tmc_cur_z", 600);
    char c[80];
    snprintf(c, sizeof(c), "TMC BOOST z %d%s%s", mA, mA > 0 && settings.nozzleFullstep ? " ms=1" : "",
             mA > 0 && settings.nozzleSpread ? " spread=1" : "");
    OctoReply r = octo.call(c, 10000);
    if (!r.ok && mA > 0 && r.error.find("usage") != std::string::npos)
    {
        // motion board firmware before 27 Nov 2026: no full steps / SpreadCycle, only the current
        if (normalCurrent)
            return raised_ = false, true;
        snprintf(c, sizeof(c), "TMC BOOST z %d", mA);
        r = octo.call(c, 10000);
    }
    if (!r.ok)
        return err = "Z motor current: " + (r.error.empty() ? std::string("motion board offline") : r.error), false;
    if (mA <= 0)
        raised_ = false;
    return true;
}

NozzleCurrent::~NozzleCurrent()
{
    if (raised_)
        octo.post("TMC BOOST z 0"); // still moving: the Octopus does it as soon as it stands
}

std::vector<NozzleStep> Nozzles::plan(int target) const
{
    std::vector<NozzleStep> p;
    const int from = mounted_;
    if (target == from)
        return p;
    const float safe = settings.nozzleSafeZ, sp = settings.nozzleSpeed, zsp = settings.nozzleSpeedZ; // sp: X / Y, zsp: Z
    const float sx = settings.nozzleSlide[0], sy = settings.nozzleSlide[1];
    const bool slide = fabsf(sx) > 0.001f || fabsf(sy) > 0.001f;
    int job = 0, jobSlot = 0;
    auto move = [&](float x, float y, float z, float speed, const char *what) {
        if (!p.empty() && p.back().kind == NozzleStep::MOVE && fabsf(p.back().x - x) < 0.001f && fabsf(p.back().y - y) < 0.001f &&
            fabsf(p.back().z - z) < 0.001f)
            return; // already there (e.g. push-off height = travel height)
        NozzleStep s{NozzleStep::MOVE};
        s.x = x, s.y = y, s.z = z, s.speed = speed;
        s.job = job, s.jobSlot = jobSlot, s.what = what;
        p.push_back(s);
    };
    auto expect = [&](int slot, bool present) {
        if (!settings.nozzleCheck)
            return;
        NozzleStep s{NozzleStep::EXPECT};
        s.slot = slot, s.present = present;
        p.push_back(s);
    };
    // Z motor for pushing on / off: current, full steps, SpreadCycle (on = false: normal again)
    const bool zMode = settings.nozzleCur >= 1 || settings.nozzleFullstep || settings.nozzleSpread;
    auto current = [&](float mA) {
        if (!zMode)
            return;
        NozzleStep s{NozzleStep::CURRENT};
        s.ms = mA >= 1 ? (uint32_t)mA : 0;
        p.push_back(s);
    };
    auto homeZ = [&] {
        if (!settings.nozzleHomeZ)
            return;
        NozzleStep h{NozzleStep::HOMEZ};
        h.job = job, h.jobSlot = jobSlot, h.what = "homing Z";
        p.push_back(h);
        // Homing ends at level: straight up to the travel height before anything moves sideways
        for (auto it = p.rbegin(); it != p.rend(); ++it)
            if (it->kind == NozzleStep::MOVE)
            {
                const float hx = it->x, hy = it->y;
                move(hx, hy, safe, zsp, "up to travel height");
                break;
            }
    };
    // Without homing Z: straight up to the travel height where it stands
    auto upToTravel = [&] {
        if (settings.nozzleHomeZ)
            return;
        for (auto it = p.rbegin(); it != p.rend(); ++it)
            if (it->kind == NozzleStep::MOVE)
            {
                const float hx = it->x, hy = it->y;
                move(hx, hy, safe, zsp, "up to travel height");
                break;
            }
    };
    auto mounted = [&](int slot) {
        NozzleStep s{NozzleStep::MOUNTED};
        s.slot = slot;
        p.push_back(s);
    };
    p.push_back(NozzleStep{NozzleStep::ROTATE0});
    float x, y;
    if (from && slotXY(from, x, y))
    {
        job = 1, jobSlot = from;
        // Put back: front, down to park, in at park, push-off (raised current), check the flag, out, home Z
        expect(from, false); // the slot must be free for it
        move(x + sx, y + sy, safe, 0, slide ? "to the front of the slot" : "over the slot");
        move(x + sx, y + sy, settings.nozzleZDrop, zsp, "down to park height");
        if (slide)
            move(x, y, settings.nozzleZDrop, sp, "straight into the slot");
        current(settings.nozzleCur >= 1 ? settings.nozzleCur : 1); // 1 = normal current, only the mode
        move(x, y, settings.nozzleZOff, zsp, "push-off height: the slot takes the nozzle");
        current(0);
        if (settings.nozzleOffCheck)
        {
            NozzleStep f{NozzleStep::ZFLAG};
            f.slot = from, f.job = job, f.jobSlot = jobSlot, f.what = "checking the seesaw flag";
            p.push_back(f);
        }
        if (slide)
            move(x + sx, y + sy, settings.nozzleZOff, sp, "out to the front");
        mounted(0);
        homeZ();
        upToTravel();
        expect(from, true);
    }
    if (target && slotXY(target, x, y))
    {
        job = 2, jobSlot = target;
        // Pick up: front at travel height, in over the slot, push-off height, push on (raised current), park, out
        expect(target, true);
        if (slide)
        {
            move(x + sx, y + sy, safe, 0, "to the front of the slot");
            move(x, y, safe, sp, "in over the slot at travel height");
        }
        else
            move(x, y, safe, 0, "over the slot");
        move(x, y, settings.nozzleZOff, zsp, "down to push-off height");
        current(settings.nozzleCur >= 1 ? settings.nozzleCur : 1);
        move(x, y, settings.nozzleZPick, zsp, "down: pushing on"); // pushed on
        NozzleStep w{NozzleStep::WAIT};
        w.ms = settings.nozzleWaitMs;
        p.push_back(w);
        move(x, y, settings.nozzleZDrop, zsp, "up to park height");
        current(0);
        if (slide)
            move(x + sx, y + sy, settings.nozzleZDrop, sp, "straight out to the front");
        else
            move(x, y, safe, zsp, "up to travel height");
        mounted(target);
        homeZ();
        upToTravel();
        expect(target, false);
        // Centre it: the bottom camera measures where the tip sits relative to the rotation centre
        if (settings.nozzleCalibrate && vision::available(vision::BOTTOM))
        {
            // camera height first, where it stands, then over the camera (the paste tip clears the frame)
            const float *c = settings.camBottomPos;
            float hx = c[0], hy = c[1];
            for (auto it = p.rbegin(); it != p.rend(); ++it)
                if (it->kind == NozzleStep::MOVE)
                {
                    hx = it->x, hy = it->y;
                    break;
                }
            const bool way = settings.camEntrySet(); // way in: down and up there, never over the camera
            if (way)
            {
                hx = settings.camBottomEntry[0], hy = settings.camBottomEntry[1];
                move(hx, hy, safe, 0, "to the camera way in");
            }
            move(hx, hy, c[2], 0, "down to the camera height");
            move(c[0], c[1], c[2], 0, "over the bottom camera");
            NozzleStep cal{NozzleStep::CALIBRATE};
            cal.slot = target;
            p.push_back(cal);
            if (way)
            {
                move(hx, hy, c[2], 0, "back to the camera way in");
                move(hx, hy, safe, 0, "up to travel height");
            }
            else
                move(c[0], c[1], safe, 0, "up to travel height");
        }
        // Tip height: touch the load cell (seesaw stops on contact)
        if (settings.nozzleTouchoff && settings.loadcell)
        {
            NozzleStep t{NozzleStep::TOUCHOFF};
            t.slot = target;
            p.push_back(t);
        }
    }
    return p;
}

void Nozzles::simApply(const NozzleStep &s)
{
    if (s.kind != NozzleStep::MOUNTED)
        return;
    if (mounted_)
        simMask_ |= 1u << (mounted_ - 1); // the old one stays in its slot
    if (s.slot)
        simMask_ &= ~(1u << (s.slot - 1)); // the new one leaves its slot
}

static std::string slotText(int n) { return "slot " + std::to_string(n); }

Nozzles::Progress Nozzles::progress()
{
    std::lock_guard<std::mutex> l(progressM_);
    return progress_;
}

void Nozzles::setProgress(const NozzleStep *s)
{
    std::lock_guard<std::mutex> l(progressM_);
    if (!s)
        progress_ = Progress();
    else if (s->job)
        progress_ = {s->job, s->jobSlot, s->what};
}

// Blocking version for commands (the controller thread waits; jobs use their own executor)
bool Nozzles::change(int target, std::string &err)
{
    if (target < 0 || target > count())
    {
        err = "no such nozzle slot";
        return false;
    }
    if (target != mounted_ && !positionsSet(target, err))
        return false;
    char cmd[96];
    NozzleCurrent zCurrent; // normal Z current again however this ends
    const uint32_t halts = commands::haltCount();
    KeepoutPass pass(rackReach());
    if (target != mounted_)
    {
        // Straight up before the way to the rack
        snprintf(cmd, sizeof(cmd), "MOVE z=%.3f", travelZ());
        const OctoReply r = octo.call(cmd, 60000);
        if (!r.ok || !octo.call("WAIT", 120000).ok)
            return err = r.error.empty() ? "move failed" : r.error, false;
    }
    struct Done
    {
        ~Done() { nozzles.setProgress(nullptr); }
    } done;
    for (const NozzleStep &s : plan(target))
    {
        setProgress(&s);
        if (commands::haltCount() != halts)
        {
            motion.invalidateTargets();
            return err = "stopped", false;
        }
        switch (s.kind)
        {
        case NozzleStep::ROTATE0:
        {
            const OctoReply r = octo.call("ROTATE 0", 30000);
            if (!r.ok)
                return err = r.error, false;
            break;
        }
        case NozzleStep::MOVE:
        {
            if (s.speed > 0)
                snprintf(cmd, sizeof(cmd), "MOVE x=%.3f y=%.3f z=%.3f speed=%.2f", s.x, s.y, s.z, s.speed);
            else
                snprintf(cmd, sizeof(cmd), "MOVE x=%.3f y=%.3f z=%.3f", s.x, s.y, s.z);
            OctoReply r = octo.call(cmd, 60000);
            if (r.ok)
                r = octo.call("WAIT", 120000);
            if (!r.ok)
            {
                motion.invalidateTargets();
                return err = r.error.empty() ? "move failed" : r.error, false;
            }
            break;
        }
        case NozzleStep::WAIT:
            delay(s.ms);
            break;
        case NozzleStep::CURRENT:
            if (!zCurrent.set((int)s.ms, err))
            {
                motion.invalidateTargets();
                return false;
            }
            break;
        case NozzleStep::HOMEZ:
            if (!homeZ(err))
                return false;
            break;
        case NozzleStep::CALIBRATE:
            if (!calibrate(s.slot, err))
            {
                motion.invalidateTargets();
                return false;
            }
            break;
        case NozzleStep::TOUCHOFF:
            if (!touchOff(s.slot, err))
                return false;
            break;
        case NozzleStep::ZFLAG:
            if (!pushedOff(s.slot, err))
            {
                motion.invalidateTargets();
                return false;
            }
            break;
        case NozzleStep::MOUNTED:
            if (octo.simulated())
                simApply(s);
            setMounted(s.slot);
            break;
        case NozzleStep::EXPECT:
        {
            bool there = false;
            if (!slotShows(s.slot, s.present, there))
                return err = "nozzle sensors not readable (tool changer board silent or Octopus offline)", false;
            if (there != s.present)
            {
                motion.invalidateTargets();
                err = s.present ? slotText(s.slot) + ": no nozzle seen in the slot"
                                : slotText(s.slot) + ": slot is not empty";
                return false;
            }
            break;
        }
        }
    }
    motion.invalidateTargets();
    return true;
}

bool Nozzles::pushedOff(int slot, std::string &err)
{
    delay(80); // settled
    const OctoReply r = octo.call("SENSORS", 5000);
    const Record *in = r.ok ? r.first("sensors") : nullptr;
    if (!in || !in->find("z_flag"))
        return err = "seesaw flag not readable (Octopus offline?)", false;
    if (in->flag("z_flag"))
        return err = slotText(slot) + ": nozzle did not come off (seesaw flag still seen at push-off height: Z lost steps)", false;
    return true;
}

bool Nozzles::homeZ(std::string &err)
{
    const OctoReply r = octo.call("HOME Z", 120000);
    if (!r.ok)
        return err = "Z homing after the nozzle change: " + (r.error.empty() ? std::string("motion board offline") : r.error), false;
    delay(120); // a fresh status with Z = 0
    motion.syncTargets();
    return true;
}

float Nozzles::travelZ() const { return fmaxf(0.0f, settings.nozzleSafeZ); }

float Nozzles::rackReach() const { return hypotf(settings.nozzleSlide[0], settings.nozzleSlide[1]) + 0.5f; }

bool Nozzles::putInto(int n, std::string &err)
{
    if (n < 1 || n > count())
        return err = "no such nozzle slot", false;
    if (!positionsSet(n, err))
        return false;
    if (settings.nozzleCheck)
    {
        bool there = false;
        if (!slotShows(n, false, there))
            return err = "nozzle sensors not readable (tool changer board silent or Octopus offline)", false;
        if (there)
            return err = slotText(n) + ": slot is not empty", false;
    }
    // From now on it belongs to that slot; then it is an ordinary "put back"
    if (mounted_ && mounted_ != n)
        std::swap(slots_[mounted_ - 1], slots_[n - 1]);
    setMounted(n);
    save();
    return change(0, err);
}

bool Nozzles::calibrate(int n, std::string &err)
{
    if (n < 1 || n > MAX_NOZZLES)
        return err = "no such slot", false;
    mosfets.bottomLight(false); // calibration colour; the top light goes dark by itself (Octopus)
    delay(settings.camSettleMs);
    float dx = 0, dy = 0;
    const bool ok = vision::measureNozzle(dx, dy, err);
    mosfets.setLight(false, 0);
    if (!ok)
        return false;
    slot(n).dx = dx;
    slot(n).dy = dy;
    save();
    return true;
}

float Nozzles::simTipDz(int n)
{
    static const float DZ[MAX_NOZZLES] = {0.10f, -0.15f, 0.22f, 0.0f, -0.08f, 0.30f, -0.20f, 0.05f};
    return n >= 1 && n <= MAX_NOZZLES ? DZ[n - 1] : 0.0f;
}

// Seesaw: head 2 (vacuum nozzle) goes down with negative Z, its tip is reach + z above the bed; the paste tip goes
// down with positive Z, reach - z. Two touches; contact = Z of the second, slow one. Each touch gives the first
// contact (z0, Octopus firmware from 28 Nov 2026): a spring-loaded tip touches long before the force reaches
// lc_trigger. The back-off before the slow touch is from that first contact, so the slow touch starts clear of
// the pad (else it would zero the load cell with the spring pressed in).
// reachNow = stored reach of what is on the head, plain = the one without a nozzle's own dz.
static bool touchPad(bool paste, float reachNow, float plain, float maxSpeed, float &contact, std::string &err)
{
    if (!settings.loadcell)
        return err = "no load cell (Settings > Load cell)", false;
    const float dn = paste ? 1.0f : -1.0f; // Z direction of that tip going down
    const float pad = settings.loadcellHeight;
    KeepoutPass pass(0.5f);
    const bool slow = maxSpeed > 0;
    // travel from level down to the contact if the stored height is right
    const float expect = fmaxf(0.0f, reachNow - pad);
    // slow: the whole way from level is probed (to loadcell_depth below the stored and the plain height), so a wrong
    // stored height can't ram the pad
    const float start = slow ? 0.0f : fmaxf(0.0f, expect - settings.loadcellBackoff - 2.0f);
    const float safe = slow || paste ? 0.0f : fmaxf(0.0f, fminf(-settings.nozzleSafeZ, start));
    const float fast = slow ? fminf(maxSpeed, settings.loadcellSpeed) : settings.loadcellSpeed;
    const float slowest = slow ? fminf(maxSpeed, settings.loadcellSlow) : settings.loadcellSlow;
    const uint32_t halts = commands::haltCount();
    // Z for the way there and back; may be above level (high rack)
    const float travel = settings.nozzleSafeZ > 0 ? settings.nozzleSafeZ : dn * safe;
    char c[128];
    auto run = [&](const char *line, bool wait) -> bool {
        if (commands::haltCount() != halts)
            return err = "stopped", false;
        OctoReply r = octo.call(line, 60000);
        if (r.ok && wait)
            r = octo.call("WAIT", 120000);
        if (!r.ok)
            err = r.error.empty() ? std::string("motion board offline") : r.error;
        return r.ok;
    };
    auto probe = [&](float down, float speed, float &at) {
        if (commands::haltCount() != halts)
            return err = "stopped", false;
        snprintf(c, sizeof(c), "PROBE z=%.3f speed=%.3f", dn * down, speed);
        const OctoReply r = octo.call(c, 300000);
        if (!r.ok)
            return err = r.error.empty() ? std::string("probe failed") : r.error, false;
        const Record *h = r.first("probe");
        if (!h || !h->flag("hit"))
            return err = paste ? "no contact with the load cell: check loadcell_x / _y / _height, the paste offset and worktop_z_paste"
                               : "no contact with the load cell: check loadcell_x / _y / _height and worktop_z_nozzle",
                   false;
        at = dn * (h->find("z0") ? h->num("z0") : h->num("z")); // first touch, else where it stopped
        return true;
    };
    float d1 = 0, d2 = 0;
    snprintf(c, sizeof(c), "SET lc_trigger %.0f", paste ? settings.lcTriggerPaste : settings.lcTriggerNozzle);
    bool ok = run(c, false);
    snprintf(c, sizeof(c), "MOVE z=%.3f", travel);
    ok = ok && run(c, true);
    // the pad position is the head's with the nozzle over it
    const float x = settings.loadcellPos[0] - (paste ? settings.head1Offset[0] : 0.0f);
    const float y = settings.loadcellPos[1] - (paste ? settings.head1Offset[1] : 0.0f);
    snprintf(c, sizeof(c), "MOVE x=%.3f y=%.3f", x, y);
    ok = ok && run(c, true);
    snprintf(c, sizeof(c), "MOVE z=%.3f", dn * start);
    ok = ok && run(c, true);
    // slow (at most 1 mm/s, stops on contact): 10 mm further than the stored height, so a stored worktop that is too
    // short can't hide the pad
    ok = ok && probe((slow ? fmaxf(expect, plain - pad) + 10.0f : expect) + settings.loadcellDepth, fast, d1);
    snprintf(c, sizeof(c), "MOVE z=%.3f speed=%.3f", dn * fmaxf(0.0f, d1 - settings.loadcellBackoff), fast);
    ok = ok && run(c, true);
    ok = ok && probe(d1 + 1.0f, slowest, d2);
    snprintf(c, sizeof(c), "MOVE z=%.3f speed=%.3f", travel, settings.loadcellSpeed); // up
    const bool up = run(c, true); // lift even after a failed touch
    motion.invalidateTargets();
    if (!ok || !up)
        return false;
    contact = dn * d2;
    return true;
}

bool Nozzles::touchOff(int n, std::string &err, float *reachOut, float *zOut, float maxSpeed)
{
    if (n < 0 || n > MAX_NOZZLES)
        return err = "no such slot", false;
    float z = 0;
    if (!touchPad(false, settings.reach(1), settings.reach(1), maxSpeed, z, err))
        return false;
    // the worktop Z of the nozzle (worktop_z_nozzle) for every nozzle, no per-nozzle dz
    const float reach = settings.loadcellHeight - z;
    settings.worktopZ[1] = -reach;
    settings.save();
    if (reachOut)
        *reachOut = reach;
    if (zOut)
        *zOut = z;
    return true;
}

bool Nozzles::touchOffPaste(std::string &err, float *reachOut, float *zOut, float maxSpeed)
{
    float z = 0;
    if (!touchPad(true, settings.reach(0), settings.reach(0), maxSpeed, z, err))
        return false;
    const float reach = z + settings.loadcellHeight;
    settings.worktopZ[0] = reach;
    settings.save();
    if (reachOut)
        *reachOut = reach;
    if (zOut)
        *zOut = z;
    return true;
}
