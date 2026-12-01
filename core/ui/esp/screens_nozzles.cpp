// Nozzle rack (Pi): slots with name / sensor / on the head; change, rename, tip offset, teach the rack
#include "screens.h"
#include "../../octo/octopus.h"
#include <cmath>

NozzlesScreen nozzlesScreen;

enum
{
    NZ_ROWS = 200, // + row: the slots, then put back, teach first, teach last, heights
};

static std::string slotTitle(int num, const std::string &name)
{
    return std::to_string(num) + "  " + (name.empty() ? std::string("(no name)") : name);
}

void NozzlesScreen::poll()
{
    waiting_ = true;
    ui.send(
        "NOZZLES",
        [this](const Reply &r) {
            waiting_ = false;
            if (!r.ok)
                return;
            std::vector<Slot> list;
            for (auto &rec : r.records)
            {
                if (rec.type == "rack")
                    mounted_ = (int)rec.integer("mounted");
                if (rec.type != "nozzle")
                    continue;
                Slot s;
                s.num = (int)rec.integer("num");
                s.name = rec.str("name");
                s.dx = rec.num("dx"), s.dy = rec.num("dy"), s.dz = rec.num("dz"), s.x = rec.num("x"), s.y = rec.num("y");
                s.present = (int)rec.integer("present", -1);
                s.mounted = rec.flag("mounted");
                list.push_back(s);
            }
            slots_ = std::move(list);
            ui.redraw();
        },
        false, false);
}

void NozzlesScreen::tick()
{
    // A nozzle taken out by hand changes its sensor: look again every second
    if (!waiting_ && !busy_ && millis() - lastPoll_ > 1000)
    {
        lastPoll_ = millis();
        poll();
    }
}

void NozzlesScreen::draw(Gfx &g)
{
    g.background();
    std::string on = "none";
    for (auto &s : slots_)
        if (s.mounted)
            on = s.name.empty() ? "slot " + std::to_string(s.num) : s.name;
    std::string right = busy_ ? std::string("changing ...") : "on head: " + on;
    const OctoStatus os = octo.status();
    if (touching_ && os.loadOk)
    {
        char t[32];
        snprintf(t, sizeof(t), "touching: %.1f g", (double)os.load);
        right = t;
    }
    g.titleBar("Nozzles", true, right.c_str(), busy_ ? th::ACCENT : th::DIM);
    std::vector<Row> rows;
    for (auto &s : slots_)
    {
        Row r;
        r.icon = s.present == 1 ? Icon::Check : s.mounted ? Icon::Move : Icon::None;
        r.iconColor = s.present == 1 ? th::OK : s.mounted ? th::ACCENT : th::DIM;
        r.label = slotTitle(s.num, s.name);
        r.sub = s.mounted ? "on the head" : s.present == 1 ? "in the rack" : s.present == 0 ? "slot empty" : "sensor unknown";
        if (s.dx != 0 || s.dy != 0)
        {
            char t[40];
            snprintf(t, sizeof(t), " · offset %.2f / %.2f", s.dx, s.dy);
            r.sub += t;
        }
        if (s.mounted)
            r.pill = "ON HEAD";
        r.chev = true;
        rows.push_back(r);
    }
    if (slots_.empty())
    {
        Row r;
        r.icon = Icon::Warn, r.label = "No nozzle rack";
        r.sub = "set the number of slots: Settings, nozzle_count";
        rows.push_back(r);
    }
    Row put, touchRow, rackY, push, park, pushOff, travel, heights, invert, front;
    put.icon = Icon::Back, put.label = "Put the nozzle back";
    put.sub = mounted_ ? "into its slot, the head stays empty" : "nothing on the head";
    touchRow.icon = Icon::Sensor, touchRow.label = "Touch off on the load cell";
    touchRow.sub = machine.setting("loadcell", "0") == "1" ? "measures the tip height of the nozzle on the head"
                                                         : "no load cell (Settings > Load cell)";
    rackY.icon = Icon::Move, rackY.label = "Rack Y", rackY.sub = "the same for every slot", rackY.chev = true;
    rackY.value = machine.setting("nozzle_y", "0");
    push.icon = park.icon = travel.icon = Icon::Move, push.chev = park.chev = travel.chev = true;
    push.label = "Z: push-on", push.sub = "jog the holder onto a nozzle, save";
    push.value = machine.setting("nozzle_z_pick", "?");
    park.label = "Z: park", park.sub = "jog until the nozzle sits in its slot, save";
    park.value = machine.setting("nozzle_z_drop", "?");
    pushOff.icon = Icon::Move, pushOff.chev = true;
    pushOff.label = "Z: push-off", pushOff.sub = "putting back: in the slot, the nozzle comes off here";
    pushOff.value = machine.setting("nozzle_z_off", "?");
    travel.label = "Z: travel at the rack", travel.sub = "clear of the rack, free to move sideways";
    travel.value = machine.setting("nozzle_z_safe", "?");
    heights.icon = Icon::Gear, heights.label = "Type the heights in", heights.chev = true;
    heights.sub = "push-on, then park";
    invert.icon = Icon::Sensor, invert.label = "Invert slot sensors";
    invert.sub = "full slots show empty and the other way round";
    invert.value = machine.setting("nozzle_sensor_invert", "0") == "1" ? "on" : "off";
    rows.push_back(put);
    rows.push_back(touchRow);
    rows.push_back(rackY);
    for (const Slot &s : slots_)
    {
        Row r;
        const std::string k = "nozzle_x_" + std::to_string(s.num);
        r.icon = Icon::Move, r.label = "Slot " + std::to_string(s.num) + " X", r.chev = true;
        r.value = machine.setting(k.c_str(), "0");
        r.sub = r.value == "0" ? "not set yet" : "holder centred over this slot";
        if (r.value == "0")
            r.valueColor = th::WARN;
        rows.push_back(r);
    }
    rows.push_back(push);
    rows.push_back(park);
    rows.push_back(pushOff);
    rows.push_back(travel);
    rows.push_back(heights);
    front.icon = Icon::Gear, front.label = "Distance to the front", front.chev = true;
    front.sub = "from every slot, Y only; 0 = straight from above";
    front.value = machine.setting("nozzle_slide_y", "0") + " mm";
    rows.push_back(invert);
    rows.push_back(front);
    list_.draw(g, NZ_ROWS, rows);
}

