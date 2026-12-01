/**
 * general_settings.h - Pi settings in /settings.txt (the Octopus has its own: machine_store.h)
 * -----------------------------------------------------------------------------
 * Every setting is one "key = value" line. The table in general_settings.cpp lists
 * them all (key, type, range, default); GET / SET (protocol.md) and the file use the
 * same table. Machine values (steps, speeds, currents, homing, z_home, syringe_d,
 * paste_speed, rot_speed, e0_speed, e1_speed, pump_power ...) live on the Octopus.
 *
 * Job:       travel_speed worktop_z_paste worktop_z_nozzle pick_z pick_ms place_ms paste_output
 *            paste_retract head1_offset_x/_y reject_x/_y beep
 * Joystick:  joy_x_min/_center/_max (same for y) joy_deadzone joy_invert_x/_y joy_swap joy_jog_speed joy_hold_ms
 * Vacuum:    vac_baseline vac_pick_min vac_check vac_retries vac_wait_ms valve_used
 * Cameras:   cam_<bottom|top>_dev _w _h _exposure _wb _thresh, cam_*_m00/_m01/_m10/_m11 (px -> mm),
 *            cam_bottom_cx/_cy (nozzle centre px), cam_bottom_x/_y/_z (where the nozzle looks),
 *            cam_top_off_x/_y (camera centre minus nozzle, mm), cam_bottom_invert, cam_settle_ms
 * Vision:    vision_parts vision_fiducials vision_pockets vision_place_check vision_required
 *            vision_max_offset vision_max_angle fid_diameter fid_search pocket_search
 *            light_top light_bottom cal_step cal_grid setup_step backlight
 * Nozzles:   nozzle_count nozzle_y nozzle_x_1 .. _8 nozzle_z_pick nozzle_z_drop nozzle_z_off nozzle_z_safe
 *            nozzle_slide_x/_y nozzle_speed nozzle_speed_z nozzle_off_check nozzle_wait_ms nozzle_sensor_invert nozzle_check (see ../nozzles.h)
 *            nozzle_touchoff
 * Load cell: loadcell loadcell_x/_y loadcell_height loadcell_speed/_slow loadcell_backoff loadcell_depth
 * -----------------------------------------------------------------------------
 */
#pragma once

#include <Arduino.h>
#include <motion.h>
#include "../../vision/picture_view.h"

enum PasteOutput : uint8_t
{
    PASTE_NONE,
    PASTE_MOTOR
};

enum ZHome : uint8_t
{
    ZHOME_NONE,
    ZHOME_FLAG
};

#define TEXT_SETTING_LEN 48

struct CamSettings
{
    char dev[TEXT_SETTING_LEN];
    uint16_t w, h;
    float exposure;  // -1 = auto
    float wb;        // white balance, K (2800 ... 6500); -1 = automatic (drifts: a red ring turns orange)
    float thresh;    // -1 = Otsu
    float m[4];      // px -> mm: [m00 m01; m10 m11] (scale, rotation, skew)
    float k[2];      // lens distortion k1 / k2 (vision/detect.h undistortPx), 0 = none
    uint16_t turn;   // live picture: degrees clockwise (0 / 90 / 180 / 270), then mirrored
    uint8_t flipX, flipY;
};

class GeneralSettings
{
public:
    // ---- job --------------------------------------------------------------------------
    uint8_t beep;
    float travelSpeed;
    // Seesaw Z where the tip touches the worktop, absolute as taught: [0] paste tip (> 0), [1] nozzle (< 0)
    float worktopZ[2];
    // travel from level to the worktop (> 0): [0] paste tip, [1] nozzle
    float reach(int head) const { return head == 0 ? worktopZ[0] : -worktopZ[1]; }
    float pickZ;                   // seesaw Z at a feeder pocket, absolute as taught
    float testPlace[2], testPlaceZ; // TEST PLACE: X / Y and the seesaw Z, absolute
    // lowest seesaw Z, absolute as taught: 0 place, 1 pick (nozzle: Z never below), 2 paste (Z never above)
    // -50 = no limit
    float minZ[3];
    float limitZ(float z, int which) const // z kept within minZ[which]
    {
        if (minZ[which] <= -49.9f)
            return z;
        return which == 2 ? (z > minZ[which] ? minZ[which] : z) : (z < minZ[which] ? minZ[which] : z);
    }
    uint16_t pickMs;
    uint16_t placeMs;
    uint8_t pasteOutput; // PasteOutput
    float pasteRetract;  // microlitres
    float head1Offset[2];
    float rejectX, rejectY;

