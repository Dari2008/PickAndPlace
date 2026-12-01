// Testing -> Homing (one axis at a time) and Calibration -> Sensorless homing (StallGuard threshold)
#include "screens.h"
#include "widgets.h"
#include "../machine/machine.h"
#include "../hw/input.h"
#include <cmath>

#include <cstdio>
#include <cstdlib>
#include <cstring>

HomeAxesScreen homeAxesScreen;
SgCalScreen sgCalScreen;
FindLengthScreen findLengthScreen;
PositionsScreen positionsScreen;
TeachPosScreen teachPosScreen;
HeadOffsetsScreen headOffsetsScreen;

namespace commands
{
void urgentLine(const std::string &line); // ctrl/protocol: HALT straight to the Octopus
}

enum
{
    CANCEL_ID = 5
};

// While an axis homes / measures: what runs, and one big Cancel button instead of the list
static void drawRunning(Gfx &g, const std::string &what)
{
    g.card(16, 40, 288, 64);
    g.icon(Icon::Home, 30, 65, th::ACCENT);
    g.text(g.fit(what + " ...", Font::BodyBold, 240), 52, 62, Font::BodyBold, th::TEXT);
    g.text("the motor stops at once on Cancel", 52, 84, Font::Small, th::DIM);
    g.button(CANCEL_ID, "Cancel", 40, 124, 240, 64, Kind::Danger, Icon::Stop);
}

// The UI link and the command loop are both busy with the HOME: go past them
static void cancelNow()
{
    commands::urgentLine("HALT");
    ui.toast("Stopping ...", th::WARN);
}

// ---------------------------------------------------------------- Testing -> Homing

enum
{
    HA_ROWS = 10
};

struct HomeItem
{
    const char *cmd, *label, *sub;
};
static const HomeItem HOME_ITEMS[] = {
    {"HOME X", "Home X", "both X motors, each stops on its own stall"},
    {"HOME Y", "Home Y", "Y on its own"},
    {"HOME Z", "Home Z", "seesaw flag edge"},
    {"HOME E1", "Home gantry (E1)", "feeder gantry"},
    {"HOME", "Home everything", "Z, X, Y, gantry - like before a job"},
};

void HomeAxesScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Homing");
    if (!running_.empty())
    {
        drawRunning(g, cancelled_ ? "Stopping " + running_ : running_);
        g.hint("Cancel if it runs the wrong way or doesn't stop at the end");
        return;
    }
    std::vector<Row> rows;
    for (const HomeItem &h : HOME_ITEMS)
    {
        Row r;
        r.icon = Icon::Home, r.label = h.label, r.sub = h.sub;
        rows.push_back(r);
    }
    Row stop;
    stop.icon = Icon::Stop, stop.iconColor = th::BAD, stop.label = "Stop", stop.sub = "halts the motors at once";
    rows.push_back(stop);
    list_.draw(g, HA_ROWS, rows, 25, 35);
    g.hint("One axis at a time: see how each one homes");
}

void HomeAxesScreen::action(uint16_t id)
{
    if (!running_.empty())
    {
        if (id == CANCEL_ID && !cancelled_)
        {
            cancelled_ = true;
            cancelNow();
        }
        return;
    }
    if (id < HA_ROWS)
        return;
    const size_t i = id - HA_ROWS, n = sizeof(HOME_ITEMS) / sizeof(HOME_ITEMS[0]);
    if (i == n)
    {
        ui.send("HALT", nullptr, false);
        return;
    }
    if (i > n)
        return;
    running_ = HOME_ITEMS[i].label;
    cancelled_ = false;
    const std::string what = HOME_ITEMS[i].label;
    ui.send(
        HOME_ITEMS[i].cmd,
        [this, what](const Reply &r) {
            running_.clear();
            if (r.ok)
                ui.toast(what + ": done", th::OK);
            else if (cancelled_)
                ui.toast(what + ": cancelled", th::WARN);
            else
                ui.toast(what + ": " + r.error, th::BAD);
            cancelled_ = false;
        },
        false);
}

// ---------------------------------------------------------------- Calibration -> Sensorless homing

