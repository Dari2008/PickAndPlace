/**
 * feeder_scan.h - auto detect: find the feeders on the rail (protocol SCAN)
 * -----------------------------------------------------------------------------
 *   1. Home E1 on its switch (D15).
 *   2. Drive E1 along the rail (feeder_scan_fast). The step ISR stops E1 on
 *      the step the feeder switch (DIAG4) closes; back off feeder_scan_back mm
 *      and approach again at feeder_scan_slow: that is the feeder's position.
 *      The scan runs away from the gantry's home end (e1_home_dir).
 *   3. Read the feeder's NFC tag (3 tries).
 *   4. Match and save at once: a known tag ID updates that feeder's file
 *      (feeder_pos + name/part/advance from the tag, pockets kept); an
 *      unknown tag creates a new feeder. Without a readable tag, a tag-less
 *      feeder within 5 mm is updated, otherwise a new "Feeder NN" is made.
 *   5. Drive off the switch and go on, up to E1_MAX_TRAVEL.
 * Ask mode (SCAN ASK): no QR code. At every hit E1 waits ("!scan state=asking
 * pos= near=") until the operator says which feeder it is: SCAN USE <n> (that
 * feeder's feeder_pos = here), SCAN NEW (a new feeder) or SCAN SKIP. Once every
 * feeder has a position: "!scan state=all_found", SCAN CONTINUE or SCAN STOP.
 * Nothing here blocks the main loop (HOME / PROBE are polled), so STOP always works.
 * Progress goes out as "!scan ..." events. update() runs it from loop().
 * -----------------------------------------------------------------------------
 */
#pragma once

#include <Arduino.h>
#include <string>
#include <vector>

class FeederScan
{
public:
    // nullptr if started, else a PROGMEM error text.
    PGM_P start(bool ask = false);
    void stop() { stop_ = true; }
    // Ask mode, while asking: feeder number, ANSWER_NEW or ANSWER_SKIP. nullptr if taken, else an error text.
    static const int ANSWER_NEW = 0, ANSWER_SKIP = -1;
    PGM_P answer(int num);
    PGM_P cont(); // all feeders found: go on to the end of the rail
    void update();
    bool active() const { return state_ != IDLE; }

private:
    enum State : uint8_t
    {
        IDLE,
        HOMING,
        SEARCHING, // fast, to the next feeder
        BACKING,   // back off the fast hit
        FINE,      // slow approach: the exact position
        READING,
        ASKING,
        CONFIRM, // all feeders found: continue?
        LEAVING
    };
    void search();
    void arrived();
    void startLeaving();
    bool allAssigned();
    void handleFeeder();
    void handleAnswer();
    void askEvent();
public:
    // Top camera over the QR code of the feeder at E1 = e1 and read it (blocking; scan and FEEDER QR)
    static bool readQrAt(float e1, std::string &text, std::string &err);

private:
    void finish(PGM_P error);
    void event(PGM_P state);

    State state_ = IDLE;
    bool stop_ = false;
    bool nfcOk_ = false;
    bool ask_ = false;
    bool answered_ = false;
    int answer_ = 0;
    uint8_t near_ = 0; // ask mode: the feeder taught nearest to the hit (within ASK_NEAR_MM), or 0
    bool confirmAsked_ = false, continue_ = false;
    std::vector<uint8_t> assigned_; // ask mode: feeders given a position in this scan
    uint64_t homeTicket_ = 0;
    float fastHit_ = 0.0f, leftMm_ = 0.0f;
    float hitPos_ = 0.0f;
    uint8_t count_ = 0;
    uint32_t lastEvent_ = 0;
};

extern FeederScan feederScan;
