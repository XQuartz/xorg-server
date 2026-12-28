/*
 * Darwin event queue and event handling
 *
 * Copyright 2007-2008 Apple Inc.
 * Copyright 2004 Kaleb S. KEITHLEY. All Rights Reserved.
 * Copyright (c) 2002-2004 Torrey T. Lyons. All Rights Reserved.
 *
 * This file is based on mieq.c by Keith Packard,
 * which contains the following copyright:
 * Copyright 1990, 1998  The Open Group
 *
 *
 * Copyright (c) 2002-2012 Apple Inc. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation files
 * (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT.  IN NO EVENT SHALL THE ABOVE LISTED COPYRIGHT
 * HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above
 * copyright holders shall not be used in advertising or otherwise to
 * promote the sale, use or other dealings in this Software without
 * prior written authorization.
 */

#include "xqSanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <X11/X.h>
#include <X11/Xmd.h>
#include <X11/Xproto.h>
#include "misc.h"
#include "windowstr.h"
#include "pixmapstr.h"
#include "inputstr.h"
#include "inpututils.h"
#include "eventstr.h"
#include "mi.h"
#include "scrnintstr.h"
#include "mipointer.h"
#include "os.h"
#include "exglobals.h"

#include "xqDDX.h"
#include "xqKeyboard.h"
#include "xqRandR.h"
#include "xqEventQueue.h"

#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>

#include <IOKit/hidsystem/IOLLEvent.h>

#include <X11/extensions/applewmconst.h>
#include "applewmExt.h"
#include "xqEvent.h"

int xqAllModifierFlags = 0;  // last known modifier state
int xqAllModifierMask = 0;
int xqX11ModifierMask = 0;

#define FD_ADD_MAX 128
static int fd_add[FD_ADD_MAX];
static int fd_add_count = 0;
static pthread_mutex_t fd_add_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fd_add_ready_cond = PTHREAD_COND_INITIALIZER;
static pthread_t fd_add_tid = NULL;

static BOOL mieqInitialized;
static pthread_mutex_t mieqInitializedMutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mieqInitializedCond = PTHREAD_COND_INITIALIZER;

_X_NOTSAN
extern inline void
xqWaitForMieqInit(void)
{
    if (!mieqInitialized) {
        pthread_mutex_lock(&mieqInitializedMutex);
        while (!mieqInitialized) {
            pthread_cond_wait(&mieqInitializedCond, &mieqInitializedMutex);
        }
        pthread_mutex_unlock(&mieqInitializedMutex);
    }
}

_X_NOTSAN
static inline void
xqSignalMieqInit(void)
{
    pthread_mutex_lock(&mieqInitializedMutex);
    mieqInitialized = TRUE;
    pthread_cond_broadcast(&mieqInitializedCond);
    pthread_mutex_unlock(&mieqInitializedMutex);
}

/*** Pthread Magics ***/
static pthread_t
create_thread(void *(*func)(void *), void *arg)
{
    pthread_attr_t attr;
    pthread_t tid;

    pthread_attr_init(&attr);
    pthread_attr_setscope(&attr, PTHREAD_SCOPE_SYSTEM);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (&pthread_attr_set_qos_class_np) {
        pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INITIATED, 0);
    }
    pthread_create(&tid, &attr, func, arg);
    pthread_attr_destroy(&attr);

    return tid;
}

/*
 * xqPressModifierKey
 * Press or release the given modifier key (one of NX_MODIFIERKEY_* constants)
 */
static void
xqPressModifierKey(int pressed, int key)
{
    int keycode = xqModifierNXKeyToNXKeycode(key, 0);

    if (keycode == 0) {
        ErrorF("xqPressModifierKey bad keycode: key=%d\n", key);
        return;
    }

    xqSendKeyboardEvents(pressed, keycode);
}

/*
 * xqUpdateModifiers
 *  Send events to update the modifier state.
 */

static int xqX11ModifierMaskList[] = {
#ifdef NX_DEVICELCMDKEYMASK
    NX_DEVICELCTLKEYMASK,   NX_DEVICERCTLKEYMASK,
    NX_DEVICELSHIFTKEYMASK, NX_DEVICERSHIFTKEYMASK,
    NX_DEVICELCMDKEYMASK,   NX_DEVICERCMDKEYMASK,
    NX_DEVICELALTKEYMASK,   NX_DEVICERALTKEYMASK,
#else
    NX_CONTROLMASK,         NX_SHIFTMASK,          NX_COMMANDMASK,
    NX_ALTERNATEMASK,
#endif
    NX_ALPHASHIFTMASK,
    0
};

