#include "feeder_scan.h"
#include <motion.h>
#include "settings/general_settings.h"
#include "protocol/out.h"
#include "protocol/ports.h"
#include "settings/feeder_store.h"
#include "../octo/octopus.h"
#include "../vision/camera.h"
#include "../vision/vision.h"

#include <cmath>
#include <cstdlib>

FeederScan feederScan;

static const float NO_TAG_MATCH_MM = 5.0f; // untagged feeder counts as "same" within this
static const uint16_t PROGRESS_MS = 500;   // "!scan state=searching e1=..." interval
static const float ASK_NEAR_MM = 15.0f;    // ask mode: suggest the feeder taught within this
static const uint16_t ASK_REPEAT_MS = 2000; // ask mode: "!scan state=asking" again (a display that reconnected)

// The scan runs away from the gantry's home end: e1_home_dir -1 = home at 0 (scan towards travel_e1),
// +1 = home at travel_e1 (scan towards 0)
static float scanDir() { return mval("e1_home_dir", -1) >= 0 ? -1.0f : 1.0f; }
static float farEnd() { return scanDir() > 0 ? mval("travel_e1", 500) : 0.0f; }
static bool atFarEnd(float e1) { return scanDir() > 0 ? e1 >= farEnd() - 1.0f : e1 <= 1.0f; }

void FeederScan::event(PGM_P state)
{
    Print &p = ports.all;
    p.print(F("!scan"));
    out::strP(p, PSTR("state"), state);
#if HAS_E1
    out::flt(p, PSTR("e1"), motion.getPosition(E1_AXIS), 1);
#endif
    out::num(p, PSTR("count"), count_);
    p.println();
    lastEvent_ = millis();
}

PGM_P FeederScan::start(bool ask)
{
#if !HAS_E1
    return PSTR("this board has no E1");
#else
    if (!feeders.scan())
        return PSTR("no SD card");
    nfcOk_ = false; // feeders are identified by their QR code (top camera), not by NFC
    state_ = HOMING;
    stop_ = false;
    ask_ = ask;
    answered_ = false;
    confirmAsked_ = continue_ = false;
    assigned_.clear();
    count_ = 0;
    homeTicket_ = octo.send("HOME E1"); // polled in update(): the main loop keeps answering
    event(PSTR("homing"));
    return nullptr;
#endif
}

void FeederScan::update()
{
#if HAS_E1
    switch (state_)
    {
    case IDLE:
        return;

    case HOMING:
    {
        OctoReply r;
        if (stop_)
        {
            octo.urgent("HALT"); // aborts HOME on the board; its answer comes first
            const uint32_t t0 = millis();
            while (!octo.poll(homeTicket_, r) && millis() - t0 < 3000)
                delay(5);
            homeTicket_ = 0;
            motion.syncTargets();
            finish(nullptr);
            return;
        }
        if (!octo.poll(homeTicket_, r))
        {
            if (millis() - lastEvent_ >= PROGRESS_MS)
                event(PSTR("homing"));
            break;
        }
        homeTicket_ = 0;
        delay(120); // a fresh !status
        motion.syncTargets();
        if (!r.ok)
        {
            finish(PSTR("gantry homing failed (DIAG6 / StallGuard)"));
            return;
        }
        search();
        break;
    }

    case SEARCHING:
    case FINE:
    {
        if (stop_)
        {
            motion.cancelFeederProbe();
            finish(nullptr);
            return;
        }
        const int8_t r = motion.pollFeederProbe();
        if (r == 0)
        {
            if (millis() - lastEvent_ >= PROGRESS_MS)
                event(state_ == FINE ? PSTR("precise") : PSTR("searching"));
            break;
        }
        const float at = motion.getTargetPosition(E1_AXIS); // from the PROBE answer: where E1 stopped
        if (state_ == SEARCHING)
        {
            if (r < 0)
            {
                finish(nullptr); // end of the rail
                return;
            }
            // back off, then find the switch again slowly
            fastHit_ = at;
            const float travel = mval("travel_e1", 500);
            float back = fastHit_ - scanDir() * settings.feederScanBack;
            back = back < 0 ? 0 : back > travel ? travel : back;
            motion.moveE1To(back, settings.feederScanFast);
            state_ = BACKING;
            event(PSTR("precise"));
            break;
        }
        hitPos_ = r > 0 ? at : fastHit_; // the slow pass missed it: the fast position
        arrived();
        break;
    }

    case BACKING:
    {
        if (stop_)
        {
            motion.stop();
            finish(nullptr);
            return;
        }
        if (motion.isBusy())
            break;
        const float travel = mval("travel_e1", 500);
        float to = fastHit_ + scanDir() * (settings.feederScanBack + 2.0f);
        to = to < 0 ? 0 : to > travel ? travel : to;
        motion.startFeederProbe(to, settings.feederScanSlow);
        state_ = FINE;
        break;
    }

    case READING:
        handleFeeder();
        if (state_ == IDLE)
            return; // failed
        startLeaving();
        break;

    case ASKING:
        if (stop_)
        {
            finish(nullptr);
            return;
        }
        if (!answered_)
        {
            if (millis() - lastEvent_ >= ASK_REPEAT_MS)
                askEvent();
            break;
        }
        handleAnswer();
        if (state_ == IDLE)
            return; // failed
        if (!confirmAsked_ && allAssigned())
        {
            confirmAsked_ = true; // once: after that, hits are new feeders
            continue_ = false;
            state_ = CONFIRM;
            event(PSTR("all_found"));
            break;
        }
        startLeaving();
        break;

    case CONFIRM:
        if (stop_)
        {
            finish(nullptr);
            return;
        }
        if (continue_)
            startLeaving();
        else if (millis() - lastEvent_ >= ASK_REPEAT_MS)
            event(PSTR("all_found"));
        break;

    case LEAVING:
        // off the feeder switch in 2 mm steps (polled), then on to the next feeder
        if (stop_)
        {
            motion.stop();
            finish(nullptr);
            return;
        }
        if (motion.isBusy())
            break;
        if (!motion.feederSwitchHit())
        {
            if (count_ >= MAX_FEEDERS || atFarEnd(motion.getPosition(E1_AXIS)))
                finish(nullptr);
            else
                search();
            return;
        }
        if (leftMm_ >= FEEDER_SWITCH_RELEASE || atFarEnd(motion.getPosition(E1_AXIS)))
        {
            finish(PSTR("feeder switch stays pressed (DIAG4)"));
            return;
        }
        motion.moveAxisBy(E1_AXIS, scanDir() * 2.0f, settings.feederScanFast);
        leftMm_ += 2.0f;
        break;
    }
#endif
}