void NozzlesScreen::touch()
{
    busy_ = touching_ = true;
    ui.redraw();
    ui.send(
        "NOZZLE TOUCH",
        [this](const Reply &r) {
            busy_ = touching_ = false;
            if (r.ok && !r.records.empty())
            {
                char t[64];
                snprintf(t, sizeof(t), "Tip height measured: reach %.2f mm", r.records[0].num("reach"));
                ui.toast(t, th::OK);
            }
            poll();
        },
        true, true);
}

void NozzlesScreen::change(int slot)
{
    busy_ = true;
    ui.redraw();
    ui.send(
        "NOZZLE CHANGE " + std::to_string(slot),
        [this, slot](const Reply &r) {
            busy_ = false;
            if (r.ok)
                ui.toast(slot ? "Nozzle " + std::to_string(slot) + " is on the head" : "Nozzle put back");
            poll();
        },
        true, true);
}

static void editOffset(const NozzlesScreen::Slot s)
{
    NumberEditor::Spec x;
    x.title = "Offset X · nozzle " + std::to_string(s.num);
    x.what = "tip offset from the holder centre";
    x.unit = "mm";
    x.value = s.dx, x.min = -5, x.max = 5, x.decimals = 2, x.steps = {0.01f, 0.1f, 1};
    numberEditor.open(x, [s](float vx) {
        ui.post([s, vx] {
            NumberEditor::Spec y;
            y.title = "Offset Y · nozzle " + std::to_string(s.num);
            y.what = "tip offset from the holder centre";
            y.unit = "mm";
            y.value = s.dy, y.min = -5, y.max = 5, y.decimals = 2, y.steps = {0.01f, 0.1f, 1};
            numberEditor.open(y, [s, vx](float vy) {
                char c[64];
                snprintf(c, sizeof(c), "NOZZLE %d dx=%.3f dy=%.3f", s.num, vx, vy);
                ui.send(c);
            });
        });
    });
}

