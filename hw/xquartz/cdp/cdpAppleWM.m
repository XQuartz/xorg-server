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
#include "applewmExt.h"

#include <CoreGraphics/CoreGraphics.h>
#include <X11/X.h>
#include <X11/extensions/applewmconst.h>

static Bool gCdpNativeDecorations = FALSE;

void
cdpAppleWMSetNativeDecorations(Bool enabled)
{
    Bool next = enabled ? TRUE : FALSE;
    if (gCdpNativeDecorations == next)
        return;

    gCdpNativeDecorations = next;
    cdpFrameRefreshAllWindowStyles();
}

Bool
cdpAppleWMGetNativeDecorations(void)
{
    return gCdpNativeDecorations;
}

long
cdpAppleWMWindowLevel(int level)
{
    switch (level) {
    case AppleWMWindowLevelNormal:
        return (long)NSNormalWindowLevel;
    case AppleWMWindowLevelFloating:
        return (long)NSFloatingWindowLevel;
    case AppleWMWindowLevelTornOff:
        return (long)NSSubmenuWindowLevel;
    case AppleWMWindowLevelDock:
        return (long)CGWindowLevelForKey(kCGDockWindowLevelKey);
    case AppleWMWindowLevelDesktop:
        return (long)CGWindowLevelForKey(kCGDesktopWindowLevelKey);
    default:
        return (long)NSNormalWindowLevel;
    }
}

static int
cdpDisableUpdate(void)
{
    return Success;
}

static int
cdpEnableUpdate(void)
{
    return Success;
}

static int
cdpSetWindowLevel(WindowPtr pWin, int level)
{
    if (level < 0 || level >= AppleWMNumWindowLevels)
        return BadValue;
    if (!pWin)
        return BadWindow;

    RootcompWindowPtr rcw = RootcompGetWindow(pWin);
    if (!rcw)
        return BadWindow;

    cdpFrameSetWindowLevel(rcw, cdpAppleWMWindowLevel(level));
    return Success;
}

static int
cdpAttachTransient(WindowPtr pWinChild, WindowPtr pWinParent)
{
    if (!pWinChild)
        return BadWindow;

    RootcompWindowPtr childRcw = RootcompGetWindow(pWinChild);
    if (!childRcw)
        return BadWindow;

    RootcompWindowPtr parentRcw = NULL;
    if (pWinParent) {
        parentRcw = RootcompGetWindow(pWinParent);
        if (!parentRcw)
            return BadWindow;
    }

    cdpFrameAttachTransient(childRcw, parentRcw);
    return Success;
}

static int
cdpFrameGetRect(unsigned int type, unsigned int class,
                const BoxRec *outer, const BoxRec *inner, BoxRec *ret)
{
    (void)type;
    (void)class;

    if (!ret || !inner)
        return BadValue;

    /* Zero insets when native NSWindow chrome is active (Document 4). */
    if (gCdpNativeDecorations || !outer)
        *ret = *inner;
    else
        *ret = *outer;

    return Success;
}

static int
cdpFrameHitTest(unsigned int class, int x, int y,
                const BoxRec *outer, const BoxRec *inner, int *ret)
{
    (void)class;
    (void)x;
    (void)y;
    (void)outer;
    (void)inner;
    if (!ret)
        return BadValue;

    /* shortcut: legacy quartz-wm HITheme frame hit-test deferred */
    *ret = 0;
    return Success;
}

static int
cdpFrameDraw(WindowPtr pWin, unsigned int class, unsigned int attr,
             const BoxRec *outer, const BoxRec *inner,
             unsigned int title_len, const unsigned char *title_bytes,
             Bool with_icon, unsigned int icon_width,
             unsigned int icon_height, const uint32_t *icon_argb)
{
    (void)pWin;
    (void)class;
    (void)attr;
    (void)outer;
    (void)inner;
    (void)title_len;
    (void)title_bytes;
    (void)with_icon;
    (void)icon_width;
    (void)icon_height;
    (void)icon_argb;
    /* shortcut: legacy quartz-wm HITheme titlebar drawing deferred */
    return Success;
}

static int
cdpSendPSN(uint32_t hi, uint32_t lo)
{
    (void)hi;
    (void)lo;
    return Success;
}

static AppleWMProcsRec cdpAppleWMProcs = {
    cdpDisableUpdate,
    cdpEnableUpdate,
    cdpSetWindowLevel,
    cdpFrameGetRect,
    cdpFrameHitTest,
    cdpFrameDraw,
    cdpSendPSN,
    cdpAttachTransient,
};

void
cdpAppleWMFillProcs(void *procsOut)
{
    if (!procsOut)
        return;

    *(AppleWMProcsRec *)procsOut = cdpAppleWMProcs;
}

void
cdpAppleWMInit(void)
{
    AppleWMExtensionInit(&cdpAppleWMProcs);
}