void FeederScan::search()
{
    state_ = SEARCHING;
    motion.startFeederProbe(farEnd(), settings.feederScanFast);
    event(PSTR("searching"));
}

// E1 stands on the exact feeder position (hitPos_)
void FeederScan::arrived()
{
    if (ask_)
    {
        near_ = feeders.findNear(hitPos_, ASK_NEAR_MM);
        answered_ = false;
        state_ = ASKING;
        askEvent();
    }
    else
    {
        state_ = READING;
        event(PSTR("reading"));
    }
}

void FeederScan::startLeaving()
{
    leftMm_ = 0;
    state_ = LEAVING;
}

// Ask mode: every feeder file got a position in this scan
bool FeederScan::allAssigned()
{
    if (!feeders.scan() || !feeders.count())
        return false;
    for (uint8_t i = 0; i < feeders.count(); i++)
    {
        bool got = false;
        for (uint8_t n : assigned_)
            got |= n == feeders.entry(i).num;
        if (!got)
            return false;
    }
    return true;
}

PGM_P FeederScan::cont()
{
    if (state_ != CONFIRM)
        return PSTR("auto detect is not waiting");
    continue_ = true;
    return nullptr;
}

// Simulation: the QR code a simulated feeder (PAP_SIM_FEEDERS) at E1 = e1 carries
static std::string simFeederQr(float e1)
{
    const char *env = getenv("PAP_SIM_FEEDERS");
    std::string list = env ? env : "";
    int best = -1, i = 0;
    float bestD = 1e9f;
    for (size_t p = 0; p < list.size(); i++)
    {
        size_t c = list.find(',', p);
        if (c == std::string::npos)
            c = list.size();
        const float d = fabsf(atof(list.substr(p, c - p).c_str()) - e1);
        if (d < bestD)
            bestD = d, best = i;
        p = c + 1;
    }
    if (best < 0 || bestD > 15)
        return "";
    const int n = best + 1;
    return "SIM-F" + std::to_string(n) + ";name=Sim feeder " + std::to_string(n) + ";part=C" + std::to_string(100 + n) +
           ";teeth=2";
}

bool FeederScan::readQrAt(float e1, std::string &text, std::string &err)
{
    if (!vision::available(vision::TOP))
        return err = "no top camera", false;
    if (!motion.isHomed())
        return err = "home X / Y first (the head carries the top camera)", false;
    const float qx = settings.feederQr0[0] + settings.feederQrDir[0] * e1;
    const float qy = settings.feederQr0[1] + settings.feederQrDir[1] * e1;
    const float hx = qx - settings.camTopOffset[0], hy = qy - settings.camTopOffset[1];
    const float f = settings.travelSpeed;
    motion.moveTo(motion.getTargetPosition(X_AXIS), motion.getTargetPosition(Y_AXIS), 0, f); // seesaw level first
    motion.moveTo(hx, hy, 0, f);
    motion.waitUntilIdle();
    if (octo.simulated())
        Cameras::setSimQr(simFeederQr(e1));
    delay(settings.camSettleMs);
    const bool ok = vision::readQr(text, err);
    if (octo.simulated())
        Cameras::setSimQr("");
    return ok;
}

