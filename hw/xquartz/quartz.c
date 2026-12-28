/*
 *
 * Quartz-specific support for the Darwin X Server
 *
 * Copyright (c) 2002-2012 Apple Inc. All rights reserved.
 * Copyright (c) 2001-2004 Greg Parker and Torrey T. Lyons.
 *                 All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE ABOVE LISTED COPYRIGHT HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above copyright
 * holders shall not be used in advertising or otherwise to promote the sale,
 * use or other dealings in this Software without prior written authorization.
 */

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include "quartzRandR.h"
#include "inputstr.h"
#include "quartz.h"
#include "darwin.h"
#include "darwinEvents.h"
#include "pseudoramiX.h"
#include "extension.h"
#include "nonsdk_extinit.h"
#include "glx_extinit.h"
#define _APPLEWM_SERVER_
#include "applewmExt.h"

#include "X11Application.h"

#include <X11/extensions/applewmconst.h>

// X headers
#include "scrnintstr.h"
#include "windowstr.h"
#include "colormapst.h"
#include "globals.h"
#include "mi.h"

// System headers
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <libkern/OSAtomic.h>
#include <signal.h>

// These are vended by the Objective-C runtime, but they are unfortunately
// not available as API in the macOS SDK.  We are following suit with swift
// and clang in declaring them inline here.  They cannot be removed or changed
// in the OS without major bincompat ramifications.
//
// These were added in macOS 10.7.
void * _Nonnull objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void * _Nonnull context);

DevPrivateKeyRec quartzScreenKeyRec;
int aquaMenuBarHeight = 0;
static void
defaultInitInput(int argc, char **argv)
{
    (void)argc;
    (void)argv;
}

static void
defaultShowFullscreen(Bool state)
{
    (void)state;
}

static void
defaultSetRootless(Bool state)
{
    (void)state;
    QuartzUpdateScreens();
}

static Bool
defaultModeEventHandler(int screenNum, struct _XQuartzEvent *e,
                        DeviceIntPtr dev)
{
    (void)screenNum;
    (void)e;
    (void)dev;
    return FALSE;
}

static void
defaultAccessibilityInit(void)
{
}

static void
defaultAccessibilityWindowsChanged(void)
{
}

static void
defaultAccessibilityFlush(void *pTimeout)
{
    (void)pTimeout;
}

static Bool
defaultIsSymbolicHotkeyEvent(const void *eventRef)
{
    (void)eventRef;
    return FALSE;
}

static Bool
defaultIsX11Window(int windowNumber)
{
    (void)windowNumber;
    return FALSE;
}

static Bool
defaultActivateWindow(int windowNumber)
{
    (void)windowNumber;
    return FALSE;
}

static Bool
defaultIsPointInX11Window(int x, int y)
{
    (void)x;
    (void)y;
    return TRUE;
}

static void
defaultHideWindows(Bool hide)
{
    (void)hide;
}

static Bool
defaultAttachGLContext(void *glContext, DrawablePtr pDrawable)
{
    (void)glContext;
    (void)pDrawable;
    return FALSE;
}

static void
defaultDetachGLContext(void *glContext)
{
    (void)glContext;
}

static QuartzModeProcsRec quartzActiveProcs = {
    .InitInput = defaultInitInput,
    .ShowFullscreen = defaultShowFullscreen,
    .SetRootless = defaultSetRootless,
    .ModeEventHandler = defaultModeEventHandler,
    .AccessibilityInit = defaultAccessibilityInit,
    .AccessibilityWindowsChanged = defaultAccessibilityWindowsChanged,
    .AccessibilityFlush = defaultAccessibilityFlush,
    .IsSymbolicHotkeyEvent = defaultIsSymbolicHotkeyEvent,
    .IsX11Window = defaultIsX11Window,
    .ActivateWindow = defaultActivateWindow,
    .IsPointInX11Window = defaultIsPointInX11Window,
    .HideWindows = defaultHideWindows,
    .AttachGLContext = defaultAttachGLContext,
    .DetachGLContext = defaultDetachGLContext,
};
static Bool quartzModeRegistered = FALSE;

