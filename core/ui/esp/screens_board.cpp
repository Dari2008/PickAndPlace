// Find the board: a job waits in LOCATE_BOARD (or Testing -> Check PCB position, without a job). Jog the top camera over board corners with the stick, take
// photos until all four corners are found, then use the position (BOARD SHOT / CLEAR / DONE)
#include "screens.h"
#include "screens_pi.h"

#include <cstdio>

BoardScreen boardScreen;

enum
{
    BD_SHOT = 1,
    BD_CLEAR,
    BD_OK
};

static std::string f3(const char *fmt, float a, float b = 0, float c = 0)
{
    char t[96];
    snprintf(t, sizeof(t), fmt, (double)a, (double)b, (double)c);
    return t;
}

static const char *const CORNER_NAMES[4] = {"LL", "LR", "UR", "UL"};

static std::string spoken(int mask)
{
    static const char *const W[4] = {"lower left", "lower right", "upper right", "upper left"};
    std::string s;
    for (int k = 0; k < 4; k++)
        if ((mask >> k) & 1)
            s += (s.empty() ? "" : ", ") + std::string(W[k]);
    return s;
}

static int maskOf(const std::string &names)
{
    int m = 0;
    for (int k = 0; k < 4; k++)
        if (names.find(CORNER_NAMES[k]) != std::string::npos)
            m |= 1 << k;
    return m;
}

void BoardScreen::openTest()
{
    test_ = true;
    ui.send("BOARD CLEAR", nullptr, false); // start with no corners
    ui.push(this);
}

void BoardScreen::enter()
{
    have_ = 0;
    busy_ = false;
    line_[0] = "Put board corners in the picture,";
    line_[1] = "then Photo. Short boards: 2 photos.";
    ui.send("BOARD", [this](const Reply &r) { read(r); }, false);
    cameraLights(1);
}

void BoardScreen::leave()
{
    cameraLights(-1);
    test_ = false;
}

void BoardScreen::read(const Reply &r)
{
    for (const Record &rec : r.records)
        if (rec.type == "board")
            have_ = maskOf(rec.str("have"));
    ui.redraw();
}

void BoardScreen::draw(Gfx &g)
{
    g.background();
    int n = 0;
    for (int k = 0; k < 4; k++)
        n += (have_ >> k) & 1;
    char t[32];
    snprintf(t, sizeof(t), "%d of 4 corners", n);
    g.titleBar(test_ ? "Check PCB position" : "Find the board", true, t, n == 4 ? th::OK : th::DIM);
    drawCameraPicture(g, 1, 4, 28, 204, 152, px_);
    // the board with its corners: green = found
    const int bx = 228, by = 36, bw = 72, bh = 40;
    g.rframe(bx, by, bw, bh, 3, th::DIM);
    const int cx[4] = {bx, bx + bw, bx + bw, bx}, cy[4] = {by + bh, by + bh, by, by};
    for (int k = 0; k < 4; k++)
    {
        if ((have_ >> k) & 1)
            g.disc(cx[k], cy[k], 6, th::OK);
        else
            g.ring(cx[k], cy[k], 6, th::WARN, 2);
    }
    g.button(BD_SHOT, busy_ ? "..." : "Photo", 212, 88, 104, 32, Kind::Primary, Icon::Sensor);
    g.button(BD_CLEAR, "Again", 212, 124, 104, 26);
    g.button(BD_OK, "OK", 212, 154, 104, 26, n == 4 ? Kind::Primary : Kind::Normal, Icon::Check);
    g.text(g.fit(line_[0], Font::Small, 312), 6, 192, Font::Small, th::TEXT);
    g.text(g.fit(line_[1], Font::Small, 312), 6, 208, Font::Small, th::DIM);
    g.hint("stick: move the camera · button held: Z");
}

void BoardScreen::shot()
{
    busy_ = true;
    line_[0] = "Looking for corners ...", line_[1].clear();
    ui.redraw();
    ui.send(
        "BOARD SHOT",
        [this](const Reply &r) {
            busy_ = false;
            if (!r.ok)
            {
                line_[0] = r.error.empty() ? "No board corner found" : r.error;
                line_[1] = "Move a corner into the picture, light, contrast";
                ui.redraw();
                return;
            }
            int found = 0;
            for (const Record &rec : r.records)
                if (rec.type == "shot")
                    found = maskOf(rec.str("found"));
            read(r);
            line_[0] = "Found: " + spoken(found);
            line_[1] = have_ == 15 ? "All four corners: press OK" : "Still missing: " + spoken(15 & ~have_);
            ui.redraw();
        },
        false);
}

void BoardScreen::finish()
{
    ui.send(
        "BOARD",
        [this](const Reply &r) {
            read(r);
            for (const Record &rec : r.records)
            {
                if (rec.type != "fit")
                    continue;
                if (!rec.flag("ok"))
                {
                    dialog.open("Board not found", rec.str("error").substr(0, 46), rec.str("error").size() > 46 ? rec.str("error").substr(46, 46) : "",
                                {{"OK", Kind::Normal, nullptr},
                                 {"Start again", Kind::Primary, [this] { ui.send("BOARD CLEAR", [this](const Reply &r2) { read(r2); }); }}},
                                Icon::Warn, th::WARN);
                    return;
                }
                const std::string l1 = f3("X %.2f  Y %.2f  angle %.2f deg", rec.num("x"), rec.num("y"), rec.num("angle"));
                const std::string l2 = f3("size %.2f x %.2f mm, fit %.2f mm", rec.num("w"), rec.num("h"), rec.num("err"));
                line_[0] = l1, line_[1] = l2; // stays on the screen after the dialog
                auto again = [this] { ui.send("BOARD CLEAR", [this](const Reply &r2) { read(r2); }); };
                if (test_)
                    dialog.open("Board found", l1, l2, {{"Again", Kind::Normal, again}, {"Done", Kind::Primary, [] { ui.pop(); }}}, Icon::Check, th::OK, 1);
                else
                    dialog.open("Board found", l1, l2, {{"Again", Kind::Normal, again}, {"Use it", Kind::Primary, [] { ui.send("BOARD DONE"); }}},
                                Icon::Check, th::OK, 1);
                return;
            }
        },
        false);
}

void BoardScreen::action(uint16_t id)
{
    if (busy_)
        return;
    switch (id)
    {
    case BD_SHOT:
        shot();
        break;
    case BD_CLEAR:
        ui.send("BOARD CLEAR", [this](const Reply &r) {
            read(r);
            line_[0] = "Corners forgotten.", line_[1] = "Photograph them again.";
        });
        break;
    case BD_OK:
        if (have_ != 15)
            ui.toast("Not all four corners yet", th::WARN);
        else
            finish();
        break;
    }
}

bool BoardScreen::back()
{
    if (test_)
        return true; // only a test: just leave
    dialog.open("Stop the job?", "The board was not found yet.", "The machine parks (run_after).",
                {{"No", Kind::Normal, nullptr}, {"Stop", Kind::Danger, [] { ui.send("STOP"); }}}, Icon::Stop, th::BAD, 0);
    return false;
}