enum
{
    SG_ROWS = 10
};

static const char *const SG_AXES[] = {"x", "y", "e1"};
static const char *const SG_NAMES[] = {"X", "Y", "Gantry (E1)"};
static const char *const SG_DIR_KEYS[] = {"home_dir_x", "home_dir_y", "e1_home_dir"};

static bool homesAtMax(int axis) { return atof(machine.setting(SG_DIR_KEYS[axis], "-1").c_str()) > 0; }

std::string SgCalScreen::key(const char *what, int which) const
{
    return std::string(what) + (which == 1 ? "x2" : SG_AXES[axis_]);
}

void SgCalScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Sensorless homing");
    if (busy_ && measuring_)
    {
        // Live load values while it runs towards the end
        const SgLive sg = machine.sgLive();
        if (sg.seq != liveSeq_ && sg.v >= 0)
        {
            liveSeq_ = sg.seq;
            const int v[2] = {sg.v, sg.v2};
            for (int k = 0; k < 2; k++)
                if (v[k] >= 0)
                {
                    if (liveMin_[k] < 0 || v[k] < liveMin_[k])
                        liveMin_[k] = v[k];
                    if (v[k] > liveMax_[k])
                        liveMax_[k] = v[k];
                }
        }
        g.card(16, 40, 288, 70);
        g.text(g.fit((cancelled_ ? "Stopping: " : "") + busyWhat_ + " ...", Font::BodyBold, 270), 30, 52, Font::BodyBold, th::TEXT);
        char t[64];
        if (sg.seq == 0 || sg.v < 0)
            snprintf(t, sizeof(t), "waiting for values ...");
        else if (sg.v2 >= 0)
            snprintf(t, sizeof(t), "X %d   X2 %d   %.0f mm", sg.v, sg.v2, (double)sg.mm);
        else
            snprintf(t, sizeof(t), "%d   %.0f mm", sg.v, (double)sg.mm);
        g.text(t, 30, 74, Font::Title, th::ACCENT);
        if (liveMin_[0] >= 0)
        {
            if (liveMin_[1] >= 0)
                snprintf(t, sizeof(t), "min-max  X %d-%d   X2 %d-%d", liveMin_[0], liveMax_[0], liveMin_[1], liveMax_[1]);
            else
                snprintf(t, sizeof(t), "min-max  %d-%d", liveMin_[0], liveMax_[0]);
            g.text(t, 30, 96, Font::Small, th::DIM);
        }
        g.button(CANCEL_ID, "Cancel", 40, 124, 240, 64, Kind::Danger, Icon::Stop);
        g.hint("the value drops when it hits the end");
        return;
    }
    if (busy_)
    {
        drawRunning(g, cancelled_ ? "Stopping: " + busyWhat_ : busyWhat_);
        g.hint("Cancel stops the motor at once");
        return;
    }
    const bool x = axis_ == 0;
    std::vector<Row> rows(x ? 10 : 9);
    int i = 0;
    rows[i].icon = Icon::Motor, rows[i].label = "Axis", rows[i].value = SG_NAMES[axis_], rows[i].sub = "tap: next axis";
    i++;
    rows[i].icon = Icon::Move, rows[i].label = "Jog -10 mm";
    i++;
    rows[i].icon = Icon::Move, rows[i].label = "Jog +10 mm";
    i++;
    rows[i].icon = Icon::Test, rows[i].label = busy_ ? "Measuring ..." : "Measure";
    rows[i].sub = result_.empty() ? "runs 50 mm towards home, into the end" : result_;
    i++;
    rows[i].label = x ? "Threshold X" : "Threshold", rows[i].value = machine.setting(key("tmc_sg_").c_str(), "-");
    rows[i].sub = "tmc_sg: higher = stops sooner";
    i++;
    if (x)
    {
        rows[i].label = "Threshold X2", rows[i].value = machine.setting("tmc_sg_x2", "-");
        rows[i].sub = "second X motor";
        i++;
    }
    rows[i].icon = Icon::Check, rows[i].label = "Use the suggestion";
    auto sug = [](int v) { return v < 0 ? std::string("-") : std::to_string(v); };
    rows[i].value = x ? sug(suggest_[0]) + " / " + sug(suggest_[1]) : sug(suggest_[0]);
    rows[i].sub = "centre between min (end) and max (free)";
    i++;
    rows[i].label = "Homing current", rows[i].value = machine.setting("home_cur", "-") + " %";
    rows[i].sub = "home_cur, % of the run current (all axes)";
    i++;
    rows[i].icon = Icon::Home, rows[i].label = "Test: home this axis", rows[i].sub = "with the saved threshold";
    i++;
    rows[i].icon = Icon::Move, rows[i].label = "Home side", rows[i].value = homesAtMax(axis_) ? "max" : "min";
    rows[i].sub = "tap: switch (min = position 0, max = travel)";
    list_.draw(g, SG_ROWS, rows, 25, 35);
    g.hint("Measure: start less than 50 mm from the home end");
}

