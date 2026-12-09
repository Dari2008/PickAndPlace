// TEST - single machine actions outside a job (display: Testing > Actions, website: Calibrate > Tests)
//
//   TEST TOUCH [PASTE] [speed=1]     load cell touch-off from level, at most `speed` mm/s (stores like NOZZLE TOUCH;
//                                    PASTE: the paste tip, worktop_z_paste)
//   TEST CHECK [cam=1] [touch=1]     nozzle on the head: slot sensor, tip in the bottom camera, load cell
//   TEST CHANGE <n> [cam=1] [touch=1]   pick up slot n (puts the current one back first), then CHECK
//   TEST PUT <n>                     put the nozzle on the head into the empty slot n (its name / offsets go with it)
//   TEST PICK <feeder>               pump on, next pocket of the feeder, vacuum check
//   TEST ORIENT [turn=1] [angle=]    part on the nozzle: Z to the camera height, then over the bottom camera; offset +
//                                    angle; straighten it (only the small error, -45..45), then turn by `angle` (deg;
//                                    default: the picked feeder's pin1 turn, so pin 1 points to the front; 0 for your own part),
//                                    look again (fine turn): the offset at that angle is what PLACE uses
//   TEST PLACE                       place it at test_place_x / _y / _z, offset corrected, at the ORIENT angle
//   TEST PART <feeder|0>             PICK (0 = the part is on the nozzle already), ORIENT, PLACE
//
// Every step stops at HALT. Z always goes to level (or nozzle_z_safe, if above) before X / Y move.
#include "commands.h"
#include <motion.h>

#include "../../octo/octopus.h"
#include "../../vision/camera.h"
#include "../../vision/vision.h"
#include "../job/runner.h"
#include "../mosfets.h"
#include "../nozzles.h"
#include "../settings/feeder_store.h"
#include "../settings/general_settings.h"

#include <cmath>
#include <string>

namespace
{
    const float Z_SPEED = 100.0f;      // mm/s (speed_z on the board limits it)
    const float TOUCH_SPEED = 20.0f;   // mm/s, at most (loadcell_speed / _slow decide)
    const uint32_t PUMP_SPIN_MS = 500; // before the first pick

    // Part hanging on the nozzle as ORIENT left it: offset at this nozzle angle
    struct Held
    {
        bool valid = false;
        float dx = 0, dy = 0, rot = 0;
    } held;
    float pickedTurn = 0; // pin1 turn of the feeder TEST PICK took the part from (0: own part)

    struct Run
    {
        std::string err;
        const uint32_t halts = commands::haltCount();

        bool stopped()
        {
            if (commands::haltCount() == halts)
                return false;
            err = "stopped";
            return true;
        }
        bool fail(const std::string &why)
        {
            if (!stopped())
                err = why;
            return false;
        }
        bool step(const char *line)
        {
            if (stopped())
                return false;
            OctoReply r = octo.call(line, 60000);
            if (r.ok)
                r = octo.call("WAIT", 300000);
            if (!r.ok)
                return fail(r.error.empty() ? "motion board offline" : r.error);
            return !stopped();
        }
        bool z(float to)
        {
            char c[64];
            snprintf(c, sizeof(c), "MOVE z=%.3f speed=%.2f", (double)to, (double)Z_SPEED);
            return step(c);
        }
        bool level() // up to the travel height (or a little above it: high rack)
        {
            // Still over the bottom camera at its Z (also after an earlier TEST ORIENT): back to the way in at
            // that Z first, then up (the paste tip would hit the frame)
            const OctoStatus s = octo.status();
            const float *cb = settings.camBottomPos;
            if (settings.camEntrySet() && hypotf(s.pos[OX] - cb[0], s.pos[OY] - cb[1]) < 20.0f && fabsf(s.pos[OZ] - cb[2]) < 0.05f)
            {
                char c[80];
                snprintf(c, sizeof(c), "MOVE x=%.3f y=%.3f", (double)settings.camBottomEntry[0], (double)settings.camBottomEntry[1]);
                if (!step(c))
                    return false;
            }
            return z(nozzles.travelZ());
        }
        // To the bottom camera: down to its Z at the way in (or where the head stands), then sideways over it
        bool camIn()
        {
            const float *c = settings.camBottomPos;
            if (!rotate(0) || (settings.camEntrySet() && !xy(settings.camBottomEntry[0], settings.camBottomEntry[1])) || !z(c[2]))
                return false;
            char mv[80];
            snprintf(mv, sizeof(mv), "MOVE x=%.3f y=%.3f", (double)c[0], (double)c[1]);
            return step(mv);
        }
        bool xy(float x, float y) // at level
        {
            char c[80];
            snprintf(c, sizeof(c), "MOVE x=%.3f y=%.3f", (double)x, (double)y);
            return level() && step(c);
        }
        bool rotate(float deg)
        {
            char c[48];
            snprintf(c, sizeof(c), "ROTATE %.3f", (double)deg);
            Cameras::setSimNozzleAngle(deg); // simulation only
            return step(c);
        }
        bool wait(uint32_t ms)
        {
            const uint32_t t0 = millis();
            while (millis() - t0 < ms)
            {
                if (stopped())
                    return false;
                delay(10);
            }
            return !stopped();
        }
    };