static void editHeights()
{
    NumberEditor::Spec z;
    z.title = "Push-on height";
    z.what = "seesaw Z that pushes a nozzle on (- = nozzle side down)";
    z.unit = "mm";
    z.value = (float)atof(machine.setting("nozzle_z_pick", "-8").c_str()), z.min = -50, z.max = 50, z.decimals = 2;
    z.steps = {0.1f, 1, 5};
    numberEditor.open(z, [](float v) {
        char c[48];
        snprintf(c, sizeof(c), "SET nozzle_z_pick %.2f", v);
        ui.send(c);
        ui.post([] {
            NumberEditor::Spec d;
            d.title = "Park height";
            d.what = "seesaw Z at which a nozzle sits in its slot";
            d.unit = "mm";
            d.value = (float)atof(machine.setting("nozzle_z_drop", "-8").c_str()), d.min = -50, d.max = 50, d.decimals = 2;
            d.steps = {0.1f, 1, 5};
            numberEditor.open(d, [](float v2) {
                char c2[48];
                snprintf(c2, sizeof(c2), "SET nozzle_z_drop %.2f", v2);
                ui.send(c2);
            });
        });
    });
}

// Rack Y (slot = 0) or the X of one slot: jog there, or type it in
static void rackPosition(int slot)
{
    const std::string key = slot ? "nozzle_x_" + std::to_string(slot) : "nozzle_y";
    const std::string title = slot ? "Slot " + std::to_string(slot) + " X" : "Rack Y";
    auto save = [key](float v) {
        char c[64];
        snprintf(c, sizeof(c), "SET %s %.2f", key.c_str(), v);
        ui.send(c, [](const Reply &r) {
            machine.refreshSettings();
            if (r.ok)
                ui.toast("Saved", th::OK);
        });
    };
    dialog.open(title, slot ? "Holder centred over this slot:" : "Holder centred over a slot:",
                slot ? "only X is saved." : "only Y is saved, for every slot.",
                {{"Cancel", Kind::Normal, nullptr},
                 {"Type in", Kind::Normal,
                  [key, title, slot, save] {
                      NumberEditor::Spec e;
                      e.title = title;
                      e.what = slot ? "machine X of this slot" : "machine Y of every slot";
                      e.unit = "mm";
                      e.value = (float)atof(machine.setting(key.c_str(), "0").c_str()), e.min = -1000, e.max = 2000, e.decimals = 2;
                      e.steps = {0.01f, 0.1f, 1, 10}, e.step = 2;
                      numberEditor.open(e, save);
                  }},
                 {"Jog there", Kind::Primary, [title, slot, save] { teachScreen.openXY(title, [slot, save](float x, float y) { save(slot ? x : y); }); }}},
                Icon::Move, th::ACCENT, 2);
}

void NozzlesScreen::action(uint16_t id)
{
    if (id < NZ_ROWS || busy_)
        return;
    const int i = id - NZ_ROWS;
    const int n = (int)slots_.size();
    const int base = slots_.empty() ? 1 : n; // the "no rack" row stands in for the slots
    if (i < n)
    {
        const Slot s = slots_[i];
        dialog.open(slotTitle(s.num, s.name),
                    s.mounted ? "This nozzle is on the head." : s.present == 1 ? "In the rack." : "The slot is empty.",
                    "Pick it up, rename it or set its tip offset.",
                    {{"Name", Kind::Normal,
                      [s] {
                          textInput.open("Nozzle " + std::to_string(s.num), s.name, false, 15, [s](const std::string &t) {
                              std::string clean;
                              for (char c : t)
                                  if (c != ' ' && c != '"')
                                      clean += c;
                              ui.send("NOZZLE " + std::to_string(s.num) + " name=" + clean);
                          });
                      }},
                     {"Offset", Kind::Normal, [s] { editOffset(s); }},
                     {"Pick up", Kind::Primary, [this, s] { change(s.num); }}},
                    Icon::Check, th::ACCENT, 2);
        return;
    }
    switch (i - base)
    {
    case 0:
        if (mounted_)
            change(0);
        break;
    case 1:
        touch();
        break;
    case 2:
        rackPosition(0);
        break;
    }
    if (i - base < 3)
        return;
    const int xs = (int)slots_.size(); // one "Slot n X" row each
    if (i - base >= 3 && i - base < 3 + xs)
    {
        rackPosition(slots_[i - base - 3].num);
        return;
    }
    switch (i - base - xs + 1) // the rows after them, numbered as before
    {
    case 4:
        teachPosScreen.open({"nozzle_z_pick", "Z: nozzle push-on", "holder pressed firmly onto a nozzle in its slot", "Z RACK"});
        break;
    case 5:
        teachPosScreen.open({"nozzle_z_drop", "Z: nozzle park", "nozzle sits in its slot", "Z PARK"});
        break;
    case 6:
        teachPosScreen.open({"nozzle_z_off", "Z: nozzle push-off", "holder in the slot where the nozzle comes off", "Z PUSHOFF"});
        break;
    case 7:
        teachPosScreen.open({"nozzle_z_safe", "Z: travel at the rack", "holder and nozzle clear of the rack, free to move", "Z SAFE"});
        break;
    case 8:
        editHeights();
        break;
    case 10:
    {
        NumberEditor::Spec d;
        d.title = "Distance to the front";
        d.what = "Y from a slot to its front; - = towards smaller Y";
        d.unit = "mm";
        d.value = (float)atof(machine.setting("nozzle_slide_y", "0").c_str()), d.min = -100, d.max = 100, d.decimals = 1;
        d.steps = {0.1f, 1, 10}, d.step = 1;
        numberEditor.open(d, [](float v) {
            char c[64];
            ui.send("SET nozzle_slide_x 0");
            snprintf(c, sizeof(c), "SET nozzle_slide_y %.2f", v);
            ui.send(c, [](const Reply &) { machine.refreshSettings(); });
        });
        break;
    }
    case 9:
        ui.send(machine.setting("nozzle_sensor_invert", "0") == "1" ? "SET nozzle_sensor_invert 0" : "SET nozzle_sensor_invert 1",
                [this](const Reply &) {
                    machine.refreshSettings();
                    poll();
                });
        break;
    }
}

