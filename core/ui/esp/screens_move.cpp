// Move (jog) and teaching a position (pocket X/Y, feeder E1)
#include "screens.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

MoveScreen moveScreen;
TeachScreen teachScreen;
ZCurrentScreen zCurrentScreen;

static const float STEPS[] = {0.1f, 1, 10, 50};
static const char *STEP_LABELS[] = {"0.1", "1", "10", "50"};
static const float TEACH_STEPS[] = {0.01f, 0.1f, 1, 10};
static const char *TEACH_LABELS[] = {"0.01", "0.1", "1", "10"};
static const float JOG_SPEED = 30; // mm/s (Z is capped by the controller)
static const char *AXES[] = {"X", "Y", "Z", "E1", "E0"};

static void sendJog(int axis, float d)
{
    char cmd[48];
    if (axis == 4)
        snprintf(cmd, sizeof(cmd), "E0 %.2f", d);
    else
        snprintf(cmd, sizeof(cmd), "JOG %s=%.3f speed=%.0f", axis == 3 ? "e1" : axis == 0 ? "x" : axis == 1 ? "y" : "z", d, JOG_SPEED);
    ui.send(cmd);
}

// ---------------------------------------------------------------- move

enum
{
    MV_AXIS = 1, // + axis (5)
    MV_YP = 20,
    MV_XM,
    MV_HALT,
    MV_XP,
    MV_YM,
    MV_ZP,
    MV_ZM,
    MV_STEP = 30, // + index
    MV_HOME = 40,
    MV_E1ZERO
};

void MoveScreen::jog(int axis, float dir)
{
    sendJog(axis, dir * STEPS[step_]);
}

bool MoveScreen::turn(int8_t steps)
{
    jog(axis_, steps);
    return true;
}

bool MoveScreen::press()
{
    axis_ = (axis_ + 1) % 5;
    return true;
}

void MoveScreen::draw(Gfx &g)
{
    const MachineStatus s = machine.status();
    char t[64];
    snprintf(t, sizeof(t), axis_ == 4 ? "step %s deg" : "step %s mm", STEP_LABELS[step_]);
    g.background();
    g.titleBar("Move", true, t);
    const float v[5] = {s.x, s.y, s.z, s.e1, s.e0};
    for (int i = 0; i < 5; i++)
    {
        snprintf(t, sizeof(t), i == 4 ? "%.0f°" : i == 3 ? "%.1f" : "%.2f", v[i]);
        g.valueBox(MV_AXIS + i, AXES[i], t, 8 + i * 61, 32, 58, 40, th::TEXT, i == axis_);
    }
    if (axis_ <= 1)
        snprintf(t, sizeof(t), "stick: X / Y · pressed: Z · click: next axis");
    else
        snprintf(t, sizeof(t), "stick up / down: move %s · press: next axis", AXES[axis_]);
    g.text(t, 160, 84, Font::Small, th::DIM, Align::Center);

    const int cx = 80, cy = 152;
    g.button(MV_YP, "Y+", cx - 22, cy - 62, 44, 36);
    g.button(MV_XM, "X-", cx - 70, cy - 18, 44, 36);
    g.button(MV_HALT, "", cx - 18, cy - 14, 36, 28, Kind::Normal, Icon::Stop);
    g.button(MV_XP, "X+", cx + 26, cy - 18, 44, 36);
    g.button(MV_YM, "Y-", cx - 22, cy + 26, 44, 36);
    // Right column: Z, or the selected E axis.
    const char *side = axis_ >= 2 ? AXES[axis_] : "Z";
    std::string p = std::string(side) + "+", m = std::string(side) + "-";
    g.button(MV_ZP, p.c_str(), 160, 90, 44, 36);
    g.button(MV_ZM, m.c_str(), 160, 134, 44, 36);
    for (int i = 0; i < 4; i++)
        g.button(MV_STEP + i, STEP_LABELS[i], 216 + (i % 2) * 50, 90 + (i / 2) * 44, 44, 36, i == step_ ? Kind::Primary : Kind::Normal);
    g.button(MV_HOME, "Home", 160, 182, 72, 34, Kind::Normal, Icon::Home);
    g.button(MV_E1ZERO, "E1 = 0", 240, 182, 72, 34);
}

