// Netplay view layouts: own view (only this device's player, full screen), picture-in-picture (this device's player
// full screen with the other players in small windows down the right side, ordered by race position), and, with two
// players on one device, just those two split top and bottom.
//
// The game sets its split-screen viewports up when a race starts and draws each of them every frame. Here, while a
// frame is drawn (appendViewportDisplayLists), the viewports are moved to the chosen layout and put back afterwards,
// so the race logic only ever sees the game's own layout and the devices stay in sync whatever each one shows.

#include "patches.h"
#include "netplay_view.h"
#include "PR/gu.h"

#include "game/engine/asset_manager.h"
#include "game/engine/relocatable_heap.h"
#include "game/engine/viewport_manager.h"
#include "game/menu/renderer/menu_render_utils.h"
#include "game/race/camera/race_camera.h"
#include "game/race/player/race_player_input.h"
#include "game/race/race_state.h"

#define VIEWPORT_COUNT 4
#define SCREEN_WIDTH 320
#define SCREEN_HEIGHT 240
#define RACE_HUD_POPUP_FONT_HANDLE (gAssetHandles[0x1F])

// Small windows, as they appear on screen (in native-height pixels: 240 is the screen's height), measured from the
// right edge of the (possibly widescreen) output. Windows anchored to the right edge are widened by RT64 with the
// screen, so their native width is PIP_WIDTH divided by the widescreen factor.
#define PIP_WIDTH 76
#define PIP_HEIGHT 56
#define PIP_GAP 6
#define PIP_TOP 8
#define PIP_RIGHT_MARGIN 8

// s32 recomp_get_netplay_view(void) (src/game/netplay.cpp): bits 0-3 the chosen view (1 own view, 2 picture-in-
// picture), bits 8-11 the ports played on this device; 0 outside netplay or with the normal split screen.
extern s32 recomp_get_netplay_view(void);
// s32 recomp_get_netplay_player_name_char(s32 port, s32 index): character `index` of that player's name, or 0.
extern s32 recomp_get_netplay_player_name_char(s32 port, s32 index);

extern Gfx *gRegionAllocPtr;
extern s16 gMenuViewportWidth;
extern s16 gMenuViewportHeight;
extern s16 gMenuViewportCenterX;
extern s16 gMenuViewportCenterY;
extern Gfx gMenuRenderModeResetDl[];
extern void initMenuAsciiFontTexture(void);

static s32 sLayout = NETPLAY_LAYOUT_NONE;
static u8 sRole[VIEWPORT_COUNT];
static u8 sOrder[VIEWPORT_COUNT] = { 0, 1, 2, 3 };
static ViewportState sSaved[VIEWPORT_COUNT];
// Small windows slide to their new place when race positions change.
static f32 sPipTop[VIEWPORT_COUNT];
static s32 sPipPlaced;

// Struct assignment would compile to a memcpy call, which patch code cannot make.
_Static_assert(sizeof(ViewportState) % sizeof(u32) == 0, "copyViewport copies whole words");
static void copyViewport(ViewportState *to, const ViewportState *from) {
    volatile u32 *dst = (volatile u32 *)to; // volatile: keeps the compiler from turning the loop into memcpy
    const u32 *src = (const u32 *)from;
    u32 i;
    for (i = 0; i < sizeof(ViewportState) / sizeof(u32); i++) {
        dst[i] = src[i];
    }
}

static s32 isSplitRaceViewport(s32 index) {
    ViewportState *viewport = &gViewportStates[index];
    return gRaceCameras[index].initialized.value != 0 && viewport->screenBoundsValid != 0 &&
           (viewport->right - viewport->left < 0x120 || viewport->bottom - viewport->top < 0xC0);
}

static f32 widescreenFactor(void) {
    return recomp_get_target_aspect_ratio(4.0f / 3.0f) / (4.0f / 3.0f);
}

// Places a viewport at the given rectangle (native pixels) and fits its projection to the shape it has on screen
// (`widen`: how much wider than native it is shown), keeping the game's vertical field of view and clipping distances.
static void placeViewport(ViewportState *viewport, s32 left, s32 top, s32 right, s32 bottom, f32 widen) {
    f32 m[4][4];
    f32 aspect = (f32)(right - left) * widen / (f32)(bottom - top);

    viewport->left = left;
    viewport->top = top;
    viewport->right = right;
    viewport->bottom = bottom;
    viewport->viewport.vp.vscale[0] = (right - left) * 2;
    viewport->viewport.vp.vscale[1] = (bottom - top) * 2;
    viewport->viewport.vp.vtrans[0] = (left + right) * 2;
    viewport->viewport.vp.vtrans[1] = (top + bottom) * 2;
    viewport->screenBoundsValid = 1;

    guMtxL2F(m, &viewport->projectionMatrix);
    m[0][0] = m[1][1] / aspect;
    guMtxF2L(m, &viewport->projectionMatrix);
    guMtxL2F(m, &viewport->overlayProjectionMatrix);
    m[0][0] = m[1][1] / aspect;
    guMtxF2L(m, &viewport->overlayProjectionMatrix);
}

