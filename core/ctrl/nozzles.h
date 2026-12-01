/**
 * nozzles.h - automatic nozzle changer: the rack, its slots and the change sequence
 * -----------------------------------------------------------------------------
 * A straight rack of push-on nozzles. Settings (GET / SET, nozzle_*): number of slots, first and last slot
 * position (the others are spaced evenly between them), the seesaw Z for pushing a nozzle on (nozzle_z_pick)
 * and for parking it in a slot (nozzle_z_drop), an optional sideways slide, speed. Each slot has a sensor: "is there
 * a nozzle in this slot". The tool changer board sends all of them to the Octopus as one byte, 5 times a second;
 * which bit is which slot is nozzle_bit_n, set by triggering the slots in order (NozzleLearn, NOZZLE LEARN).
 *
 * Per slot (file <data>/nozzles.txt, NOZZLE command): a name ("CN040", "0402"), a tip offset dx / dy
 * (default 0 / 0) and a tip height dz (how much further the tip reaches than worktop_z_nozzle; measured on the
 * load cell). Also stored: which slot's nozzle is on the head now (0 = none).
 *
 * Touch-off (load cell, HX711 on the Octopus): over the pad, the seesaw lowers the vacuum nozzle until it
 * presses the pad (PROBE z=), backs off, touches again slowly. Contact z gives the real reach:
 * reach = loadcell_height - z. Without a nozzle changer it sets worktop_z_nozzle itself.
 *
 *   nozzles.load();
 *   int n = nozzles.find("CN040");               // slot by name or number, 0 = unknown
 *   std::vector<NozzleStep> plan = nozzles.plan(n);   // moves + checks from the mounted nozzle to slot n
 *   std::string err; nozzles.change(n, err);       // runs the plan right away (commands; jobs run the plan themselves)
 *
 * Change sequence (Z: seesaw, negative = nozzle side down; all at nozzle_z_safe first):
 *   put back slot m:  slot m must be empty -> over slot m (+ slide) -> down to z_drop -> (slide in) -> up: the slot
 *                     keeps the nozzle -> slot m must show a nozzle
 *   pick up slot n:   slot n must show a nozzle -> over slot n -> down to z_pick (pushed on) -> wait ->
 *                     (slide out) -> up -> slot n must be empty
 * -----------------------------------------------------------------------------
 */
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#define MAX_NOZZLES 8

struct NozzleSlot
{
    std::string name;
    float dx = 0, dy = 0; // tip offset (mm), added to every pick / place position
    float dz = 0;         // tip reaches this much further down than worktop_z_nozzle (mm, load cell)
};

struct NozzleStep
{
    enum Kind
    {
        MOVE,       // x, y, z at speed (0 = travel speed)
        WAIT,       // ms
        ROTATE0,    // nozzle angle back to 0 before changing
        EXPECT,     // slot `slot` must (present = true) / must not show a nozzle
        MOUNTED,    // from now on slot `slot` is on the head (0 = none)
        CALIBRATE,  // head is over the bottom camera: measure the tip offset of slot `slot` and store it
        CURRENT,    // Z motor run current ms mA (0 = normal)
        HOMEZ,      // home the seesaw: pushing / pulling may have lost steps
        TOUCHOFF,   // load cell: measure the tip height of slot `slot` and store it (moves by itself)
        ZFLAG       // after push-off: the seesaw flag (DIAG2) must be clear, seen = the nozzle stuck and Z lost steps
    } kind;
    float x = 0, y = 0, z = 0, speed = 0;
    uint32_t ms = 0;
    int slot = 0;
    bool present = false;
    int job = 0;               // 1 = putting slot `jobSlot` back, 2 = picking it up (shown while it runs)
    int jobSlot = 0;
    const char *what = "";     // this step in words
};

// Z motor run current during a nozzle change (nozzle_cur); normal again when it goes out of scope
class NozzleCurrent
{
public:
    ~NozzleCurrent();
    bool set(int mA, std::string &err); // 0 = normal

private:
    bool raised_ = false;
};

// Learn which sensor bit belongs to which slot: the user triggers slot 1, 2, 3 ... (nozzle in or out, or a finger).
// Each new bit that changes goes to the next slot. Bits already taken are ignored, so taking a nozzle out and
// putting it back is one trigger. A change counts after HOLD equal polls: a sensor that only flickers (pot at its
// threshold) is left out and reported by noisy(). Nothing is stored until every slot has its bit.
class NozzleLearn
{
public:
    enum Step
    {
        WAITING,     // nothing new
        ASSIGNED,    // the slot before next() got its bit
        FINISHED,    // every slot has its bit
        TWO_AT_ONCE  // two new bits changed together (changed()): which is it? Until all is still again
    };
    static constexpr int HOLD = 3;  // polls (250 ms) a change must last
    static constexpr int QUIET = 6; // polls without a lasting change after TWO_AT_ONCE before it goes on
    static constexpr int NOISY = 6; // changes within one step = flickering
    void start(unsigned raw, int slots);
    void cancel() { active_ = false; }
    Step feed(unsigned raw);
    bool active() const { return active_; }
    int next() const { return next_; }   // slot waited for, 1..slots
    int slots() const { return slots_; }
    unsigned changed() const { return changed_; } // TWO_AT_ONCE: which bits
    unsigned noisy() const;                       // bits that keep flickering
    int bit(int slot) const { return bit_[(slot - 1) % MAX_NOZZLES]; }

private:
    bool active_ = false;
    int slots_ = 0, next_ = 1;
    unsigned base_ = 0, last_ = 0, used_ = 0, changed_ = 0;
    int held_[8] = {0}, flips_[8] = {0}; // per bit: polls unlike base_, changes in this step
    int quiet_ = 0;                      // > 0: after TWO_AT_ONCE, polls still to wait
    int bit_[MAX_NOZZLES] = {0};
};