static int xqAllModifierMaskAdditions[] = { NX_SECONDARYFNMASK, 0 };

static void
xqUpdateModifiers(int pressed,                    // KeyPress or KeyRelease
                  int flags)                      // modifier flags that have changed
{
    int *f;
    int key;

    /* Capslock is special.  This mask is the state of capslock (on/off),
     * not the state of the button.  Hopefully we can find a better solution.
     */
    if (NX_ALPHASHIFTMASK & flags) {
        xqPressModifierKey(KeyPress, NX_MODIFIERKEY_ALPHALOCK);
        xqPressModifierKey(KeyRelease, NX_MODIFIERKEY_ALPHALOCK);
    }

    for (f = xqX11ModifierMaskList; *f; f++)
        if (*f & flags && *f != NX_ALPHASHIFTMASK) {
            key = xqModifierNXMaskToNXKey(*f);
            if (key == -1)
                ErrorF("xqUpdateModifiers: Unsupported NXMask: 0x%x\n",
                       *f);
            else
                xqPressModifierKey(pressed, key);
        }
}

/* A display that wakes or re-attaches reports a series of changes, and the first ones can describe a layout with a
 * display missing. Act once, after a quiet period, so that clients see only the final layout. The delay has a limit,
 * so that a display that keeps changing still gets handled.
 */
#define DISPLAY_CHANGE_QUIET_MS 100
#define DISPLAY_CHANGE_MAX_MS   5000

static OsTimerPtr displayChangeTimer;
static CARD32 displayChangeFirst;
static Bool displayChangePending;

static CARD32
xqDisplayChangeTimer(OsTimerPtr timer, CARD32 now, void *arg)
{
    displayChangePending = FALSE;

    xqUpdateScreens();

    /* Update our RandR info */
    xqRandRUpdateFakeModes(TRUE);

    return 0;
}

static void
xqDisplayChanged(CARD32 now)
{
    CARD32 elapsed, delay = DISPLAY_CHANGE_QUIET_MS;

    if (!displayChangePending) {
        displayChangePending = TRUE;
        displayChangeFirst = now;
    }

    elapsed = now - displayChangeFirst;
    if (elapsed >= DISPLAY_CHANGE_MAX_MS)
        delay = 0;
    else if (delay > DISPLAY_CHANGE_MAX_MS - elapsed)
        delay = DISPLAY_CHANGE_MAX_MS - elapsed;

    /* A delay of zero would cancel the timer. */
    if (delay == 0)
        delay = 1;

    /* Setting the timer again replaces the previous deadline. */
    displayChangeTimer = TimerSet(displayChangeTimer, 0, delay, xqDisplayChangeTimer, NULL);
}

/* Generic handler for Xquartz-specific events.  When possible, these should
   be moved into their own individual functions and set as handlers using
   mieqSetHandler. */

