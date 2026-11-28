#pragma once

#include "patches.h"

// Netplay view layouts (patches/netplay_view.c): how this device arranges the players' views in a multiplayer race.
// Only the drawing changes: the layout is applied to the viewports while a frame is drawn and undone straight after,
// so game logic never sees it.

enum {
    NETPLAY_LAYOUT_NONE = 0,   // the game's own split screen
    NETPLAY_LAYOUT_SINGLE = 1, // own view: this device's player full screen, nobody else
    NETPLAY_LAYOUT_PIP = 2,    // this device's player full screen, the others in small windows down the right side
    NETPLAY_LAYOUT_ROWS = 3,   // two players on this device: just those two, split top and bottom
};

enum {
    NETPLAY_VIEW_NORMAL = 0, // unchanged (no layout this frame)
    NETPLAY_VIEW_MAIN = 1,   // full screen
    NETPLAY_VIEW_PIP = 2,    // a small window, anchored to the right edge of the screen
    NETPLAY_VIEW_ROW = 3,    // half the screen (NETPLAY_LAYOUT_ROWS)
    NETPLAY_VIEW_HIDDEN = 4, // not drawn
};

// Called at the start and the end of appendViewportDisplayLists.
void netplayViewBegin(void);
void netplayViewEnd(void);

s32 netplayViewLayout(void);
s32 netplayViewRole(s32 viewportIndex);
// The order to draw the viewports in: the full-screen view first, so the small windows go on top of it.
s32 netplayViewOrder(s32 position);
// Draws a small window's name and race position (called while that viewport is drawn).
void netplayViewDrawPipLabel(s32 viewportIndex);
