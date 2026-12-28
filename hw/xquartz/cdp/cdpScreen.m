/*
 * Copyright (c) 2026 XQuartz Contributors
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
 */

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include "cdp.h"
#include "cdpFullscreen.h"
#include "darwin.h"
#ifdef DAMAGE
#include "damage.h"
#endif
#include "extinit.h"
#include "micmap.h"
#include "nonsdk_extinit.h"
#include "quartzRandR.h"
#include "rootcomp.h"
#include "windowstr.h"

#include <stdlib.h>

Bool
cdpShouldManageWindow(WindowPtr pWin)
{
    return pWin != NULL && pWin->parent != NULL && pWin->parent->parent == NULL;
}

static const RootcompConfigRec cdpRootcompConfig = {
    .redirect_subwindows = TRUE,
    .suppress_cow = TRUE,
    .root_clip_input_only = TRUE,
    .dispose_on_unrealize = FALSE,
    .track_wm_windows = TRUE,
};

static void
cdpDisplayInit(void)
{
    /* cdp relies on read-only RandR 1.2/1.5 + RRXinerama instead of PseudoramiX. */
    darwinScreensFound = 1;
    XQuartzIsRootless = XQuartzRootlessDefault;
    XQuartzBackingScale = (XQuartzHiDPIEnabled && XQuartzMaxBackingScale > 1)
                          ? XQuartzMaxBackingScale
                          : 1;
    cdpAppleWMInit();
    cdpWmSetEnabled(XQuartzInternalWMEnabled);
    cdpStartGlobalPointerMonitor();
}

static Bool
cdpAddScreen(int index, ScreenPtr pScreen)
{
    DarwinFramebufferPtr dfb = SCREEN_PRIV(pScreen);

    (void)index;

    /* shortcut: 24-bit TrueColor only; add 8-bit PseudoColor if legacy clients require it */
    dfb->visuals = TrueColorMask;
    dfb->preferredCVC = TrueColor;
    dfb->depth = 24;
    dfb->bitsPerRGB = 8;
    dfb->bitsPerPixel = 32;
    dfb->redMask = RM_ARGB(0, 8, 8, 8);
    dfb->greenMask = GM_ARGB(0, 8, 8, 8);
    dfb->blueMask = BM_ARGB(0, 8, 8, 8);

    int displayCount = 0;
    QuartzDisplayInfo *displays = QuartzEnumerateDisplays(pScreen, &displayCount,
                                                          &dfb->x, &dfb->y,
                                                          &dfb->width, &dfb->height);
    free(displays);

    dfb->pitch = 0;
    dfb->framebuffer = NULL;
    return TRUE;
}

static Bool
cdpRequiredExtensionsAvailable(void)
{
#if defined(COMPOSITE) && defined(DAMAGE) && defined(PRESENT)
    /* Present has no runtime noPresentExtension global in xserver; only compile-time PRESENT. */
    return !noCompositeExtension && !noDamageExtension;
#else
    return FALSE;
#endif
}

static Bool
cdpSetupScreen(int index, ScreenPtr pScreen)
{
    (void)index;

    if (!cdpRequiredExtensionsAvailable())
        return FALSE;

#ifdef DAMAGE
    if (!DamageSetup(pScreen))
        return FALSE;
#endif

    RootcompProcsRec procs = {
        .ShouldManageWindow = cdpShouldManageWindow,
    };
    cdpFrameFillRootcompProcs(&procs);

    if (!RootcompScreenInit(pScreen, &cdpRootcompConfig, &procs))
        return FALSE;

    if (!cdpFrameScreenInit(pScreen))
        return FALSE;

    if (!cdpWmArbitratorScreenInit(pScreen))
        return FALSE;

    return cdpPixmapScreenInit(pScreen);
}

static Bool
cdpInitCursor(ScreenPtr pScreen)
{
    return cdpCursorInit(pScreen);
}

static void
cdpSuspendScreen(ScreenPtr pScreen)
{
    (void)pScreen;
}

static void
cdpResumeScreen(ScreenPtr pScreen)
{
    (void)pScreen;
}

static void
cdpUpdateScreen(ScreenPtr pScreen)
{
    (void)pScreen;
    cdpFrameRepositionAllWindows();
}

static void
cdpSetRootless(Bool state)
{
    if (state)
        cdpFullscreenExit();
    else
        cdpFullscreenEnter();
}

static void
cdpShowFullscreen(Bool state)
{
    if (state)
        cdpFullscreenEnter();
    else
        cdpFullscreenExit();
}

const QuartzModeProcsRec cdpModeProcs = {
    .DisplayInit = cdpDisplayInit,
    .AddScreen = cdpAddScreen,
    .SetupScreen = cdpSetupScreen,
    .InitCursor = cdpInitCursor,
    .SuspendScreen = cdpSuspendScreen,
    .ResumeScreen = cdpResumeScreen,
    .AddPseudoramiXScreens = QuartzAddPseudoramiXScreens,
    .UpdateScreen = cdpUpdateScreen,
    .IsX11Window = cdpIsX11Window,
    .IsPointInX11Window = cdpIsPointInX11Window,
    .SetRootless = cdpSetRootless,
    .ShowFullscreen = cdpShowFullscreen,
};

Bool
CDPModeBundleInit(void)
{
    if (!cdpRequiredExtensionsAvailable())
        return FALSE;

    return QuartzRegisterModeProcs(&cdpModeProcs);
}
