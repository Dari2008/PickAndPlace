// Calibration -> Keep-out zones: list, and one zone (corners and heights taken over where the head stands)
#include "screens.h"
#include <cmath>

KeepoutScreen keepoutScreen;
KeepoutZoneScreen keepoutZoneScreen;

static std::string heightText(float h)
{
    if (h <= -49.9f)
        return "off";
    char t[24];
    snprintf(t, sizeof(t), "%.1f mm", (double)h);
    return t;
}

// ---------------------------------------------------------------- list

enum
{
    KO_ROWS = 10
};

void KeepoutScreen::enter() { load(); }

void KeepoutScreen::load()
{
    ui.send(
        "KEEPOUT",
        [this](const Reply &r) {
            if (!r.ok)
                return;
            zones_.clear();
            for (const Record &rec : r.records)
                if (rec.type == "zone")
                    zones_.push_back(rec);
            ui.redraw();
        },
        false);
}

void KeepoutScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Keep-out zones");
    std::vector<Row> rows;
    for (const Record &z : zones_)
    {
        Row r;
        r.icon = Icon::Warn, r.iconColor = z.flag("on") ? th::WARN : th::DIM;
        r.label = z.str("name");
        r.sub = "nozzle " + heightText(z.num("nozzle")) + " · paste " + heightText(z.num("paste"));
        r.value = !z.flag("complete") ? "not set" : z.flag("on") ? "on" : "off";
        r.chev = true;
        rows.push_back(r);
    }
    Row add;
    add.icon = Icon::Plus, add.label = "Add a zone", add.sub = "a rectangle: no tip lower than its height in there";
    rows.push_back(add);
    list_.draw(g, KO_ROWS, rows, 25, 35);
}

void KeepoutScreen::action(uint16_t id)
{
    if (id < KO_ROWS)
        return;
    const size_t i = id - KO_ROWS;
    if (i < zones_.size())
        keepoutZoneScreen.open(zones_[i]);
    else
        ui.send("KEEPOUT ADD", [](const Reply &r) {
            if (r.ok && !r.records.empty())
                keepoutZoneScreen.open(r.records[0]);
        });
}

// ---------------------------------------------------------------- one zone

enum
{
    KZ_C1 = 1,
    KZ_C2,
    KZ_NOZ,
    KZ_NOZ_SET,
    KZ_PASTE,
    KZ_PASTE_SET,
    KZ_ON,
    KZ_TIP,
    KZ_DEL
};

void KeepoutZoneScreen::open(const Record &z)
{
    z_ = z;
    ui.push(this);
}

void KeepoutZoneScreen::send(const std::string &what)
{
    ui.send("KEEPOUT " + z_.str("num") + " " + what, [this](const Reply &r) {
        for (const Record &rec : r.records)
            if (rec.type == "zone")
                z_ = rec;
        if (r.ok)
            ui.toast("Saved", th::OK);
        ui.redraw();
    });
}

void KeepoutZoneScreen::type(const char *key, const char *title)
{
    NumberEditor::Spec s;
    s.title = title;
    s.what = "lowest height above the worktop, -50 = off";
    s.unit = "mm";
    const float now = z_.num(key);
    s.value = now <= -49.9f ? 5 : now;
    s.min = -50, s.max = 100, s.decimals = 1, s.steps = {0.1f, 1, 10}, s.step = 1;
    const std::string k = key;
    numberEditor.open(s, [this, k](float v) {
        char t[48];
        snprintf(t, sizeof(t), "%s=%.2f", k.c_str(), (double)v);
        send(t);
    });
}

void KeepoutZoneScreen::draw(Gfx &g)
{
    g.background();
    const bool on = z_.flag("on");
    g.titleBar(z_.str("name").c_str(), true, on ? "on" : "off", on ? th::WARN : th::DIM);
    const MachineStatus st = machine.status();
    char t[80];
    snprintf(t, sizeof(t), "X %.2f  Y %.2f  Z %.2f", (double)st.x, (double)st.y, (double)st.z);
    g.text(t, 10, 40, Font::Body, th::ACCENT);
    auto corner = [&](const char *x, const char *y) {
        if (z_.num(x) < 0 || z_.num(y) < 0)
            return std::string("not set");
        char c[32];
        snprintf(c, sizeof(c), "%.0f / %.0f", (double)z_.num(x), (double)z_.num(y));
        return std::string(c);
    };
    const int w = 146, h = 28;
    auto button = [&](int id, const std::string &s, int col, int row, Kind k = Kind::Normal) {
        g.button(id, s.c_str(), 10 + col * 154, 56 + row * 32, w, h, k, Icon::None, Font::Small);
    };
    button(KZ_C1, "Corner 1: " + corner("x1", "y1"), 0, 0);
    button(KZ_C2, "Corner 2: " + corner("x2", "y2"), 1, 0);
    button(KZ_NOZ, "Nozzle height = here", 0, 1);
    button(KZ_NOZ_SET, "Nozzle: " + heightText(z_.num("nozzle")), 1, 1);
    button(KZ_PASTE, "Paste height = here", 0, 2);
    button(KZ_PASTE_SET, "Paste: " + heightText(z_.num("paste")), 1, 2);
    button(KZ_TIP, paste_ ? "Corners with: paste tip" : "Corners with: nozzle", 0, 3);
    button(KZ_ON, on ? "Switch off" : "Switch on", 1, 3, on ? Kind::Normal : Kind::Primary);
    button(KZ_DEL, "Delete", 1, 4, Kind::Danger);
    if (!st.homed)
        g.text("Not homed", 14, 198, Font::Small, th::WARN);
    g.hint("stick: X / Y · pressed: Z · tap a corner: taken over");
}

void KeepoutZoneScreen::action(uint16_t id)
{
    const std::string tip = paste_ ? " PASTE" : "";
    switch (id)
    {
    case KZ_C1:
        send("CORNER 1" + tip);
        break;
    case KZ_C2:
        send("CORNER 2" + tip);
        break;
    case KZ_NOZ:
        send("HERE NOZZLE");
        break;
    case KZ_PASTE:
        send("HERE PASTE");
        break;
    case KZ_NOZ_SET:
        type("nozzle", "Nozzle: lowest height");
        break;
    case KZ_PASTE_SET:
        type("paste", "Paste tip: lowest height");
        break;
    case KZ_TIP:
        paste_ = !paste_;
        ui.redraw();
        break;
    case KZ_ON:
        send(z_.flag("on") ? "on=0" : "on=1");
        break;
    case KZ_DEL:
    {
        const std::string line = "KEEPOUT " + z_.str("num") + " DELETE";
        dialog.open("Delete " + z_.str("name") + "?", "", "", {{"Cancel", Kind::Normal, nullptr}, {"Delete", Kind::Danger, [line] {
                        ui.send(line, [](const Reply &r) {
                            if (r.ok)
                                ui.pop();
                        });
                    }}});
        break;
    }
    }
}