void SgCalScreen::save(const std::string &k, float v)
{
    char line[64];
    snprintf(line, sizeof(line), "SET %s %d", k.c_str(), (int)(v + 0.5f));
    ui.send(line, [k](const Reply &r) {
        machine.refreshSettings();
        if (r.ok)
            ui.toast(k + " saved", th::OK);
    });
}

void SgCalScreen::action(uint16_t id)
{
    if (busy_)
    {
        if (id == CANCEL_ID && !cancelled_)
        {
            cancelled_ = true;
            cancelNow();
        }
        return;
    }
    if (id < SG_ROWS)
        return;
    const bool x = axis_ == 0;
    int row = (int)id - SG_ROWS;
    if (!x && row >= 5)
        row++; // no "Threshold X2" row: the rows below move up
    switch (row)
    {
    case 0:
        axis_ = (axis_ + 1) % 3;
        result_.clear();
        suggest_[0] = suggest_[1] = -1;
        list_.reset();
        break;
    case 1:
    case 2:
    {
        char line[48];
        snprintf(line, sizeof(line), "JOG %s=%d", SG_AXES[axis_], row == 1 ? -10 : 10);
        ui.send(line);
        break;
    }
    case 3:
        busy_ = true;
        cancelled_ = false;
        busyWhat_ = std::string("Measuring ") + SG_NAMES[axis_];
        measuring_ = true;
        liveSeq_ = machine.sgLive().seq;
        liveMin_[0] = liveMin_[1] = liveMax_[0] = liveMax_[1] = -1;
        result_.clear();
        ui.send(std::string("SGTEST ") + SG_AXES[axis_], [this](const Reply &r) {
            busy_ = false;
            measuring_ = false;
            ui.redraw();
            if (!r.ok)
            {
                result_ = cancelled_ ? "cancelled" : "failed: " + r.error;
                cancelled_ = false;
                return;
            }
            result_.clear();
            for (size_t k = 0; k < r.records.size() && k < 2; k++)
            {
                const Record &rec = r.records[k];
                char t[64];
                // free-running minimum -> value stalled at the end, or "no stall"
                snprintf(t, sizeof(t), "%s%s %s-%s%s", k ? " · " : "", rec.str("axis").c_str(), rec.str("min").c_str(),
                         rec.str("max").c_str(), rec.integer("stall", 0) ? "" : " NO stall");
                result_ += t;
                suggest_[k] = rec.integer("suggest", -1);
            }
            result_ += " (min-max)";
        }, false);
        break;
    case 4:
    case 5:
    {
        const int which = row == 5 ? 1 : 0;
        const std::string k = key("tmc_sg_", which);
        NumberEditor::Spec s;
        s.title = "Threshold " + std::string(which ? "X2" : SG_NAMES[axis_]);
        s.what = "tmc_sg: stall when the load value drops below 2 x this";
        s.value = (float)atof(machine.setting(k.c_str(), "80").c_str());
        s.min = 0, s.max = 255, s.decimals = 0;
        s.steps = {1, 5, 20};
        numberEditor.open(s, [this, k](float v) { save(k, v); });
        break;
    }
    case 6:
        if (result_.empty() || result_ == "cancelled" || result_.compare(0, 7, "failed:") == 0)
        {
            ui.toast("Measure first", th::WARN);
            break;
        }
        save(key("tmc_sg_"), (float)suggest_[0]);
        if (x)
            save("tmc_sg_x2", (float)suggest_[1]);
        break;
    case 7:
    {
        NumberEditor::Spec s;
        s.title = "Homing current";
        s.what = "% of the run current while homing sensorless";
        s.value = (float)atof(machine.setting("home_cur", "60").c_str());
        s.unit = "%";
        s.min = 10, s.max = 100, s.decimals = 0;
        s.steps = {5, 1, 20};
        numberEditor.open(s, [this](float v) { save("home_cur", v); });
        break;
    }
    case 9:
    {
        char line[48];
        snprintf(line, sizeof(line), "SET %s %d", SG_DIR_KEYS[axis_], homesAtMax(axis_) ? -1 : 1);
        ui.send(line, [](const Reply &r) {
            machine.refreshSettings();
            if (r.ok)
                ui.toast("Home side saved", th::OK);
        });
        break;
    }
    case 8:
    {
        static const char *const CMD[] = {"HOME X", "HOME Y", "HOME E1"};
        busy_ = true;
        cancelled_ = false;
        busyWhat_ = std::string("Homing ") + SG_NAMES[axis_];
        ui.send(
            CMD[axis_],
            [this](const Reply &r) {
                busy_ = false;
                if (r.ok)
                    ui.toast(std::string(SG_NAMES[axis_]) + " homed", th::OK);
                else if (cancelled_)
                    ui.toast(std::string(SG_NAMES[axis_]) + ": cancelled", th::WARN);
                else
                    ui.toast(std::string(SG_NAMES[axis_]) + ": " + r.error, th::BAD);
                cancelled_ = false;
            },
            false);
        break;
    }
    }
}