QuartzModeProcsPtr quartzProcs = &quartzActiveProcs;

static Bool
quartzValidateRequiredProcs(const QuartzModeProcsRec *procs)
{
    return procs != NULL &&
           procs->DisplayInit != NULL &&
           procs->AddScreen != NULL &&
           procs->SetupScreen != NULL &&
           procs->InitCursor != NULL &&
           procs->SuspendScreen != NULL &&
           procs->ResumeScreen != NULL &&
           procs->AddPseudoramiXScreens != NULL &&
           procs->UpdateScreen != NULL;
}

Bool
QuartzRegisterModeProcs(const QuartzModeProcsRec *procs)
{
    if (!quartzValidateRequiredProcs(procs))
        return FALSE;

    quartzActiveProcs = *procs;

    if (!quartzActiveProcs.InitInput)
        quartzActiveProcs.InitInput = defaultInitInput;
    if (!quartzActiveProcs.ShowFullscreen)
        quartzActiveProcs.ShowFullscreen = defaultShowFullscreen;
    if (!quartzActiveProcs.SetRootless)
        quartzActiveProcs.SetRootless = defaultSetRootless;
    if (!quartzActiveProcs.ModeEventHandler)
        quartzActiveProcs.ModeEventHandler = defaultModeEventHandler;
    if (!quartzActiveProcs.AccessibilityInit)
        quartzActiveProcs.AccessibilityInit = defaultAccessibilityInit;
    if (!quartzActiveProcs.AccessibilityWindowsChanged)
        quartzActiveProcs.AccessibilityWindowsChanged = defaultAccessibilityWindowsChanged;
    if (!quartzActiveProcs.AccessibilityFlush)
        quartzActiveProcs.AccessibilityFlush = defaultAccessibilityFlush;
    if (!quartzActiveProcs.IsSymbolicHotkeyEvent)
        quartzActiveProcs.IsSymbolicHotkeyEvent = defaultIsSymbolicHotkeyEvent;
    if (!quartzActiveProcs.IsX11Window)
        quartzActiveProcs.IsX11Window = defaultIsX11Window;
    if (!quartzActiveProcs.ActivateWindow)
        quartzActiveProcs.ActivateWindow = defaultActivateWindow;
    if (!quartzActiveProcs.IsPointInX11Window)
        quartzActiveProcs.IsPointInX11Window = defaultIsPointInX11Window;
    if (!quartzActiveProcs.HideWindows)
        quartzActiveProcs.HideWindows = defaultHideWindows;
    if (!quartzActiveProcs.AttachGLContext)
        quartzActiveProcs.AttachGLContext = defaultAttachGLContext;
    if (!quartzActiveProcs.DetachGLContext)
        quartzActiveProcs.DetachGLContext = defaultDetachGLContext;

    quartzProcs = &quartzActiveProcs;
    quartzModeRegistered = TRUE;
    return TRUE;
}

Bool XQuartzUsingCDP = FALSE;
Bool XQuartzInternalWMEnabled = TRUE;
Bool XQuartzHiDPIEnabled = FALSE;
int XQuartzMaxBackingScale = 1;
int XQuartzBackingScale = 1;

#ifdef HAVE_XQUARTZ_CDP
extern Bool CDPModeBundleInit(void);
#endif

Bool
QuartzSelectModeBundle(Bool preferCDP)
{
    XQuartzUsingCDP = FALSE;

#ifdef HAVE_XQUARTZ_CDP
#ifdef HAVE_XQUARTZ_XPR
    if (preferCDP) {
        if (CDPModeBundleInit()) {
            XQuartzUsingCDP = TRUE;
            return TRUE;
        }
        ErrorF("CDP backend unavailable; falling back to xpr.\n");
    }
    return QuartzModeBundleInit();
#else
    (void)preferCDP;
    if (CDPModeBundleInit()) {
        XQuartzUsingCDP = TRUE;
        return TRUE;
    }
    return FALSE;
#endif
#elif defined(HAVE_XQUARTZ_XPR)
    (void)preferCDP;
    return QuartzModeBundleInit();
#else
    (void)preferCDP;
    return FALSE;
#endif
}