    // After every action: the runner must read the position again
    struct Targets
    {
        ~Targets() { motion.invalidateTargets(); }
    };


    int partSeen() // by the vacuum: 1 / 0, -1 = no sensor
    {
        return vision::vacuumAvailable() && !std::isnan(vision::vacuumHpa()) ? (int)vision::partOnNozzle() : -1;
    }

    bool touch(Print &p, Run &run, float speed, bool paste)
    {
        if (paste)
        {
            float reach = 0, z = 0;
            std::string err;
            if (!nozzles.touchOffPaste(err, &reach, &z, speed))
                return run.fail(err);
            out::rec(p, PSTR("touch"));
            out::str(p, PSTR("tip"), "paste");
            out::flt(p, PSTR("z"), z, 3);
            out::flt(p, PSTR("reach"), reach, 3);
            p.println();
            return true;
        }
        const int n = nozzles.count() ? nozzles.mounted() : 0;
        float reach = 0, z = 0;
        std::string err;
        if (!nozzles.touchOff(n, err, &reach, &z, speed))
            return run.fail(err);
        out::rec(p, PSTR("touch"));
        out::num(p, PSTR("slot"), n);
        out::flt(p, PSTR("z"), z, 3);
        out::flt(p, PSTR("reach"), reach, 3);
        out::flt(p, PSTR("dz"), n ? nozzles.slot(n).dz : 0.0f, 3);
        p.println();
        return true;
    }

    // picked = nothing speaks against a nozzle sitting properly on the head. False only when stopped.
    bool check(Print &p, Run &run, bool cam, bool touchIt)
    {
        const int n = nozzles.mounted();
        bool picked = true;
        std::string why;
        auto bad = [&](const std::string &w) {
            picked = false;
            why += (why.empty() ? "" : "; ") + w;
        };
        if (nozzles.count() && !n)
            bad("no nozzle known on the head");
        int slotEmpty = -1;
        if (n)
        {
            bool there = false;
            if (nozzles.slotShows(n, false, there))
            {
                slotEmpty = !there;
                if (there)
                    bad("its slot still shows a nozzle");
            }
        }
        float dx = 0, dy = 0;
        int seen = -1;
        if (cam)
        {
            std::string err;
            // camera height first, then over the camera (the paste tip would hit the frame)
            if (!run.camIn())
                return false;
            if (n)
            {
                seen = nozzles.calibrate(n, err);
                dx = nozzles.slot(n).dx, dy = nozzles.slot(n).dy;
            }
            else
            {
                mosfets.bottomLight(false);
                delay(settings.camSettleMs);
                seen = vision::measureNozzle(dx, dy, err);
                mosfets.setLight(false, 0);
            }
            if (run.stopped())
                return false;
            if (!seen)
                bad(err);
            if (!run.level())
                return false;
        }
        int touched = -1;
        float dz = n ? nozzles.slot(n).dz : 0;
        if (touchIt)
        {
            std::string err;
            float reach = 0;
            // Without a rack, TOUCH sets worktop_z_nozzle: wanted there too. With a rack and nothing known on the
            // head it would store the wrong thing: left out.
            if (nozzles.count() && !n)
                touched = -1;
            else
            {
                touched = nozzles.touchOff(n, err, &reach, nullptr, TOUCH_SPEED);
                if (run.stopped())
                    return false;
                if (!touched)
                    bad(err);
                else
                    dz = n ? nozzles.slot(n).dz : 0;
            }
        }
        out::rec(p, PSTR("check"));
        out::num(p, PSTR("slot"), n);
        out::num(p, PSTR("picked"), picked);
        out::num(p, PSTR("slot_empty"), slotEmpty);
        out::num(p, PSTR("seen"), seen);
        out::flt(p, PSTR("dx"), dx, 3);
        out::flt(p, PSTR("dy"), dy, 3);
        out::num(p, PSTR("touched"), touched);
        out::flt(p, PSTR("dz"), dz, 3);
        out::str(p, PSTR("error"), why.c_str());
        p.println();
        return true;
    }

