/**
 * keepout.h - keep-out zones: rectangles on the worktop where a tip may not be lower than a height
 * -----------------------------------------------------------------------------
 *   keepout.load();                           // /keepout.txt, and watches every line to the Octopus from now on
 *   keepout.segment(from, to, err);           // straight head move x, y, z: false + reason when it enters a zone
 *   KeepoutPass pass(1.0f);                   // while it lives: moves of up to 1 mm in X / Y are not checked
 *
 * Checked: MOVE, JOG, JOGV (joystick) and PROBE z, for the nozzle tip (head + slot offset) and the paste tip
 * (head + head1_offset). Only once X / Y are homed. Not checked: HOME, SGTEST, FINDLEN, a part on the nozzle.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct KeepoutZone
{
    static constexpr float OFF = -50; // no limit for that tip
    std::string name;
    float x1 = -1, y1 = -1, x2 = -1, y2 = -1; // worktop = machine mm; -1 = corner not set
    float nozzle = OFF, paste = OFF;          // lowest tip height above the worktop in there
    bool on = false;
    bool complete() const { return x1 >= 0 && y1 >= 0 && x2 >= 0 && y2 >= 0 && (nozzle > OFF + 0.1f || paste > OFF + 0.1f); }
};

class Keepout
{
public:
    static constexpr size_t MAX_ZONES = 16;
    void load();
    bool save();
    std::vector<KeepoutZone> zones();
    void set(const std::vector<KeepoutZone> &z);

    bool active(); // any zone switched on
    // Head moves straight from `a` to `b` (x, y, z)
    bool segment(const float a[3], const float b[3], std::string &err);
    // Tip height (above the worktop) that clears every zone that is on
    float clearHeight(bool paste);
    // Joystick stopped at a zone: millis() of the last time (0 = never) and its name
    uint32_t blockedAt() const { return blockedMs_; }
    std::string blockedBy();

private:
    friend class KeepoutPass;
    bool guard(std::string &line, std::string &err, bool jog);
    void guardJogV(std::string &line);
    void rejected(const std::string &line);
    void jogBlocked(const std::string &why);
    std::mutex m_, pm_;
    std::vector<KeepoutZone> zones_;
    std::atomic<bool> any_{false};
    // End of the moves queued so far
    float planned_[3] = {0, 0, 0};
    bool plannedOk_ = false;
    std::atomic<float> pass_{0};
    std::atomic<uint32_t> blockedMs_{0};
    std::string blockedBy_;
};

extern Keepout keepout;

// Nozzle change at the rack, load cell: up and down there, whatever zone lies over it
class KeepoutPass
{
public:
    explicit KeepoutPass(float xyMm) : before_(keepout.pass_) { keepout.pass_ = xyMm; }
    ~KeepoutPass() { keepout.pass_ = before_; }

private:
    float before_;
};