static void
xqMieqEventHandler(int screenNum, InternalEvent *ie, DeviceIntPtr dev)
{
    XQuartzEvent *e = &(ie->xquartz_event);

    switch (e->subtype) {
    case XQEventControllerNotify:
        XQ_DEBUG_LOG("XQEventControllerNotify\n");
        xqAppleWMSendEvent(AppleWMControllerNotify,
                           AppleWMControllerNotifyMask,
                           e->data[0],
                           e->data[1]);
        break;

    case XQEventPasteboardNotify:
        XQ_DEBUG_LOG("XQEventPasteboardNotify\n");
        xqAppleWMSendEvent(AppleWMPasteboardNotify,
                           AppleWMPasteboardNotifyMask,
                           e->data[0],
                           e->data[1]);
        break;

    case XQEventActivate:
        XQ_DEBUG_LOG("XQEventActivate\n");
        xqShow();
        xqAppleWMSendEvent(AppleWMActivationNotify,
                           AppleWMActivationNotifyMask,
                           AppleWMIsActive, 0);
        break;

    case XQEventDeactivate:
        XQ_DEBUG_LOG("XQEventDeactivate\n");
        xqAppleWMSendEvent(AppleWMActivationNotify,
                           AppleWMActivationNotifyMask,
                           AppleWMIsInactive, 0);
        xqHide();
        break;

    case XQEventReloadPreferences:
        XQ_DEBUG_LOG("XQEventReloadPreferences\n");
        xqAppleWMSendEvent(AppleWMActivationNotify,
                           AppleWMActivationNotifyMask,
                           AppleWMReloadPreferences, 0);
        break;

    case XQEventToggleFullscreen:
        XQ_DEBUG_LOG("XQEventToggleFullscreen\n");
        if (xqIsRootless)
            ErrorF(
                "Ignoring XQEventToggleFullscreen because of rootless mode.");
        else
            xqRandRToggleFullscreen();
        break;

    case XQEventSetRootless:
        XQ_DEBUG_LOG("XQEventSetRootless\n");
        if (e->data[0]) {
            xqRandRSetFakeRootless();
        }
        else {
            xqRandRSetFakeFullscreen(FALSE);
        }
        break;

    case XQEventSetRootClip:
        xqSetRootClip(e->data[0]);
        break;

    case XQEventQuit:
        GiveUp(0);
        break;

    case XQEventSpaceChanged:
        XQ_DEBUG_LOG("XQEventSpaceChanged\n");
        xqSpaceChanged(e->data[0]);
        break;

    case XQEventListenOnOpenFD:
        ErrorF("Calling ListenOnOpenFD() for new fd: %d\n", (int)e->data[0]);
        ListenOnOpenFD((int)e->data[0], 1);
        break;

    case XQEventReloadKeymap:
        xqKeyboardReloadHandler();
        break;

    case XQEventReloadKeyRepeat:
        XQ_DEBUG_LOG("XQEventReloadKeyRepeat\n");
        xqKeyboardReloadRepeat();
        break;

    case XQEventDisplayChanged:
        XQ_DEBUG_LOG("XQEventDisplayChanged\n");
        xqDisplayChanged(GetTimeInMillis());
        break;

    default:
        if (!xqDDXEventHandler(screenNum, e, dev))
            ErrorF("Unknown application defined event type %d.\n", e->subtype);
    }
}

void
xqListenOnOpenFD(int fd)
{
    ErrorF("xqListenOnOpenFD: %d\n", fd);

    pthread_mutex_lock(&fd_add_lock);
    if (fd_add_count < FD_ADD_MAX)
        fd_add[fd_add_count++] = fd;
    else
        ErrorF("FD Addition buffer at max.  Dropping fd addition request.\n");

    pthread_cond_broadcast(&fd_add_ready_cond);
    pthread_mutex_unlock(&fd_add_lock);
}

static void *
xqProcessFDAdditionQueueThread(void *args)
{
    /* TODO: Possibly adjust this to no longer be a race... maybe trigger this
     *       once a client connects and claims to be the WM.
     *
     * From ajax:
     * There's already an internal callback chain for setting selection [in 1.5]
     * ownership.  See the CallSelectionCallback at the bottom of
     * ProcSetSelectionOwner, and xfixes/select.c for an example of how to hook
     * into it.
     */

    struct timespec sleep_for;
    struct timespec sleep_remaining;

    sleep_for.tv_sec = 3;
    sleep_for.tv_nsec = 0;

    ErrorF(
        "X11.app: xqProcessFDAdditionQueueThread: Sleeping to allow xinitrc to catchup.\n");
    while (nanosleep(&sleep_for, &sleep_remaining) != 0) {
        sleep_for = sleep_remaining;
    }

    pthread_mutex_lock(&fd_add_lock);
    while (true) {
        while (fd_add_count) {
            xqSendDDXEvent(XQEventListenOnOpenFD, 1,
                           fd_add[--fd_add_count]);
        }
        pthread_cond_wait(&fd_add_ready_cond, &fd_add_lock);
    }

    return NULL;
}

Bool
xqEQInit(void)
{
    int *p;

    for (p = xqX11ModifierMaskList; *p; p++) {
        xqX11ModifierMask |= *p;
    }

    xqAllModifierMask = xqX11ModifierMask;
    for (p = xqAllModifierMaskAdditions; *p; p++) {
        xqAllModifierMask |= *p;
    }

    /* The server frees its timers at reset. */
    displayChangeTimer = NULL;
    displayChangePending = FALSE;

    mieqInit();
    mieqSetHandler(ET_XQuartz, xqMieqEventHandler);

    if (!fd_add_tid)
        fd_add_tid = create_thread(xqProcessFDAdditionQueueThread, NULL);

    xqSignalMieqInit();

    return TRUE;
}