// ---------------------------------------------------------------- sensor order
NozzleLearnScreen nozzleLearnScreen;

void NozzleLearnScreen::apply(const Reply &r)
{
    waiting_ = false;
    failed_ = !r.ok || r.records.empty();
    if (failed_)
    {
        active_ = false;
        ui.redraw();
        return;
    }
    const Record &l = r.records[0];
    active_ = l.flag("active");
    next_ = (int)l.integer("next");
    count_ = (int)l.integer("count");
    two_ = l.str("step") == "two";
    bits_ = l.str("bits");
    changed_ = (int)l.integer("changed");
    noisy_ = (int)l.integer("noisy");
    if (l.str("step") == "finished")
    {
        done_ = true;
        machine.refreshSettings();
    }
    ui.redraw();
}

void NozzleLearnScreen::enter()
{
    done_ = two_ = failed_ = active_ = false;
    next_ = count_ = 0;
    bits_.clear();
    lastPoll_ = millis();
    waiting_ = true;
    ui.send("NOZZLE LEARN START", [this](const Reply &r) { apply(r); }, false, false);
}

void NozzleLearnScreen::tick()
{
    if (!active_ || waiting_ || millis() - lastPoll_ < 250)
        return;
    lastPoll_ = millis();
    waiting_ = true;
    ui.send("NOZZLE LEARN", [this](const Reply &r) { apply(r); }, false, false);
}

bool NozzleLearnScreen::back()
{
    if (active_)
        ui.send("NOZZLE LEARN CANCEL");
    return true;
}

void NozzleLearnScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar("Nozzle sensor order");
    g.card(8, 40, 304, 150);
    char t[48];
    if (failed_)
    {
        g.text("Tool changer not heard", 160, 90, Font::Body, th::WARN, Align::Center);
        g.text("check the wire and nozzle_count", 160, 122, Font::Body, th::DIM, Align::Center);
    }
    else if (done_)
    {
        g.text("Saved", 160, 80, Font::Big, th::OK, Align::Center);
        snprintf(t, sizeof(t), "slot 1..%d = bit %s", count_, bits_.c_str());
        g.text(t, 160, 122, Font::Body, th::TEXT, Align::Center);
    }
    else if (active_)
    {
        snprintf(t, sizeof(t), "Trigger slot %d of %d", next_, count_);
        g.text(t, 160, 80, Font::Big, th::TEXT, Align::Center);
        auto list = [](int mask) {
            std::string s;
            for (int i = 0; i < 8; i++)
                if ((mask >> i) & 1)
                    s += (s.empty() ? "" : ", ") + std::to_string(i);
            return s;
        };
        const std::string hint = two_     ? "Bits " + list(changed_) + " changed: wait, then again"
                                 : noisy_ ? "Bit " + list(noisy_) + " flickers: turn its pot"
                                          : std::string("nozzle in or out, hold it 1 s");
        g.text(hint, 160, 122, Font::Body, two_ || noisy_ ? th::WARN : th::DIM, Align::Center);
        if (!bits_.empty())
            g.text("bits so far: " + bits_, 160, 152, Font::Body, th::DIM, Align::Center);
    }
    else
        g.text("...", 160, 100, Font::Big, th::DIM, Align::Center);
}