class Nozzles
{
public:
    void load();
    bool save();

    int count() const;                    // nozzle_count (0 = no changer)
    bool slotXY(int n, float &x, float &y) const; // nozzle_x_n, nozzle_y; false = no such slot or its X not set
    bool positionsSet(int target, std::string &err) const; // slots of a change to target (and the mounted one) taught
    int find(const std::string &nameOrNumber) const; // 1..count, 0 = not found
    NozzleSlot &slot(int n) { return slots_[(n - 1) % MAX_NOZZLES]; }
    int mounted() const { return mounted_; }
    void setMounted(int n);               // saved
    // Tip offset of the nozzle on the head (0 / 0 without one)
    float offsetX() const { return mounted_ ? slots_[mounted_ - 1].dx : 0.0f; }
    float offsetY() const { return mounted_ ? slots_[mounted_ - 1].dy : 0.0f; }
    // Heights don't use a per-nozzle dz any more (28 Nov 2026): worktop_z_nozzle is the taught worktop for every nozzle
    float offsetZ() const { return 0.0f; }

    // Sensors: bit n-1 = slot n shows a nozzle. false = sensors not readable (Octopus offline).
    bool readPresent(unsigned &mask);
    // The byte as sent, before nozzle_bit_n and nozzle_sensor_invert. false = tool changer board silent or Octopus offline.
    bool readRaw(unsigned &raw);
    // For a check right after a move: the sensors arrive 5 times a second, so wait up to SENSOR_SETTLE_MS for slot
    // `slot` to show `want`. there = what it shows in the end. false = sensors not readable.
    bool slotShows(int slot, bool want, bool &there);
    static constexpr uint32_t SENSOR_SETTLE_MS = 1000;
    std::vector<NozzleStep> plan(int target) const;
    // After push-off: the seesaw flag must be clear (still seen when the nozzle stuck and Z lost steps)
    bool pushedOff(int slot, std::string &err);
    // Seesaw back on its flag, right where the head stands (blocking); nothing to do without a flag (z_home none)
    bool homeZ(std::string &err);
    // Seesaw Z for X / Y moves near the rack: level, or nozzle_z_safe when that is above level (nozzle side up)
    float travelZ() const;
    // What change() does right now: job 0 nothing, 1 putting back, 2 picking up (any thread)
    struct Progress
    {
        int job = 0, slot = 0;
        std::string what;
    };
    Progress progress();
    void setProgress(const NozzleStep *s); // nullptr = nothing runs
    float rackReach() const; // how far X / Y move at a slot (slide), for KeepoutPass
    bool change(int target, std::string &err); // blocking, outside jobs (NOZZLE CHANGE)
    // The nozzle on the head into the empty slot `slot` (blocking); its name and offsets go with it
    bool putInto(int slot, std::string &err);
    // Bottom light on, measure the tip, light off; stores dx / dy of `slot` (the head stands over the camera)
    bool calibrate(int slot, std::string &err);
    // Load cell touch-off of the nozzle on the head (blocking, moves). slot 0 = no changer: sets worktop_z_nozzle.
    // reach = measured head 2 reach with this nozzle, z = contact seesaw Z.
    bool touchOff(int slot, std::string &err, float *reach = nullptr, float *z = nullptr,
                  float maxSpeed = 0); // > 0: from level, Z never faster than this (mm/s)
    // The same with the paste tip (head 1): sets worktop_z_paste
    bool touchOffPaste(std::string &err, float *reach = nullptr, float *z = nullptr, float maxSpeed = 1);
    // Simulation: how much further each slot's nozzle reaches (the simulated load cell uses it)
    static float simTipDz(int slot);

    // Simulation (pap-core --sim): the rack is emulated here
    void simApply(const NozzleStep &s);
    void simFill() { simMask_ = 0xFF; } // every slot full again
    void simTake(int slot) { simMask_ &= ~(1u << (slot - 1)); } // somebody took that nozzle out
    void simFlipBit(int bit) { simRaw_ ^= 1u << bit; } // as if that sensor changed (raw byte, for NOZZLE LEARN)

private:
    NozzleSlot slots_[MAX_NOZZLES];
    std::mutex progressM_;
    Progress progress_;
    int mounted_ = 0;
    bool loaded_ = false;
    unsigned simMask_ = 0xFF; // all slots full, nothing on the head
    unsigned simRaw_ = 0;
};

extern Nozzles nozzles;