// ---------------------------------------------------------------- Testing -> Find length

enum
{
    FL_ROWS = 10
};

static const char *const FL_TRAVEL[] = {"travel_x", "travel_y", "travel_e1"};

static bool flHomed(int axis)
{
    const MachineStatus st = machine.status();
    return axis == 2 ? st.e1Homed : st.homed;
}

void FindLengthScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Find length");
    if (busy_)
    {
        drawRunning(g, cancelled_ ? "Stopping: " + busyWhat_ : busyWhat_);
        g.hint("Cancel stops the motor at once");
        return;
    }
    const bool homed = flHomed(axis_);
    std::vector<Row> rows(4);
    rows[0].icon = Icon::Motor, rows[0].label = "Axis", rows[0].value = SG_NAMES[axis_], rows[0].sub = "tap: next axis";
    if (homed)
    {
        rows[1].icon = Icon::Move, rows[1].label = "Find length";
        rows[1].sub = "runs from home to the far end until it stalls";
    }
    else
    {
        rows[1].icon = Icon::Home, rows[1].label = axis_ == 2 ? "Home the gantry first" : "Home X + Y first";
        rows[1].sub = "the length is measured from home";
    }
    rows[2].icon = Icon::Test, rows[2].label = "Length", rows[2].value = result_.empty() ? "-" : result_;
    rows[2].sub = std::string(FL_TRAVEL[axis_]) + " now " + machine.setting(FL_TRAVEL[axis_], "-") + " mm";
    rows[3].icon = Icon::Check, rows[3].label = "Save as travel";
    rows[3].value = suggest_ < 0 ? "-" : std::to_string(suggest_) + " mm";
    rows[3].sub = "length minus the pull-off, so it never hits the end";
    list_.draw(g, FL_ROWS, rows, 25, 35);
    g.hint(homed ? "uses the sensorless homing settings" : "not homed: home first");
}

