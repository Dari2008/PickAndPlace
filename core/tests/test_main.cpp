// pap-core tests, no hardware: make test
//   unit: settings, .pap checking, image detection, calibration maths
//   end to end: a whole job against the simulated Octopus, cameras and vacuum sensor
#include <array>
#include <atomic>
#include <Arduino.h>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../ctrl/board_locate.h"
#include "../octo/octo_sim.h"
#include "../ctrl/feeder_scan.h"
#include "../ctrl/mosfets.h"
#include "../ctrl/nozzles.h"
#include "../ctrl/keepout.h"
#include "../ctrl/job/runner.h"
#include "../ctrl/protocol/commands.h"
#include "../ctrl/protocol/ports.h"
#include "../ctrl/settings/feeder_store.h"
#include "../ctrl/settings/general_settings.h"
#include "../ctrl/settings/catalog.h"
#include <map>
#include <algorithm>
#include "../ctrl/settings/machine_store.h"
#include "../ctrl/settings/storage.h"
#include "../dev/joystick.h"
#include "../dev/sensors.h"
#include "../octo/octopus.h"
#include "../vision/camera.h"
#include "../vision/detect.h"
#include "../vision/vision.h"

// ---- tiny test framework --------------------------------------------------------------------
static int g_failed = 0, g_checks = 0;
#define CHECK(cond)                                                                                  \
    do                                                                                               \
    {                                                                                                \
        g_checks++;                                                                                  \
        if (!(cond))                                                                                 \
        {                                                                                            \
            g_failed++;                                                                              \
            std::cerr << "  FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl;        \
        }                                                                                            \
    } while (0)
#define CHECK_NEAR(a, b, tol) CHECK(std::fabs((double)(a) - (double)(b)) <= (tol))

// The runner calls service() while it waits (main.cpp has the real one)
static std::function<void()> g_onLocate; // a job waits in LOCATE_BOARD: what the operator does (once)

void service()
{
    if (runner.state() == RUN_LOCATE && g_onLocate)
    {
        auto f = g_onLocate;
        g_onLocate = nullptr;
        f();
    }
    if (octo.initPending() && octo.connected())
    {
        octo.initDone();
        octo.call("REPORT 50");
        motion.syncTargets();
    }
    ports.poll();
    if (runner.state() == RUN_MESSAGE) // a job's PAUSE "...": the operator presses OK
        runner.cont();
    std::this_thread::sleep_for(std::chrono::microseconds(300));
}

static std::string g_data;

// Run one command through a port and collect the answer lines (until ok / error)
static std::vector<std::string> cmd(const std::string &line, int timeoutMs = 20000)
{
    auto ch = std::make_shared<Channel>("test");
    ports.add(ch);
    ch->pushLine(line);
    std::vector<std::string> out;
    const uint32_t t0 = millis();
    while (millis() - t0 < (uint32_t)timeoutMs)
    {
        service();
        std::string l;
        while (ch->popLine(l, 0))
        {
            if (l[0] == '!')
                continue;
            out.push_back(l);
            if (l == "ok" || l.compare(0, 5, "error") == 0)
            {
                ch->close();
                service();
                return out;
            }
        }
    }
    ch->close();
    out.push_back("error test timeout");
    return out;
}

// PAP_TEST_ERRORS=1: print every refused command (some are expected)
static bool lastOk(const std::vector<std::string> &v)
{
    const bool ok = !v.empty() && v.back() == "ok";
    if (!ok && getenv("PAP_TEST_ERRORS"))
        std::cerr << "    E " << (v.empty() ? "no answer" : v.back()) << std::endl;
    return ok;
}

static void writeFile(const std::string &path, const std::string &text)
{
    FILE *f = fopen(sdfs_path(path.c_str()).c_str(), "wb");
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
}

// ---- unit tests -------------------------------------------------------------------------------
static void testSettings()
{
    settings.setDefaults();
    CHECK(settings.find("cam_bottom_dev") >= 0);
    char v[80];
    settings.valueAt((uint8_t)settings.find("cam_bottom_dev"), v, sizeof(v));
    CHECK(std::string(v) == "/dev/video0");
    CHECK(settings.setValue((uint8_t)settings.find("cam_top_dev"), "/dev/video4") == nullptr);
    CHECK(std::string(settings.cam[1].dev) == "/dev/video4");
    CHECK(settings.setValue((uint8_t)settings.find("joy_deadzone"), "99") != nullptr); // out of range
    CHECK(settings.setValue((uint8_t)settings.find("paste_output"), "aux") != nullptr); // removed 10 Nov 2026
    CHECK(settings.setValue((uint8_t)settings.find("paste_output"), "none") == nullptr);
    CHECK(settings.pasteOutput == PASTE_NONE);
    CHECK(settings.save());
    settings.setDefaults();
    CHECK(settings.load());
    CHECK(std::string(settings.cam[1].dev) == "/dev/video4");
    settings.setDefaults();
    settings.save();
}

static void testJoystickAxis()
{
    CHECK_NEAR(Joystick::axis(13200, 0, 13200, 26400, 8, false), 0, 1e-6);
    CHECK_NEAR(Joystick::axis(26400, 0, 13200, 26400, 8, false), 1, 1e-6);
    CHECK_NEAR(Joystick::axis(0, 0, 13200, 26400, 8, true), 1, 1e-6);
    CHECK_NEAR(Joystick::axis(13200 + 500, 0, 13200, 26400, 8, false), 0, 1e-6); // inside the dead zone
    CHECK(Joystick::axis(20000, 0, 13200, 26400, 8, false) > 0.4f);
}

static void testDetectPart()
{
    std::mt19937 rng(5);
    for (float ang : {0.0f, 7.5f, -12.0f, 33.0f})
    {
        Gray g(640, 480, 20);
        fillRotRect(g, 330, 230, 150, 80, ang, 220);
        for (auto &p : g.px)
            p = (uint8_t)std::max(0, std::min(255, p + (int)(rng() % 9) - 4));
        const PartPx p = detectPart(g, 320, 240, -1, false, 200);
        CHECK(p.ok);
        CHECK_NEAR(p.cx, 330, 1.0);
        CHECK_NEAR(p.cy, 230, 1.0);
        CHECK_NEAR(p.angle, ang, 1.0);
        CHECK_NEAR(p.w, 150, 4.0);
        CHECK_NEAR(p.h, 80, 4.0);
    }
    // A square part turned by 50 deg reads as -40 (90 deg symmetric)
    Gray g(400, 400, 10);
    fillRotRect(g, 200, 200, 100, 100, 50, 230);
    const PartPx p = detectPart(g, 200, 200, -1, false, 100);
    CHECK(p.ok);
    CHECK_NEAR(p.angle, -40, 1.0);
    // Dark part on a light background
    Gray d(320, 240, 220);
    fillRotRect(d, 150, 130, 60, 30, 10, 30);
    const PartPx q = detectPart(d, 160, 120, -1, true, 80);
    CHECK(q.ok);
    CHECK_NEAR(q.angle, 10, 1.5);
    // Nothing there
    Gray e(320, 240, 30);
    CHECK(!detectPart(e, 160, 120, -1, false, 80).ok);
    // The lit head behind the part: a bright disc (falling off outwards) around a brighter part on the nozzle.
    // One threshold for the picture would take head + part; the part alone is the rectangle.
    for (float ang : {12.0f, -25.0f})
    {
        Gray h(640, 480, 15);
        for (int y = 0; y < 480; y++)
            for (int x = 0; x < 640; x++)
            {
                const float d = hypotf(x - 315.0f, y - 245.0f);
                if (d < 170)
                    h.at(x, y) = (uint8_t)(165 - d * 0.25f);
            }
        fillRotRect(h, 322, 236, 130, 64, ang, 235);
        for (auto &px : h.px)
            px = (uint8_t)std::max(0, std::min(255, px + (int)(rng() % 9) - 4));
        const PartPx hp = detectPart(h, 320, 240, -1, false, 190);
        CHECK(hp.ok);
        CHECK_NEAR(hp.cx, 322, 1.5);
        CHECK_NEAR(hp.cy, 236, 1.5);
        CHECK_NEAR(hp.angle, ang, 1.0);
        CHECK_NEAR(hp.w, 130, 5.0);
        CHECK_NEAR(hp.h, 64, 5.0);
    }
}

static void testDetectFeatures()
{
    Gray g(640, 480, 40);
    fillCircle(g, 335, 228, 25, 230); // fiducial
    fillCircle(g, 100, 100, 8, 230);  // a via (too small)
    const Feature f = detectCircle(g, 320, 240, 100, 25, -1);
    CHECK(f.ok);
    CHECK_NEAR(f.x, 335, 0.5);
    CHECK_NEAR(f.y, 228, 0.5);
    CHECK(!detectCircle(g, 320, 240, 100, 60, -1).ok); // wrong size
    Gray tape(640, 480, 200);
    fillRotRect(tape, 300, 250, 70, 90, 0, 30); // dark pocket
    const Feature pk = detectPocket(tape, 320, 240, 80, -1);
    CHECK(pk.ok);
    CHECK_NEAR(pk.x, 300, 1.0);
    CHECK_NEAR(pk.y, 250, 1.0);
}

// Board corners in drawn pictures: left end of a long board, bright on dark and dark on bright
static void testBoardDetect()
{
    for (int dark = 0; dark < 2; dark++)
        for (int flip = 0; flip < 2; flip++)
        {
            Gray g(640, 480, dark ? 200 : 40);
            fillRotRect(g, 520, 240, 640, 300, 3, dark ? 60 : 170); // left end in the picture, right end outside
            // flip: picture Y down = machine Y down (else machine Y up, as usual for a camera looking down)
            const float m[4] = {0.05f, 0, 0, flip ? 0.05f : -0.05f};
            std::vector<BoardCornerPx> c;
            std::string err;
            CHECK(detectBoardCorners(g, m, c, err));
            CHECK(c.size() == 2);
            const BoardCornerPx *ll = nullptr, *ul = nullptr;
            for (const auto &k : c)
                if (k.kind == 0)
                    ll = &k;
                else if (k.kind == 3)
                    ul = &k;
            CHECK(ll && ul);
            if (!ll || !ul)
                continue;
            CHECK(flip ? ll->y < ul->y : ll->y > ul->y); // lower = smaller machine Y
            CHECK_NEAR(hypotf(ll->x - ul->x, ll->y - ul->y), 300, 1.5); // the short edge
            CHECK(ll->x > 190 && ll->x < 230 && ul->x > 190 && ul->x < 230);
        }
    Gray none(640, 480, 90);
    std::vector<BoardCornerPx> c;
    std::string err;
    const float m[4] = {0.05f, 0, 0, -0.05f};
    CHECK(!detectBoardCorners(none, m, c, err));
    // White paper, uneven light (dark top left, bright right) and a few specks: no corner anywhere
    Gray paper(640, 360, 0);
    for (int y = 0; y < paper.h; y++)
        for (int x = 0; x < paper.w; x++)
        {
            const float v = 110 + 90.0f * x / paper.w + 40.0f * y / paper.h - 30.0f * hypotf(x / 640.0f, y / 360.0f);
            paper.px[y * paper.w + x] = (uint8_t)std::max(0.0f, std::min(255.0f, v));
        }
    for (int k = 0; k < 5; k++)
        fillRotRect(paper, 100 + k * 110, 60 + k * 50, 6, 3, 30, 40);
    CHECK(!detectBoardCorners(paper, m, c, err));
    // Dark board on that paper, with bright silkscreen / pads on it, one corner in the picture
    fillRotRect(paper, 520, 260, 400, 260, 2, 45);
    for (int k = 0; k < 6; k++)
        fillRotRect(paper, 380 + k * 40, 220 + (k % 2) * 40, 14, 8, 2, 200);
    fillRotRect(paper, 330, 200, 4, 4, 0, 210); // pad right at the edge
    c.clear();
    CHECK(detectBoardCorners(paper, m, c, err));
    CHECK(c.size() == 1);
    if (c.size() == 1)
    {
        // the board's upper left corner (picture y down = machine y down here: m11 < 0 -> up is -y)
        CHECK(c[0].kind == 3);
        const float a2 = 2 * 3.14159265f / 180;
        const float ex = 520 + cosf(a2) * -200 - sinf(a2) * -130, ey = 260 + sinf(a2) * -200 + cosf(a2) * -130;
        CHECK_NEAR(c[0].x, ex, 2.0);
        CHECK_NEAR(c[0].y, ey, 2.0);
    }
    // Colour frame like the real one: pinkish paper from shadow (Y 75) to light (Y 215), a nearly black green
    // board turned 2 deg with a notch between two tabs at its lower end, its grey side face showing on the left
    {
        const int W = 640, H = 360;
        const float a2 = 2 * 3.14159265f / 180, cs = cosf(a2), sn = sinf(a2);
        Gray top(W, H, 0), side(W, H, 0);
        fillRotRect(top, 330, 130, 170, 300, 2, 1);
        fillRotRect(top, 330 - 138 * sn, 130 + 138 * cs, 100, 25, 2, 0); // the notch
        fillRotRect(side, 322, 130, 170, 300, 2, 1);                      // side face, 8 px further left
        Gray luma(W, H);
        std::vector<uint8_t> yuyv((size_t)W * H * 2);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                int Y = (int)(75 + 140.0f * x / W), U = -4, V = 5; // paper
                if (top.at(x, y))
                    Y = 25, U = -5, V = -20;
                else if (side.at(x, y))
                    Y = 14, U = -1, V = 0;
                luma.at(x, y) = (uint8_t)Y;
                const size_t i = ((size_t)y * W + (x & ~1)) * 2;
                yuyv[i + ((x & 1) ? 2 : 0)] = (uint8_t)Y;
                if (!(x & 1))
                    yuyv[i + 1] = (uint8_t)(U + 128), yuyv[i + 3] = (uint8_t)(V + 128);
            }
        c.clear();
        CHECK(detectBoardCorners(luma, m, c, err, &yuyv));
        CHECK(c.size() == 2);
        for (const auto &k : c)
        {
            const float lx = k.kind == 0 ? -85.0f : 85.0f; // LL / LR of the top face
            const float ex = 330 + lx * cs - 150 * sn, ey = 130 + lx * sn + 150 * cs;
            CHECK(k.kind == 0 || k.kind == 1);
            CHECK_NEAR(k.x, ex, 1.5);
            CHECK_NEAR(k.y, ey, 1.5);
        }
    }
    // the whole board in the middle of the worktop: four corners at once
    Gray all(640, 480, 40);
    fillRotRect(all, 320, 240, 300, 200, -2, 170);
    CHECK(detectBoardCorners(all, m, c, err));
    CHECK(c.size() == 4);
    // a fitted rectangle from four corners: turned 1.5 degrees, 40 x 10 mm, lower left at (120, 80)
    const float a = 1.5f * 3.14159265f / 180;
    float k4[4][2];
    const float S[4][2] = {{0, 0}, {40, 0}, {40, 10}, {0, 10}};
    for (int i = 0; i < 4; i++)
        k4[i][0] = 120 + cosf(a) * S[i][0] - sinf(a) * S[i][1], k4[i][1] = 80 + sinf(a) * S[i][0] + cosf(a) * S[i][1];
    BoardFit f = fitBoard(k4);
    CHECK(f.ok);
    CHECK_NEAR(f.x, 120, 1e-3);
    CHECK_NEAR(f.y, 80, 1e-3);
    CHECK_NEAR(f.angle, 1.5, 1e-3);
    CHECK_NEAR(f.w, 40, 1e-3);
    CHECK_NEAR(f.h, 10, 1e-3);
    k4[2][0] += 3; // one corner wrong
    CHECK(!fitBoard(k4).ok);
}

// The board in the simulated top camera: photographed at both ends (BOARD), then in a job (LOCATE_BOARD)
static void testBoardLocate()
{
    CHECK(lastOk(cmd("HOME", 60000)));
    for (const char *c : {"SET cam_top_m00 0.02", "SET cam_top_m01 0", "SET cam_top_m10 0", "SET cam_top_m11 -0.02", "SET cam_top_k1 0",
                          "SET cam_top_k2 0", "SET cam_top_off_x 30", "SET cam_top_off_y 5", "SET cam_settle_ms 20"})
        CHECK(lastOk(cmd(c)));
    const float a = 1.2f * 3.14159265f / 180, x0 = 120, y0 = 80, W = 40, H = 10;
    float corners[4][2];
    const float S[4][2] = {{0, 0}, {W, 0}, {W, H}, {0, H}};
    for (int i = 0; i < 4; i++)
        corners[i][0] = x0 + cosf(a) * S[i][0] - sinf(a) * S[i][1], corners[i][1] = y0 + sinf(a) * S[i][0] + cosf(a) * S[i][1];
    Cameras::setSimBoard(true, corners);
    // camera centre over board point (bx, by): the head is cam_top_off away
    auto headOver = [&](float bx, float by, char *line, size_t n) {
        const float mx = x0 + cosf(a) * bx - sinf(a) * by, my = y0 + sinf(a) * bx + cosf(a) * by;
        snprintf(line, n, "MOVE x=%.3f y=%.3f", mx - 30, my - 5);
    };
    char line[96];
    CHECK(lastOk(cmd("BOARD CLEAR")));
    CHECK(!lastOk(cmd("BOARD DONE"))); // no corners yet
    headOver(3, 5, line, sizeof(line));
    CHECK(lastOk(cmd(line)));
    auto r = cmd("BOARD SHOT", 20000);
    CHECK(lastOk(r));
    std::string found;
    for (auto &l : r)
        if (l.compare(0, 4, "shot") == 0)
            found = Record::parse(l).str("found");
    CHECK(found == "LL,UL");
    headOver(37, 5, line, sizeof(line));
    CHECK(lastOk(cmd(line)));
    CHECK(lastOk(cmd("BOARD SHOT", 20000)));
    r = cmd("BOARD DONE");
    CHECK(lastOk(r));
    for (auto &l : r)
        if (l.compare(0, 3, "fit") == 0)
        {
            const Record f = Record::parse(l);
            CHECK(f.flag("ok"));
            CHECK_NEAR(f.num("x"), x0, 0.05);
            CHECK_NEAR(f.num("y"), y0, 0.05);
            CHECK_NEAR(f.num("angle"), 1.2, 0.1);
            CHECK_NEAR(f.num("w"), W, 0.08);
            CHECK_NEAR(f.num("h"), H, 0.08);
        }

    // In a job: LOCATE_BOARD waits, the operator photographs both ends, then the job goes on with the board
    // where it really lies (origin in the file is 3 mm off and not turned)
    writeFile("/jobs/loc.pap", "[job]\nname = loc\nrun_before = find\n[board]\norigin = 117, 82\n[feeders]\n"
                               "[func find]\nLOCATE_BOARD\nMOVE X10 Y5 Z5\n");
    CHECK(lastOk(cmd("CHECK /jobs/loc.pap")));
    writeFile("/jobs/loc-abs.pap", "[job]\nname = abs\nrun_before = find\n[board]\ncoords = absolute\n[feeders]\n"
                                   "[func find]\nLOCATE_BOARD\nMOVE X10 Y5 Z5\n");
    CHECK(!lastOk(cmd("CHECK /jobs/loc-abs.pap"))); // LOCATE_BOARD needs relative positions
    writeFile("/jobs/abs.pap", "[job]\nname = abs\n[board]\ncoords = absolute\n[feeders]\n");
    CHECK(lastOk(cmd("CHECK /jobs/abs.pap"))); // no origin needed
    bool asked = false, jogged = false;
    g_onLocate = [&] {
        asked = true;
        // jogging works while it waits
        jogged = lastOk(cmd("JOG x=1"));
        boardLocator.clear();
        int got = 0;
        std::string err;
        for (float bx : {3.0f, 37.0f})
        {
            headOver(bx, 5, line, sizeof(line));
            octo.call(line, 20000);
            octo.call("WAIT", 60000);
            CHECK(boardLocator.shot(got, err));
        }
        runner.boardFound(boardLocator.fit());
    };
    CHECK(lastOk(cmd("RUN /jobs/loc.pap")));
    const uint32_t t0 = millis();
    while ((runner.active() || runner.state() == RUN_STARTING) && millis() - t0 < 120000)
    {
        service();
        runner.update();
    }
    CHECK(asked);
    CHECK(jogged);
    CHECK(runner.state() == RUN_DONE);
    // board (10, 5) -> machine, the board as it really lies
    for (uint32_t t1 = millis(); motion.isBusy() && millis() - t1 < 30000;) // the last move of the job may still run
        service();
    octo.call("WAIT", 60000);
    const OctoReply pos = octo.call("POS");
    const Record *p = pos.first("pos");
    CHECK(p);
    if (p)
    {
        CHECK_NEAR(p->num("x"), x0 + cosf(a) * 10 - sinf(a) * 5, 0.06);
        CHECK_NEAR(p->num("y"), y0 + sinf(a) * 10 + cosf(a) * 5, 0.06);
    }
    g_onLocate = nullptr;
    Cameras::setSimBoard(false);
    for (const char *c : {"SET cam_top_m11 0.02", "SET cam_top_off_x 0", "SET cam_top_off_y 0"})
        CHECK(lastOk(cmd(c)));
}

static void testCalibrationMaths()
{
    // A camera turned by 30 deg, 0.05 mm per pixel, mirrored in Y (bottom camera)
    const float a = 30.0f * 3.14159265f / 180.0f, k = 0.05f;
    const float M[4] = {k * cosf(a), k * sinf(a), k * sinf(a), -k * cosf(a)};
    // Where the nozzle would appear after moving (+3, 0) and (0, +3): solve M * d = move
    const float det = M[0] * M[3] - M[1] * M[2];
    auto inv = [&](float mx, float my, float &px, float &py) {
        px = (M[3] * mx - M[1] * my) / det;
        py = (-M[2] * mx + M[0] * my) / det;
    };
    float d[2][2];
    inv(3, 0, d[0][0], d[0][1]);
    inv(0, 3, d[1][0], d[1][1]);
    float m[4];
    CHECK(matrixFromMoves(d, 3, 1, m));
    for (int i = 0; i < 4; i++)
        CHECK_NEAR(m[i], M[i], 1e-5);
    CHECK_NEAR(mmPerPx(m), k, 1e-5);
    float x, y;
    pxToMm(m, 10, 0, x, y);
    CHECK_NEAR(hypotf(x, y), 0.5, 1e-4);
    // Top camera (it moves): the matrix has the opposite sign
    float mt[4];
    CHECK(matrixFromMoves(d, 3, -1, mt));
    CHECK_NEAR(mt[0], -M[0], 1e-5);
    CHECK_NEAR(normalize45(91), 1, 1e-4);
    CHECK_NEAR(normalize45(-46), 44, 1e-4);
}

static void testLensFit()
{
    // Synthetic camera 640 x 480: 0.04 mm/px turned 10 deg, barrel distortion k1 = -0.08, k2 = 0.01.
    // The mark is seen where the distorted lens puts it for a 3 x 3 grid of head moves (top camera).
    const float w = 640, h = 480, a = 10.0f * 3.14159265f / 180.0f, s = 0.04f;
    const float M[4] = {-s * cosf(a), s * sinf(a), -s * sinf(a), -s * cosf(a)}; // top camera: sign -1
    const float kTrue[2] = {-0.08f, 0.01f};
    const float det = M[0] * M[3] - M[1] * M[2];
    const float R2 = 320.0f * 320.0f + 240.0f * 240.0f;
    float moves[9][2], px[9][2];
    int n = 0;
    for (int iy = -1; iy <= 1; iy++)
        for (int ix = -1; ix <= 1; ix++)
        {
            const float mx = ix * 6.0f, my = iy * 4.5f;
            // undistorted pixel offset from the centre for a mark offset of -move (the camera moved)
            const float ux = (M[3] * -mx - M[1] * -my) / det, uy = (-M[2] * -mx + M[0] * -my) / det;
            // distort: q with q (1 + k1 r^2 + k2 r^4) = u (fixed-point steps)
            float qx = ux, qy = uy;
            for (int it = 0; it < 50; it++)
            {
                const float r2 = (qx * qx + qy * qy) / R2, f = 1 + kTrue[0] * r2 + kTrue[1] * r2 * r2;
                qx = ux / f, qy = uy / f;
            }
            moves[n][0] = mx, moves[n][1] = my;
            px[n][0] = 320 + qx, px[n][1] = 240 + qy;
            n++;
        }
    float m[4], k[2], rmsLin, rmsLens;
    CHECK(fitLens(moves, px, n, w, h, -1, m, k, rmsLin, rmsLens));
    CHECK_NEAR(k[0], kTrue[0], 0.01);
    CHECK_NEAR(k[1], kTrue[1], 0.02);
    for (int i = 0; i < 4; i++)
        CHECK_NEAR(m[i], M[i], 0.001);
    CHECK(rmsLens < 0.05f);
    CHECK(rmsLin > rmsLens * 10);
    // A corner measurement converts back to the right mm with the correction
    float dx, dy;
    camPxToMm(m, k, w, h, px[0][0], px[0][1], 320, 240, dx, dy);
    CHECK_NEAR(dx, -moves[0][0], 0.02);
    CHECK_NEAR(dy, -moves[0][1], 0.02);
}


// Synthetic camera picture of a checkerboard: scale s mm/px, turned a deg, barrel k1, squares sq mm.
// bleed: ink spreads into the white squares by this share of a square (dark squares touch at the corners);
// vignette: brightness at the picture corners (1 = even light); noise: +- grey levels; blur: box radius px.
struct BoardPic
{
    float s = 0.03f, a = 7.0f, sq = 1.5f, k1 = -0.1f, bleed = 0, vignette = 1, ox = 0.3f, oy = 0.2f;
    int noise = 0, blur = 0;
};

static Gray makeBoard(const BoardPic &b)
{
    const int W = 640, H = 480, SS = 3;
    const float a = b.a * 3.14159265f / 180.0f, R2 = 320.0f * 320.0f + 240.0f * 240.0f;
    Gray g(W, H, 0);
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> nd(-b.noise, b.noise);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            float sum = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++)
                {
                    // seen pixel -> undistorted -> board mm
                    const float qx = x + (sx + 0.5f) / SS - 320, qy = y + (sy + 0.5f) / SS - 240;
                    const float r2 = (qx * qx + qy * qy) / R2, f = 1 + b.k1 * r2;
                    const float ux = qx * f * b.s, uy = qy * f * b.s;
                    const float bx = (cosf(a) * ux + sinf(a) * uy + b.ox) / b.sq, by = (-sinf(a) * ux + cosf(a) * uy + b.oy) / b.sq;
                    const int ix = (int)floorf(bx), iy = (int)floorf(by);
                    const float fx = bx - ix, fy = by - iy;
                    bool white = (ix + iy) & 1;
                    if (white && (fx < b.bleed || fx > 1 - b.bleed || fy < b.bleed || fy > 1 - b.bleed))
                        white = false;
                    sum += white ? 230 : 25;
                }
            const float r2 = ((x - 320.0f) * (x - 320.0f) + (y - 240.0f) * (y - 240.0f)) / R2;
            const float v = sum / (SS * SS) * (1 - (1 - b.vignette) * r2) + (b.noise ? nd(rng) : 0);
            g.at(x, y) = (uint8_t)std::max(0.0f, std::min(255.0f, v));
        }
    for (int r = 0; r < b.blur; r++)
    {
        Gray o = g;
        for (int y = 1; y < H - 1; y++)
            for (int x = 1; x < W - 1; x++)
            {
                int t = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++)
                        t += g.at(x + dx, y + dy);
                o.at(x, y) = (uint8_t)(t / 9);
            }
        g = o;
    }
    return g;
}