void
xqEQFini(void)
{
    mieqFini();
}

/*
 * ProcessInputEvents
 *  Read and process events from the event queue until it is empty.
 */
void
ProcessInputEvents(void)
{
    char nullbyte;
    int x = sizeof(nullbyte);

    mieqProcessInputEvents();

    // Empty the signaling pipe
    while (x == sizeof(nullbyte)) {
        x = read(xqEventReadFD, &nullbyte, sizeof(nullbyte));
    }
}

/* Sends a null byte down xqEventWriteFD, which will cause the
   Dispatch() event loop to check out event queue */
static void
xqPokeEQ(void)
{
    char nullbyte = 0;
    //  <daniels> oh, i ... er ... christ.
    write(xqEventWriteFD, &nullbyte, sizeof(nullbyte));
}

void
xqInputReleaseButtonsAndKeys(DeviceIntPtr pDev)
{
    input_lock();
    {
        int i;
        if (pDev->button) {
            for (i = 0; i < pDev->button->numButtons; i++) {
                if (BitIsOn(pDev->button->down, i)) {
                    QueuePointerEvents(pDev, ButtonRelease, i,
                                       POINTER_ABSOLUTE,
                                       NULL);
                }
            }
        }

        if (pDev->key) {
            for (i = 0; i < XQ_NUM_KEYCODES; i++) {
                if (BitIsOn(pDev->key->down, i + XQ_MIN_KEYCODE)) {
                    QueueKeyboardEvents(pDev, KeyRelease, i + XQ_MIN_KEYCODE);
                }
            }
        }
        xqPokeEQ();
    } input_unlock();
}

void
xqSendTabletEvents(DeviceIntPtr pDev, int ev_type, int ev_button,
                   double pointer_x, double pointer_y,
                   double pressure, double tilt_x,
                   double tilt_y)
{
    ScreenPtr screen;
    ValuatorMask valuators;

    screen = miPointerGetScreen(pDev);
    if (!screen) {
        XQ_DEBUG_LOG("%s called before screen was initialized\n",
                     __FUNCTION__);
        return;
    }

    /* Fix offset between darwin and X screens */
    pointer_x -= xqMainScreenX + screen->x;
    pointer_y -= xqMainScreenY + screen->y;

    /* Adjust our pointer location to the [0,1] range */
    pointer_x = pointer_x / (double)screenInfo.width;
    pointer_y = pointer_y / (double)screenInfo.height;

    valuator_mask_zero(&valuators);
    valuator_mask_set_double(&valuators, 0, XQ_VALUATOR_LIMIT * pointer_x);
    valuator_mask_set_double(&valuators, 1, XQ_VALUATOR_LIMIT * pointer_y);
    valuator_mask_set_double(&valuators, 2, XQ_VALUATOR_LIMIT * pressure);
    valuator_mask_set_double(&valuators, 3, XQ_VALUATOR_LIMIT * tilt_x);
    valuator_mask_set_double(&valuators, 4, XQ_VALUATOR_LIMIT * tilt_y);

    input_lock();
    {
        if (ev_type == ProximityIn || ev_type == ProximityOut) {
            QueueProximityEvents(pDev, ev_type, &valuators);
        } else {
            QueuePointerEvents(pDev, ev_type, ev_button, POINTER_ABSOLUTE,
                               &valuators);
        }
        xqPokeEQ();
    } input_unlock();
}