static s32 chooseLayout(s32 *localMask) {
    s32 view = recomp_get_netplay_view();
    s32 mode = view & 0xF;
    s32 locals = 0;
    s32 i;

    *localMask = (view >> 8) & 0xF;
    if (mode == 0 || *localMask == 0 || gRaceDemoPlaybackEnabled || gPlayerCount < 2 || gPlayerCount > 4) {
        return NETPLAY_LAYOUT_NONE;
    }
    // Only while the race shows the game's split screen: not during the intro fade, the results, or anything that
    // reshapes the viewports (the winner's view grows to full screen at the end of a race).
    for (i = 0; i < gPlayerCount; i++) {
        if (!isSplitRaceViewport(i)) {
            return NETPLAY_LAYOUT_NONE;
        }
        if (*localMask & (1 << i)) {
            locals++;
        }
    }
    if (locals == 1) {
        return mode == 2 ? NETPLAY_LAYOUT_PIP : NETPLAY_LAYOUT_SINGLE;
    }
    if (locals == 2 && gPlayerCount > 2) {
        return NETPLAY_LAYOUT_ROWS;
    }
    return NETPLAY_LAYOUT_NONE;
}

void netplayViewBegin(void) {
    s32 localMask;
    s32 count = 0;
    s32 others[VIEWPORT_COUNT];
    s32 otherCount = 0;
    s32 i;
    s32 j;

    sLayout = chooseLayout(&localMask);
    for (i = 0; i < VIEWPORT_COUNT; i++) {
        sRole[i] = NETPLAY_VIEW_NORMAL;
        sOrder[i] = i;
    }
    if (sLayout == NETPLAY_LAYOUT_NONE) {
        sPipPlaced = 0;
        return;
    }
    for (i = 0; i < VIEWPORT_COUNT; i++) {
        copyViewport(&sSaved[i], &gViewportStates[i]);
    }

    // Local players first, in port order.
    for (i = 0; i < gPlayerCount; i++) {
        if (localMask & (1 << i)) {
            sOrder[count++] = i;
        }
    }
    for (i = 0; i < gPlayerCount; i++) {
        if (!(localMask & (1 << i))) {
            others[otherCount++] = i;
        }
    }
    // The other players by race position, the leader at the top.
    for (i = 0; i < otherCount; i++) {
        for (j = i + 1; j < otherCount; j++) {
            if (gRacePlayers[others[j]].state.rankIndex < gRacePlayers[others[i]].state.rankIndex) {
                s32 t = others[i];
                others[i] = others[j];
                others[j] = t;
            }
        }
    }
    for (i = 0; i < otherCount; i++) {
        sOrder[count + i] = others[i];
    }
    for (i = count + otherCount; i < VIEWPORT_COUNT; i++) {
        sOrder[i] = i; // viewports the race does not use
    }

    if (sLayout == NETPLAY_LAYOUT_ROWS) {
        sRole[sOrder[0]] = NETPLAY_VIEW_ROW;
        sRole[sOrder[1]] = NETPLAY_VIEW_ROW;
        placeViewport(&gViewportStates[sOrder[0]], 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT / 2 - 1, 1.0f);
        placeViewport(&gViewportStates[sOrder[1]], 0, SCREEN_HEIGHT / 2 + 1, SCREEN_WIDTH, SCREEN_HEIGHT, 1.0f);
    } else {
        sRole[sOrder[0]] = NETPLAY_VIEW_MAIN;
        placeViewport(&gViewportStates[sOrder[0]], 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 1.0f);
    }
    for (i = 0; i < otherCount; i++) {
        s32 port = others[i];
        if (sLayout == NETPLAY_LAYOUT_PIP) {
            f32 target = PIP_TOP + i * (PIP_HEIGHT + PIP_GAP);
            s32 top;
            sRole[port] = NETPLAY_VIEW_PIP;
            if (!sPipPlaced) {
                sPipTop[port] = target;
            } else {
                sPipTop[port] += (target - sPipTop[port]) * 0.25f;
                if (sPipTop[port] - target < 0.5f && target - sPipTop[port] < 0.5f) {
                    sPipTop[port] = target;
                }
            }
            top = (s32)(sPipTop[port] + 0.5f);
            {
                f32 widen = widescreenFactor();
                s32 right = SCREEN_WIDTH - (s32)(PIP_RIGHT_MARGIN / widen + 0.5f);
                s32 left = right - (s32)(PIP_WIDTH / widen + 0.5f);
                placeViewport(&gViewportStates[port], left, top, right, top + PIP_HEIGHT, widen);
            }
        } else {
            sRole[port] = NETPLAY_VIEW_HIDDEN;
            gViewportStates[port].screenBoundsValid = 0;
        }
    }
    sPipPlaced = sLayout == NETPLAY_LAYOUT_PIP;
}