    // NOZZLE CHANGE without its own calibration (CHECK does that, slowly)
    bool change(Run &run, int n)
    {
        const uint8_t cal = settings.nozzleCalibrate, off = settings.nozzleTouchoff;
        settings.nozzleCalibrate = settings.nozzleTouchoff = 0;
        std::string err;
        const bool ok = nozzles.change(n, err);
        settings.nozzleCalibrate = cal, settings.nozzleTouchoff = off;
        return ok ? !run.stopped() : run.fail(err);
    }

    bool pick(Print &p, Run &run, int num)
    {
        Feeder f;
        if (num < 1 || num > 255 || !feeders.load((uint8_t)num, f))
            return run.fail("no such feeder");
        if (!f.pocketCount)
            return run.fail("feeder has no pockets");
        held.valid = false;
        pickedTurn = FeederStore::pin1Turn(f);
        const uint8_t pocket = f.next >= 1 && f.next <= f.pocketCount ? f.next : 1;
        const bool last = pocket >= f.pocketCount;
        float x = f.pockets[pocket - 1].x, y = f.pockets[pocket - 1].y;
        std::string note;
        if (settings.visionPockets && vision::available(vision::TOP))
        {
            float dx = 0, dy = 0;
            std::string err;
            if (!run.xy(x - settings.camTopOffset[0], y - settings.camTopOffset[1]))
                return false;
            mosfets.setLight(true, settings.lightTop / 100.0f);
            const bool waited = run.wait(settings.camSettleMs);
            const bool found = waited && vision::findPocket(dx, dy, err);
            mosfets.topLightIdle();
            if (!waited)
                return false;
            if (found)
                x += dx, y += dy;
            else
                note = err;
        }
        mosfets.enablePump(mval("pump_power", 100) / 100.0f);
        if (!run.rotate(0) || !run.xy(x - nozzles.offsetX(), y - nozzles.offsetY()) || !run.wait(PUMP_SPIN_MS) ||
            !run.z(settings.limitZ(settings.pickZ, 1)))
            return false;
        mosfets.openValve();
        f.next = last ? 1 : pocket + 1;
        feeders.save(f);
        if (!run.wait(settings.pickMs) || !run.level() || !run.wait(settings.vacWaitMs))
            return false;
        const int part = partSeen();
        // Pockets used up: the next ones come forward, as in a job
        if (last)
        {
            if (octo.status().e1Homed)
            {
                motion.moveE1To(f.feederPos, mval("e1_speed", 30));
                motion.rotate(FeederStore::moveDeg(f), mval("e0_speed", 180));
                if (!run.step("WAIT"))
                    return false;
            }
            else
                note += (note.empty() ? "" : "; ") + std::string("feeder not advanced: home the gantry");
        }
        out::rec(p, PSTR("pick"));
        out::num(p, PSTR("feeder"), num);
        out::num(p, PSTR("pocket"), pocket);
        out::num(p, PSTR("part"), part);
        out::flt(p, PSTR("drop"), vision::vacuumAvailable() ? vision::vacuumDropHpa() : 0.0f, 1);
        out::str(p, PSTR("note"), note.c_str());
        p.println();
        return true;
    }