void FindLengthScreen::action(uint16_t id)
{
    if (busy_)
    {
        if (id == CANCEL_ID && !cancelled_)
        {
            cancelled_ = true;
            cancelNow();
        }
        return;
    }
    if (id < FL_ROWS)
        return;
    switch (id - FL_ROWS)
    {
    case 0:
        axis_ = (axis_ + 1) % 3;
        result_.clear();
        suggest_ = -1;
        break;
    case 1:
    {
        const bool homed = flHomed(axis_);
        static const char *const HOME_CMD[] = {"HOME XY", "HOME XY", "HOME E1"};
        static const char *const FIND_CMD[] = {"FINDLEN x", "FINDLEN y", "FINDLEN e1"};
        busy_ = true;
        cancelled_ = false;
        busyWhat_ = homed ? std::string("Finding the length of ") + SG_NAMES[axis_] : axis_ == 2 ? "Homing the gantry" : "Homing X + Y";
        ui.send(
            homed ? FIND_CMD[axis_] : HOME_CMD[axis_],
            [this, homed](const Reply &r) {
                busy_ = false;
                if (!r.ok)
                    ui.toast(cancelled_ ? std::string("Cancelled") : r.error, cancelled_ ? th::WARN : th::BAD);
                else if (!homed)
                    ui.toast("Homed - now find the length", th::OK);
                else if (!r.records.empty())
                {
                    char t[24];
                    snprintf(t, sizeof(t), "%.1f mm", atof(r.records[0].str("mm").c_str()));
                    result_ = t;
                    suggest_ = (int)r.records[0].integer("suggest", -1);
                    ui.toast(std::string("Length ") + t, th::OK);
                }
                cancelled_ = false;
                ui.redraw();
            },
            false);
        break;
    }
    case 2:
        break;
    case 3:
    {
        if (suggest_ < 0)
        {
            ui.toast("Find the length first", th::WARN);
            break;
        }
        char line[48];
        snprintf(line, sizeof(line), "SET %s %d", FL_TRAVEL[axis_], suggest_);
        ui.send(line, [this](const Reply &r) {
            machine.refreshSettings();
            if (r.ok)
                ui.toast(std::string(FL_TRAVEL[axis_]) + " saved - home again", th::OK);
        });
        break;
    }
    }
}

// ---------------------------------------------------------------- Calibration -> Positions

static const TeachPos TEACH_POS[] = {
    {"cam_bottom", "Bottom camera", "nozzle tip centred over the bottom camera"},
    {"cam_bottom_entry", "Bottom camera: way in", "Z goes down / up here, clear of the frame"},
    {"loadcell", "Load cell pad", "vacuum nozzle over the middle of the pad"},
    {"reject", "Drop point", "where skipped parts are dropped"},
    {"test_place", "Test place", "nozzle where Testing > Parts places"},
    {"worktop_z_nozzle", "Z: worktop, nozzle", "nozzle tip just touches the worktop", "Z NOZZLE"},
    {"worktop_z_paste", "Z: worktop, paste tip", "paste tip just touches the worktop", "Z PASTE"},
    {"pick_z", "Z: feeder pickup", "nozzle tip on a part in a feeder", "Z PICK"},
    {"test_place_z", "Z: test place", "nozzle tip, part on it, at the test place", "Z TEST"},
    {"nozzle_z_pick", "Z: nozzle push-on", "holder pressed firmly onto a nozzle in its slot", "Z RACK"},
    {"nozzle_z_drop", "Z: nozzle park", "nozzle sits in its slot", "Z PARK"},
    {"nozzle_z_off", "Z: nozzle push-off", "holder in the slot where the nozzle comes off", "Z PUSHOFF"},
    {"nozzle_z_safe", "Z: travel at the rack", "holder and nozzle clear of the rack, free to move", "Z SAFE"},
    {"cam_bottom_z", "Z: bottom camera", "nozzle tip sharp in the bottom camera", "Z CAMERA"},
    {"place_min_z", "Lowest Z: placing", "nozzle as low as it may go on the plate", "ZMIN PLACE"},
    {"pick_min_z", "Lowest Z: feeder pick", "nozzle as low as it may go at a feeder", "ZMIN PICK"},
    {"paste_min_z", "Lowest Z: paste", "paste tip as low as it may go on the plate", "ZMIN PASTE"},
};
static const size_t N_TEACH = sizeof(TEACH_POS) / sizeof(TEACH_POS[0]);

enum
{
    PS_ROWS = 10,
    TP_GO = 1,
    TP_SAVE,
    TP_HOME,
    TP_LIVE
};