const char             *quartzOpenGLBundle = NULL;

/* These are initialized by X11Application with default values set in NSUserDefaults+XQuartzDefaults */
Bool XQuartzFullscreenDisableHotkeys;
Bool XQuartzOptionSendsAlt;
Bool XQuartzEnableKeyEquivalents;
Bool XQuartzFullscreenMenu;
Bool XQuartzRootlessDefault;

Bool XQuartzFullscreenVisible = FALSE;
Bool XQuartzIsRootless = TRUE;
Bool XQuartzServerVisible = FALSE;

int32_t XQuartzShieldingWindowLevel = 0;

/*
   ===========================================================================

   Screen functions

   ===========================================================================
 */

/*
 * QuartzAddScreen
 *  Do mode dependent initialization of each screen for Quartz.
 */
Bool
QuartzAddScreen(int index,
                ScreenPtr pScreen)
{
    // The clang static analyzer thinks we leak displayInfo here
#ifndef __clang_analyzer__
    // allocate space for private per screen Quartz specific storage
    QuartzScreenPtr displayInfo = calloc(1, sizeof(QuartzScreenRec));

    // QUARTZ_PRIV(pScreen) = displayInfo;
    dixSetPrivate(&pScreen->devPrivates, quartzScreenKey, displayInfo);
#endif /* __clang_analyzer__ */

    // do Quartz mode specific initialization
    return quartzProcs->AddScreen(index, pScreen);
}

/*
 * QuartzSetupScreen
 *  Finalize mode specific setup of each screen.
 */
Bool
QuartzSetupScreen(int index,
                  ScreenPtr pScreen)
{
    // do Quartz mode specific setup
    if (!quartzProcs->SetupScreen(index, pScreen))
        return FALSE;

    // setup cursor support
    if (!quartzProcs->InitCursor(pScreen))
        return FALSE;

#if defined(RANDR)
    Bool randrOk = XQuartzUsingCDP ? QuartzRandR12Init(pScreen)
                                   : QuartzRandRInit(pScreen);
    if (!randrOk) {
        DEBUG_LOG("Failed to init RandR extension.\n");
        return FALSE;
    }
#endif

    return TRUE;
}

/*
 * QuartzBlockHandler
 *  Clean out any autoreleased objects.
 */
static void
QuartzBlockHandler(void *blockData, void *pTimeout)
{
    static void *poolToken = NULL;

    if (poolToken) {
        objc_autoreleasePoolPop(poolToken);
    }
    poolToken = objc_autoreleasePoolPush();
    
    XQuartzPumpRunLoop();

    quartzProcs->AccessibilityFlush(pTimeout);
}

/*
 * QuartzWakeupHandler
 */
static void
QuartzWakeupHandler(void *blockData, int result)
{
    XQuartzPumpRunLoop();
}

/*
 * QuartzInitOutput
 *  Quartz display initialization.
 */
void
QuartzInitOutput(int argc,
                 char **argv)
{
    /* For XQuartz, we want to just use the default signal handler to work better with CrashTracer */
    signal(SIGSEGV, SIG_DFL);
    signal(SIGABRT, SIG_DFL);
    signal(SIGILL, SIG_DFL);
#ifdef SIGEMT
    signal(SIGEMT, SIG_DFL);
#endif
    signal(SIGFPE, SIG_DFL);
#ifdef SIGBUS
    signal(SIGBUS, SIG_DFL);
#endif
#ifdef SIGSYS
    signal(SIGSYS, SIG_DFL);
#endif
#ifdef SIGXCPU
    signal(SIGXCPU, SIG_DFL);
#endif
#ifdef SIGXFSZ
    signal(SIGXFSZ, SIG_DFL);
#endif

    if (!RegisterBlockAndWakeupHandlers(QuartzBlockHandler,
                                        QuartzWakeupHandler,
                                        NULL)) {
        FatalError("Could not register block and wakeup handlers.");
    }

    if (!dixRegisterPrivateKey(&quartzScreenKeyRec, PRIVATE_SCREEN, 0))
        FatalError("Failed to alloc quartz screen private.\n");

    if (!quartzModeRegistered || !quartzValidateRequiredProcs(quartzProcs)) {
        FatalError("Quartz mode procs are not initialized.\n");
    }

    // Do display mode specific initialization
    quartzProcs->DisplayInit();
    quartzProcs->AccessibilityInit();
}