static void checkBoard(const char *what, const BoardPic &b, size_t minPts)
{
    const Gray g = makeBoard(b);
    std::vector<GridPt> pts;
    std::string err;
    const bool ok = detectGrid(g, pts, err);
    CHECK(ok);
    if (!ok)
    {
        std::cout << "  grid (" << what << "): " << err << std::endl;
        return;
    }
    CHECK(pts.size() >= minPts);
    float k[2], A[4], rl, rk;
    CHECK(fitGrid(pts, b.sq, 640, 480, k, A, rl, rk));
    CHECK_NEAR(k[0], b.k1, 0.03);
    CHECK_NEAR(sqrtf(fabsf(A[0] * A[3] - A[1] * A[2])), 1.0f / b.s, 0.4);
    CHECK(rk < 0.6f);
    if (rk >= 0.6f || fabsf(k[0] - b.k1) >= 0.03f)
        std::cout << "  grid (" << what << "): " << pts.size() << " points, k1 " << k[0] << ", rms " << rk << std::endl;
}

static void testGridCal()
{
    BoardPic b;
    checkBoard("clean", b, 60);
    // printed: ink bleed, light falls off towards the corners, a bit soft, noisy
    BoardPic p;
    p.bleed = 0.06f, p.vignette = 0.45f, p.blur = 2, p.noise = 10;
    checkBoard("printed", p, 60);
    // strong bleed: the dark squares grow into one piece
    BoardPic q = p;
    q.bleed = 0.12f, q.a = 31;
    checkBoard("ink bleed", q, 60);
    // small squares (~20 px) and big ones (~100 px, few on the picture)
    BoardPic sm = p;
    sm.sq = 0.6f, sm.blur = 1;
    checkBoard("small squares", sm, 200);
    BoardPic bg = p;
    bg.sq = 3.0f, bg.k1 = -0.05f;
    checkBoard("big squares", bg, 15);
    float Q[4];
    const float M[4] = {0.9f, -0.5f, 0.45f, 0.95f};
    nearestOrthogonal(M, Q);
    CHECK_NEAR(Q[0] * Q[3] - Q[1] * Q[2], 1.0f, 0.001);
}


