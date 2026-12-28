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

#ifndef _CDP_H_
#define _CDP_H_

#include <IOSurface/IOSurface.h>

#include "quartz.h"
#include "rootcomp.h"

extern const QuartzModeProcsRec cdpModeProcs;

Bool CDPModeBundleInit(void);
Bool cdpShouldManageWindow(WindowPtr pWin);

Bool cdpPixmapScreenInit(ScreenPtr pScreen);
IOSurfaceRef cdpPixmapGetIOSurface(PixmapPtr pPixmap);

Bool cdpFrameScreenInit(ScreenPtr pScreen);
void cdpFrameFlushBatch(void);
void cdpFrameFillRootcompProcs(RootcompProcsRec *procs);
unsigned long cdpResolveWindowStyle(WindowPtr pWin, Bool nativeDecorations);
void cdpFrameSetWindowStyleMask(RootcompWindowPtr pRcWin, unsigned long styleMask);
void cdpFrameSetWindowTitle(RootcompWindowPtr pRcWin, const char *title);
void cdpFrameRefreshAllWindowStyles(void);
void cdpFrameRepositionAllWindows(void);
void cdpFrameSetWindowLevel(RootcompWindowPtr pRcWin, long level);
void cdpFrameAttachTransient(RootcompWindowPtr child, RootcompWindowPtr parent);
void cdpWindowRootRect(WindowPtr pWin, int *x, int *y,
                       unsigned int *w, unsigned int *h);
Bool cdpIsX11Window(int windowNumber);
Bool cdpIsPointInX11Window(int x, int y);
void cdpStartGlobalPointerMonitor(void);
Bool cdpGetGlobalPointer(int *x, int *y);
CGFloat cdpGetBackingScale(void);
#ifdef __OBJC__
NSRect cdpX11RectToCocoa(int x, int y, unsigned int w, unsigned int h,
                         CGFloat primaryHeight);
CGRect cdpDamageBoxToLayerRect(const BoxRec *box, CGFloat surfaceHeight);
void cdpFrameAttachAllToFullscreenHost(CALayer *hostLayer, CGFloat hostHeight);
void cdpFrameLayoutFullscreenHost(CALayer *hostLayer, CGFloat hostHeight);
void cdpFrameDetachAllFromFullscreenHost(void);
void cdpFrameTrackExternalWindowNumber(NSInteger windowNumber, BOOL add);
#endif

Bool cdpCursorInit(ScreenPtr pScreen);

void cdpAppleWMInit(void);
void cdpAppleWMSetNativeDecorations(Bool enabled);
Bool cdpAppleWMGetNativeDecorations(void);
long cdpAppleWMWindowLevel(int level);
void cdpAppleWMFillProcs(void *procsOut);

Bool cdpWmArbitratorScreenInit(ScreenPtr pScreen);
Bool cdpWmArbitratorStartNow(void);
void cdpWmArbitratorTeardown(void);
Bool cdpWmIsActive(void);
Bool cdpWmIsEnabled(void);
void cdpWmSetEnabled(Bool enabled);
Bool cdpWmYieldNow(void);
Bool cdpWmTryReengage(void);
ClientPtr cdpWmGetClient(void);
WindowPtr cdpWmGetSentinelWindow(int screenIndex);

void cdpWmDeliverEvent(ClientPtr client, int count, const void *buf, void *userdata);
void cdpWmAdoptScreen(ScreenPtr pScreen, WindowPtr pSentinel, ClientPtr wmClient);
void cdpWmClearScreenProperties(ScreenPtr pScreen, ClientPtr wmClient);
void cdpWmSyncWindowTitle(WindowPtr pWin);
void cdpWmSyncWindowTransient(WindowPtr pWin);

#endif /* _CDP_H_ */