/*
 * QuartzInitInput
 *  Inform the main thread the X server is ready to handle events.
 */
void
QuartzInitInput(int argc,
                char **argv)
{
    if (screenInfo.numScreens != 1)
        FatalError("XQuartz requires exactly one unified screen (got %d).\n",
                   screenInfo.numScreens);

#if defined(RANDR)
    if (noRRExtension)
        FatalError("XQuartz requires the RANDR extension.\n");
#endif

    X11ApplicationSetCanQuit(0);
    X11ApplicationServerReady();
    // Do final display mode specific initialization before handling events
    quartzProcs->InitInput(argc, argv);
}

void
QuartzUpdateScreens(void)
{
    ScreenPtr pScreen;
    WindowPtr pRoot;
    int x, y, width, height, sx, sy;
    xEvent e;
    BoxRec bounds;

    /* The global coordinates of every window change with the screen origins. */
    quartzProcs->AccessibilityWindowsChanged();

    pScreen = screenInfo.screens[0];

    if (XQuartzUsingCDP) {
        int count = 0;
        QuartzDisplayInfo *displays = QuartzEnumerateDisplays(pScreen, &count,
                                                              &x, &y, &width, &height);
        free(displays);
    } else {
        PseudoramiXResetScreens();
        quartzProcs->AddPseudoramiXScreens(&x, &y, &width, &height, pScreen);
    }

    pScreen->x = x;
    pScreen->y = y;
    pScreen->mmWidth = pScreen->mmWidth * ((double)width / pScreen->width);
    pScreen->mmHeight = pScreen->mmHeight * ((double)height / pScreen->height);
    pScreen->width = width;
    pScreen->height = height;

    DarwinAdjustScreenOrigins(&screenInfo);

    /* DarwinAdjustScreenOrigins or UpdateScreen may change pScreen->x/y,
     * so use it rather than x/y
     */
    sx = pScreen->x + darwinMainScreenX;
    sy = pScreen->y + darwinMainScreenY;

    /* Adjust the root window. */
    pRoot = pScreen->root;
    AppleWMSetScreenOrigin(pRoot);
    pScreen->ResizeWindow(pRoot, x - sx, y - sy, width, height, NULL);

    /* <rdar://problem/7770779> pointer events are clipped to old display region after display reconfiguration
     * http://xquartz.macosforge.org/trac/ticket/346
     */
    bounds.x1 = 0;
    bounds.x2 = width;
    bounds.y1 = 0;
    bounds.y2 = height;
    pScreen->ConstrainCursor(inputInfo.pointer, pScreen, &bounds);
    inputInfo.pointer->spriteInfo->sprite->physLimits = bounds;
    inputInfo.pointer->spriteInfo->sprite->hotLimits = bounds;

    DEBUG_LOG(
        "Root Window: %dx%d @ (%d, %d) darwinMainScreen (%d, %d) xy (%d, %d) dixScreenOrigins (%d, %d)\n",
        width, height, x - sx, y - sy, darwinMainScreenX, darwinMainScreenY,
        x, y,
        pScreen->x, pScreen->y);

    /* Send an event for the root reconfigure */
    e.u.u.type = ConfigureNotify;
    e.u.configureNotify.window = pRoot->drawable.id;
    e.u.configureNotify.aboveSibling = None;
    e.u.configureNotify.x = x - sx;
    e.u.configureNotify.y = y - sy;
    e.u.configureNotify.width = width;
    e.u.configureNotify.height = height;
    e.u.configureNotify.borderWidth = wBorderWidth(pRoot);
    e.u.configureNotify.override = pRoot->overrideRedirect;
    DeliverEvents(pRoot, &e, 1, NullWindow);

    quartzProcs->UpdateScreen(pScreen);

    /* PaintWindow needs to be called after UpdateScreen updates the screen pixmap */
    pScreen->PaintWindow(pRoot, &pRoot->borderClip, PW_BACKGROUND);

    /* Tell RandR about the new size and emit change events even if the bounding box is unchanged. */
    if (XQuartzUsingCDP)
        QuartzRandR12Update(pScreen);
    else
        RRScreenSizeNotify(pScreen);
    RRTellChanged(pScreen);
}