static void testCrashGuard()
{
    CHECK(lastOk(cmd("HOME", 60000)));
    cmd("WAIT", 60000);
    CHECK(lastOk(cmd("SET travel_y 250")));
    const float ty = octo.valueNum("travel_y", 0);
    CHECK(ty > 0);
    // absolute beyond travel: refused; relative: stops at the edge; at the edge: refused
    CHECK(!lastOk(cmd("MOVE y=" + std::to_string(ty + 50))));
    CHECK(!lastOk(cmd("MOVE y=-5")));
    CHECK(lastOk(cmd("JOG y=" + std::to_string(ty + 500) + " speed=200", 60000)));
    cmd("WAIT", 60000);
    delay(300);
    CHECK_NEAR(octo.status().pos[OY], ty, 0.05);
    CHECK(!lastOk(cmd("JOG y=10")));
    CHECK(lastOk(cmd("JOG y=-10 speed=200", 60000)));
    cmd("WAIT", 60000);
}

static void testPapCheck()
{
    feeders.scan();
    nozzles.load();
    // The feeders the example job names (by part ID or name)
    for (const char *what : {"part=C25804", "part=C1525", "part=C45783", "name=\"LED red 0805\""})
    {
        const auto r = cmd("FEEDER ADD");
        CHECK(lastOk(r));
        const Record rec = Record::parse(r[0]);
        const std::string n = rec.str("num");
        CHECK(lastOk(cmd("FEEDER SET " + n + " " + what)));
        CHECK(lastOk(cmd("FEEDER SET " + n + " pos=" + std::to_string(40 + 70 * (atoi(n.c_str()) - 1)))));
        CHECK(lastOk(cmd("POCKET " + n + " ADD x=" + std::to_string(150 + 10 * atoi(n.c_str())) + " y=40")));
        CHECK(lastOk(cmd("POCKET " + n + " ADD x=" + std::to_string(150 + 10 * atoi(n.c_str())) + " y=44")));
    }
    FILE *src = nullptr;
    for (const char *p : {"../../../pap-syntax/test-board_v2.pap", "../../pap-syntax/test-board_v2.pap",
                          "../pap-syntax/test-board_v2.pap", "pap-syntax/test-board_v2.pap"})
        if (!src)
            src = fopen(p, "rb");
    CHECK(src != nullptr);
    if (!src)
        return;
    std::string job;
    if (src)
    {
        char b[4096];
        size_t n;
        while ((n = fread(b, 1, sizeof(b), src)) > 0)
            job.append(b, n);
        fclose(src);
    }
    const size_t park = job.find("Y280 Z50"); // a fixed machine Z: not held by the lowest heights (testJobRun)
    if (park != std::string::npos)
        job.erase(park + 4, 4);
    writeFile("/jobs/board.pap", job);
    auto r = cmd("CHECK /jobs/board.pap");
    CHECK(lastOk(r));
    bool summary = false;
    for (auto &l : r)
        if (l.compare(0, 7, "summary") == 0)
        {
            summary = true;
            const Record rec = Record::parse(l);
            CHECK(rec.integer("parts") == 6);
            CHECK(rec.integer("funcs") == 6);
        }
    CHECK(summary);
    // A broken file reports its problems with line numbers
    writeFile("/jobs/bad.pap", "[job]\nname = bad\n[board]\n[part R9]\nat = 1\nfeeder = nope\n[func f]\nMOVE Q3\n");
    r = cmd("CHECK /jobs/bad.pap");
    int problems = 0;
    for (auto &l : r)
        if (l.compare(0, 7, "problem") == 0)
            problems++;
    CHECK(problems >= 4);
    // Fiducials in [board]
    const size_t at = job.find("\n[feeders]") + 1; // the section header, not the comment above it
    writeFile("/jobs/fid.pap", job.substr(0, at) + "fiducial = 2, 2\nfiducial = 60, 40\n" + job.substr(at));
    CHECK(lastOk(cmd("CHECK /jobs/fid.pap")));
    // Several boards in one job: ORIGIN moves to the next board, FIDUCIALS measures it there
    writeFile("/jobs/multi.pap", "[job]\nname = multi\nrun_before = b2\n[board]\norigin = 20, 30\n[feeders]\n"
                                 "[func b2]\nORIGIN X120 Y30\nFIDUCIALS 2, 2 ; 60, 40\nFIDUCIALS 1,1;2,2;3,3\n");
    CHECK(lastOk(cmd("CHECK /jobs/multi.pap")));
    writeFile("/jobs/multi-bad.pap", "[job]\nname = bad\nrun_before = b2\n[board]\norigin = 20, 30\n[feeders]\n"
                                     "[func b2]\nORIGIN X120\nFIDUCIALS 2, 2\nFIDUCIALS 1,1;2,2;3,3;4,4\n");
    r = cmd("CHECK /jobs/multi-bad.pap");
    problems = 0;
    for (auto &l : r)
        if (l.compare(0, 7, "problem") == 0)
            problems++;
    CHECK(problems == 3);
}

// ---- end to end ---------------------------------------------------------------------------------
static void testJobRun()
{
    CHECK(lastOk(cmd("HOME", 60000)));
    // Vision: bottom camera on, fiducials on (the job gets two), vacuum check on
    CHECK(lastOk(cmd("SET vision_parts 1")));
    CHECK(lastOk(cmd("SET vision_fiducials 1")));
    CHECK(lastOk(cmd("SET vac_check 1")));
    CHECK(lastOk(cmd("SET cam_settle_ms 50")));
    CHECK(lastOk(cmd("SET pick_ms 20")));
    CHECK(lastOk(cmd("SET place_ms 20")));

    // Lowest heights: the seesaw never goes past them (reach 10: nozzle -5 at feeders, -7 placing, paste +8)
    CHECK(lastOk(cmd("SET pick_min_z -5")));
    CHECK(lastOk(cmd("SET place_min_z -7")));
    CHECK(lastOk(cmd("SET paste_min_z 8")));
    std::atomic<bool> watch{true};
    float zMin = 0, zMax = 0;
    std::thread watcher([&] {
        while (watch)
        {
            const float z = octo.status().pos[OZ];
            zMin = std::min(zMin, z), zMax = std::max(zMax, z);
            delay(2);
        }
    });

    auto ch = std::make_shared<Channel>("job");
    ports.add(ch);
    ch->pushLine("RUN /jobs/fid.pap");
    bool done = false, sawPart = false, sawFid = false, failed = false, sawLine = false;
    int continues = 0;
    std::string lastJob;
    const uint32_t t0 = millis();
    // The main loop of pap-core, in short
    while (!done && millis() - t0 < 180000)
    {
        service();
        feederScan.update();
        runner.update();
        std::string l;
        while (ch->popLine(l, 0))
        {
            if (l.compare(0, 8, "!message") == 0)
            {
                ch->pushLine("CONTINUE");
                continues++;
            }
            if (l.compare(0, 7, "!vision") == 0)
            {
                const Record r = Record::parse(l);
                if (r.str("what") == "part")
                    sawPart = true;
                if (r.str("what") == "fiducials")
                    sawFid = true;
            }
            if (l.compare(0, 4, "!job") == 0)
            {
                lastJob = l;
                const Record r = Record::parse(l);
                if (r.integer("line") > 0)
                    sawLine = true;
                const std::string st = r.str("state");
                if (st == "done" || st == "failed" || st == "stopped")
                {
                    done = true;
                    failed = st != "done";
                }
            }
            if (l.compare(0, 5, "error") == 0)
            {
                std::cerr << "  job: " << l << std::endl;
                failed = done = true;
            }
        }
        // A job's PAUSE waits in runner.update(); it calls service() itself, so the loop above
        // only sees the messages between parts. Answer messages there too:
        if (runner.state() == RUN_MESSAGE)
            runner.cont();
    }
    watch = false;
    watcher.join();
    std::cerr << "  z " << zMin << " .. " << zMax << std::endl;
    CHECK(zMin > -7.05f && zMin < -4.5f);
    CHECK(zMax < 8.05f);
    for (const char *k : {"pick", "place", "paste"})
        CHECK(lastOk(cmd(std::string("SET ") + k + "_min_z -50")));
    if (failed || !done)
        std::cerr << "  last job state: " << lastJob << std::endl;
    CHECK(done);
    CHECK(!failed);
    const Record r = Record::parse(lastJob);
    CHECK(r.integer("done") == 6);
    CHECK(r.integer("skipped") == 0);
    CHECK(sawPart);
    CHECK(sawFid);
    CHECK(sawLine); // JOB line= follows the file
    ch->close();
}


// Feeder advance in teeth of the feed wheel: teeth x 360 / feeder_wheel_teeth
static void testFeederTeeth()
{
    auto r = cmd("FEEDER SET 1 teeth=2");
    CHECK(lastOk(r));
    Record rec = Record::parse(r[0]);
    CHECK(rec.integer("teeth") == 2);
    CHECK_NEAR(rec.num("advance"), 36, 1e-3); // 20-tooth wheel
    CHECK(lastOk(cmd("SET feeder_wheel_teeth 24")));
    r = cmd("FEEDER 1");
    CHECK(lastOk(r));
    CHECK_NEAR(Record::parse(r[0]).num("advance"), 30, 1e-3);
    // Degrees again: advance= clears the teeth count
    r = cmd("FEEDER SET 1 advance=17.5");
    CHECK(lastOk(r));
    rec = Record::parse(r[0]);
    CHECK(rec.integer("teeth") == 0);
    CHECK_NEAR(rec.num("advance"), 17.5, 1e-3);
    CHECK(lastOk(cmd("SET feeder_wheel_teeth 20")));
    CHECK(lastOk(cmd("FEEDER SET 1 teeth=1")));
    // Part height: 0 ... 50 mm, shown and kept in the file
    CHECK(!lastOk(cmd("FEEDER SET 1 part_height=-1")));
    r = cmd("FEEDER SET 1 part_height=0.8");
    CHECK(lastOk(r));
    CHECK_NEAR(Record::parse(r[0]).num("part_height"), 0.8, 1e-3);
    // Survives a reload from the file
    Feeder f;
    CHECK(feeders.load(1, f));
    CHECK(f.teeth == 1);
    CHECK_NEAR(f.partHeight, 0.8, 1e-3);
    CHECK(lastOk(cmd("FEEDER SET 1 part_height=0")));
    CHECK_NEAR(FeederStore::advanceDeg(f), 18, 1e-3);
}