void FeederScan::handleFeeder()
{
    std::string qr, qrErr;
    const bool tag = settings.feederQr && readQrAt(hitPos_, qr, qrErr);
    char id[FEEDER_TAG_LEN + 1] = "";
    uint8_t num = 0;
    if (tag)
    {
        FeederStore::qrId(qr.c_str(), id);
        num = feeders.findByTag(id);
    }
    if (!num)
        num = feeders.findUntaggedNear(hitPos_, NO_TAG_MATCH_MM);

    bool isNew = false;
    if (!num)
    {
        const int16_t added = feeders.add();
        if (added < 0)
        {
            finish(PSTR("can't create a feeder (SD card full / missing)"));
            return;
        }
        num = (uint8_t)added;
        isNew = true;
    }
    if (!feeders.load(num, feeder))
    {
        finish(PSTR("can't read the feeder file"));
        return;
    }
    feeder.feederPos = hitPos_;
    if (tag)
        FeederStore::applyQr(feeder, qr.c_str());
    if (!feeders.save(feeder))
    {
        finish(PSTR("can't save the feeder file"));
        return;
    }
    count_++;

    Print &p = ports.all;
    p.print(F("!scan found"));
    out::num(p, PSTR("num"), num);
    out::flt(p, PSTR("pos"), hitPos_, 2);
    out::num(p, PSTR("tag"), tag);
    out::num(p, PSTR("new"), isNew);
    out::str(p, PSTR("name"), feeder.name);
    out::str(p, PSTR("id"), feeder.tag);
    if (!tag && settings.feederQr)
        out::str(p, PSTR("qr_error"), qrErr.c_str());
    p.println();
}

void FeederScan::askEvent()
{
    Print &p = ports.all;
    p.print(F("!scan"));
    out::strP(p, PSTR("state"), PSTR("asking"));
    out::flt(p, PSTR("e1"), hitPos_, 1);
    out::flt(p, PSTR("pos"), hitPos_, 2);
    out::num(p, PSTR("near"), near_);
    out::num(p, PSTR("count"), count_);
    p.println();
    lastEvent_ = millis();
}

PGM_P FeederScan::answer(int num)
{
    if (state_ != ASKING || answered_)
        return PSTR("auto detect is not asking");
    if (num > 0 && feeders.indexOf((uint8_t)num) < 0)
        return PSTR("no such feeder");
    answer_ = num;
    answered_ = true;
    return nullptr;
}

// Ask mode: the operator said which feeder sits at hitPos_
void FeederScan::handleAnswer()
{
    Print &p = ports.all;
    if (answer_ == ANSWER_SKIP)
    {
        p.print(F("!scan skipped"));
        out::flt(p, PSTR("pos"), hitPos_, 2);
        p.println();
        return;
    }
    uint8_t num = (uint8_t)answer_;
    const bool isNew = answer_ == ANSWER_NEW;
    if (isNew)
    {
        const int16_t added = feeders.add();
        if (added < 0)
        {
            finish(PSTR("can't create a feeder (SD card full / missing)"));
            return;
        }
        num = (uint8_t)added;
    }
    if (!feeders.load(num, feeder))
    {
        finish(PSTR("can't read the feeder file"));
        return;
    }
    feeder.feederPos = hitPos_;
    if (!feeders.save(feeder))
    {
        finish(PSTR("can't save the feeder file"));
        return;
    }
    count_++;
    assigned_.push_back(num);
    p.print(F("!scan found"));
    out::num(p, PSTR("num"), num);
    out::flt(p, PSTR("pos"), hitPos_, 2);
    out::num(p, PSTR("tag"), 0);
    out::num(p, PSTR("new"), isNew);
    out::str(p, PSTR("name"), feeder.name);
    out::str(p, PSTR("id"), feeder.tag);
    p.println();
}

void FeederScan::finish(PGM_P error)
{
#if HAS_E1
    motion.cancelFeederProbe();
    if (homeTicket_)
    {
        octo.urgent("HALT");
        homeTicket_ = 0;
    }
#endif
    state_ = IDLE;
    feeders.scan();
    Print &p = ports.all;
    p.print(F("!scan"));
    out::strP(p, PSTR("state"), error ? PSTR("failed") : PSTR("done"));
    out::num(p, PSTR("count"), count_);
    if (error)
        out::strP(p, PSTR("error"), error);
    p.println();
}