static std::string posText(const TeachPos &p)
{
    if (p.zcmd)
    {
        float h = (float)atof(machine.setting(p.key, "-50").c_str());
        if (p.limit() && h <= -49.9f)
            return "off";
        char t[24];
        snprintf(t, sizeof(t), "%.2f mm", (double)h);
        return t;
    }
    const std::string x = machine.setting((std::string(p.key) + "_x").c_str(), "-");
    const std::string y = machine.setting((std::string(p.key) + "_y").c_str(), "-");
    return x + " / " + y;
}

void PositionsScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Positions");
    std::vector<Row> rows(N_TEACH);
    for (size_t i = 0; i < N_TEACH; i++)
    {
        rows[i].icon = Icon::Move, rows[i].label = TEACH_POS[i].label, rows[i].value = posText(TEACH_POS[i]);
        rows[i].sub = TEACH_POS[i].what, rows[i].chev = true;
    }
    list_.draw(g, PS_ROWS, rows, 25, 35);
}

void PositionsScreen::action(uint16_t id)
{
    if (id >= PS_ROWS && id < PS_ROWS + N_TEACH)
        teachPosScreen.open(TEACH_POS[id - PS_ROWS]);
}

void TeachPosScreen::open(const TeachPos &p)
{
    pos_ = p;
    busy_ = false;
    ui.push(this);
}

void TeachPosScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar(pos_.label);
    const MachineStatus st = machine.status();
    g.card(16, 32, 288, 72);
    g.text(g.fit(pos_.what, Font::Small, 270), 28, 46, Font::Small, th::DIM);
    char t[64];
    // only what this position stores: Z alone, or X / Y alone
    if (pos_.zcmd)
        snprintf(t, sizeof(t), "Z %.2f", (double)st.z);
    else
        snprintf(t, sizeof(t), "X %.2f  Y %.2f", (double)st.x, (double)st.y);
    g.text(g.fit(t, Font::Title, 270), 28, 74, Font::Title, th::ACCENT);
    g.text(("saved  " + posText(pos_)).c_str(), 28, 96, Font::Small, th::DIM);
    if (!st.homed)
    {
        // Positions only mean something from home
        g.text("Not homed: home X + Y first", 160, 124, Font::Body, th::WARN, Align::Center);
        g.button(TP_HOME, busy_ ? "Homing ..." : "Home X + Y", 60, 146, 200, 44, Kind::Primary, Icon::Home);
        g.hint("then jog there with the joystick");
        return;
    }
    if (pos_.zcmd)
    {
        if (pos_.limit())
            g.button(TP_GO, "No limit", 16, 120, 140, 44);
        g.button(TP_SAVE, "Save here", pos_.limit() ? 164 : 16, 120, pos_.limit() ? 140 : 288, 44, Kind::Primary, Icon::Check);
        g.hint("stick pressed: Z · Save here stores only Z");
        return;
    }
    g.button(TP_GO, "Go to saved", 16, 120, 140, 44, Kind::Normal, Icon::Move);
    g.button(TP_SAVE, "Save here", 164, 120, 140, 44, Kind::Primary, Icon::Check);
    if (std::string(pos_.key) == "cam_bottom")
        g.button(TP_LIVE, "Live bottom camera", 16, 172, 288, 40, Kind::Normal, Icon::Sensor);
    g.hint("stick: X / Y · Save here stores only X / Y");
}