// Feeders by QR code: text format, real QR picture -> decoder, and a whole auto detect (SCAN)
static void testFeederQr()
{
    char id[FEEDER_TAG_LEN + 1];
    FeederStore::qrId("F07;name=100n 0402;part=C1525;teeth=2", id);
    CHECK(std::string(id) == "F07");
    FeederStore::qrId("name=x;id=ABC", id);
    CHECK(std::string(id) == "ABC");
    Feeder f;
    memset(&f, 0, sizeof(f));
    FeederStore::applyQr(f, "F09; name = LED red ; part=C84256; teeth=3");
    CHECK(std::string(f.tag) == "F09");
    CHECK(std::string(f.name) == "LED red");
    CHECK(std::string(f.part) == "C84256");
    CHECK(f.teeth == 3);

    // The simulated top camera shows a real QR code; the decoder reads it back
    Cameras::setSimQr("F42;name=Test feeder");
    std::string text, err;
    CHECK(vision::readQr(text, err));
    CHECK(text == "F42;name=Test feeder");
    Cameras::setSimQr("");
    CHECK(!vision::readQr(text, err)); // the fiducial is no QR code

    // Auto detect: the gantry finds the 4 simulated feeders, the top camera reads each code
    auto ch = std::make_shared<Channel>("scan");
    ports.add(ch);
    ch->pushLine("SCAN");
    bool done = false;
    int found = 0, withId = 0;
    const uint32_t t0 = millis();
    while (!done && millis() - t0 < 120000)
    {
        service();
        feederScan.update();
        std::string l;
        while (ch->popLine(l, 0))
        {
            if (l.compare(0, 11, "!scan found") == 0)
            {
                found++;
                withId += !Record::parse(l).str("id").empty();
            }
            if (l.compare(0, 5, "!scan") == 0)
            {
                const std::string st = Record::parse(l).str("state");
                if (st == "done" || st == "failed")
                    done = true;
            }
        }
    }
    ch->close();
    CHECK(done);
    CHECK(found == 4);
    CHECK(withId == 4);
    // The feeders taught before (at 40 / 110 / 180 / 250) got their codes, no duplicates
    auto r = cmd("FEEDERS");
    int named = 0, total = 0;
    for (auto &l : r)
        if (l.compare(0, 7, "feeder ") == 0)
        {
            total++;
            const Record rec = Record::parse(l);
            named += rec.str("name").rfind("Sim feeder", 0) == 0 && rec.integer("teeth") == 2;
        }
    CHECK(total == 4);
    CHECK(named == 4);
    // FEEDER QR reads one feeder again
    r = cmd("FEEDER QR 2", 60000);
    CHECK(lastOk(r));
}

// SCAN ASK: at every feeder the operator says which one it is (USE / NEW / SKIP), no QR code
static void testFeederAsk()
{
    CHECK(!lastOk(cmd("SCAN USE 1"))); // not asking
    auto ch = std::make_shared<Channel>("scanask");
    ports.add(ch);
    ch->pushLine("SCAN ASK");
    bool done = false;
    int asked = 0, found = 0, newNum = 0, near1 = -1;
    float newPos = 0;
    const uint32_t t0 = millis();
    while (!done && millis() - t0 < 120000)
    {
        service();
        feederScan.update();
        std::string l;
        while (ch->popLine(l, 0))
        {
            const Record rec = Record::parse(l);
            if (l.compare(0, 11, "!scan found") == 0)
            {
                found++;
                CHECK(rec.str("id").empty() || rec.integer("new") == 0);
                if (rec.integer("new"))
                    newNum = (int)rec.integer("num"), newPos = (float)rec.num("pos");
            }
            else if (l.compare(0, 5, "!scan") == 0)
            {
                const std::string st = rec.str("state");
                if (st == "done" || st == "failed")
                    done = true;
                if (st == "asking" && rec.num("pos") > 0)
                {
                    // answers: 1st feeder = the one taught there, 2nd = new, 3rd = skip, 4th = stop
                    const float pos = (float)rec.num("pos");
                    const int near = (int)rec.integer("near");
                    static float lastPos = -1;
                    if (fabsf(pos - lastPos) < 0.01f)
                        continue; // the same question again
                    lastPos = pos;
                    asked++;
                    if (asked == 1)
                    {
                        near1 = near;
                        CHECK(!lastOk(cmd("SCAN USE 99"))); // no such feeder
                        CHECK(lastOk(cmd(("SCAN USE " + std::to_string(near)).c_str())));
                        CHECK(!lastOk(cmd("SCAN NEW"))); // answered already
                    }
                    else if (asked == 2)
                        CHECK(lastOk(cmd("SCAN NEW")));
                    else if (asked == 3)
                        CHECK(lastOk(cmd("SCAN SKIP")));
                    else
                        CHECK(lastOk(cmd("SCAN STOP")));
                }
            }
        }
    }
    ch->close();
    CHECK(done);
    CHECK(asked == 4);
    CHECK(near1 > 0);
    CHECK(found == 2);
    CHECK(newNum > 0);
    CHECK_NEAR(newPos, 110, 15);
    // the new feeder has the position; delete it again (later tests expect 4 feeders)
    auto r = cmd(("FEEDER " + std::to_string(newNum)).c_str());
    CHECK(lastOk(r));
    if (!r.empty())
        CHECK_NEAR(Record::parse(r[0]).num("pos"), newPos, 0.01);
    CHECK(lastOk(cmd(("FEEDER DELETE " + std::to_string(newNum)).c_str())));

    // Gantry homes at the far end (e1_home_dir +1): the scan runs towards 0, the first feeder is the last one
    CHECK(lastOk(cmd("SET e1_home_dir 1")));
    ch = std::make_shared<Channel>("scanask2");
    ports.add(ch);
    ch->pushLine("SCAN ASK");
    float first = -1;
    done = false;
    const uint32_t t1 = millis();
    while (!done && millis() - t1 < 120000)
    {
        service();
        feederScan.update();
        std::string l;
        while (ch->popLine(l, 0))
        {
            const Record rec = Record::parse(l);
            if (l.compare(0, 5, "!scan") != 0 || l.compare(0, 11, "!scan found") == 0)
                continue;
            const std::string st = rec.str("state");
            if (st == "done" || st == "failed")
                done = true;
            if (st == "asking" && first < 0)
            {
                first = (float)rec.num("pos");
                CHECK(lastOk(cmd("SCAN STOP")));
            }
        }
    }
    ch->close();
    CHECK(done);
    CHECK_NEAR(first, 250, 1);
    CHECK(lastOk(cmd("SET e1_home_dir -1")));

    // Every feeder gets its own position: "all_found" once, CONTINUE runs on to the end of the rail
    CHECK(!lastOk(cmd("SCAN CONTINUE"))); // not waiting
    ch = std::make_shared<Channel>("scanask3");
    ports.add(ch);
    ch->pushLine("SCAN ASK");
    done = false;
    int allFound = 0, asks = 0;
    float lastAsk = -1;
    std::vector<float> got;
    const uint32_t t2 = millis();
    while (!done && millis() - t2 < 120000)
    {
        service();
        feederScan.update();
        std::string l;
        while (ch->popLine(l, 0))
        {
            const Record rec = Record::parse(l);
            if (l.compare(0, 11, "!scan found") == 0)
            {
                got.push_back((float)rec.num("pos"));
                continue;
            }
            if (l.compare(0, 5, "!scan") != 0)
                continue;
            const std::string st = rec.str("state");
            if (st == "done" || st == "failed")
                done = true;
            if (st == "asking" && fabsf((float)rec.num("pos") - lastAsk) > 0.01f)
            {
                lastAsk = (float)rec.num("pos");
                asks++;
                CHECK(rec.integer("near") > 0);
                CHECK(lastOk(cmd(("SCAN USE " + std::to_string(rec.integer("near"))).c_str())));
            }
            if (st == "all_found" && !allFound++)
                CHECK(lastOk(cmd("SCAN CONTINUE")));
        }
    }
    ch->close();
    CHECK(done);
    CHECK(asks == 4);
    CHECK(allFound >= 1);
    CHECK(got.size() == 4);
    // fast search, back off, slow approach: the exact simulated positions
    const float want[] = {40, 110, 180, 250};
    for (size_t i = 0; i < got.size() && i < 4; i++)
        CHECK_NEAR(got[i], want[i], 0.01);

    // Stop while E1 searches: answered at once, the scan ends within a few seconds
    ch = std::make_shared<Channel>("scanstop");
    ports.add(ch);
    ch->pushLine("SCAN ASK");
    bool searching = false;
    done = false;
    const uint32_t t3 = millis();
    uint32_t stopAt = 0;
    while (!done && millis() - t3 < 60000)
    {
        service();
        feederScan.update();
        std::string l;
        while (ch->popLine(l, 0))
        {
            if (l.compare(0, 5, "!scan") != 0)
                continue;
            const std::string st = Record::parse(l).str("state");
            if (st == "done" || st == "failed")
                done = true;
            if (st == "searching" && !searching)
            {
                searching = true;
                const uint32_t c0 = millis();
                CHECK(lastOk(cmd("SCAN STOP")));
                CHECK(millis() - c0 < 1000);
                stopAt = millis();
            }
        }
    }
    ch->close();
    CHECK(searching && done);
    CHECK(stopAt && millis() - stopAt < 5000);
}

// Feeder types: the nozzle on the dot -> the pockets open in the window (WS2812 feeder, from the back: 4 at X 43.2 .. 67.2)
static void testFeederTypes()
{
    auto r = cmd("FEEDER TYPES");
    CHECK(lastOk(r));
    bool ws = false;
    for (auto &l : r)
        if (l.compare(0, 6, "ftype ") == 0)
        {
            const Record t = Record::parse(l);
            if (t.str("id") == "ws2812")
                ws = t.integer("fit") == 4 && t.str("name") == "WS2812 LED strip";
        }
    CHECK(ws);
    r = cmd("FEEDER ADD");
    CHECK(lastOk(r));
    const int n = r.empty() ? 0 : (int)Record::parse(r[0]).integer("num");
    const std::string N = std::to_string(n);
    CHECK(!lastOk(cmd("FEEDER SET " + N + " type=nonsense")));
    // a dot without a type: kept, no pockets
    r = cmd("FEEDER DOT " + N + " x=100 y=200");
    CHECK(lastOk(r));
    CHECK(Record::parse(r[0]).integer("pockets") == 0);
    // the type with the dot already there: pockets at once (feeder X = machine +X, feeder Y flipped)
    r = cmd("FEEDER SET " + N + " type=ws2812 next=1");
    CHECK(lastOk(r));
    r = cmd("FEEDER " + N);
    std::vector<std::pair<float, float>> pk;
    for (auto &l : r)
        if (l.compare(0, 7, "pocket ") == 0)
            pk.push_back({(float)Record::parse(l).num("x"), (float)Record::parse(l).num("y")});
    CHECK(pk.size() == 4);
    const float wantX[] = {139.2f, 147.2f, 155.2f, 163.2f};
    for (size_t i = 0; i < pk.size() && i < 4; i++)
    {
        CHECK_NEAR(pk[i].first, wantX[i], 0.01);
        CHECK_NEAR(pk[i].second, 209, 0.01);
    }
    const Record fr = Record::parse(r[0]);
    CHECK(fr.str("type") == "ws2812" && fr.integer("teeth") == 8 && fr.flag("dot"));
    CHECK_NEAR(fr.num("dot_x"), 100, 0.01);
    // not mirrored, turned 90 deg: feeder X along machine +Y, feeder Y along -X
    CHECK(lastOk(cmd("SET feeder_mirror 0")));
    CHECK(lastOk(cmd("SET feeder_turn 90")));
    r = cmd("FEEDER DOT " + N + " x=10 y=20");
    CHECK(lastOk(r));
    pk.clear();
    for (auto &l : r)
        if (l.compare(0, 7, "pocket ") == 0)
            pk.push_back({(float)Record::parse(l).num("x"), (float)Record::parse(l).num("y")});
    CHECK(pk.size() == 4);
    if (pk.size() == 4)
    {
        CHECK_NEAR(pk[0].first, 10 + 9, 0.01); // dy -9 turned: x = -dy
        CHECK_NEAR(pk[0].second, 20 + 39.2, 0.01);
    }
    CHECK(lastOk(cmd("SET feeder_turn 0")));
    CHECK(lastOk(cmd("SET feeder_mirror 1")));
    // back to manual: the pockets stay, the file keeps the dot
    r = cmd("FEEDER SET " + N + " type=none");
    CHECK(lastOk(r));
    CHECK(Record::parse(r[0]).str("type").empty() && Record::parse(r[0]).integer("pockets") == 4);
    // pin 1 in the tape: names or degrees, saved, a quarter turn per side
    CHECK(!lastOk(cmd("FEEDER SET " + N + " pin1=up")));
    CHECK(lastOk(cmd("FEEDER SET " + N + " pin1=left")));
    {
        Feeder pf;
        CHECK(feeders.load((uint8_t)n, pf) && pf.pin1 == 1);
        CHECK_NEAR(FeederStore::pin1Turn(pf), 90, 1e-3);
        CHECK(lastOk(cmd("FEEDER SET " + N + " pin1=270")));
        CHECK(feeders.load((uint8_t)n, pf) && pf.pin1 == 3);
        CHECK_NEAR(FeederStore::pin1Turn(pf), -90, 1e-3);
        r = cmd("FEEDER " + N);
        CHECK(!r.empty() && Record::parse(r[0]).str("pin1") == "right");
    }
    CHECK(lastOk(cmd("FEEDER DELETE " + N)));
}