void
xqSendPointerEvents(DeviceIntPtr pDev, int ev_type, int ev_button,
                    double pointer_x, double pointer_y,
                    double pointer_dx, double pointer_dy)
{
    static int xqFakeMouseButtonDown = 0;
    ScreenPtr screen;
    ValuatorMask valuators;

    screen = miPointerGetScreen(pDev);
    if (!screen) {
        XQ_DEBUG_LOG("%s called before screen was initialized\n",
                     __FUNCTION__);
        return;
    }

    /* Handle fake click */
    if (ev_type == ButtonPress && xqFakeButtons && ev_button == 1) {
        if (xqFakeMouseButtonDown != 0) {
            /* We're currently "down" with another button, so release it first */
            xqSendPointerEvents(pDev, ButtonRelease,
                                xqFakeMouseButtonDown,
                                pointer_x, pointer_y, 0.0, 0.0);
            xqFakeMouseButtonDown = 0;
        }
        if (xqAllModifierFlags & xqFakeMouse2Mask) {
            ev_button = 2;
            xqFakeMouseButtonDown = 2;
            xqUpdateModKeys(
                xqAllModifierFlags & ~xqFakeMouse2Mask);
        }
        else if (xqAllModifierFlags & xqFakeMouse3Mask) {
            ev_button = 3;
            xqFakeMouseButtonDown = 3;
            xqUpdateModKeys(
                xqAllModifierFlags & ~xqFakeMouse3Mask);
        }
    }

    if (ev_type == ButtonRelease && ev_button == 1) {
        if (xqFakeMouseButtonDown) {
            ev_button = xqFakeMouseButtonDown;
        }

        if (xqFakeMouseButtonDown == 2) {
            xqUpdateModKeys(
                xqAllModifierFlags & ~xqFakeMouse2Mask);
        }
        else if (xqFakeMouseButtonDown == 3) {
            xqUpdateModKeys(
                xqAllModifierFlags & ~xqFakeMouse3Mask);
        }

        xqFakeMouseButtonDown = 0;
    }

    /* Fix offset between darwin and X screens */
    pointer_x -= xqMainScreenX + screen->x;
    pointer_y -= xqMainScreenY + screen->y;

    valuator_mask_zero(&valuators);
    valuator_mask_set_double(&valuators, 0, pointer_x);
    valuator_mask_set_double(&valuators, 1, pointer_y);

    if (ev_type == MotionNotify) {
        if (pointer_dx != 0.0)
            valuator_mask_set_double(&valuators, 2, pointer_dx);
        if (pointer_dy != 0.0)
            valuator_mask_set_double(&valuators, 3, pointer_dy);
    }

    input_lock();
    {
        QueuePointerEvents(pDev, ev_type, ev_button, POINTER_ABSOLUTE,
                           &valuators);
        xqPokeEQ();
    } input_unlock();
}

void
xqSendKeyboardEvents(int ev_type, int keycode)
{
    input_lock();
    {
        QueueKeyboardEvents(xqKeyboard, ev_type, keycode + XQ_MIN_KEYCODE);
        xqPokeEQ();
    } input_unlock();
}

/* Send the appropriate number of button clicks to emulate scroll wheel */
void
xqSendScrollEvents(double scroll_x, double scroll_y) {
    ScreenPtr screen;
    ValuatorMask valuators;

    screen = miPointerGetScreen(xqPointer);
    if (!screen) {
        XQ_DEBUG_LOG(
            "xqSendScrollEvents called before screen was initialized\n");
        return;
    }

    valuator_mask_zero(&valuators);
    valuator_mask_set_double(&valuators, 4, scroll_y);
    valuator_mask_set_double(&valuators, 5, scroll_x);

    input_lock();
    {
        QueuePointerEvents(xqPointer, MotionNotify, 0,
                           POINTER_RELATIVE, &valuators);
        xqPokeEQ();
    } input_unlock();
}

/* Send the appropriate KeyPress/KeyRelease events to GetKeyboardEvents to
   reflect changing modifier flags (alt, control, meta, etc) */
void
xqUpdateModKeys(int flags)
{
    xqUpdateModifiers(
        KeyRelease, xqAllModifierFlags & ~flags &
        xqX11ModifierMask);
    xqUpdateModifiers(
        KeyPress, ~xqAllModifierFlags & flags &
        xqX11ModifierMask);
    xqAllModifierFlags = flags;
}

/*
 * xqSendDDXEvent
 *  Send the X server thread a message by placing it on the event queue.
 */
void
xqSendDDXEvent(int type, int argc, ...)
{
    XQuartzEvent e;
    int i;
    va_list args;

    memset(&e, 0, sizeof(e));
    e.header = ET_Internal;
    e.type = ET_XQuartz;
    e.length = sizeof(e);
    e.time = GetTimeInMillis();
    e.subtype = type;

    if (argc > 0 && argc < XQUARTZ_EVENT_MAXARGS) {
        va_start(args, argc);
        for (i = 0; i < argc; i++)
            e.data[i] = (uint32_t)va_arg(args, uint32_t);
        va_end(args);
    }

    xqWaitForMieqInit();

    input_lock();
    {
        mieqEnqueue(NULL, (InternalEvent *)&e);
        xqPokeEQ();
    } input_unlock();
}
