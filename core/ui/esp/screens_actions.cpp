// Testing -> Actions: homing, load cell touch-off, nozzle changes and parts, one action at a time (TEST commands)
#include "screens.h"
#include "../../ctrl/protocol/commands.h"
#include "../../ctrl/nozzles.h"
#include "../../octo/octopus.h"

#include <cmath>

ActionsScreen actionsScreen;
NozzleTestScreen nozzleTestScreen;
PartTestScreen partTestScreen;

static const int STOP_ID = 900;

// The UI link and the command loop are both busy with the action: HALT goes past them
static void stopNow()
{
    commands::urgentLine("HALT");
    ui.toast("Stopping ...", th::WARN);
}

static void drawBusy(Gfx &g, const std::string &what)
{
    const Nozzles::Progress p = nozzles.progress();
    if (p.job)
    {
        // which of the two, in words and colour
        const bool back = p.job == 1;
        g.rrect(16, 34, 288, 40, 8, back ? th::WARN_BG : th::ACCENT_BG);
        g.text((back ? "PUTTING BACK  nozzle " : "PICKING UP  nozzle ") + std::to_string(p.slot), 160, 54, Font::Title, back ? th::WARN : th::ACCENT, Align::Center);
        g.text(p.what, 160, 98, Font::Body, th::TEXT, Align::Center);
    }
    else
    {
        g.text(what, 160, 76, Font::Title, th::ACCENT, Align::Center);
        const OctoStatus s = octo.status();
        if (s.loadOk && what.find("height") != std::string::npos)
        {
            // the force on the pad, live (stops at the trigger force)
            char t[48];
            snprintf(t, sizeof(t), "%.1f g", (double)s.load);
            g.text(t, 160, 108, Font::Title, fabsf(s.load) >= 1 ? th::WARN : th::TEXT, Align::Center);
        }
        else
            g.text("X / Y move fast, Z slowly", 160, 108, Font::Small, th::DIM, Align::Center);
    }
    g.button(STOP_ID, "STOP", 60, 136, 200, 56, Kind::Danger, Icon::Stop);
}

static bool mayLeave(bool busy)
{
    if (busy)
        ui.toast("Running: press STOP first", th::WARN);
    return !busy; // false = stay here
}

static void ask(const std::string &title, const std::string &l1, const std::string &l2, std::function<void()> go)
{
    dialog.open(title, l1, l2, {{"Cancel", Kind::Normal, nullptr}, {"Start", Kind::Primary, go}}, Icon::Warn, th::WARN);
}

static std::string f2(const char *fmt, float a, float b = 0, float c = 0)
{
    char t[96];
    snprintf(t, sizeof(t), fmt, (double)a, (double)b, (double)c);
    return t;
}

// "check" record in two lines
static void showCheck(const Record &r)
{
    const bool picked = r.flag("picked");
    const std::string err = r.str("error");
    std::string l1, l2;
    if (r.integer("seen", -1) == 1)
        l1 = f2("offset %.2f / %.2f", r.num("dx"), r.num("dy"));
    if (r.integer("touched", -1) == 1)
        l1 += (l1.empty() ? "" : "  ") + f2("height %+.2f", r.num("dz"));
    const int empty = (int)r.integer("slot_empty", -1);
    l2 = !err.empty() ? err : empty < 0 ? "slot sensor not readable" : "its slot is empty";
    if (l1.empty())
        l1 = "camera and load cell not used";
    if (l2.size() > 48)
        l2 = l2.substr(0, 48);
    dialog.open(picked ? "Nozzle is on" : "Nozzle: problem", l1, l2, {{"OK", Kind::Primary, nullptr}}, picked ? Icon::Check : Icon::Warn,
                picked ? th::OK : th::WARN);
}

// ---------------------------------------------------------------- actions

enum
{
    AC_ROWS = 10
};