    // Part angle difference folded to -45 ... 45 deg (a rectangle looks the same every 90 deg)
    float fold90(float a)
    {
        a = fmodf(a, 90.0f);
        if (a > 45.0f)
            a -= 90.0f;
        if (a <= -45.0f)
            a += 90.0f;
        return a;
    }

    bool orient(Print &p, Run &run, bool turn, float target)
    {
        held.valid = false;
        if (!vision::available(vision::BOTTOM))
            return run.fail("bottom camera not available");
        // Z to the camera height first, then over the camera; up again only from the way in (Run::level)
        if (!run.camIn())
            return false;
        struct Light
        {
            Light() { mosfets.bottomLight(true); }
            ~Light() { mosfets.setLight(false, 0); }
        } light;
        vision::PartResult a, b;
        if (!run.wait(settings.camSettleMs))
            return false;
        if (!vision::measurePart(a))
        {
            run.level();
            return run.fail("part not found: " + a.error);
        }
        b = a;
        float rot = 0;
        const bool tooFar = fabsf(a.angle) > settings.visionMaxAngle || hypotf(a.dx, a.dy) > settings.visionMaxOffset;
        int passes = 0;
        float rest = 0, gain = 1;
        if (turn)
        {
            // Turn the part to the target angle and look again, until it sits straight (within 0.2 deg). How much
            // the picture angle moves per nozzle degree is learnt from the turns themselves (+1, or -1 with
            // cam_bottom_rot_sign the wrong way round), so it doesn't run off to a crooked angle.
            float prevRot = 0, prevRest = fold90(a.angle - target);
            rot = target - a.angle;
            bool straight = false;
            for (passes = 1; passes <= 8; passes++)
            {
                if (!run.rotate(rot) || !run.wait(settings.camSettleMs))
                    return false;
                if (!vision::measurePart(b))
                {
                    run.level();
                    return run.fail("part not found after turning: " + b.error);
                }
                rest = fold90(b.angle - target);
                if (fabsf(rest) < 0.2f)
                {
                    straight = true;
                    break;
                }
                const float dr = fold90(rot - prevRot);
                if (fabsf(dr) > 0.05f)
                {
                    const float g = (rest - prevRest) / dr;
                    if (fabsf(g) > 0.3f && fabsf(g) < 2.0f)
                        gain = g;
                }
                prevRot = rot, prevRest = rest;
                rot -= rest / gain;
            }
            if (!straight)
            {
                run.level();
                char t[120];
                snprintf(t, sizeof(t), "part not straight after %d turns: %.1f deg left (check the bottom camera calibration)", passes - 1,
                         (double)rest);
                return run.fail(t);
            }
        }
        if (!run.level())
            return false;
        held.valid = true;
        held.dx = b.dx, held.dy = b.dy, held.rot = rot;
        out::rec(p, PSTR("orient"));
        out::flt(p, PSTR("dx"), a.dx, 3);
        out::flt(p, PSTR("dy"), a.dy, 3);
        out::flt(p, PSTR("angle"), a.angle, 2);
        out::flt(p, PSTR("w"), a.widthMm, 2);
        out::flt(p, PSTR("h"), a.heightMm, 2);
        out::flt(p, PSTR("rot"), rot, 2);
        out::flt(p, PSTR("dx2"), b.dx, 3);
        out::flt(p, PSTR("dy2"), b.dy, 3);
        out::flt(p, PSTR("angle2"), b.angle, 2); // after turning
        out::flt(p, PSTR("target"), turn ? target : 0, 2);
        out::flt(p, PSTR("rest"), rest, 2);     // left from the target after the last look
        out::num(p, PSTR("turns"), passes);
        out::num(p, PSTR("rot_sign_wrong"), gain < 0); // the picture turns the other way: cam_bottom_rot_sign
        out::num(p, PSTR("too_far"), tooFar);    // a job would skip this part
        p.println();
        return true;
    }