static void
pokeActivityCallback(CFRunLoopTimerRef timer, void *info)
{
    UpdateSystemActivity(OverallAct);
}

static void
QuartzScreenSaver(int state)
{
    static CFRunLoopTimerRef pokeActivityTimer = NULL;
    static CFRunLoopTimerContext pokeActivityContext =
    { 0, NULL, NULL, NULL, NULL };
    static OSSpinLock pokeActivitySpinLock = OS_SPINLOCK_INIT;

    OSSpinLockLock(&pokeActivitySpinLock);

    if (state) {
        if (pokeActivityTimer == NULL)
            goto QuartzScreenSaverEnd;

        CFRunLoopTimerInvalidate(pokeActivityTimer);
        CFRelease(pokeActivityTimer);
        pokeActivityTimer = NULL;
    }
    else {
        if (pokeActivityTimer != NULL)
            goto QuartzScreenSaverEnd;

        pokeActivityTimer = CFRunLoopTimerCreate(NULL,
                                                 CFAbsoluteTimeGetCurrent(),
                                                 30, 0, 0,
                                                 pokeActivityCallback,
                                                 &pokeActivityContext);
        if (pokeActivityTimer == NULL) {
            ErrorF("Unable to create pokeActivityTimer.\n");
            goto QuartzScreenSaverEnd;
        }

        CFRunLoopAddTimer(
            CFRunLoopGetMain(), pokeActivityTimer, kCFRunLoopCommonModes);
    }
QuartzScreenSaverEnd:
    OSSpinLockUnlock(&pokeActivitySpinLock);
}

void
QuartzShowFullscreen(Bool state)
{
    DEBUG_LOG("QuartzShowFullscreen: state=%d\n", state);

    if (XQuartzIsRootless) {
        ErrorF("QuartzShowFullscreen called while in rootless mode.\n");
        return;
    }

    QuartzScreenSaver(!state);

    if (XQuartzFullscreenVisible == state)
        return;

    XQuartzFullscreenVisible = state;

    quartzProcs->ShowFullscreen(XQuartzFullscreenVisible);

    /* Under cdp, NSWindow Fullscreen Space manages menu bar and Dock visibility per Space. */
    if (!XQuartzUsingCDP)
        X11ApplicationShowHideMenubar(!XQuartzFullscreenVisible);
}

void
QuartzSetRootless(Bool state)
{
    DEBUG_LOG("QuartzSetRootless state=%d\n", state);

    if (XQuartzIsRootless == state)
        return;

    if (state)
        QuartzShowFullscreen(FALSE);

    XQuartzIsRootless = state;

    quartzProcs->SetRootless(state);

    if (!XQuartzUsingCDP)
        X11ApplicationShowHideMenubar(TRUE);
}

/*
 * QuartzShow
 *  Show the X server on screen. Does nothing if already shown.
 *  Calls mode specific screen resume to restore the X clip regions
 *  (if needed) and the X server cursor state.
 */
void
QuartzShow(void)
{
    int i;

    if (XQuartzServerVisible)
        return;

    XQuartzServerVisible = TRUE;
    for (i = 0; i < screenInfo.numScreens; i++) {
        if (screenInfo.screens[i]) {
            quartzProcs->ResumeScreen(screenInfo.screens[i]);
        }
    }

    if (!XQuartzIsRootless && !XQuartzUsingCDP)
        QuartzShowFullscreen(TRUE);
}