    // ---- joystick (ADS1115 raw counts) ------------------------------------------------
    float joyMin[2], joyCenter[2], joyMax[2]; // x, y
    uint8_t joyDeadzone;                      // % of half travel
    uint8_t joyInvert[2];
    uint8_t joyJogInvert[2]; // jogging only: stick right / up moves the axis the other way
    uint8_t joySwap;
    float joyJogSpeed; // mm/s at full deflection
    uint16_t joyHoldMs;

    // ---- vacuum sensor (BMP280) -------------------------------------------------------
    float vacBaseline; // hPa, pump off
    float vacPickMin;  // hPa below the baseline that means "part on the nozzle"
    uint8_t vacCheck;
    uint8_t valveUsed; // 0 = no valve: the pump itself goes on to pick and off to let go
    uint8_t vacRetries;
    uint16_t vacWaitMs;

    // ---- cameras ----------------------------------------------------------------------
    CamSettings cam[2]; // 0 = bottom, 1 = top
    PictureView camView(int c) const
    {
        PictureView v;
        v.turn = cam[c].turn, v.flipX = cam[c].flipX, v.flipY = cam[c].flipY;
        return v;
    }
    float camBottomCenter[2];  // nozzle centre in the bottom image, px
    float camBottomPos[3];     // machine X, Y, Z where the nozzle is above the bottom camera
    // Way in to the bottom camera (-1 = not set): Z goes down to cam_bottom_z here, then sideways over the
    // camera; back here at that Z before it goes up (the paste tip would hit the frame)
    float camBottomEntry[2];
    bool camEntrySet() const { return camBottomEntry[0] >= 0 && camBottomEntry[1] >= 0; }
    float camTopOffset[2];     // top camera centre - nozzle, mm
    uint8_t camBottomInvert;   // part darker than the background
    float camBottomRotSign;    // +1 / -1: a positive nozzle turn turns the part this way in machine axes
    uint16_t camSettleMs;      // wait after a move before a picture

    // ---- vision -----------------------------------------------------------------------
    uint8_t visionParts, visionFiducials, visionPockets, visionPlaceCheck, visionRequired;
    float visionMaxOffset; // mm
    float visionMaxAngle;  // deg
    float fidDiameter, fidSearch, pocketSearch;
    uint8_t lightTop, lightBottom; // %
    char lightPartRgb[TEXT_SETTING_LEN]; // bottom ring colour when it measures a part (RRGGBB)
    char lightCalRgb[TEXT_SETTING_LEN];  // ... for the nozzle tip, calibration, live picture
    float calStep;                 // mm moved during a camera calibration
    float calGrid;                 // square size of the printed checkerboard, mm
    uint8_t setupStep;             // Menu > Setup: the step reached
    // Visual homing: after HOME X/Y the top camera finds the bottom camera lens and corrects X/Y
    uint8_t vhome;                 // on / off
    float vhomeRef[2];             // lens position in machine mm (Calibration > Head offsets), -1 = not set
    float vhomeMax;                // mm: a larger correction fails (wrong thing found?)
    uint8_t backlight;             // %

