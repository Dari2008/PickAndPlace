// Settings from the catalog (SETTINGS): a group or search results, editors per kind, choice list
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include "screens.h"

SettingsGroupScreen settingsGroupScreen;
ChoiceScreen choiceScreen;

enum
{
    SG_ROWS = 10,
    CH_ROWS = 10
};

static std::string lower(std::string s)
{
    for (auto &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

static void saveSetting(const std::string &key, const std::string &value)
{
    ui.send("SET " + key + " " + quote(value), [](const Reply &r) {
        machine.refreshSettings();
        if (r.ok)
            ui.toast("Saved");
    });
}

// "12.5 mm/s", "on", "sensorless"
static std::string shown(const CatalogEntry &e)
{
    if (e.kind == "bool")
        return e.value == "1" || e.value == "on" ? "on" : "off";
    if (e.value.empty())
        return "-";
    return e.unit.empty() || e.kind != "num" ? e.value : e.value + " " + e.unit;
}

static void editNumber(const CatalogEntry &e);

// A machine X or Y position (mm, range of the whole machine): 0 = X, 1 = Y, -1 = something else
static int positionAxis(const CatalogEntry &e)
{
    if (e.unit != "mm" || e.min > -500 || e.max < 1000)
        return -1;
    const std::string &k = e.key;
    auto ends = [&](const char *s) { const size_t n = strlen(s); return k.size() >= n && k.compare(k.size() - n, n, s) == 0; };
    if (ends("_x") || k.compare(0, 9, "nozzle_x_") == 0)
        return 0;
    if (ends("_y"))
        return 1;
    return -1;
}

void editSetting(const CatalogEntry &e)
{
    const int axis = e.kind == "bool" || e.kind == "choice" || e.kind == "text" ? -1 : positionAxis(e);
    if (axis >= 0)
    {
        // type it in, or jog the nozzle holder there (stick, X / Y / Z buttons) and take its X or Y
        const CatalogEntry c = e;
        dialog.open(e.label, "Type it in, or jog the holder there:", axis ? "only its Y is saved." : "only its X is saved.",
                    {{"Cancel", Kind::Normal, nullptr},
                     {"Type in", Kind::Normal, [c] { editNumber(c); }},
                     {"Jog there", Kind::Primary,
                      [c, axis] {
                          const std::string key = c.key;
                          const int dec = std::max(2, std::min(c.decimals, 5));
                          teachScreen.openXY(c.label, [key, dec, axis](float x, float y) { saveSetting(key, fmtNum(axis ? y : x, dec)); });
                      }}},
                    Icon::Move, th::ACCENT, 2);
        return;
    }
    editNumber(e);
}

static void editNumber(const CatalogEntry &e)
{
    if (e.kind == "bool")
    {
        saveSetting(e.key, e.value == "1" ? "0" : "1");
        return;
    }
    if (e.kind == "choice")
    {
        choiceScreen.open(e);
        return;
    }
    if (e.kind == "text")
    {
        const std::string key = e.key;
        textInput.open(e.label, e.value, false, 60, [key](const std::string &t) { saveSetting(key, t); });
        return;
    }
    NumberEditor::Spec s;
    s.title = e.label;
    s.what = e.help.empty() ? e.key : e.help;
    s.value = (float)atof(e.value.c_str());
    s.unit = e.unit;
    s.min = e.min;
    s.max = e.max > e.min ? e.max : 1e9f;
    s.decimals = (uint8_t)std::max(0, std::min(e.decimals, 5));
    switch (s.decimals)
    {
    case 0:
        s.steps = {1, 10, 100};
        break;
    case 1:
        s.steps = {0.1f, 1, 10};
        break;
    case 2:
        s.steps = {0.01f, 0.1f, 1};
        break;
    default:
        s.steps = {0.001f, 0.01f, 0.1f};
        break;
    }
    s.step = 1;
    const std::string key = e.key;
    const int dec = s.decimals;
    numberEditor.open(s, [key, dec](float v) { saveSetting(key, fmtNum(v, dec)); });
}

// ---------------------------------------------------------------- group / search

void SettingsGroupScreen::openGroup(const std::string &group)
{
    group_ = group;
    search_.clear();
    list_.reset();
    ui.push(this);
    if (cam() >= 0)
    {
        cameraLights(cam());
        applyCamera();
    }
}

int SettingsGroupScreen::cam() const
{
    if (!search_.empty())
        return -1;
    return group_ == "Bottom camera" ? 0 : group_ == "Top camera" ? 1 : -1;
}

// CAM <name> INFO opens the camera with the settings as they are now (exposure, white balance, size)
void SettingsGroupScreen::applyCamera() const
{
    ui.send(std::string("CAM ") + (cam() == 0 ? "bottom" : "top") + " INFO", nullptr, false);
}

void SettingsGroupScreen::leave()
{
    if (cam() >= 0)
        cameraLights(-1);
}

void SettingsGroupScreen::resume()
{
    if (cam() >= 0)
        applyCamera();
}

void SettingsGroupScreen::openSearch(const std::string &text)
{
    group_.clear();
    search_ = text;
    list_.reset();
    ui.push(this);
}

std::vector<CatalogEntry> SettingsGroupScreen::entries() const
{
    std::vector<CatalogEntry> out;
    const std::string q = lower(search_);
    for (auto &e : machine.catalog())
    {
        if (!search_.empty())
        {
            if (lower(e.key + " " + e.label + " " + e.group + " " + e.help).find(q) != std::string::npos)
                out.push_back(e);
        }
        else if (e.group == group_)
            out.push_back(e);
    }
    return out;
}

void SettingsGroupScreen::draw(Gfx &g)
{
    g.background();
    const auto list = entries();
    if (search_.empty())
        g.titleBar(group_.c_str());
    if (cam() >= 0)
    {
        // camera group: its live picture above the settings, to see each change
        drawCameraPicture(g, cam(), 4, 27, 312, 100, px_);
    }
    else
    {
        const std::string t = "\"" + search_ + "\"";
        g.titleBar(t.c_str(), true, (std::to_string(list.size()) + " found").c_str());
    }
    std::vector<Row> rows;
    for (auto &e : list)
    {
        Row r;
        r.label = e.label;
        r.sub = search_.empty() ? e.help : e.group + (e.help.empty() ? "" : " · " + e.help);
        if (e.kind == "bool")
            r.toggle = e.value == "1" ? 1 : 0;
        else
        {
            r.value = shown(e);
            r.valueColor = th::TEXT;
        }
        rows.push_back(r);
    }
    if (rows.empty())
    {
        Row r;
        r.icon = Icon::Warn;
        r.label = search_.empty() ? "Loading ..." : "No setting matches";
        r.sub = search_.empty() ? "" : "try a shorter word, e.g. speed, nozzle, camera";
        rows.push_back(r);
    }
    list_.draw(g, SG_ROWS, rows, cam() >= 0 ? 130 : 25, cam() >= 0 ? 36 : 38);
}

void SettingsGroupScreen::action(uint16_t id)
{
    const auto list = entries();
    const int i = id - SG_ROWS;
    if (i >= 0 && i < (int)list.size())
        editSetting(list[i]);
}

// ---------------------------------------------------------------- choice

void ChoiceScreen::open(const CatalogEntry &e)
{
    e_ = e;
    options_.clear();
    size_t p = 0;
    while (p <= e.choices.size())
    {
        size_t bar = e.choices.find('|', p);
        if (bar == std::string::npos)
            bar = e.choices.size();
        options_.push_back(e.choices.substr(p, bar - p));
        p = bar + 1;
    }
    list_.reset();
    ui.push(this);
}

void ChoiceScreen::draw(Gfx &g)
{
    g.background();
    g.titleBar(e_.label.c_str());
    std::vector<Row> rows;
    for (auto &o : options_)
    {
        Row r;
        r.label = o;
        const bool cur = o == e_.value;
        r.icon = cur ? Icon::Check : Icon::None;
        r.iconColor = th::OK;
        if (cur)
            r.pill = "CURRENT";
        rows.push_back(r);
    }
    list_.draw(g, CH_ROWS, rows, 25, 38);
}

void ChoiceScreen::action(uint16_t id)
{
    const int i = id - CH_ROWS;
    if (i < 0 || i >= (int)options_.size())
        return;
    saveSetting(e_.key, options_[i]);
    ui.pop();
}