/*
 * QuartzHide
 *  Remove the X server display from the screen. Does nothing if already
 *  hidden. Calls mode specific screen suspend to set X clip regions to
 *  prevent drawing (if needed) and restore the Aqua cursor.
 */
void
QuartzHide(void)
{
    int i;

    if (XQuartzServerVisible) {
        for (i = 0; i < screenInfo.numScreens; i++) {
            if (screenInfo.screens[i]) {
                quartzProcs->SuspendScreen(screenInfo.screens[i]);
            }
        }
    }

    if (!XQuartzIsRootless && !XQuartzUsingCDP)
        QuartzShowFullscreen(FALSE);
    XQuartzServerVisible = FALSE;
}

/*
 * QuartzSetRootClip
 *  Enable or disable rendering to the X screen.
 */
void
QuartzSetRootClip(int mode)
{
    int i;

    if (!XQuartzServerVisible)
        return;

    for (i = 0; i < screenInfo.numScreens; i++) {
        if (screenInfo.screens[i]) {
            SetRootClip(screenInfo.screens[i], mode);
        }
    }
}

/*
 * QuartzSpaceChanged
 *  Unmap offscreen windows, map onscreen windows
 */
void
QuartzSpaceChanged(uint32_t space_id)
{
    /* Do something special here, so we don't depend on quartz-wm for spaces to work... */
    DEBUG_LOG("Space Changed (%u) ... do something interesting...\n",
              space_id);
}

/*
 * QuartzCopyDisplayIDs
 *  Associate an X11 screen with one or more CoreGraphics display IDs by copying
 *  the list into a private array. Free the previously copied array, if present.
 */
void
QuartzCopyDisplayIDs(ScreenPtr pScreen,
                     int displayCount, CGDirectDisplayID *displayIDs)
{
    QuartzScreenPtr pQuartzScreen = QUARTZ_PRIV(pScreen);

    free(pQuartzScreen->displayIDs);
    if (displayCount) {
        size_t size = displayCount * sizeof(CGDirectDisplayID);
        pQuartzScreen->displayIDs = malloc(size);
        memcpy(pQuartzScreen->displayIDs, displayIDs, size);
    }
    else {
        pQuartzScreen->displayIDs = NULL;
    }
    pQuartzScreen->displayCount = displayCount;
}

CGRect
QuartzDisplayScreenBounds(CGDirectDisplayID id)
{
    CGRect frame;

    frame = CGDisplayBounds(id);

    DEBUG_LOG("    %dx%d @ (%d,%d).\n",
              (int)frame.size.width, (int)frame.size.height,
              (int)frame.origin.x, (int)frame.origin.y);

    Boolean ok;
    (void)CFPreferencesAppSynchronize(CFSTR("com.apple.spaces"));
    Boolean spacePerDisplay = !CFPreferencesGetAppBooleanValue(CFSTR("spans-displays"),
                                                               CFSTR("com.apple.spaces"),
                                                               &ok);
    if (!ok)
        spacePerDisplay = true;

    /* Remove menubar to help standard X11 window managers.
     * On Mavericks and later, the menu bar is on all displays when spans-displays is false or unset.
     */
    if (XQuartzIsRootless &&
        (spacePerDisplay || (frame.origin.x == 0 && frame.origin.y == 0))) {
        frame.origin.y += aquaMenuBarHeight;
        frame.size.height -= aquaMenuBarHeight;
    }

    DEBUG_LOG("    %dx%d @ (%d,%d).\n",
              (int)frame.size.width, (int)frame.size.height,
              (int)frame.origin.x, (int)frame.origin.y);

    return frame;
}