    // ---- nozzle changer (../nozzles.h) ------------------------------------------------------
    uint8_t feederWheelTeeth;     // teeth of the feeder feed wheel (feeder teeth = ... per advance)
    float feederExtraDeg;         // motor degrees E0 turns more on every advance (and reverse): the gears' slack
    uint8_t feederQr;             // auto detect reads each feeder's QR code with the top camera
    float feederScanFast;         // mm/s: auto detect searches the next feeder at this speed,
    float feederScanBack;         // mm: backs off this far after the hit,
    float feederScanSlow;         // mm/s: and finds the exact position again at this speed
    float feederQr0[2];           // machine X / Y of the QR code of a feeder found at E1 = 0
    float feederTurn;             // feeder X (front tip -> upright) in machine coordinates, degrees from +X towards +Y
    uint8_t feederMirror;         // feeder Y flipped (machine Y runs the other way than the feeder's Y)
    float feederQrDir[2];         // how far the QR code moves in X / Y per mm of E1 (rail along X: 1 / 0)
    uint8_t nozzleCount;          // slots in the rack, 0 = no changer
    float nozzleY;                // machine Y of every slot
    float nozzleX[8];             // machine X of each slot, 0 = not set
    float nozzleZPick;            // seesaw Z that pushes the nozzle on (negative = nozzle side down)
    float nozzleZDrop;            // seesaw Z at which a nozzle sits in its slot to be pulled off
    float nozzleZOff;             // seesaw Z the holder goes to in the slot so the nozzle comes off (push-off)
    float nozzleSafeZ;            // seesaw Z for moving to / from the rack
    float nozzleSlide[2];         // sideways slide into / out of the slot (0 / 0 = straight down and up)
    float nozzleSpeed;            // mm/s for the X / Y moves at the rack (into and out of the slots)
    bool nozzleOffCheck;          // after push-off the seesaw flag must be clear (seen: stuck, Z lost steps)
    float nozzleSpeedZ;           // mm/s for the Z moves at the rack (pushing on / off, park, travel height)
    uint8_t nozzleHomeZ;          // home Z after every push-on / pull-off
    float nozzleCur;              // Z motor mA (RMS) while pushing on / pulling off, 0 = tmc_cur_z
    uint8_t nozzleFullstep;       // Z in real full steps at the rack (more holding force per step)
    uint8_t nozzleSpread;         // Z in SpreadCycle at the rack (more torque than StealthChop)
    uint16_t nozzleWaitMs;        // pause while pushed on
    uint8_t nozzleSensorInvert;   // 0: sensor bit set = nozzle in the slot
    uint8_t nozzleBit[8];         // which bit of the tool changer byte is slot n+1 (NOZZLE LEARN)
    uint8_t nozzleCheck;          // check every step with the slot sensors
    uint8_t nozzleCalibrate;      // after every pick-up: bottom camera measures the tip offset
    uint8_t nozzleTouchoff;       // after every pick-up: touch the load cell, store the tip height (dz)

    // ---- load cell (HX711 on the Octopus EXP1): nozzle tip height ---------------------------
    uint8_t loadcell;             // a load cell is fitted
    float loadcellPos[2];         // machine X / Y of the pad (the vacuum nozzle, head 2, above it)
    float loadcellHeight;         // pad surface above the bed, mm
    float loadcellSpeed;          // first touch, mm/s
    float loadcellSlow;           // second, precise touch, mm/s
    float loadcellBackoff;        // lift between the two touches, mm
    float lcTriggerNozzle, lcTriggerPaste; // g, the touch stops at this force
    float loadcellDepth;          // search this far past the expected contact, mm

    GeneralSettings() { setDefaults(); }
    void setDefaults();
    bool load();
    bool save();
    void applySpeeds() {}

    uint8_t count() const;
    void keyAt(uint8_t i, char *key) const; // key: at least 40 bytes
    void valueAt(uint8_t i, char *out, uint8_t size) const;
    int find(const char *key) const;
    // type: 'b' bool, 'c' choice (paste_output), 't' text, 'n' number (integer: whole numbers only)
    void metaAt(uint8_t i, char &type, float &min, float &max, float &def, bool &integer) const;
    PGM_P setValue(uint8_t i, const char *value);
};

extern GeneralSettings settings;

// Octopus machine value (cached GET of the board), e.g. mval("e1_speed", 30)
float mval(const char *key, float def);
// "x", "y", "z", "e0", "e1"
const char *axisKey(uint8_t axis);