void MoveScreen::action(uint16_t id)
{
    if (id >= MV_AXIS && id < MV_AXIS + 5)
        axis_ = id - MV_AXIS;
    else if (id >= MV_STEP && id < MV_STEP + 4)
        step_ = id - MV_STEP;
    else
        switch (id)
        {
        case MV_YP:
            jog(1, 1);
            break;
        case MV_YM:
            jog(1, -1);
            break;
        case MV_XP:
            jog(0, 1);
            break;
        case MV_XM:
            jog(0, -1);
            break;
        case MV_ZP:
            jog(axis_ >= 2 ? axis_ : 2, 1);
            break;
        case MV_ZM:
            jog(axis_ >= 2 ? axis_ : 2, -1);
            break;
        case MV_HALT:
            ui.send("HALT");
            break;
        case MV_HOME:
            homingScreen.start();
            break;
        case MV_E1ZERO:
            ui.send("SETPOS e1=0", [](const Reply &r) {
                if (r.ok)
                    ui.toast("E1 = 0 here");
            });
            break;
        }
}

// ---------------------------------------------------------------- X / Y / Z with a Z motor current

enum
{
    ZC_YP = 1,
    ZC_XM,
    ZC_HALT,
    ZC_XP,
    ZC_YM,
    ZC_ZP,
    ZC_ZM,
    ZC_LESS,
    ZC_VALUE,
    ZC_MORE,
    ZC_HOME,
    ZC_SAVE,
    ZC_SPREAD,
    ZC_STEP = 30 // + index
};
static const int ZC_MIN = 50, ZC_MAX = 1700;

int ZCurrentScreen::normal() const { return atoi(machine.setting("tmc_cur_z", "600").c_str()); }

void ZCurrentScreen::enter()
{
    mA_ = 0, step_ = 1, last_ = 0;
    spread_ = changed_ = waiting_ = told_ = false;
}

void ZCurrentScreen::leave()
{
    if (active() || changed_ || waiting_)
        ui.send("TMC BOOST z 0", nullptr, false); // still moving: the Octopus does it as soon as it stands
}

void ZCurrentScreen::set(int mA)
{
    mA = std::max(ZC_MIN, std::min(ZC_MAX, mA));
    mA_ = mA == normal() ? 0 : mA;
    changed_ = true, told_ = false;
    last_ = 0;
    ui.redraw();
}

// The Octopus takes it only while the machine stands, and drops it after 60 s, HALT or an alarm: sent again and again
void ZCurrentScreen::apply()
{
    const int mA = mA_;
    const bool spread = spread_;
    waiting_ = true;
    last_ = millis();
    // SpreadCycle alone: BOOST with the normal current (0 would end the boost)
    std::string cmd = "TMC BOOST z " + std::to_string(spread && !mA ? normal() : mA);
    if (spread)
        cmd += " spread=1";
    ui.send(
        cmd,
        [this, mA, spread](const Reply &r) {
            waiting_ = false;
            if (r.ok)
            {
                if (changed_ && mA == mA_ && spread == spread_)
                {
                    changed_ = false;
                    ui.redraw();
                }
                return;
            }
            const bool moving = r.error.find("stands still") != std::string::npos;
            if (!moving && !changed_)
            {
                changed_ = true;
                ui.redraw();
            }
            if (!moving && !told_)
            {
                told_ = true;
                ui.toast(r.error.find("usage") != std::string::npos ? "Motion board firmware too old: flash it" : "Z current: " + r.error, th::WARN);
            }
        },
        false, false);
}

void ZCurrentScreen::tick()
{
    stickJogXYZ();
    if (!waiting_ && (changed_ || active()) && (!last_ || millis() - last_ > (changed_ ? 400u : 5000u)))
        apply();
}