void ActionsScreen::run(const std::string &cmd, const std::string &what)
{
    busy_ = what;
    ui.redraw();
    ui.send(
        cmd,
        [this, what](const Reply &r) {
            busy_.clear();
            ui.redraw();
            if (!r.ok)
            {
                dialog.open(what, r.error.substr(0, 48), r.error.size() > 48 ? r.error.substr(48, 48) : "", {{"OK", Kind::Primary, nullptr}},
                            Icon::Warn, th::BAD);
                return;
            }
            for (const Record &rec : r.records)
            {
                if (rec.type == "check")
                    return showCheck(rec);
                if (rec.type == "touch")
                {
                    dialog.open(what, f2("contact at Z %.3f, reach %.3f mm", rec.num("z"), rec.num("reach")),
                                rec.str("tip") == "paste" ? "saved as worktop_z_paste (paste tip)"
                                : rec.integer("slot")    ? f2("saved: this nozzle %+.3f mm", rec.num("dz"))
                                                         : "saved as worktop_z_nozzle",
                                {{"OK", Kind::Primary, nullptr}}, Icon::Check, th::OK);
                    return;
                }
                if (rec.type == "feature")
                {
                    ui.toast(rec.flag("ok") ? f2("Mark at %.2f / %.2f mm", rec.num("dx"), rec.num("dy")) : "Not found: " + rec.str("error"),
                             rec.flag("ok") ? th::OK : th::WARN);
                    return;
                }
            }
            ui.toast(what + ": done", th::OK);
        },
        false);
}

void ActionsScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Actions");
    if (!busy_.empty())
    {
        drawBusy(g, busy_);
        return;
    }
    std::vector<Row> rows(11);
    rows[0].icon = Icon::Home, rows[0].label = "Home all", rows[0].sub = "X + Y, then Z, then the gantry";
    rows[1].icon = Icon::Home, rows[1].label = "Home one axis", rows[1].sub = "X, Y, Z or the gantry on its own", rows[1].chev = true;
    rows[2].icon = Icon::Sensor, rows[2].label = "Nozzle height, slow", rows[2].sub = "load cell, 1 mm/s all the way down; saves it";
    rows[3].icon = Icon::Check, rows[3].label = "Check the nozzle on the head", rows[3].sub = "slot sensor, camera, load cell (1 mm/s)";
    rows[4].icon = Icon::Refresh, rows[4].label = "Change nozzle", rows[4].sub = "pick one up, or put it into an empty slot", rows[4].chev = true;
    rows[5].icon = Icon::Feeders, rows[5].label = "Parts", rows[5].sub = "pick, straighten on the camera, place", rows[5].chev = true;
    rows[6].icon = Icon::Sensor, rows[6].label = "Find mark", rows[6].sub = "top camera, where it looks now";
    rows[7].icon = Icon::Pump, rows[7].label = "Paste dot", rows[7].sub = "0.5 ul where the tip is now";
    rows[8].icon = Icon::Sensor, rows[8].label = "Paste tip height, slow", rows[8].sub = "load cell, 1 mm/s all the way down; saves it";
    rows[9].icon = Icon::Gear, rows[9].label = "Trigger force: nozzle", rows[9].sub = "the load cell stops the nozzle at this force";
    rows[9].value = machine.setting("lc_trigger_nozzle", "30") + " g";
    rows[10].icon = Icon::Gear, rows[10].label = "Trigger force: paste tip", rows[10].sub = "the load cell stops the paste tip at this force";
    rows[10].value = machine.setting("lc_trigger_paste", "30") + " g";
    list_.draw(g, AC_ROWS, rows, 25, 35);
}

bool ActionsScreen::back() { return mayLeave(!busy_.empty()); }

void ActionsScreen::action(uint16_t id)
{
    if (!busy_.empty())
    {
        if (id == STOP_ID)
            stopNow();
        return;
    }
    switch (id - AC_ROWS)
    {
    case 0:
        run("HOME", "Home all");
        break;
    case 1:
        ui.push(&homeAxesScreen);
        break;
    case 2:
        ask("Nozzle height", "Goes to the load cell pad and down", "at 1 mm/s. The pad must be free.", [this] { run("TEST TOUCH speed=1", "Nozzle height"); });
        break;
    case 3:
        ask("Check nozzle", "To the bottom camera, then to the load", "cell (1 mm/s). No part on the nozzle.",
            [this] { run(machine.setting("loadcell", "0") == "1" ? "TEST CHECK" : "TEST CHECK touch=0", "Check nozzle"); });
        break;
    case 4:
        ui.push(&nozzleTestScreen);
        break;
    case 5:
        ui.push(&partTestScreen);
        break;
    case 6:
        run("CAM top FIDUCIAL", "Find mark");
        break;
    case 7:
        ask("Paste dot", "Pushes 0.5 ul out of the syringe", "right where the paste tip is.", [this] { run("PASTE 0.5", "Paste dot"); });
        break;
    case 8:
        ask("Paste tip height", "Paste tip goes to the load cell pad and", "down at 1 mm/s. The pad must be free.",
            [this] { run("TEST TOUCH PASTE speed=1", "Paste tip height"); });
        break;
    case 9:
    case 10:
    {
        const bool paste = id - AC_ROWS == 10;
        const std::string key = paste ? "lc_trigger_paste" : "lc_trigger_nozzle";
        NumberEditor::Spec s;
        s.title = paste ? "Trigger force: paste tip" : "Trigger force: nozzle";
        s.what = "the load cell stops it at this force";
        s.unit = "g";
        s.value = (float)atof(machine.setting(key.c_str(), "30").c_str()), s.min = 1, s.max = 5000, s.decimals = 0;
        s.steps = {1, 10, 100};
        numberEditor.open(s, [key](float v) {
            char c[64];
            snprintf(c, sizeof(c), "SET %s %.0f", key.c_str(), (double)v);
            ui.send(c, [](const Reply &) { machine.refreshSettings(); });
        });
        break;
    }
    }
}