void netplayViewEnd(void) {
    s32 i;

    if (sLayout == NETPLAY_LAYOUT_NONE) {
        return;
    }
    for (i = 0; i < VIEWPORT_COUNT; i++) {
        copyViewport(&gViewportStates[i], &sSaved[i]);
        sRole[i] = NETPLAY_VIEW_NORMAL;
        sOrder[i] = i;
    }
    sLayout = NETPLAY_LAYOUT_NONE;
}

s32 netplayViewLayout(void) {
    return sLayout;
}

s32 netplayViewRole(s32 viewportIndex) {
    if (viewportIndex < 0 || viewportIndex >= VIEWPORT_COUNT) {
        return NETPLAY_VIEW_NORMAL;
    }
    return sRole[viewportIndex];
}

s32 netplayViewOrder(s32 position) {
    return sOrder[position];
}

void netplayViewDrawPipLabel(s32 viewportIndex) {
    char name[16];
    s32 length = 0;
    s32 x;
    s32 i;

    while (length < 10) {
        s32 c = recomp_get_netplay_player_name_char(viewportIndex, length);
        if (c == 0) {
            break;
        }
        name[length++] = (char)c;
    }

    s16 savedCenterX = gMenuViewportCenterX;
    s16 savedWidth = gMenuViewportWidth;

    gSPDisplayList(gRegionAllocPtr++, gMenuRenderModeResetDl);
    // Text positions are relative to gMenuViewportCenterX. Sprites are not widened like the window, so centre them
    // on where the window appears: PIP_WIDTH / 2 + PIP_RIGHT_MARGIN from the right edge.
    gMenuViewportCenterX = SCREEN_WIDTH - PIP_RIGHT_MARGIN - PIP_WIDTH / 2;
    gMenuViewportWidth = PIP_WIDTH;
    // The window's own scissor is in widened coordinates and would clip these unwidened sprites: use the whole screen.
    gEXSetScissorAlign(gRegionAllocPtr++, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT, 0, 0, -SCREEN_WIDTH, 0, 0, 0,
                       SCREEN_WIDTH, SCREEN_HEIGHT);
    gDPSetScissor(gRegionAllocPtr++, G_SC_NON_INTERLACE, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    gEXSetRectAspect(gRegionAllocPtr++, G_EX_ASPECT_ADJUST);
    gEXSetRectAlign(gRegionAllocPtr++, G_EX_ORIGIN_RIGHT, G_EX_ORIGIN_RIGHT, -SCREEN_WIDTH * 4, 0,
                    -SCREEN_WIDTH * 4, 0);
    {
        // A one-pixel dark frame, so the window stands out against the main view (bright snow especially).
        s32 left = SCREEN_WIDTH - PIP_RIGHT_MARGIN - PIP_WIDTH;
        s32 right = SCREEN_WIDTH - PIP_RIGHT_MARGIN;
        s32 top = gViewportStates[viewportIndex].top;
        s32 bottom = gViewportStates[viewportIndex].bottom;
        gDPPipeSync(gRegionAllocPtr++);
        gDPSetCycleType(gRegionAllocPtr++, G_CYC_1CYCLE);
        gDPSetRenderMode(gRegionAllocPtr++, G_RM_OPA_SURF, G_RM_OPA_SURF2);
        gDPSetCombineMode(gRegionAllocPtr++, G_CC_PRIMITIVE, G_CC_PRIMITIVE);
        gDPSetPrimColor(gRegionAllocPtr++, 0, 0, 16, 20, 36, 255);
        gDPFillRectangle(gRegionAllocPtr++, left - 1, top - 1, right + 1, top);
        gDPFillRectangle(gRegionAllocPtr++, left - 1, bottom, right + 1, bottom + 1);
        gDPFillRectangle(gRegionAllocPtr++, left - 1, top, left, bottom);
        gDPFillRectangle(gRegionAllocPtr++, right, top, right + 1, bottom);
        gSPDisplayList(gRegionAllocPtr++, gMenuRenderModeResetDl);
    }
    drawScaledAssetTableSprite(-PIP_WIDTH / 2 - 4, PIP_HEIGHT / 2 - 20,
                               getRelocatableHeapBlockBase(RACE_HUD_POPUP_FONT_HANDLE),
                               gRacePlayers[viewportIndex].state.rankIndex, 1);
    initMenuAsciiFontTexture();
    x = -(length * 8) / 2;
    for (i = 0; i < length; i++) {
        if (name[i] != ' ') {
            drawMenuAsciiCharImpl(x, -PIP_HEIGHT / 2 + 2, (u8)name[i], 2);
        }
        x += 8;
    }
    gEXSetRectAlign(gRegionAllocPtr++, G_EX_ORIGIN_NONE, G_EX_ORIGIN_NONE, 0, 0, 0, 0);
    gMenuViewportCenterX = savedCenterX;
    gMenuViewportWidth = savedWidth;
}

#undef VIEWPORT_COUNT