void ZCurrentScreen::draw(Gfx &g)
{
    const MachineStatus s = machine.status();
    char t[64];
    g.background();
    snprintf(t, sizeof(t), "step %s mm", STEP_LABELS[step_]);
    g.titleBar("Move, Z current", true, t);
    const float v[3] = {s.x, s.y, s.z};
    for (int i = 0; i < 3; i++)
    {
        snprintf(t, sizeof(t), "%.2f", v[i]);
        g.valueBox(0, AXES[i], t, 8 + i * 102, 32, 98, 40, th::TEXT, false);
    }
    g.text("stick: X / Y · pressed: Z", 80, 84, Font::Small, th::DIM, Align::Center);
    const int cx = 80, cy = 152;
    g.button(ZC_YP, "Y+", cx - 22, cy - 58, 44, 36);
    g.button(ZC_XM, "X-", cx - 70, cy - 18, 44, 36);
    g.button(ZC_HALT, "", cx - 18, cy - 14, 36, 28, Kind::Normal, Icon::Stop);
    g.button(ZC_XP, "X+", cx + 26, cy - 18, 44, 36);
    g.button(ZC_YM, "Y-", cx - 22, cy + 22, 44, 36);
    g.button(ZC_ZP, "Z+", 160, 78, 44, 30);
    g.button(ZC_ZM, "Z-", 160, 112, 44, 30);
    for (int i = 0; i < 4; i++)
        g.button(ZC_STEP + i, STEP_LABELS[i], 212 + (i % 2) * 52, 78 + (i / 2) * 34, 48, 30, i == step_ ? Kind::Primary : Kind::Normal);
    g.button(ZC_LESS, "-", 160, 148, 34, 30);
    snprintf(t, sizeof(t), "%d mA", wanted());
    g.button(ZC_VALUE, t, 198, 148, 76, 30, mA_ && !changed_ ? Kind::Primary : Kind::Normal);
    g.button(ZC_MORE, "+", 278, 148, 34, 30);
    g.button(ZC_SPREAD, spread_ ? "SpreadCycle: on" : "SpreadCycle: off", 160, 182, 152, 26,
             spread_ && !changed_ ? Kind::Primary : Kind::Normal);
    g.text(changed_ ? "not set yet" : active() ? "only on this screen" : "normal Z driver", 80, 222, Font::Small,
           changed_ ? th::WARN : th::DIM, Align::Center);
    g.button(ZC_HOME, "Home Z", 160, 212, 80, 24, Kind::Normal);
    g.button(ZC_SAVE, "Save", 244, 212, 68, 24);
}

void ZCurrentScreen::action(uint16_t id)
{
    if (id >= ZC_STEP && id < ZC_STEP + 4)
    {
        step_ = id - ZC_STEP;
        ui.redraw();
        return;
    }
    const float d = STEPS[step_];
    switch (id)
    {
    case ZC_YP:
    case ZC_YM:
        sendJog(1, id == ZC_YP ? d : -d);
        break;
    case ZC_XP:
    case ZC_XM:
        sendJog(0, id == ZC_XP ? d : -d);
        break;
    case ZC_ZP:
    case ZC_ZM:
        sendJog(2, id == ZC_ZP ? d : -d);
        break;
    case ZC_HALT:
        ui.send("HALT");
        if (active())
            changed_ = true; // HALT ends it: send it again
        break;
    case ZC_LESS:
        set(wanted() - 50);
        break;
    case ZC_MORE:
        set(wanted() + 50);
        break;
    case ZC_SPREAD:
        spread_ = !spread_;
        changed_ = true, told_ = false;
        last_ = 0;
        ui.redraw();
        break;
    case ZC_HOME:
        ui.send("HOME Z");
        break;
    case ZC_VALUE:
    {
        NumberEditor::Spec e;
        e.title = "Z motor current";
        e.what = "RMS, until you leave the Move screen";
        e.unit = "mA";
        e.value = (float)wanted(), e.min = ZC_MIN, e.max = ZC_MAX, e.decimals = 0;
        e.steps = {10, 50, 100}, e.step = 1;
        numberEditor.open(e, [this](float v) { set((int)lroundf(v)); });
        break;
    }
    case ZC_SAVE:
    {
        const int mA = wanted();
        auto save = [mA](const char *key) {
            char c[48];
            snprintf(c, sizeof(c), "SET %s %d", key, mA);
            ui.send(c, [](const Reply &r) {
                machine.refreshSettings();
                if (r.ok)
                    ui.toast("Saved", th::OK);
            });
        };
        dialog.open("Save " + std::to_string(mA) + " mA", "Always: the normal Z motor current", "Rack: only for nozzle changes",
                    {{"Cancel", Kind::Normal, nullptr},
                     {"Rack", Kind::Normal, [save] { save("nozzle_cur"); }},
                     {"Always", Kind::Primary, [save] { save("tmc_cur_z"); }}},
                    Icon::Motor, th::ACCENT);
        break;
    }
    }
}

// ---------------------------------------------------------------- teach

enum
{
    T_BOX = 1, // + 0/1/2
    T_MINUS0 = 10,
    T_PLUS0,
    T_MINUS1,
    T_PLUS1,
    T_MINUS2,
    T_PLUS2,
    T_STEP = 20, // + index
    T_CANCEL = 30,
    T_SAVE,
    T_LIVE
};

void TeachScreen::openXY(const std::string &title, std::function<void(float, float)> onSave)
{
    e1_ = false;
    axis_ = 0;
    step_ = 1;
    title_ = title;
    onSaveXY_ = onSave;
    ui.push(this);
}