// ---------------------------------------------------------------- change nozzle

enum
{
    NT_CAM = 10,
    NT_TOUCH,
    NT_CHECK,
    NT_SLOTS
};

void NozzleTestScreen::enter()
{
    list_.reset();
    busy_.clear();
    waiting_ = false;
    poll();
}

void NozzleTestScreen::poll()
{
    waiting_ = true;
    lastPoll_ = millis();
    ui.send(
        "NOZZLES",
        [this](const Reply &r) {
            waiting_ = false;
            if (!r.ok)
                return;
            slots_.clear();
            mounted_ = 0;
            for (const Record &rec : r.records)
            {
                if (rec.type == "rack")
                    mounted_ = (int)rec.integer("mounted");
                if (rec.type == "nozzle")
                    slots_.push_back({(int)rec.integer("num"), rec.str("name"), (int)rec.integer("present", -1), rec.flag("mounted")});
            }
            ui.redraw();
        },
        false, false);
}

void NozzleTestScreen::tick()
{
    if (!waiting_ && busy_.empty() && millis() - lastPoll_ > 1000)
        poll();
}

void NozzleTestScreen::run(const std::string &cmd, const std::string &what)
{
    busy_ = what;
    ui.redraw();
    ui.send(
        cmd,
        [this, what](const Reply &r) {
            busy_.clear();
            ui.redraw();
            poll();
            if (!r.ok)
            {
                dialog.open(what, r.error.substr(0, 48), r.error.size() > 48 ? r.error.substr(48, 48) : "", {{"OK", Kind::Primary, nullptr}},
                            Icon::Warn, th::BAD);
                return;
            }
            for (const Record &rec : r.records)
                if (rec.type == "check")
                    return showCheck(rec);
            ui.toast(what + ": done", th::OK);
        },
        false);
}

std::string NozzleTestScreen::options() const
{
    return std::string(" cam=") + (cam_ ? "1" : "0") + " touch=" + (touch_ ? "1" : "0");
}

void NozzleTestScreen::draw(Gfx &g)
{
    g.background();
    const std::string on = mounted_ ? "on head: " + std::to_string(mounted_) : "head: none";
    g.titleBar("Change nozzle", true, on.c_str(), th::DIM);
    if (!busy_.empty())
    {
        drawBusy(g, busy_);
        return;
    }
    std::vector<Row> rows(3);
    rows[0].icon = Icon::Sensor, rows[0].label = "Camera check", rows[0].sub = "after a change: find the tip, save its offset";
    rows[0].value = cam_ ? "on" : "off";
    rows[1].icon = Icon::Sensor, rows[1].label = "Load cell check", rows[1].sub = "after a change: 1 mm/s down, saves the height";
    rows[1].value = touch_ ? "on" : "off";
    rows[2].icon = Icon::Check, rows[2].label = "Check it now", rows[2].sub = "the nozzle on the head, with the checks above";
    for (const Slot &s : slots_)
    {
        Row r;
        r.icon = s.present == 1 ? Icon::Check : Icon::None, r.iconColor = th::OK;
        if (s.mounted)
            r.pill = "PUT BACK", r.pillColor = th::WARN, r.pillBg = th::WARN_BG;
        else if (s.present == 1)
            r.pill = mounted_ ? "SWAP" : "PICK UP";
        else if (s.present == 0)
            r.pill = "PUT HERE", r.pillColor = th::WARN, r.pillBg = th::WARN_BG;
        r.label = std::to_string(s.num) + "  " + (s.name.empty() ? std::string("(no name)") : s.name);
        r.sub = s.mounted ? "on the head" : s.present == 1 ? "in the rack" : s.present == 0 ? "slot empty" : "sensor unknown";
        r.chev = true;
        rows.push_back(r);
    }
    list_.draw(g, NT_CAM, rows, 25, 35);
}

