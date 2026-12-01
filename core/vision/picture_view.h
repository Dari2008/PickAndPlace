#pragma once

// How a live picture is shown; what the cameras measure does not change with it
struct PictureView
{
    int turn = 0; // degrees clockwise: 0, 90, 180, 270
    bool flipX = false, flipY = false; // left <-> right, top <-> bottom (after the turn)
};