void TeachScreen::openE1(const std::string &title, std::function<void(float)> onSave)
{
    e1_ = true;
    axis_ = 0;
    step_ = 2;
    title_ = title;
    onSaveE1_ = onSave;
    ui.push(this);
}

void TeachScreen::jog(int axis, int dir)
{
    sendJog(e1_ ? 3 : axis, dir * TEACH_STEPS[step_]);
}

bool TeachScreen::turn(int8_t steps)
{
    jog(axis_, steps);
    return true;
}

bool TeachScreen::press()
{
    if (!e1_)
        axis_ = (axis_ + 1) % 3; // knob: X, Y, Z
    else
        step_ = (step_ + 1) % 4;
    return true;
}

void TeachScreen::draw(Gfx &g)
{
    const MachineStatus s = machine.status();
    char t[64];
    snprintf(t, sizeof(t), "step %s mm", TEACH_LABELS[step_]);
    g.background();
    g.titleBar(title_.c_str(), true, t);
    if (e1_)
    {
        snprintf(t, sizeof(t), "%.2f", s.e1);
        g.valueBox(T_BOX, "E1 carriage", t, 8, 32, 304, 48, th::TEXT, true);
        g.text("Stick: move E1 until the feeder motor engages · press: step", 160, 92, Font::Small, th::DIM, Align::Center);
        g.button(T_MINUS0, "E1-", 8, 104, 148, 40);
        g.button(T_PLUS0, "E1+", 164, 104, 148, 40);
    }
    else
    {
        const float v[3] = {s.x, s.y, s.z};
        static const char *const N[3] = {"X", "Y", "Z"};
        for (int i = 0; i < 3; i++)
        {
            snprintf(t, sizeof(t), "%.2f", v[i]);
            g.valueBox(T_BOX + i, N[i], t, 8 + i * 102, 32, 98, 48, th::TEXT, axis_ == i);
        }
        g.text("stick: X / Y · pressed: Z · Z-: nozzle down", 160, 92, Font::Small, th::DIM, Align::Center);
        static const char *const L[6] = {"X-", "X+", "Y-", "Y+", "Z-", "Z+"};
        for (int i = 0; i < 6; i++)
            g.button(T_MINUS0 + i, L[i], 8 + i * 52, 104, 48, 40);
    }
    for (int i = 0; i < 4; i++)
        g.button(T_STEP + i, TEACH_LABELS[i], 8 + i * 78, 152, 70, 30, i == step_ ? Kind::Primary : Kind::Normal, Icon::None, Font::Small);
    if (e1_)
    {
        g.button(T_CANCEL, "Cancel", 8, 192, 148, 38);
        g.button(T_SAVE, "Save here", 164, 192, 148, 38, Kind::Primary, Icon::Check);
    }
    else
    {
        g.button(T_CANCEL, "Cancel", 8, 192, 92, 38);
        g.button(T_LIVE, "Live camera", 106, 192, 100, 38, Kind::Normal, Icon::Sensor, Font::Small);
        g.button(T_SAVE, "Save here", 212, 192, 100, 38, Kind::Primary, Icon::Check);
    }
}

void TeachScreen::action(uint16_t id)
{
    if (id >= T_BOX && id <= T_BOX + 2)
        axis_ = e1_ ? 0 : id - T_BOX;
    else if (id >= T_STEP && id < T_STEP + 4)
        step_ = id - T_STEP;
    else if (id == T_MINUS0 || id == T_PLUS0)
        jog(0, id == T_PLUS0 ? 1 : -1);
    else if (id == T_MINUS1 || id == T_PLUS1)
        jog(1, id == T_PLUS1 ? 1 : -1);
    else if (!e1_ && (id == T_MINUS2 || id == T_PLUS2))
        jog(2, id == T_PLUS2 ? 1 : -1);
    else if (id == T_CANCEL)
        ui.pop();
    else if (id == T_LIVE)
        camerasScreen.open(1);
    else if (id == T_SAVE)
    {
        // Wait until the moves are done, then read the exact position.
        ui.send("WAIT", [this](const Reply &w) {
            if (!w.ok)
                return;
            ui.send("POS", [this](const Reply &r) {
                if (!r.ok || r.records.empty())
                    return;
                const Record &p = r.records[0];
                ui.pop();
                if (e1_ && onSaveE1_)
                    onSaveE1_(p.num("e1"));
                else if (!e1_ && onSaveXY_)
                    onSaveXY_(p.num("x"), p.num("y"));
            });
        });
    }
}