bool NozzleTestScreen::back() { return mayLeave(!busy_.empty()); }

void NozzleTestScreen::action(uint16_t id)
{
    if (!busy_.empty())
    {
        if (id == STOP_ID)
            stopNow();
        return;
    }
    if (id == NT_CAM || id == NT_TOUCH)
    {
        (id == NT_CAM ? cam_ : touch_) ^= true;
        ui.redraw();
        return;
    }
    if (id == NT_CHECK)
    {
        run("TEST CHECK" + options(), "Check nozzle");
        return;
    }
    if (id < NT_SLOTS || id >= NT_SLOTS + slots_.size())
        return;
    const Slot s = slots_[id - NT_SLOTS];
    const std::string n = std::to_string(s.num);
    const std::string change = "TEST CHANGE " + n + options(), put = "TEST PUT " + n;
    const bool front = atof(machine.setting("nozzle_slide_x", "0").c_str()) != 0 || atof(machine.setting("nozzle_slide_y", "0").c_str()) != 0;
    const std::string how = front ? "Straight in from the front." : "No front distance: from above!";
    if (s.mounted)
        ask("PUT BACK nozzle " + n, how, "The head is empty afterwards.", [this, put] { run(put, "Put nozzle back"); });
    else if (s.present == 1)
        ask(mounted_ ? "SWAP " + std::to_string(mounted_) + " for " + n : "PICK UP nozzle " + n,
            mounted_ ? "1. PUT BACK nozzle " + std::to_string(mounted_) : "The holder must be empty now.",
            (mounted_ ? "2. PICK UP nozzle " + n : std::string("From above, out to the front")) + (cam_ || touch_ ? ", then check" : ""),
            [this, change] { run(change, "Nozzle change"); });
    else if (s.present == 0)
        ask("PUT into empty slot " + n, mounted_ ? "The nozzle on the head becomes nozzle " + n + "." : "Only if one is on the head", mounted_ ? how : "(the machine knows of none).",
            [this, put] { run(put, "Put nozzle down"); });
    else
        dialog.open("Slot " + n, "The slot sensor can't be read.", "What should happen?",
                    {{"Cancel", Kind::Normal, nullptr},
                     {"Put", Kind::Normal, [this, put] { run(put, "Put nozzle down"); }},
                     {"Pick up", Kind::Primary, [this, change] { run(change, "Nozzle change"); }}});
}

// ---------------------------------------------------------------- parts

enum
{
    PT_FEEDER = 1,
    PT_PICK,
    PT_VACUUM,
    PT_ORIENT,
    PT_PLACE,
    PT_ALL
};

void PartTestScreen::enter()
{
    busy_.clear();
    result_[0].clear(), result_[1].clear();
    ui.send("CAM bottom INFO", nullptr, false); // opens the camera
    ui.send("LIGHT bottom PART", nullptr, false);
}

void PartTestScreen::leave() { cameraLights(-1); }

bool PartTestScreen::back() { return mayLeave(!busy_.empty()); }

void PartTestScreen::show(const Record &r)
{
    if (r.type == "pick")
    {
        const int part = (int)r.integer("part", -1);
        result_[0] = "pocket " + r.str("pocket") + ": " + (part < 0 ? "no vacuum sensor" : part ? "part on the nozzle" : "NO part on the nozzle") + f2(" (%.0f hPa)", r.num("drop"));
        result_[1] = r.str("note");
    }
    else if (r.type == "orient")
    {
        result_[0] = f2("angle %.1f  offset %.2f / %.2f mm", r.num("angle"), r.num("dx"), r.num("dy"));
        if (r.flag("too_far"))
            result_[0] += " (too far)";
        result_[1] = f2("straight at %.0f deg (%.2f off, %.0f turns)", r.num("target"), r.num("rest"), (float)r.integer("turns"));
        if (r.flag("rot_sign_wrong"))
            result_[1] += ", cam_bottom_rot_sign reversed?";
    }
    else if (r.type == "place")
    {
        const int part = (int)r.integer("part", -1);
        result_[0] = f2("placed at %.2f / %.2f, Z %.2f", r.num("x"), r.num("y"), r.num("z"));
        result_[1] = std::string(r.flag("corrected") ? "corrected by the camera" : "not measured") + (part == 1 ? ", STILL on the nozzle" : "");
    }
}

