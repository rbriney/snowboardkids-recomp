#include "patches.h"

#include "game/audio/audio_engine.h"
#include "game/audio/sound_manager.h"
#include "game/engine/frame_render_task.h"
#include "game/engine/game_task_scheduler.h"
#include "game/engine/system_render.h"
#include "game/engine/system_runtime.h"
#include "game/menu/main_menu/controller_main_menu_flow.h"

// The game's main thread polls its three message queues without ever blocking. On the N64 nothing else needed the CPU;
// here it kept one core fully busy between frames, which drains a phone's battery.

// Sleeps until a message arrives from outside the game's threads. Native side: src/game/recomp_api.cpp.
extern void recomp_wait_for_message(void);
void initGameSystems(void); // system_boot.h also declares main, which clang rejects

// Returns 0 once a message has been received from one of the queues.
static s32 receiveMainMessage(OSMesg *msg) {
    if ((osRecvMesg(&gFramebufferRenderDoneQueue, msg, OS_MESG_NOBLOCK) != 0) &&
        (osRecvMesg(&gControllerInputUpdateQueue, msg, OS_MESG_NOBLOCK) != 0) &&
        (osRecvMesg(&gSchedulerClientQueue, msg, OS_MESG_NOBLOCK) != 0)) {
        // Another game thread may have filled a queue that was already checked; only sleep if all are still empty.
        if ((gFramebufferRenderDoneQueue.validCount == 0) && (gControllerInputUpdateQueue.validCount == 0) &&
            (gSchedulerClientQueue.validCount == 0)) {
            recomp_wait_for_message();
        }
        return -1;
    }
    return 0;
}

static void serviceAllRumbleMotors(void) {
    serviceRumbleMotorRequest(0);
    serviceRumbleMotorRequest(1);
    serviceRumbleMotorRequest(2);
    serviceRumbleMotorRequest(3);
}

static void initAllRumbleMotors(void) {
    requestRumbleMotorInit(0);
    requestRumbleMotorInit(1);
    requestRumbleMotorInit(2);
    requestRumbleMotorInit(3);
}

RECOMP_PATCH void gameThreadMain(void *arg0) {
    OSMesg msg = NULL;
    s32 skipGameUpdate = 0;
    s32 done = 0;

    initGameSystems();

    while (!done) {
        // @recomp Sleep while there is nothing to do instead of polling.
        if (receiveMainMessage(&msg) != 0) {
            continue;
        }

        switch (*(s16 *)msg) {
            case 1:
                gLastSchedulerRetraceCounter = gRetraceCounter;
                if (skipGameUpdate == 0) {
                    skipGameUpdate = 1;
                    updateGameTaskScheduler();
                    updateSoundManager();
                    serviceAllRumbleMotors();
                    requestControllerRead();
                } else {
                    skipGameUpdate = 0;
                }
                break;
            case 5:
                gPendingFramebufferSwapCount++;
                gFrameRenderTasks[0].status = gFrameRenderTaskStatuses[0][0] & 0xFFFE;
                break;
            case 6:
                gPendingFramebufferSwapCount++;
                gFrameRenderTasks[1].status = gFrameRenderTaskStatuses[1][0] & 0xFFFE;
                break;
            case 3:
                done = 1;
                break;
            case 9:
                updateControllerInputState();
                break;
        }
    }

    fadeOutAllMusicSequences();
    osViBlack(1);
    initAllRumbleMotors();
    serviceAllRumbleMotors();
    initAllRumbleMotors();
    serviceAllRumbleMotors();
    initAllRumbleMotors();
    serviceAllRumbleMotors();

    while (1) {
        do {
            while (receiveMainMessage(&msg) != 0) {
            }
        } while (*(s16 *)msg != 1);
        initAllRumbleMotors();
        serviceAllRumbleMotors();
    }
}