    bool place(Print &p, Run &run)
    {
        const float *t = settings.testPlace;
        if (t[0] < 0 || t[1] < 0)
            return run.fail("test place position not set (Calibration > Positions)");
        const float rotNow = octo.status().pos[OROT];
        const bool known = held.valid && fabsf(rotNow - held.rot) < 0.5f;
        const float cx = known ? held.dx : nozzles.offsetX(), cy = known ? held.dy : nozzles.offsetY();
        const float z = settings.limitZ(settings.testPlaceZ, 0); // absolute, as taught
        if (!run.xy(t[0] - cx, t[1] - cy) || !run.z(z))
            return false;
        mosfets.closeValve();
        held.valid = false;
        if (!run.wait(settings.placeMs) || !run.level() || !run.rotate(0))
            return false;
        const int part = partSeen(); // still on the nozzle?
        mosfets.disablePump();
        out::rec(p, PSTR("place"));
        out::flt(p, PSTR("x"), t[0] - cx, 3);
        out::flt(p, PSTR("y"), t[1] - cy, 3);
        out::flt(p, PSTR("z"), z, 3);
        out::num(p, PSTR("corrected"), known);
        out::num(p, PSTR("part"), part);
        p.println();
        return true;
    }
}

void cmdTest(Port &port, Args &args)
{
    Print &p = port.io;
    if (commands::refuseIfBusy(port))
        return;
    const OctoStatus s = octo.status();
    if (!s.valid || !octo.connected())
    {
        out::error(p, PSTR("motion board offline"));
        return;
    }
    if (!s.homed || !motion.isHomed())
    {
        out::error(p, PSTR("home first"));
        return;
    }
    Targets targets;
    Run run;
    bool bad = false;
    float cam = 1, touchIt = 1, turn = 1, speed = TOUCH_SPEED, num = -1, angle = NAN;
    args.kv(PSTR("cam"), cam, bad);
    args.kv(PSTR("touch"), touchIt, bad);
    args.kv(PSTR("turn"), turn, bad);
    args.kv(PSTR("speed"), speed, bad);
    args.kv(PSTR("angle"), angle, bad);
    const bool hasNum = args.count() >= 3 && Args::number(args[2], num);
    bool ok = false;
    if (bad || speed <= 0)
        run.err = "bad number";
    else if (args.is(1, PSTR("TOUCH")))
        ok = touch(p, run, speed, args.is(2, PSTR("PASTE")));
    else if (args.is(1, PSTR("CHECK")))
        ok = check(p, run, cam != 0, touchIt != 0);
    else if (args.is(1, PSTR("CHANGE")) && hasNum)
    {
        if (num < 1 || num > nozzles.count())
            run.err = "no such nozzle slot";
        else
            ok = change(run, (int)num) && check(p, run, cam != 0, touchIt != 0);
    }
    else if (args.is(1, PSTR("PUT")) && hasNum)
    {
        ok = nozzles.putInto((int)num, run.err);
        if (ok)
        {
            out::rec(p, PSTR("put"));
            out::num(p, PSTR("slot"), (int)num);
            p.println();
        }
    }
    else if (args.is(1, PSTR("PICK")) && hasNum)
        ok = pick(p, run, (int)num);
    else if (args.is(1, PSTR("ORIENT")))
        ok = orient(p, run, turn != 0, std::isnan(angle) ? pickedTurn : angle);
    else if (args.is(1, PSTR("PLACE")))
        ok = place(p, run);
    else if (args.is(1, PSTR("PART")) && hasNum)
    {
        if (settings.testPlace[0] < 0 || settings.testPlace[1] < 0)
            run.err = "test place position not set (Calibration > Positions)"; // before anything is picked
        else
        {
            if (num < 1)
                pickedTurn = 0; // own part: as you hold it
            ok = num < 1 || pick(p, run, (int)num);
            if (ok && num >= 1 && partSeen() == 0)
                ok = run.fail("no part on the nozzle (vacuum)");
            ok = ok && orient(p, run, turn != 0, std::isnan(angle) ? pickedTurn : angle) && place(p, run);
        }
    }
    else
        run.err = "usage: TEST TOUCH|CHECK|CHANGE <n>|PUT <n>|PICK <feeder>|ORIENT|PLACE|PART <feeder|0>";
    if (!ok)
    {
        out::error(p, run.err.empty() ? "failed" : run.err.c_str());
        return;
    }
    out::ok(p);
}