void PartTestScreen::run(const std::string &cmd, const std::string &what)
{
    busy_ = what;
    result_[0].clear(), result_[1].clear();
    ui.redraw();
    ui.send(
        cmd,
        [this](const Reply &r) {
            busy_.clear();
            for (const Record &rec : r.records)
                show(rec);
            if (!r.ok)
                result_[0] = r.error.substr(0, 52), result_[1] = r.error.size() > 52 ? r.error.substr(52) : "";
            ui.send("LIGHT bottom PART", nullptr, false);
            ui.redraw();
        },
        false);
}

void PartTestScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Parts", true, busy_.empty() ? "" : busy_.c_str(), th::ACCENT);
    drawCameraPicture(g, 0, 4, 28, 204, 144, px_);
    const int x = 212, w = 104;
    if (!busy_.empty())
        g.button(STOP_ID, "STOP", x, 60, w, 80, Kind::Danger, Icon::Stop);
    else
    {
        const auto list = machine.feeders();
        std::string name = "no feeders";
        if (!list.empty())
        {
            const auto &f = list[feeder_ % list.size()];
            name = std::to_string(f.num) + " " + (f.name.empty() ? f.part : f.name);
        }
        const MachineStatus s = machine.status();
        const bool vac = s.valve;
        g.button(PT_FEEDER, g.fit(name, Font::Small, w - 12).c_str(), x, 28, w, 23, Kind::Normal, Icon::None, Font::Small);
        g.button(PT_PICK, "Pick", x, 53, w, 23, Kind::Normal, Icon::None, Font::Small);
        g.button(PT_VACUUM, vac ? "Vacuum on" : "Vacuum off", x, 78, w, 23, vac ? Kind::Primary : Kind::Normal, Icon::None, Font::Small);
        g.button(PT_ORIENT, "Orientation", x, 103, w, 23, Kind::Normal, Icon::None, Font::Small);
        g.button(PT_PLACE, "Place", x, 128, w, 23, Kind::Normal, Icon::None, Font::Small);
        g.button(PT_ALL, "All in one", x, 153, w, 23, Kind::Primary, Icon::None, Font::Small);
    }
    if (result_[0].empty() && busy_.empty())
    {
        g.text("Own part: Vacuum on, hold it on the nozzle.", 8, 186, Font::Small, th::DIM);
        g.text("Places at Calibration > Positions > Test place", 8, 202, Font::Small, th::DIM);
    }
    else
    {
        g.text(g.fit(result_[0], Font::Small, 304), 8, 186, Font::Small, th::ACCENT);
        g.text(g.fit(result_[1], Font::Small, 304), 8, 202, Font::Small, th::TEXT);
    }
}

void PartTestScreen::action(uint16_t id)
{
    if (!busy_.empty())
    {
        if (id == STOP_ID)
            stopNow();
        return;
    }
    const auto list = machine.feeders();
    const std::string num = list.empty() ? "" : std::to_string(list[feeder_ % list.size()].num);
    const bool vac = machine.status().valve;
    switch (id)
    {
    case PT_FEEDER:
        if (!list.empty())
            feeder_ = (feeder_ + 1) % (int)list.size();
        ui.redraw();
        break;
    case PT_PICK:
        if (num.empty())
            ui.toast("No feeders yet", th::WARN);
        else
            run("TEST PICK " + num, "picking");
        break;
    case PT_VACUUM:
        ui.send(vac ? "VALVE OFF" : "PUMP ON", [vac](const Reply &r) {
            if (r.ok)
                ui.send(vac ? "PUMP OFF" : "VALVE ON");
        });
        break;
    case PT_ORIENT:
        run("TEST ORIENT", "measuring");
        break;
    case PT_PLACE:
        run("TEST PLACE", "placing");
        break;
    case PT_ALL:
    {
        if (vac || num.empty())
            ask("Part on the nozzle", "Straightens it on the camera (pin 1", "stays), places it at the test place.", [this] { run("TEST PART 0", "running"); });
        else
            ask("Feeder " + num, "Picks, straightens it on the camera", "(pin 1 stays), places it at the test place.", [this, num] { run("TEST PART " + num, "running"); });
        break;
    }
    }
}