void TeachPosScreen::action(uint16_t id)
{
    if (busy_)
        return;
    const MachineStatus st = machine.status();
    const std::string kx = std::string(pos_.key) + "_x", ky = std::string(pos_.key) + "_y";
    char line[96];
    switch (id)
    {
    case TP_LIVE:
        camerasScreen.open(0);
        break;
    case TP_HOME:
        busy_ = true;
        ui.send("HOME XY", [this](const Reply &r) {
            busy_ = false;
            if (r.ok)
                ui.toast("Homed", th::OK);
            ui.redraw();
        });
        ui.redraw();
        break;
    case TP_GO:
    {
        if (pos_.zcmd)
        {
            ui.send(std::string("CAL ") + pos_.zcmd + " OFF", [](const Reply &) { machine.refreshSettings(); });
            break;
        }
        const float x = (float)atof(machine.setting(kx.c_str(), "-1").c_str());
        const float y = (float)atof(machine.setting(ky.c_str(), "-1").c_str());
        if (x < 0 || y < 0)
        {
            ui.toast("Not set yet", th::WARN);
            break;
        }
        snprintf(line, sizeof(line), "MOVE x=%.3f y=%.3f", x, y);
        ui.send(line);
        break;
    }
    case TP_SAVE:
        if (pos_.zcmd)
        {
            busy_ = true;
            ui.send(std::string("CAL ") + pos_.zcmd, [this](const Reply &r) {
                busy_ = false;
                machine.refreshSettings();
                if (r.ok && !r.records.empty())
                {
                    // the Z the Pi read after the motor stopped: what was really stored
                    char t[64];
                    snprintf(t, sizeof(t), "saved: Z %.2f", r.records[0].num("z"));
                    ui.toast(t, th::OK);
                }
            });
            ui.redraw();
            break;
        }
        // The Pi waits until the joystick has stopped and takes the position from the motor board
        // (the display's last status may be a moment old)
        (void)st;
        busy_ = true;
        ui.send("CAL XY " + std::string(pos_.key), [this](const Reply &r) {
            busy_ = false;
            machine.refreshSettings();
            if (r.ok && !r.records.empty())
            {
                char t[64];
                snprintf(t, sizeof(t), "saved: X %.2f  Y %.2f", r.records[0].num("x"), r.records[0].num("y"));
                ui.toast(t, th::OK);
            }
        });
        ui.redraw();
        break;
    }
}

// ---------------------------------------------------------------- Calibration -> Head offsets

enum
{
    HO_NOZZLE = 1, // bottom camera finds the nozzle tip, centres it, saves the reference
    HO_PASTE,      // the same with the paste tip -> head1_offset
    HO_FIND,       // top camera finds the bottom camera lens, centres it -> cam_top_off
    HO_EYE,        // lens centred on the cross by hand -> cam_top_off
    HO_GOTO,       // over the bottom camera (nozzle / paste tip / top camera, whichever is next)
    HO_VHOME,
    HO_AGAIN
};

static const char *const HO_WHAT[] = {
    "nozzle tip over the bottom camera, then Nozzle",
    "paste tip over it (hold stick: Z), then Paste tip",
    "top camera above the lens: Find - or centre + By eye",
    "paste tip and top camera saved relative to the nozzle"};

void HeadOffsetsScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar(step_ == 0 ? "Head offsets 1/3: nozzle" : step_ == 1 ? "Head offsets 2/3: paste tip"
               : step_ == 2 ? "Head offsets 3/3: top camera" : "Head offsets: done");
    const int cam = step_ == 2 ? 1 : 0; // steps 1, 2: bottom camera; 3: top camera
    drawCameraPicture(g, step_ >= 3 ? 1 : cam, 4, 28, 212, 152, px_);

    const int x = 222, w = 94, h = 30;
    auto kind = [this](int s) { return step_ == s ? Kind::Primary : Kind::Normal; };
    if (busy_)
        g.text("centring ...", x + w / 2, 100, Font::BodyBold, th::ACCENT, Align::Center);
    else if (step_ >= 3)
    {
        const bool on = machine.setting("vhome", "0") == "1";
        g.button(HO_VHOME, on ? "V.home ON" : "V.home off", x, 28, w, h, on ? Kind::Primary : Kind::Normal, Icon::Home,
                 Font::Small);
        g.button(HO_AGAIN, "Again", x, 64, w, h, Kind::Normal, Icon::Refresh, Font::Small);
    }
    else
    {
        g.button(HO_NOZZLE, "Nozzle", x, 28, w, h, kind(0), Icon::Sensor, Font::Small);
        g.button(HO_PASTE, "Paste tip", x, 62, w, h, kind(1), Icon::Sensor, Font::Small);
        g.button(HO_FIND, "Find cam", x, 96, w, h, kind(2), Icon::Sensor, Font::Small);
        g.button(HO_EYE, "By eye", x, 130, w, h, Kind::Normal, Icon::Check, Font::Small);
        g.button(HO_GOTO, "Go to cam", x, 164, w, h - 4, Kind::Normal, Icon::Move, Font::Small);
    }

    const MachineStatus st = machine.status();
    char t[64];
    snprintf(t, sizeof(t), "X %.2f  Y %.2f  Z %.2f", (double)st.x, (double)st.y, (double)st.z);
    g.text(t, 8, 192, Font::Small, th::TEXT);
    g.text(g.fit(result_.empty() ? HO_WHAT[step_] : result_, Font::Small, 304), 8, 208, Font::Small,
           result_.compare(0, 4, "not ") == 0 ? th::WARN : th::ACCENT);
    g.hint("stick: X / Y  ·  held down: Z");
}

