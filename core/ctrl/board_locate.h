/**
 * board_locate.h - where the board lies, from photos of its four corners (top camera)
 * -----------------------------------------------------------------------------
 * The operator jogs the top camera over a part of the board and takes a photo (BOARD SHOT); every
 * corner in it is found and recognised (lower left, lower right, upper right, upper left, in machine
 * directions). A short board needs two photos (each end with two corners), a long one four. With
 * all four, fit() gives the lower left corner (board origin) and the angle of the board.
 *
 *   boardLocator.clear();
 *   boardLocator.shot(found, err);           // head where the operator put it
 *   BoardFit f = boardLocator.fit();         // f.ok once all four corners are known
 * -----------------------------------------------------------------------------
 */
#pragma once
#include <string>

struct BoardFit
{
    bool ok = false;
    float x = 0, y = 0; // lower left corner, machine mm (where the nozzle goes to be on it)
    float angle = 0;    // degrees, counter-clockwise from machine X
    float w = 0, h = 0; // measured size along the board's X / Y, mm
    float err = 0;      // largest distance of a measured corner from the fitted rectangle, mm
    std::string error;
};

// LL, LR, UR, UL in machine mm
BoardFit fitBoard(const float c[4][2]);

class BoardLocator
{
public:
    void clear() { have_ = 0; }
    // Photo where the head stands now; found = bit mask of the corners in it (bit 0 = LL ...)
    bool shot(int &found, std::string &err);
    void add(int kind, float x, float y); // a corner (also from tests)
    int have() const { return have_; }    // bit mask
    int count() const;
    const float *corner(int kind) const { return c_[kind]; }
    BoardFit fit() const;
    static std::string names(int mask); // "LL,UL"

private:
    int have_ = 0;
    float c_[4][2] = {};
};

extern BoardLocator boardLocator;