// Top light is always on, dark while the bottom (NeoPixel) light is on
static int lightAfter(const char *line, const char *key)
{
    cmd(line);
    const uint32_t t0 = millis();
    while (millis() - t0 < 300) // a few status reports
        service();
    auto r = cmd("STATUS");
    return r.empty() ? -1 : (int)Record::parse(r[0]).integer(key, -1);
}

// CAL HEADS NOZZLE CAM with the bottom camera at the very end of Y: test moves away from the edge
static void testHeadsAtEdge()
{
    // the shown picture: 3 x 2, turned clockwise, then mirrored
    for (int m = 0; m < 3; m++)
    {
        std::vector<uint8_t> rgb;
        for (int i = 0; i < 6; i++)
            rgb.insert(rgb.end(), 3, (uint8_t)i);
        int w = 3, h = 2;
        PictureView v;
        v.turn = m == 0 ? 90 : m == 1 ? 0 : 270;
        v.flipX = m == 1;
        applyView(rgb, w, h, v);
        std::string t;
        for (size_t i = 0; i < rgb.size(); i += 3)
            t += (char)('0' + rgb[i]);
        CHECK(w == (m == 1 ? 3 : 2) && h == (m == 1 ? 2 : 3));
        CHECK(t == (m == 0 ? "304152" : m == 1 ? "210543" : "251403"));
    }

    CHECK(lastOk(cmd("HOME", 60000)));
    cmd("WAIT", 60000);
    CHECK(lastOk(cmd("SET travel_x 300")));
    CHECK(lastOk(cmd("SET travel_y 250")));
    std::atomic<bool> run{true};
    std::atomic<float> camY{250}; // head Y with the tip on the cross
    // camera turned by 90 degrees, 40 px per mm; the simulated tip is drawn at +12 / -8 px
    std::thread follow([&] {
        while (run)
        {
            const OctoStatus s = octo.status();
            Cameras::setSimShift(-12 + 40 * (s.pos[OY] - camY), 8 - 40 * (s.pos[OX] - 150));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    auto at = [](const char *xy) {
        CHECK(lastOk(cmd(std::string("MOVE ") + xy + " speed=200", 60000)));
        cmd("WAIT", 60000);
        delay(200);
    };
    at("x=149.5 y=250");
    CHECK(lastOk(cmd("CAL HEADS NOZZLE CAM", 60000)));
    CHECK_NEAR(octo.status().pos[OX], 150, 0.06);
    CHECK_NEAR(octo.status().pos[OY], 250, 0.06);
    // X at its end as well: that one clamped, too
    at("x=150 y=248");
    CHECK(lastOk(cmd("CAL HEADS NOZZLE CAM", 60000)));
    CHECK_NEAR(octo.status().pos[OY], 250, 0.06);
    // the cross is 0.3 mm beyond the end: as far as it goes, the rest is measured
    camY = 250.3f;
    at("x=150 y=249.5");
    const std::vector<std::string> rv = cmd("CAL HEADS NOZZLE CAM", 60000);
    CHECK(lastOk(rv));
    const std::string r = rv.empty() ? "" : rv.front();
    CHECK_NEAR(octo.status().pos[OY], 250, 0.02);
    CHECK(r.find("y=250.3") != std::string::npos || r.find("y=250.29") != std::string::npos);
    // 3 mm beyond: refused, and it says why
    camY = 253;
    at("x=150 y=249.5");
    const std::vector<std::string> farv = cmd("CAL HEADS NOZZLE CAM", 60000);
    CHECK(!lastOk(farv));
    const std::string far = farv.empty() ? "" : farv.back();
    CHECK(far.find("end of") != std::string::npos);
    // CAL BOTTOM at the edge: the matrix comes out right (camera turned by 90 degrees, 0.025 mm / px)
    camY = 250;
    at("x=150 y=250");
    CHECK(lastOk(cmd("CAL BOTTOM step=2", 60000)));
    CHECK_NEAR(settings.cam[0].m[0], 0, 0.0008);
    CHECK_NEAR(settings.cam[0].m[1], -0.025, 0.0008);
    CHECK_NEAR(settings.cam[0].m[2], 0.025, 0.0008);
    CHECK_NEAR(settings.cam[0].m[3], 0, 0.0008);
    run = false;
    follow.join();
    Cameras::setSimShift(0, 0);
    settings.setDefaults();
}

// Keep-out zones
static void testKeepout()
{
    settings.setDefaults();
    keepout.load(); // installs the guard
    for (const char *c : {"HOME", "SET travel_x 300", "SET travel_y 300", "SET worktop_z_nozzle -10", "SET worktop_z_paste 10", "SET head1_offset_x 30",
                          "SET head1_offset_y 0", "NOZZLE MOUNTED 0"})
        CHECK(lastOk(cmd(c, 60000)));
    cmd("WAIT", 60000);
    auto ok = [](const std::string &c) {
        const auto r = cmd(c, 60000);
        cmd("WAIT", 60000);
        delay(70); // a fresh status: JOG is shortened at the edges with it
        return lastOk(r);
    };
    CHECK(ok("KEEPOUT ADD"));
    CHECK(!ok("KEEPOUT 1 on=1")); // nothing set yet
    CHECK(ok("KEEPOUT 1 x1=140 y1=140 x2=100 y2=100 nozzle=6 paste=8 name=clip"));
    CHECK(!ok("KEEPOUT 1 name=\"a b\""));
    CHECK(ok("KEEPOUT 1 on=1"));
    CHECK(ok("MOVE x=50 y=120 z=0 speed=200"));
    // nozzle: level (10 mm up) passes; 5 mm up does not, neither into it nor right through
    CHECK(ok("MOVE x=120 speed=200"));
    CHECK(ok("MOVE z=-4 speed=200"));    // 6 mm up: allowed
    CHECK(!ok("MOVE z=-5 speed=200"));
    CHECK(!ok("JOG z=-1 speed=200"));
    CHECK(ok("MOVE z=0 speed=200"));
    CHECK(ok("MOVE x=200 speed=200"));
    CHECK(ok("MOVE z=-5 speed=200"));
    CHECK(!ok("MOVE x=20 speed=200"));   // through it
    CHECK(!ok("JOG x=-70 speed=200"));
    CHECK(ok("MOVE x=200 y=20 speed=200"));
    CHECK(ok("MOVE x=20 speed=200"));    // past it
    CHECK(ok("MOVE z=-9 speed=200"));
    CHECK(!ok("MOVE x=220 y=220 z=-3 speed=200")); // diagonal: still too low in the middle of it
    // paste tip: 30 mm to the right of the head
    CHECK(ok("MOVE z=0 speed=200"));
    CHECK(ok("MOVE x=60 y=120 speed=200"));
    CHECK(ok("MOVE z=5 speed=200"));
    CHECK(!ok("MOVE x=90 speed=200"));   // the tip would be at 120
    CHECK(ok("MOVE z=2 speed=200"));     // 8 mm up
    CHECK(ok("MOVE x=90 speed=200"));
    // several in a row without waiting: the end of the queue counts
    CHECK(ok("MOVE z=0 speed=200"));
    CHECK(lastOk(cmd("MOVE x=200 y=200 speed=200")));
    CHECK(lastOk(cmd("MOVE z=-8 speed=200")));
    CHECK(!lastOk(cmd("MOVE x=120 y=120 speed=200")));
    cmd("WAIT", 60000);
    // switched on while the tip is in there: up works, sideways does not
    CHECK(ok("KEEPOUT 1 on=0"));
    CHECK(ok("MOVE x=120 y=120 speed=200"));
    CHECK(ok("KEEPOUT 1 on=1"));
    CHECK(!ok("MOVE x=200 speed=200"));
    CHECK(!ok("MOVE z=-9 speed=200"));
    CHECK(ok("MOVE z=-6 speed=200"));
    CHECK(ok("MOVE z=0 speed=200"));
    CHECK(ok("MOVE x=200 y=200 speed=200"));
    // load cell in a zone: the touch-off may go down there
    for (const char *c : {"SET loadcell 1", "SET loadcell_x 120", "SET loadcell_y 120"})
        CHECK(ok(c));
    CHECK(ok("NOZZLE TOUCH"));
    CHECK(ok("SET worktop_z_nozzle -10"));
    // pass only for short moves
    {
        KeepoutPass pass(0.5f);
        CHECK(ok("MOVE z=-6 speed=200"));
        CHECK(!ok("MOVE x=130 speed=200"));
        CHECK(ok("MOVE z=0 speed=200"));
    }
    // corners and heights taken over from the head
    CHECK(ok("MOVE x=10 y=20 z=-3 speed=200"));
    CHECK(ok("KEEPOUT ADD"));
    CHECK(ok("KEEPOUT 2 CORNER 1"));
    CHECK(ok("KEEPOUT 2 CORNER 2 PASTE"));
    CHECK(ok("KEEPOUT 2 HERE NOZZLE"));
    const KeepoutZone z = keepout.zones()[1];
    CHECK_NEAR(z.x1, 10, 0.02);
    CHECK_NEAR(z.x2, 40, 0.02);
    CHECK_NEAR(z.nozzle, 7, 0.02);
    // job travel height clears the zones that are on
    CHECK_NEAR(keepout.clearHeight(false), 6, 0.001);
    CHECK_NEAR(keepout.clearHeight(true), 8, 0.001);
    // saved and loaded again
    keepout.set({});
    CHECK(!keepout.active());
    keepout.load();
    CHECK(keepout.active() && keepout.zones().size() == 2 && keepout.zones()[0].name == "clip");
    // joystick: stopped before the zone, the other axis goes on
    CHECK(ok("MOVE x=90 y=120 z=-5 speed=200"));
    delay(150);
    CHECK(keepout.blockedAt() == 0);
    commands::jogVelocity("JOGV x=50.00 y=0.00");
    CHECK(keepout.blockedAt() != 0);
    CHECK(keepout.blockedBy().find("clip") != std::string::npos);
    const uint32_t t = keepout.blockedAt();
    delay(30);
    commands::jogVelocity("JOGV x=-50.00 y=0.00"); // away
    CHECK(keepout.blockedAt() == t);
    CHECK(ok("KEEPOUT 2 DELETE"));
    CHECK(ok("KEEPOUT 1 DELETE"));
    CHECK(!keepout.active());
    CHECK(ok("MOVE z=0 speed=200"));
    settings.setDefaults();
    settings.save();
}

static float field(const std::vector<std::string> &r, const char *type, const char *key)
{
    for (const auto &l : r)
        if (l.compare(0, strlen(type), type) == 0 && l[strlen(type)] == ' ')
            return Record::parse(l).num(key);
    CHECK(false);
    return -999;
}

// TEST: single actions outside a job
static void testActions()
{
    CHECK(lastOk(cmd("HOME", 60000)));
    cmd("WAIT", 60000);
    for (const char *c : {"SET travel_x 300", "SET travel_y 300", "SET nozzle_count 3", "SET nozzle_x_1 10", "SET nozzle_x_2 20", "SET nozzle_x_3 30",
                          "SET nozzle_y 200", "SET loadcell 1", "SET loadcell_x 120", "SET loadcell_y 60", "SET cam_bottom_x 150",
                          "SET cam_bottom_y 100", "NOZZLE MOUNTED 0", "NOZZLE 1 name=A dz=0", "NOZZLE 3 name=C dz=0.5"})
        CHECK(lastOk(cmd(c)));
    nozzles.simFill();
    CHECK(!lastOk(cmd("TEST")));
    CHECK(!lastOk(cmd("TEST CHANGE 9")));
    // Change + check: sensor, camera, slow touch; the settings of NOZZLE CHANGE stay as they are
    CHECK(lastOk(cmd("SET nozzle_calibrate 1")));
    auto r = cmd("TEST CHANGE 1 cam=1 touch=1", 120000);
    CHECK(lastOk(r));
    CHECK(nozzles.mounted() == 1 && settings.nozzleCalibrate == 1);
    CHECK(field(r, "check", "picked") == 1);
    CHECK(field(r, "check", "slot_empty") == 1);
    CHECK(field(r, "check", "seen") == 1);
    CHECK(field(r, "check", "touched") == 1);
    // the touch sets the worktop height itself (simulated worktop 10 mm + this nozzle's length), no per-nozzle dz
    CHECK_NEAR(settings.reach(1), 10 + Nozzles::simTipDz(1), 0.02);
    // Wrong stored height by 5 mm, both ways: the slow one starts from level and still finds it
    for (const char *wrong : {"SET worktop_z_nozzle -5", "SET worktop_z_nozzle -15"})
    {
        CHECK(lastOk(cmd(wrong)));
        CHECK(lastOk(cmd("TEST TOUCH", 120000)));
        CHECK_NEAR(settings.reach(1), 10 + Nozzles::simTipDz(1), 0.02);
    }
    // Paste tip on the pad; every touch sets its own trigger force on the board
    CHECK(lastOk(cmd("SET head1_offset_x 20")));
    CHECK(lastOk(cmd("SET head1_offset_y 10")));
    CHECK(lastOk(cmd("SET worktop_z_paste 8")));
    CHECK(lastOk(cmd("SET paste_min_z 7")));
    CHECK(lastOk(cmd("SET lc_trigger_paste 55")));
    CHECK(lastOk(cmd("SET lc_trigger_nozzle 22")));
    auto trigger = [] {
        const OctoReply g = octo.call("GET lc_trigger");
        return g.records.empty() ? 0.0f : g.records[0].num("value");
    };
    CHECK(lastOk(cmd("TEST TOUCH PASTE", 120000)));
    CHECK_NEAR(settings.reach(0), 9.3, 0.02);
    CHECK_NEAR(settings.minZ[2], 7, 0.001); // absolute: the touch-off doesn't move it
    CHECK(lastOk(cmd("SET paste_min_z -50")));
    CHECK_NEAR(trigger(), 55, 0.1);
    delay(200);
    CHECK_NEAR(octo.status().pos[OZ], 0, 0.02);
    CHECK(lastOk(cmd("TEST TOUCH", 120000)));
    CHECK_NEAR(trigger(), 22, 0.1);
    // Into another slot: full one refused, an empty one takes its name along
    CHECK(!lastOk(cmd("TEST PUT 3", 60000)));
    CHECK(nozzles.mounted() == 1);
    nozzles.simTake(3);
    CHECK(lastOk(cmd("TEST PUT 3", 60000)));
    CHECK(nozzles.mounted() == 0);
    CHECK(nozzles.slot(3).name == "A" && nozzles.slot(1).name == "C");
    // Nothing on the head: says so, stores nothing
    const float reach = settings.reach(1);
    r = cmd("TEST CHECK", 120000);
    CHECK(lastOk(r) && field(r, "check", "picked") == 0);
    CHECK(settings.reach(1) == reach);

    // High rack: travel 0.5 mm above level. Nothing goes sideways near it lower than that
    CHECK(lastOk(cmd("SET nozzle_z_safe 0.5")));
    nozzles.simFill();
    nozzles.setMounted(0);
    {
        for (const auto &st : nozzles.plan(2))
            if (st.kind == NozzleStep::MOVE)
                CHECK(st.z <= 0.5f);
        // every sideways step of a change starts and ends at the travel height
        nozzles.setMounted(1);
        float px = -1, py = -1, pz = 0.5f;
        for (const auto &st : nozzles.plan(2))
        {
            if (st.kind == NozzleStep::HOMEZ)
                pz = 0; // homing leaves it at level
            if (st.kind != NozzleStep::MOVE)
                continue;
            // sideways only at the travel height, or at the camera height over to the bottom camera
            const float cz = settings.camBottomPos[2];
            if (px >= 0 && hypotf(st.x - px, st.y - py) > 0.01f)
                CHECK((pz >= 0.499f || pz == cz) && (st.z >= 0.499f || st.z == cz));
            px = st.x, py = st.y, pz = st.z;
        }
        nozzles.setMounted(0);
        // Slide-in slots: back = down beside it, in at park, up (unlocked), out. Pick up = push on, up to park, out, up
        CHECK(lastOk(cmd("SET nozzle_slide_y -15")));
        CHECK(lastOk(cmd("SET nozzle_z_pick -6")));
        CHECK(lastOk(cmd("SET nozzle_z_drop -4")));
        CHECK(lastOk(cmd("SET nozzle_z_off -1")));
        CHECK(lastOk(cmd("SET nozzle_calibrate 0")));
        nozzles.setMounted(1);
        std::string seq;
        for (const auto &st : nozzles.plan(2))
        {
            char t[64];
            if (st.kind == NozzleStep::HOMEZ)
                seq += "home ";
            if (st.kind == NozzleStep::ZFLAG)
                seq += "flag ";
            if (st.kind == NozzleStep::CURRENT)
                seq += st.ms ? "cur " : "norm ";
            if (st.kind != NozzleStep::MOVE)
                continue;
            snprintf(t, sizeof(t), "%.0f,%.0f,%.1f ", st.x, st.y, st.z);
            seq += t;
        }
        // back: front, park, in at park, push-off (raised current), flag, out at push-off height, home, travel.
        // pick up: front, in at travel, push-off height, push on (raised), park, out at park, home, travel
        CHECK(seq == "10,185,0.5 10,185,-4.0 10,200,-4.0 cur 10,200,-1.0 norm flag 10,185,-1.0 home 10,185,0.5 "
                     "20,185,0.5 20,200,0.5 20,200,-1.0 cur 20,200,-6.0 20,200,-4.0 norm 20,185,-4.0 home 20,185,0.5 ");
        nozzles.setMounted(0);
        for (const char *c : {"SET nozzle_slide_y 0", "SET nozzle_z_pick -8", "SET nozzle_z_drop -8", "SET nozzle_z_off 0"})
            CHECK(lastOk(cmd(c)));
        CHECK(lastOk(cmd("TEST CHANGE 1", 120000)));
        CHECK_NEAR(nozzles.travelZ(), 0.5, 0.001);
        // Push-off on the flag (the sim's flag: Z < 0): "stuck", stops with the nozzle still on the head
        CHECK(lastOk(cmd("SET nozzle_z_off -1")));
        CHECK(!lastOk(cmd("NOZZLE CHANGE 0", 120000)));
        CHECK(nozzles.mounted() == 1);
        CHECK(lastOk(cmd("SET nozzle_z_off 0")));
        CHECK(lastOk(cmd("NOZZLE CHANGE 0", 120000)));
        CHECK(nozzles.mounted() == 0);
    }
    CHECK(lastOk(cmd("MOVE z=0.5 speed=50")));
    CHECK(lastOk(cmd("CAL Z PARK", 20000)));
    CHECK_NEAR(settings.nozzleZDrop, 0.5, 0.02);
    CHECK(lastOk(cmd("SET nozzle_z_drop -8")));
    CHECK(lastOk(cmd("SET nozzle_z_safe 0")));
    // Part: place position missing -> refused before anything moves
    CHECK(!lastOk(cmd("TEST PART 0", 60000)));
    CHECK(lastOk(cmd("SET test_place_x 80")));
    CHECK(lastOk(cmd("SET test_place_y 90")));
    CHECK(lastOk(cmd("SET test_place_z -7")));
    Feeder f{};
    f.num = 9, f.next = 1, f.pocketCount = 2;
    f.pockets[0] = {50, 50}, f.pockets[1] = {54, 50};
    CHECK(feeders.save(f));
    CHECK(!lastOk(cmd("TEST PICK 77", 60000)));
    r = cmd("TEST PICK 9", 60000);
    CHECK(lastOk(r) && field(r, "pick", "pocket") == 1);
    CHECK(feeders.load(9, f) && f.next == 2);
    CHECK_NEAR(octo.status().pos[OX], 50, 1.0);
    CHECK_NEAR(octo.status().pos[OZ], 0, 0.02);
    CHECK(octo.status().pump > 0 && octo.status().valve);
    r = cmd("TEST ORIENT", 60000);
    CHECK(lastOk(r));
    const float dx = field(r, "orient", "dx2"), dy = field(r, "orient", "dy2");
    // only straightened (pin 1 stays as in the tape): the turn is the small error, never a quarter turn;
    // the place uses the offset measured at that angle
    CHECK_NEAR(field(r, "orient", "target"), 0, 0.01);
    CHECK(fabsf(field(r, "orient", "rot")) < 45);
    CHECK(fabsf(field(r, "orient", "rest")) < 0.2); // straight
    CHECK(field(r, "orient", "turns") >= 1 && field(r, "orient", "turns") <= 8);
    CHECK_NEAR(octo.status().pos[OROT], field(r, "orient", "rot"), 0.05);
    r = cmd("TEST PLACE", 60000);
    CHECK(lastOk(r));
    CHECK(field(r, "place", "corrected") == 1);
    CHECK_NEAR(field(r, "place", "x"), 80 - dx, 0.01);
    CHECK_NEAR(field(r, "place", "y"), 90 - dy, 0.01);
    CHECK_NEAR(field(r, "place", "z"), -7, 0.02); // absolute, as taught
    delay(300);
    CHECK(!octo.status().valve && octo.status().pump == 0);
    // The camera turning direction set the wrong way round: still ends straight, and says so
    {
        const std::string sign = settings.camBottomRotSign >= 0 ? "-1" : "1", back = settings.camBottomRotSign >= 0 ? "1" : "-1";
        CHECK(lastOk(cmd("SET cam_bottom_rot_sign " + sign)));
        r = cmd("TEST ORIENT", 60000);
        CHECK(lastOk(r));
        CHECK(fabsf(field(r, "orient", "rest")) < 0.2);
        CHECK(lastOk(cmd("SET cam_bottom_rot_sign " + back)));
    }
    // pin 1 at the back of feeder 9's tape: the part test turns it half round to the front
    f.pin1 = 2, f.next = 1;
    CHECK(feeders.save(f));
    CHECK(lastOk(cmd("TEST PICK 9", 60000)));
    r = cmd("TEST ORIENT", 60000);
    CHECK(lastOk(r) && fabsf(field(r, "orient", "target") - 180) < 0.01 && fabsf(field(r, "orient", "rest")) < 0.2);
    f.pin1 = 0;
    CHECK(feeders.save(f));
    // a wanted rotation: straightened, then turned by it
    r = cmd("TEST ORIENT angle=90", 60000);
    CHECK(lastOk(r));
    CHECK(fabsf(field(r, "orient", "rot") - 90) < 45 && fabsf(field(r, "orient", "rest")) < 0.2);
    // Own part, all in one; the lowest height limits it
    CHECK(lastOk(cmd("SET place_min_z " + std::to_string(5 - settings.reach(1)))));
    r = cmd("TEST PART 0", 60000);
    CHECK(lastOk(r));
    CHECK_NEAR(field(r, "place", "z"), 5 - settings.reach(1), 0.02);
    // Way in to the bottom camera: Z goes down and up only there (or at the test place), never over the camera
    {
        const float camZ = settings.camBottomPos[2];
        for (const char *c : {"SET cam_bottom_z -3", "SET cam_bottom_entry_x 120", "SET cam_bottom_entry_y 150", "SET place_min_z -50"})
            CHECK(lastOk(cmd(c)));
        std::vector<std::array<float, 3>> trace;
        SimTransport::moveLog = &trace;
        r = cmd("TEST PART 0", 60000);
        SimTransport::moveLog = nullptr;
        CHECK(lastOk(r));
        int atEntry = 0, elsewhere = 0;
        for (size_t i = 1; i < trace.size(); i++)
        {
            if (fabsf(trace[i][2] - trace[i - 1][2]) < 0.0005f)
                continue;
            const float x = trace[i][0], y = trace[i][1];
            if (hypotf(x - 120, y - 150) < 0.01f && hypotf(trace[i - 1][0] - 120, trace[i - 1][1] - 150) < 0.01f)
                atEntry++; // straight down / up at the way in
            else if (hypotf(x - 80, y - 90) > 5.0f) // the test place: down and up there is fine
                elsewhere++;
        }
        CHECK(atEntry >= 2); // down and up
        CHECK(elsewhere == 0);
        char t[48];
        snprintf(t, sizeof(t), "SET cam_bottom_z %.3f", (double)camZ);
        for (const char *c : {(const char *)t, "SET cam_bottom_entry_x -1", "SET cam_bottom_entry_y -1"})
            CHECK(lastOk(cmd(c)));
    }
    // No valve: the pump holds the part and goes off to let it go
    CHECK(lastOk(cmd("SET valve_used 0")));
    mosfets.openValve();
    delay(100);
    CHECK(octo.status().pump > 0);
    mosfets.closeValve();
    delay(100);
    CHECK(octo.status().pump == 0 && !octo.status().valve);
    CHECK(lastOk(cmd("SET valve_used 1")));
    mosfets.closeValve();
    // HALT in the middle ends it
    std::thread halt([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        commands::urgentLine("HALT");
    });
    r = cmd("TEST CHANGE 2", 60000);
    halt.join();
    CHECK(!lastOk(r));
    CHECK(r.back().find("stopped") != std::string::npos || r.back().find("aborted") != std::string::npos);
    feeders.remove(9);
    settings.setDefaults();
    settings.save();
    nozzles.setMounted(0);
    nozzles.load();
}

static void testLights()
{
    CHECK(lightAfter("LIGHT top IDLE", "light_top") == 100);
    CHECK(lightAfter("LIGHT bottom 60", "light_top") == 0);
    CHECK(lightAfter("LIGHT bottom 60", "light_bottom") == 60);
    CHECK(lightAfter("LIGHT bottom OFF", "light_top") == 100);
}

// pump_used 0: no pump connected, PUMP keeps the output off (jobs and buttons); 1 again: it runs
static void testPumpUsed()
{
    CHECK(lightAfter("PUMP ON", "pump_used") == 1);
    CHECK(lightAfter("PUMP ON", "pump") == 100);
    CHECK(lightAfter("SET pump_used 0", "pump") == 0); // off at once
    CHECK(lightAfter("PUMP ON", "pump") == 0);
    CHECK(lightAfter("PUMP 50", "pump_used") == 0);
    mosfets.enablePump(1.0f); // the job runner's path
    CHECK(lightAfter("STATUS", "pump") == 0);
    CHECK(lightAfter("SET pump_used 1", "pump") == 0);
    CHECK(lightAfter("PUMP ON", "pump") == 100);
    CHECK(lightAfter("PUMP OFF", "pump") == 0);
}

// Settings catalog: every Pi setting once, every entry in a known group, search
static void testSettingsCatalog()
{
    const auto &cat = settingsCatalog();
    const auto &groups = settingsGroups();
    std::map<std::string, int> seen;
    for (const auto &m : cat)
    {
        seen[m.key]++;
        CHECK(std::find(groups.begin(), groups.end(), m.group) != groups.end());
        CHECK(!m.label.empty());
    }
    for (auto &kv : seen)
        if (kv.second != 1)
            std::cerr << "  duplicate in the catalog: " << kv.first << std::endl;
    for (uint8_t i = 0; i < settings.count(); i++)
    {
        char key[40];
        settings.keyAt(i, key);
        if (seen[key] != 1)
            std::cerr << "  missing in the catalog: " << key << std::endl;
        CHECK(seen[key] == 1);
    }
    CHECK(seen["steps_e1"] == 1 && seen["tmc_cur_rot"] == 1 && seen["home_xy"] == 1);
    auto r = cmd("SETTINGS GROUPS");
    CHECK(lastOk(r));
    CHECK(r.size() == groups.size() + 1);
    r = cmd("SETTINGS FIND nozzle");
    CHECK(lastOk(r));
    CHECK(r.size() > 15);
    r = cmd("SETTINGS");
    CHECK(r.size() == cat.size() + 1);
    const Record rec = Record::parse(r[0]);
    CHECK(rec.type == "setting");
    CHECK(!rec.str("group").empty());
}

// Octopus microSD card: list it, copy a job into the Pi's /jobs folder
static void testOctoSd()
{
    auto r = cmd("OCTOSD LS /");
    CHECK(lastOk(r));
    bool demo = false, jobsDir = false;
    for (auto &l : r)
    {
        const Record rec = Record::parse(l);
        demo |= rec.str("name") == "demo.pap" && !rec.flag("dir");
        jobsDir |= rec.str("name") == "jobs" && rec.flag("dir");
    }
    CHECK(demo && jobsDir);
    r = cmd("OCTOSD COPY /jobs/blinky.pap");
    CHECK(lastOk(r));
    CHECK(Record::parse(r[0]).str("path") == "/jobs/blinky.pap");
    std::string text;
    FILE *f = fopen(sdfs_path("/jobs/blinky.pap").c_str(), "rb");
    CHECK(f != nullptr);
    if (f)
    {
        char b[256];
        size_t n;
        while ((n = fread(b, 1, sizeof(b), f)) > 0)
            text.append(b, n);
        fclose(f);
    }
    CHECK(text == "[job]\nname = blinky\n");
    CHECK(!lastOk(cmd("OCTOSD COPY /nope.pap")));
    CHECK(lastOk(cmd("OCTOSD COPY /demo.pap /jobs/from-octopus.pap")));
}

// Tool changer board: which sensor bit is which slot
static void testNozzleLearn()
{
    auto hold = [](NozzleLearn &n, unsigned raw, int polls = NozzleLearn::HOLD) {
        NozzleLearn::Step st = NozzleLearn::WAITING;
        for (int i = 0; i < polls; i++)
            st = n.feed(raw);
        return st;
    };
    NozzleLearn l;
    l.start(0x1F, 3);
    CHECK(l.active() && l.next() == 1);
    CHECK(hold(l, 0x1F) == NozzleLearn::WAITING);
    CHECK(hold(l, 0x1D, NozzleLearn::HOLD - 1) == NozzleLearn::WAITING); // a short blip does not count
    CHECK(hold(l, 0x1F) == NozzleLearn::WAITING);
    CHECK(hold(l, 0x1B) == NozzleLearn::ASSIGNED); // bit 2 dropped: slot 1
    CHECK(l.bit(1) == 2 && l.next() == 2);
    CHECK(hold(l, 0x1F) == NozzleLearn::WAITING);  // the same nozzle back in: already taken, not slot 2
    CHECK(hold(l, 0x1C) == NozzleLearn::TWO_AT_ONCE); // bits 0 and 1 together: neither counts
    CHECK(l.changed() == 0x03 && l.next() == 2);
    CHECK(hold(l, 0x1E, 4) == NozzleLearn::TWO_AT_ONCE); // let go one after the other: no slot from that
    CHECK(hold(l, 0x1F, 20) == NozzleLearn::WAITING);
    CHECK(l.next() == 2 && l.changed() == 0);
    l.feed(0x1D);                                     // bit 1 first, bit 0 one poll later: still two
    CHECK(hold(l, 0x1C, 3) == NozzleLearn::TWO_AT_ONCE);
    CHECK(hold(l, 0x1F, 20) == NozzleLearn::WAITING);
    // bit 3 flickers all the time: not counted, named, and slot 2 still gets its bit
    for (int i = 0; i < 10; i++)
        l.feed(i & 1 ? 0x1F : 0x17);
    CHECK(l.next() == 2 && l.noisy() == 0x08);
    NozzleLearn::Step st = NozzleLearn::WAITING;
    for (int i = 0; i < 4 && st == NozzleLearn::WAITING; i++)
        st = l.feed(i & 1 ? 0x1D : 0x15);
    CHECK(st == NozzleLearn::ASSIGNED && l.bit(2) == 1);
    CHECK(hold(l, 0x1C) == NozzleLearn::FINISHED); // bit 0 last
    CHECK(l.bit(3) == 0 && !l.active());
    CHECK(l.feed(0x00) == NozzleLearn::WAITING);   // finished: nothing moves any more

    NozzleLearn off;
    off.start(0, 0);
    CHECK(!off.active());

    auto learnPolls = [] {
        for (int i = 0; i < NozzleLearn::HOLD; i++)
            CHECK(lastOk(cmd("NOZZLE LEARN")));
    };
    // Through the commands, on the simulated board: a wrong order ends up in nozzle_bit_n
    CHECK(lastOk(cmd("SET nozzle_count 3")));
    CHECK(lastOk(cmd("NOZZLE LEARN START")));
    CHECK(lastOk(cmd("NOZZLE LEARN")));
    nozzles.simFlipBit(4);
    learnPolls();
    nozzles.simFlipBit(0);
    learnPolls();
    CHECK(settings.nozzleBit[0] == 0);            // default until it is finished
    nozzles.simFlipBit(3);
    learnPolls();
    CHECK(settings.nozzleBit[0] == 4 && settings.nozzleBit[1] == 0 && settings.nozzleBit[2] == 3);
    CHECK(!lastOk(cmd("NOZZLE LEARN")));          // finished: not learning any more
    // Cancel keeps what was stored
    CHECK(lastOk(cmd("NOZZLE LEARN START")));
    nozzles.simFlipBit(1);
    CHECK(lastOk(cmd("NOZZLE LEARN")));
    CHECK(lastOk(cmd("NOZZLE LEARN CANCEL")));
    CHECK(settings.nozzleBit[0] == 4);
    nozzles.simFlipBit(1);
    for (int i = 0; i < 8; i++)
        settings.nozzleBit[i] = (uint8_t)i;
    CHECK(lastOk(cmd("SET nozzle_count 0")));
    CHECK(!lastOk(cmd("NOZZLE LEARN START")));    // no rack
}

// Load cell: touch-off measures each nozzle's tip height (simulated: slot n reaches simTipDz(n) further)
static void testLoadcell()
{
    CHECK(lastOk(cmd("HOME", 60000)));
    CHECK(lastOk(cmd("SET loadcell 0")));
    CHECK(!lastOk(cmd("NOZZLE TOUCH", 60000))); // no load cell
    CHECK(lastOk(cmd("SET loadcell 1")));
    CHECK(lastOk(cmd("SET loadcell_x 250")));
    CHECK(lastOk(cmd("SET loadcell_y 40")));
    CHECK(lastOk(cmd("SET loadcell_height 5")));
    CHECK(lastOk(cmd("SET nozzle_touchoff 1")));
    CHECK(lastOk(cmd("SENSORS")));
    CHECK(lastOk(cmd("SET nozzle_count 3")));
    for (const char *c : {"SET nozzle_x_1 5", "SET nozzle_x_2 10", "SET nozzle_x_3 15", "SET nozzle_y 5"})
        CHECK(lastOk(cmd(c)));
    CHECK(lastOk(cmd("NOZZLE MOUNTED 0")));
    nozzles.load(); // simulated rack: all slots full again

    // The change plan ends with the touch-off
    auto plan = nozzles.plan(nozzles.mounted() == 1 ? 2 : 1);
    CHECK(!plan.empty() && plan.back().kind == NozzleStep::TOUCHOFF);

    // A change measures the new nozzle
    CHECK(lastOk(cmd("NOZZLE CHANGE 0", 60000)));
    CHECK(lastOk(cmd("NOZZLE 1 dz=0")));
    CHECK(lastOk(cmd("NOZZLE CHANGE 1", 60000)));
    CHECK(nozzles.mounted() == 1);
    CHECK_NEAR(settings.reach(1), 10 + Nozzles::simTipDz(1), 0.01); // worktop height, measured with this nozzle
    CHECK(nozzles.offsetZ() == 0);                                       // no per-nozzle dz in heights

    // NOZZLE TOUCH on its own, with a wrong stored height to start from
    CHECK(lastOk(cmd("SET worktop_z_nozzle -8.5")));
    auto r = cmd("NOZZLE TOUCH", 60000);
    CHECK(lastOk(r));
    CHECK_NEAR(Record::parse(r[0]).num("reach"), 10 + Nozzles::simTipDz(1), 0.01);
    CHECK_NEAR(settings.reach(1), 10 + Nozzles::simTipDz(1), 0.01);

    // Stored height 3 mm off and a short search: no contact, an error, the head goes back up
    CHECK(lastOk(cmd("SET loadcell_depth 0.5")));
    CHECK(lastOk(cmd("SET worktop_z_nozzle -7")));
    r = cmd("NOZZLE TOUCH", 60000);
    CHECK(!lastOk(r));
    CHECK(r.back().find("no contact") != std::string::npos);
    CHECK(lastOk(cmd("LOADCELL")));
    CHECK(lastOk(cmd("SET loadcell_depth 4")));
    CHECK(lastOk(cmd("NOZZLE CHANGE 0", 60000)));
    CHECK(lastOk(cmd("SET loadcell 0")));
    CHECK(lastOk(cmd("SET nozzle_count 0")));
}

// Run a job to its end (the pap-core main loop, in short); returns the last "!job" line
static std::string runJobFile(const std::string &path, bool &failed)
{
    auto ch = std::make_shared<Channel>("job2");
    ports.add(ch);
    ch->pushLine("RUN " + path);
    bool done = false;
    failed = false;
    std::string lastJob;
    const uint32_t t0 = millis();
    while (!done && millis() - t0 < 180000)
    {
        service();
        feederScan.update();
        runner.update();
        std::string l;
        while (ch->popLine(l, 0))
        {
            if (l.compare(0, 8, "!message") == 0)
                ch->pushLine("CONTINUE");
            if (l.compare(0, 4, "!job") == 0)
            {
                lastJob = l;
                const std::string st = Record::parse(l).str("state");
                if (st == "done" || st == "failed" || st == "stopped")
                    done = true, failed = st != "done";
            }
            if (l.compare(0, 5, "error") == 0)
            {
                std::cerr << "  job: " << l << std::endl;
                failed = done = true;
            }
        }
        if (runner.state() == RUN_MESSAGE)
            runner.cont();
    }
    ch->close();
    if (!done)
        failed = true;
    return lastJob;
}

static void testNozzles()
{
    CHECK(lastOk(cmd("SET nozzle_count 3")));
    float x, y;
    {
        // a settings file from before 26 Nov 2026: slot 1 and the last slot -> one Y, an X for each slot
        File f;
        CHECK(storage.openWrite(f, "/settings.txt"));
        f.print("nozzle_count = 3\nnozzle_first_x = 10\nnozzle_first_y = 200\nnozzle_last_x = 30\nnozzle_last_y = 210\n");
        f.close();
        settings.setDefaults();
        CHECK(settings.load());
        CHECK(nozzles.slotXY(2, x, y));
        CHECK_NEAR(x, 20, 1e-4);
        CHECK_NEAR(y, 205, 1e-4);
        CHECK_NEAR(settings.nozzleX[2], 30, 1e-4);
        CHECK(settings.save());
        settings.setDefaults();
        CHECK(settings.load());
        CHECK_NEAR(settings.nozzleX[0], 10, 1e-4);
        CHECK_NEAR(settings.nozzleY, 205, 1e-4);
    }
    {
        // a settings file from before 28 Nov 2026: the reach (travel from level) becomes the absolute worktop Z
        const GeneralSettings keep = settings;
        File f;
        CHECK(storage.openWrite(f, "/settings.txt"));
        f.print("head1_reach = 49.6\nhead2_reach = 25.7\n");
        f.close();
        settings.setDefaults();
        CHECK(settings.load());
        CHECK_NEAR(settings.worktopZ[0], 49.6, 1e-4);
        CHECK_NEAR(settings.worktopZ[1], -25.7, 1e-4);
        CHECK_NEAR(settings.reach(1), 25.7, 1e-4);
        settings.setDefaults(); // written back in the new form at once
        CHECK(settings.load());
        CHECK_NEAR(settings.worktopZ[1], -25.7, 1e-4);
        settings = keep;
        CHECK(settings.save());
    }
    CHECK(lastOk(cmd("SET nozzle_x_2 22.5")));
    CHECK(nozzles.slotXY(2, x, y));
    CHECK_NEAR(x, 22.5, 1e-4);
    CHECK(lastOk(cmd("SET nozzle_x_2 20")));
    CHECK(!nozzles.slotXY(4, x, y));
    // slot without a position: a change to it is refused before anything moves
    CHECK(lastOk(cmd("SET nozzle_count 4")));
    {
        std::string err;
        CHECK(!nozzles.positionsSet(4, err));
        CHECK(err.find("slot 4") != std::string::npos);
        CHECK(nozzles.positionsSet(3, err));
        const int on = nozzles.mounted();
        CHECK(!nozzles.putInto(4, err)); // nothing swapped, nothing moved
        CHECK(nozzles.mounted() == on);
    }
    CHECK(lastOk(cmd("SET nozzle_count 3")));

    CHECK(lastOk(cmd("NOZZLE 1 name=CN040")));
    CHECK(lastOk(cmd("NOZZLE 2 name=CN100 dx=0.1")));
    CHECK(!lastOk(cmd("NOZZLE 2 name=\"two words\"")));
    CHECK(nozzles.find("cn100") == 2);
    CHECK(nozzles.find("3") == 3);
    CHECK(nozzles.find("nope") == 0);

    auto r = cmd("NOZZLES");
    CHECK(lastOk(r));
    int slots = 0;
    for (auto &l : r)
        if (l.compare(0, 7, "nozzle ") == 0)
        {
            slots++;
            const Record rec = Record::parse(l);
            CHECK(rec.integer("present") == 1); // all in the rack
            CHECK(rec.integer("mounted") == 0);
        }
    CHECK(slots == 3);

    // Plan: nothing on the head -> only the pick-up part (expect present, down, wait, up, mounted, expect empty)
    CHECK(lastOk(cmd("SET nozzle_calibrate 0")));
    auto plan = nozzles.plan(1);
    int moves = 0, expects = 0;
    for (auto &s : plan)
        moves += s.kind == NozzleStep::MOVE, expects += s.kind == NozzleStep::EXPECT;
    CHECK(moves == 5); // over, push on, park, up, up again after homing Z
    CHECK(expects == 2);
    // Z homed once after the push, at the slot, before anything else
    int homes = 0;
    for (auto &s : plan)
        homes += s.kind == NozzleStep::HOMEZ;
    CHECK(homes == 1);
    // Z current raised before the push, normal again at the end
    std::vector<uint32_t> cur;
    for (auto &s : plan)
        if (s.kind == NozzleStep::CURRENT)
            cur.push_back(s.ms);
    CHECK(cur == (std::vector<uint32_t>{1300, 0}));
    // normal current, but still full steps / SpreadCycle: 1 = only the mode
    CHECK(lastOk(cmd("SET nozzle_cur 0")));
    cur.clear();
    for (auto &s : nozzles.plan(1))
        if (s.kind == NozzleStep::CURRENT)
            cur.push_back(s.ms);
    CHECK(cur == (std::vector<uint32_t>{1, 0}));
    for (const char *c : {"SET nozzle_fullstep 0", "SET nozzle_spread 0"})
        CHECK(lastOk(cmd(c)));
    for (auto &s : nozzles.plan(1))
        CHECK(s.kind != NozzleStep::CURRENT);
    for (const char *c : {"SET nozzle_cur 1300", "SET nozzle_fullstep 1", "SET nozzle_spread 1"})
        CHECK(lastOk(cmd(c)));
    // Lowest Z: refused on the wrong side, saved as the Z itself, OFF
    CHECK(lastOk(cmd("MOVE z=-4 speed=50", 20000)));
    CHECK(!lastOk(cmd("CAL ZMIN PASTE", 20000)));
    CHECK(lastOk(cmd("CAL ZMIN PICK", 20000)));
    CHECK_NEAR(settings.minZ[1], -4, 0.01);
    CHECK(lastOk(cmd("CAL ZMIN PICK OFF")));
    CHECK_NEAR(settings.minZ[1], -50, 0.01);
    CHECK(lastOk(cmd("MOVE z=3 speed=50", 20000)));
    CHECK(!lastOk(cmd("CAL ZMIN PLACE", 20000)));
    CHECK(lastOk(cmd("CAL ZMIN PASTE", 20000)));
    CHECK_NEAR(settings.minZ[2], 3, 0.01);
    CHECK(lastOk(cmd("CAL ZMIN PASTE OFF")));
    // Heights taken over from where the head stands
    {
        auto zTo = [](const char *z) {
            CHECK(lastOk(cmd(std::string("MOVE z=") + z + " speed=50", 20000)));
            cmd("WAIT", 20000);
        };
        auto near = [](const char *k, float v) { CHECK_NEAR(atof(Record::parse(cmd(std::string("GET ") + k)[0]).str("value").c_str()), v, 0.02); };
        CHECK(lastOk(cmd("SET worktop_z_nozzle -10")));
        CHECK(lastOk(cmd("SET place_min_z -7")));
        CHECK(lastOk(cmd("SET pick_min_z -50")));
        const float dz = nozzles.offsetZ();
        zTo("-12");
        CHECK(!lastOk(cmd("CAL Z PASTE", 20000)));
        CHECK(lastOk(cmd("CAL Z NOZZLE", 20000)));
        near("worktop_z_nozzle", -12); // absolute, as taught
        near("place_min_z", -7);   // absolute: teaching the worktop doesn't move it
        near("pick_min_z", -50);   // no limit stays no limit
        CHECK(lastOk(cmd("CAL Z RACK", 20000)));
        near("nozzle_z_pick", -12);
        zTo("-9");
        CHECK(lastOk(cmd("CAL Z PICK", 20000)));
        near("pick_z", -9); // absolute
        CHECK(lastOk(cmd("CAL Z TEST", 20000)));
        near("test_place_z", -9);
        CHECK(lastOk(cmd("CAL Z PARK", 20000)));
        near("nozzle_z_drop", -9);
        CHECK(lastOk(cmd("CAL Z SAFE", 20000)));
        near("nozzle_z_safe", -9);
        CHECK(lastOk(cmd("SET nozzle_z_safe 0")));
        CHECK(lastOk(cmd("CAL Z CAMERA", 20000)));
        near("cam_bottom_z", -9);
        CHECK(lastOk(cmd("SET pick_min_z -8")));
        CHECK(!lastOk(cmd("CAL Z PICK", 20000))); // below the lowest pick Z
        near("pick_z", -9);
        CHECK(lastOk(cmd("SET pick_min_z -50")));
        CHECK(lastOk(cmd("SET place_min_z -50")));
        zTo("8");
        CHECK(!lastOk(cmd("CAL Z NOZZLE", 20000)));
        CHECK(lastOk(cmd("CAL Z PASTE", 20000)));
        near("worktop_z_paste", 8);
        CHECK(!lastOk(cmd("CAL Z WHAT")));
        // X / Y positions: taken from the motor board after it stopped, saved
        CHECK(lastOk(cmd("MOVE x=33.5 y=44.25 speed=200", 20000)));
        auto xy = cmd("CAL XY test_place", 20000);
        CHECK(lastOk(xy));
        CHECK_NEAR(settings.testPlace[0], 33.5, 0.01);
        CHECK_NEAR(settings.testPlace[1], 44.25, 0.01);
        CHECK_NEAR(Record::parse(xy[0]).num("x"), 33.5, 0.01);
        CHECK(!lastOk(cmd("CAL XY nothing")));
        CHECK(lastOk(cmd("SET test_place_x -1")));
        CHECK(lastOk(cmd("SET test_place_y -1")));
        zTo("0");
        for (const char *d : {"worktop_z_paste 10", "worktop_z_nozzle -10", "pick_z -8", "test_place_z 0", "nozzle_z_pick -8", "nozzle_z_drop -8", "cam_bottom_z 0"})
            CHECK(lastOk(cmd(std::string("SET ") + d)));
    }
    CHECK(lastOk(cmd("MOVE z=0 speed=50", 20000)));
    // With calibration: 3 more moves (over the bottom camera, down, up) and the measuring step
    CHECK(lastOk(cmd("SET nozzle_calibrate 1")));
    plan = nozzles.plan(1);
    moves = 0;
    int cals = 0;
    for (auto &s : plan)
        moves += s.kind == NozzleStep::MOVE, cals += s.kind == NozzleStep::CALIBRATE;
    CHECK(moves == 8); // 5 + down to the camera height (here = travel height), over the camera, up
    CHECK(cals == 1);

    CHECK(lastOk(cmd("NOZZLE CHANGE CN040", 60000)));
    CHECK(nozzles.mounted() == 1);
    // The simulated bottom camera shows its "tip" 12 / -8 px off centre: 0.24 / -0.16 mm at 0.02 mm/px
    CHECK_NEAR(nozzles.slot(1).dx, 0.24, 0.03);
    CHECK_NEAR(nozzles.slot(1).dy, -0.16, 0.03);
    CHECK(lastOk(cmd("NOZZLE CHANGE 2", 60000)));
    CHECK(nozzles.mounted() == 2);
    unsigned mask = 0;
    CHECK(nozzles.readPresent(mask));
    CHECK(mask & 1u);         // nozzle 1 is back in its slot
    CHECK(!(mask & 2u));      // nozzle 2 is on the head
    CHECK(!lastOk(cmd("NOZZLE CHANGE nope")));

    // Sensors disagree: the head "has" nozzle 3, but slot 3 still shows one -> refused before moving
    CHECK(lastOk(cmd("NOZZLE MOUNTED 3")));
    r = cmd("NOZZLE CHANGE 1", 60000);
    CHECK(!lastOk(r));
    CHECK(r.back().find("slot 3") != std::string::npos);
    CHECK(lastOk(cmd("NOZZLE MOUNTED 2"))); // back to what is really on the head

    // A job: [job] nozzle = CN040 -> changes from 2 to 1 before the first pick; a bad name is a problem
    std::string job;
    FILE *f = fopen(sdfs_path("/jobs/board.pap").c_str(), "rb");
    CHECK(f != nullptr);
    if (!f)
        return;
    char b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0)
        job.append(b, n);
    fclose(f);
    const size_t at = job.find("[job]\n");
    CHECK(at != std::string::npos);
    if (at == std::string::npos)
        return;
    writeFile("/jobs/noz.pap", job.substr(0, at + 6) + "nozzle = CN040\n" + job.substr(at + 6));
    writeFile("/jobs/noz-bad.pap", job.substr(0, at + 6) + "nozzle = CN999\n" + job.substr(at + 6));
    r = cmd("CHECK /jobs/noz-bad.pap");
    bool problem = false;
    for (auto &l : r)
        problem |= l.compare(0, 7, "problem") == 0 && l.find("nozzle") != std::string::npos;
    CHECK(problem);
    CHECK(lastOk(cmd("CHECK /jobs/noz.pap")));
    bool failed = true;
    const std::string last = runJobFile("/jobs/noz.pap", failed);
    if (failed)
        std::cerr << "  nozzle job: " << last << std::endl;
    CHECK(!failed);
    CHECK(Record::parse(last).integer("done") == 6);
    CHECK(nozzles.mounted() == 1);
    CHECK(lastOk(cmd("SET nozzle_count 0")));
}

int main()
{
    char tmpl[] = "/tmp/pap-test-XXXXXX";
    g_data = mkdtemp(tmpl);
    sdfs_set_root(g_data);
    CHECK(storage.ready());
    setenv("PAP_SIM_FEEDERS", "40,110,180,250", 1);
    setenv("PAP_SIM_SPEED", "25", 1); // simulated moves 25 x faster
    octo.start("sim");
    sensors.start("/nonexistent", true);
    cams.setSimulation(true);
    const uint32_t t0 = millis();
    while (!octo.connected() && millis() - t0 < 3000)
        service();
    CHECK(octo.connected());

    struct T
    {
        const char *name;
        void (*fn)();
    } tests[] = {
        {"settings", testSettings}, {"settings catalog", testSettingsCatalog},       {"joystick axis", testJoystickAxis},   {"detect part", testDetectPart},
        {"detect features", testDetectFeatures}, {"board corners", testBoardDetect}, {"calibration maths", testCalibrationMaths}, {"lens distortion fit", testLensFit}, {"checkerboard calibration", testGridCal}, {"crash guard (soft limits)", testCrashGuard},
        {"nozzle sensor order", testNozzleLearn}, {"pap check", testPapCheck},      {"job run (simulated machine)", testJobRun}, {"feeder teeth", testFeederTeeth}, {"nozzle changer", testNozzles}, {"feeder QR codes", testFeederQr}, {"feeder scan, asking", testFeederAsk}, {"feeder types, pockets from the dot", testFeederTypes}, {"camera lights", testLights}, {"test actions", testActions}, {"keep-out zones", testKeepout}, {"head offsets at the end of Y", testHeadsAtEdge}, {"Octopus SD card", testOctoSd}, {"load cell touch-off", testLoadcell}, {"pump connected or not", testPumpUsed}, {"find the board (LOCATE_BOARD)", testBoardLocate},
    };
    for (auto &t : tests)
    {
        const int before = g_failed;
        t.fn();
        std::cout << (g_failed == before ? "PASS " : "FAIL ") << t.name << std::endl;
    }
    std::cout << g_checks << " checks, " << g_failed << " failed" << std::endl;
    cams.closeAll();
    sensors.stop();
    octo.stop();
    std::string rm = "rm -rf " + g_data;
    if (system(rm.c_str()) != 0)
        std::cerr << "could not remove " << g_data << std::endl;
    return g_failed ? 1 : 0;
}