void HeadOffsetsScreen::save(const char *cmd, int nextStep)
{
    busy_ = true;
    result_.clear();
    ui.send(cmd, [this, nextStep](const Reply &r) {
        busy_ = false;
        if (r.ok && !r.records.empty())
        {
            const Record &rec = r.records[0];
            const char *what = nextStep == 1 ? "nozzle centred" : nextStep == 2 ? "paste offset" : "camera offset";
            char t[96];
            if (rec.str("moves").empty())
                snprintf(t, sizeof(t), "%s  %s / %s mm", what, rec.str("x").c_str(), rec.str("y").c_str());
            else
                snprintf(t, sizeof(t), "%s  %s / %s mm  (%s moves, %s off)", what, rec.str("x").c_str(), rec.str("y").c_str(),
                         rec.str("moves").c_str(), rec.str("off").c_str());
            if (nextStep == 3)
                camRef_ = rec.integer("vhome_ref", 0) != 0;
            result_ = t;
            step_ = nextStep;
            cameraLights(step_ == 2 || step_ == 3 ? 1 : 0, false); // light of the camera shown now
        }
        else
            result_ = "not saved: " + r.error;
        machine.refreshSettings();
        ui.redraw();
    });
    ui.redraw();
}

void HeadOffsetsScreen::action(uint16_t id)
{
    if (busy_)
        return;
    char line[96];
    auto num = [](const char *k) { return (float)atof(machine.setting(k, "0").c_str()); };
    switch (id)
    {
    case HO_NOZZLE:
        save("CAL HEADS NOZZLE CAM", 1);
        break;
    case HO_PASTE:
        if (step_ < 1)
            ui.toast("Nozzle first", th::WARN);
        else
            save("CAL HEADS PASTE CAM", 2);
        break;
    case HO_FIND:
    case HO_EYE:
        if (step_ < 1)
            ui.toast("Nozzle first", th::WARN);
        else
            save(id == HO_FIND ? "CAL HEADS CAMERA" : "CAL HEADS CAMERA MANUAL", 3);
        break;
    case HO_GOTO:
    {
        // nozzle over the camera (its calibrated position); then the paste tip / the top camera over
        // the reference with the offsets so far
        if (step_ == 0)
            snprintf(line, sizeof(line), "MOVE x=%.3f y=%.3f", num("cam_bottom_x"), num("cam_bottom_y"));
        else
        {
            const float bx = num("cam_bottom_x"), by = num("cam_bottom_y");
            if (step_ == 1)
                snprintf(line, sizeof(line), "MOVE x=%.3f y=%.3f", bx - num("head1_offset_x"), by - num("head1_offset_y"));
            else
                snprintf(line, sizeof(line), "MOVE x=%.3f y=%.3f", bx - num("cam_top_off_x"), by - num("cam_top_off_y"));
        }
        ui.send(line);
        break;
    }
    case HO_AGAIN:
        step_ = 0;
        result_.clear();
        cameraLights(0, false);
        break;
    case HO_VHOME:
        ui.send(machine.setting("vhome", "0") == "1" ? "SET vhome 0" : "SET vhome 1", [](const Reply &) {
            machine.refreshSettings();
            ui.redraw();
        });
        break;
    }
}