QuartzDisplayInfo *
QuartzEnumerateDisplays(ScreenPtr pScreen, int *outCount,
                        int *outX, int *outY, int *outWidth, int *outHeight)
{
    CGDisplayCount i, displayCount = 0;
    CGDirectDisplayID *displayList = NULL;
    CGRect unionRect = CGRectNull, frame;

    CGGetActiveDisplayList(0, NULL, &displayCount);
    DEBUG_LOG("displayCount: %d\n", (int)displayCount);

    if (!displayCount) {
        ErrorF(
            "CoreGraphics has reported no connected displays.  Creating a stub 800x600 display.\n");
        QuartzDisplayInfo *stub = calloc(1, sizeof(*stub));
        if (!stub)
            FatalError("Unable to allocate memory for stub display.\n");
        stub[0].displayID = kCGNullDirectDisplay;
        stub[0].bounds = CGRectMake(0, 0, 800, 600);
        *outCount = 1;
        *outX = 0;
        *outY = 0;
        *outWidth = 800;
        *outHeight = 600;
        QuartzCopyDisplayIDs(pScreen, 0, NULL);
        return stub;
    }

    /* If the displays are captured, we are in a RandR game mode
     * on the primary display, so we only want to include the first
     * display.  The others are covered by the shield window.
     */
    if (CGDisplayIsCaptured(kCGDirectMainDisplay))
        displayCount = 1;

    displayList = malloc(displayCount * sizeof(CGDirectDisplayID));
    QuartzDisplayInfo *infos = calloc(displayCount, sizeof(*infos));
    if (!displayList || !infos)
        FatalError("Unable to allocate memory for list of displays.\n");

    CGGetActiveDisplayList(displayCount, displayList, &displayCount);
    QuartzCopyDisplayIDs(pScreen, displayCount, displayList);

    for (i = 0; i < displayCount; i++) {
        frame = QuartzDisplayScreenBounds(displayList[i]);
        unionRect = CGRectUnion(unionRect, frame);
        infos[i].displayID = displayList[i];
        infos[i].bounds = frame;
    }

    *outCount = (int)displayCount;
    *outX = (int)unionRect.origin.x;
    *outY = (int)unionRect.origin.y;
    *outWidth = (int)unionRect.size.width;
    *outHeight = (int)unionRect.size.height;

    DEBUG_LOG("  screen union origin: (%d,%d) size: (%d,%d).\n",
              *outX, *outY, *outWidth, *outHeight);

    for (i = 0; i < displayCount; i++) {
        infos[i].bounds.origin.x -= unionRect.origin.x;
        infos[i].bounds.origin.y -= unionRect.origin.y;
        DEBUG_LOG("    placed at X11 coordinate (%d,%d).\n",
                  (int)infos[i].bounds.origin.x, (int)infos[i].bounds.origin.y);
    }

    if (XQuartzUsingCDP && XQuartzBackingScale > 1) {
        int s = XQuartzBackingScale;
        *outX *= s;
        *outY *= s;
        *outWidth *= s;
        *outHeight *= s;
        for (i = 0; i < displayCount; i++) {
            infos[i].bounds.origin.x *= (CGFloat)s;
            infos[i].bounds.origin.y *= (CGFloat)s;
            infos[i].bounds.size.width *= (CGFloat)s;
            infos[i].bounds.size.height *= (CGFloat)s;
        }
    }

    free(displayList);
    return infos;
}

void
QuartzAddPseudoramiXScreens(int *x, int *y, int *width, int *height,
                            ScreenPtr pScreen)
{
    int count = 0;
    QuartzDisplayInfo *displays = QuartzEnumerateDisplays(pScreen, &count,
                                                          x, y, width, height);
    for (int i = 0; i < count; i++) {
        PseudoramiXAddScreen((int)displays[i].bounds.origin.x,
                             (int)displays[i].bounds.origin.y,
                             (int)displays[i].bounds.size.width,
                             (int)displays[i].bounds.size.height);
    }
    free(displays);
}

void
NSBeep(void);
void
DDXRingBell(int volume,              // volume is % of max
            int pitch,               // pitch is Hz
            int duration)            // duration is milliseconds
{
    if (volume)
        NSBeep();
}
