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
#include "darwinEvents.h"
#include "quartz.h"

#import <QuartzCore/QuartzCore.h>
#include <stdatomic.h>

/* Written on main thread during Space transitions; read lock-free from X11 thread. */
static _Atomic int gCdpDisplayMode = CDPDisplayModeRootless;

CDPDisplayMode
cdpFullscreenGetMode(void)
{
    return (CDPDisplayMode)atomic_load_explicit(&gCdpDisplayMode, memory_order_acquire);
}

Bool
cdpFullscreenIsActive(void)
{
    CDPDisplayMode mode = cdpFullscreenGetMode();
    return (mode == CDPDisplayModeTransitioningToFullscreen ||
            mode == CDPDisplayModeNativeFullscreen) ? TRUE : FALSE;
}

Bool
cdpFullscreenCanTransition(CDPDisplayMode current, Bool toFullscreen)
{
    if (toFullscreen)
        return (current == CDPDisplayModeRootless) ? TRUE : FALSE;
    return (current == CDPDisplayModeNativeFullscreen) ? TRUE : FALSE;
}

CDPDisplayMode
cdpFullscreenNextModeOnFailure(CDPDisplayMode current)
{
    if (current == CDPDisplayModeTransitioningToFullscreen)
        return CDPDisplayModeRootless;
    if (current == CDPDisplayModeTransitioningToRootless)
        return CDPDisplayModeNativeFullscreen;
    return current;
}

CGRect
cdpFullscreenSurfaceFrame(int x, int y, unsigned int w, unsigned int h,
                          CGFloat hostHeight)
{
    CGFloat s = cdpGetBackingScale();
    return CGRectMake((CGFloat)x / s,
                      hostHeight - ((CGFloat)y + (CGFloat)h) / s,
                      (CGFloat)w / s,
                      (CGFloat)h / s);
}

CGRect
cdpFullscreenTitlebarFrame(CGRect surfaceFrame, CGFloat titlebarHeight)
{
    return CGRectMake(surfaceFrame.origin.x,
                      surfaceFrame.origin.y + surfaceFrame.size.height,
                      surfaceFrame.size.width,
                      titlebarHeight);
}

static void
cdpFullscreenNotifyX11(Bool rootless, Bool fullscreenVisible)
{
    unsigned long expectedGen = serverGeneration;
    XQuartzPerformOnX11Thread(^{
        if (expectedGen != serverGeneration)
            return;
        XQuartzIsRootless = rootless;
        XQuartzFullscreenVisible = fullscreenVisible;
        QuartzUpdateScreens();
    });
    if (rootless)
        XQuartzRootlessDefault = TRUE;
}

@interface CDPRootFullscreenController : NSObject <NSWindowDelegate>

@property (nonatomic, strong) NSWindow *rootWindow;

+ (instancetype)sharedController;
- (void)ensureRootWindowOnMain;
- (void)enterFullscreenOnMain;
- (void)exitFullscreenOnMain;
- (void)clearGenerationOnMain;

@end

static CDPRootFullscreenController *gCdpFullscreenController = nil;

@implementation CDPRootFullscreenController

+ (instancetype)sharedController
{
    if (!gCdpFullscreenController)
        gCdpFullscreenController = [[CDPRootFullscreenController alloc] init];
    return gCdpFullscreenController;
}

- (void)ensureRootWindowOnMain
{
    if (self.rootWindow)
        return;

    NSScreen *screen = NSScreen.screens.firstObject;
    NSRect frame = screen ? screen.frame : NSMakeRect(0, 0, 1280, 720);
    NSWindowStyleMask mask = NSWindowStyleMaskTitled |
                             NSWindowStyleMaskClosable |
                             NSWindowStyleMaskResizable;
    NSWindow *win = [[NSWindow alloc] initWithContentRect:frame
                                                styleMask:mask
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    win.title = @"XQuartz";
    win.opaque = YES;
    win.backgroundColor = NSColor.blackColor;
    win.releasedWhenClosed = NO;
    win.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    win.delegate = self;

    NSView *contentView = win.contentView;
    contentView.wantsLayer = YES;
    contentView.layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);

    self.rootWindow = win;
}

- (void)enterFullscreenOnMain
{
    CDPDisplayMode mode = cdpFullscreenGetMode();
    if (!cdpFullscreenCanTransition(mode, TRUE))
        return;

    [self ensureRootWindowOnMain];
    NSScreen *screen = NSScreen.screens.firstObject;
    if (screen)
        [self.rootWindow setFrame:screen.frame display:NO];

    atomic_store_explicit(&gCdpDisplayMode,
                          CDPDisplayModeTransitioningToFullscreen,
                          memory_order_release);
    [self.rootWindow makeKeyAndOrderFront:nil];
    cdpFrameTrackExternalWindowNumber(self.rootWindow.windowNumber, YES);
    [self.rootWindow toggleFullScreen:nil];
}

- (void)exitFullscreenOnMain
{
    CDPDisplayMode mode = cdpFullscreenGetMode();
    if (!cdpFullscreenCanTransition(mode, FALSE))
        return;

    atomic_store_explicit(&gCdpDisplayMode,
                          CDPDisplayModeTransitioningToRootless,
                          memory_order_release);
    [self.rootWindow toggleFullScreen:nil];
}

- (void)clearGenerationOnMain
{
    if (!self.rootWindow || !self.rootWindow.contentView.layer)
        return;

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    NSArray<CALayer *> *sublayers = [self.rootWindow.contentView.layer.sublayers copy];
    for (CALayer *layer in sublayers)
        [layer removeFromSuperlayer];
    [CATransaction commit];
}

- (void)windowWillEnterFullScreen:(NSNotification *)notification
{
    (void)notification;
    if (!self.rootWindow || !self.rootWindow.contentView.layer)
        return;

    cdpFrameAttachAllToFullscreenHost(self.rootWindow.contentView.layer,
                                      self.rootWindow.contentView.bounds.size.height);
}

- (void)windowDidEnterFullScreen:(NSNotification *)notification
{
    (void)notification;
    if (!self.rootWindow || !self.rootWindow.contentView.layer)
        return;

    cdpFrameLayoutFullscreenHost(self.rootWindow.contentView.layer,
                                 self.rootWindow.contentView.bounds.size.height);
    atomic_store_explicit(&gCdpDisplayMode,
                          CDPDisplayModeNativeFullscreen,
                          memory_order_release);
    cdpFullscreenNotifyX11(FALSE, TRUE);
}

- (void)windowDidFailToEnterFullScreen:(NSNotification *)notification
{
    (void)notification;
    CDPDisplayMode next = cdpFullscreenNextModeOnFailure(cdpFullscreenGetMode());
    atomic_store_explicit(&gCdpDisplayMode, next, memory_order_release);
    cdpFrameDetachAllFromFullscreenHost();
    if (self.rootWindow) {
        cdpFrameTrackExternalWindowNumber(self.rootWindow.windowNumber, NO);
        [self.rootWindow orderOut:nil];
    }
    cdpFullscreenNotifyX11(TRUE, FALSE);
}

- (void)windowWillExitFullScreen:(NSNotification *)notification
{
    (void)notification;
    atomic_store_explicit(&gCdpDisplayMode,
                          CDPDisplayModeTransitioningToRootless,
                          memory_order_release);
    cdpFrameDetachAllFromFullscreenHost();
}

- (void)windowDidExitFullScreen:(NSNotification *)notification
{
    (void)notification;
    cdpFrameDetachAllFromFullscreenHost();
    if (self.rootWindow) {
        cdpFrameTrackExternalWindowNumber(self.rootWindow.windowNumber, NO);
        [self.rootWindow orderOut:nil];
    }
    atomic_store_explicit(&gCdpDisplayMode,
                          CDPDisplayModeRootless,
                          memory_order_release);
    cdpFullscreenNotifyX11(TRUE, FALSE);
}

- (void)windowDidFailToExitFullScreen:(NSNotification *)notification
{
    (void)notification;
    CDPDisplayMode next = cdpFullscreenNextModeOnFailure(cdpFullscreenGetMode());
    atomic_store_explicit(&gCdpDisplayMode, next, memory_order_release);
}

- (void)windowDidResize:(NSNotification *)notification
{
    (void)notification;
    if (!cdpFullscreenIsActive() || !self.rootWindow || !self.rootWindow.contentView.layer)
        return;

    cdpFrameLayoutFullscreenHost(self.rootWindow.contentView.layer,
                                 self.rootWindow.contentView.bounds.size.height);
}

@end

CALayer *
cdpFullscreenHostLayer(void)
{
    if (!gCdpFullscreenController || !gCdpFullscreenController.rootWindow)
        return nil;
    return gCdpFullscreenController.rootWindow.contentView.layer;
}

CGFloat
cdpFullscreenHostHeight(void)
{
    if (!gCdpFullscreenController || !gCdpFullscreenController.rootWindow)
        return 0.0;
    return gCdpFullscreenController.rootWindow.contentView.bounds.size.height;
}

void
cdpFullscreenEnter(void)
{
    XQuartzPerformOnMainThread(^{
        [[CDPRootFullscreenController sharedController] enterFullscreenOnMain];
    });
}

void
cdpFullscreenExit(void)
{
    XQuartzPerformOnMainThread(^{
        if (gCdpFullscreenController)
            [gCdpFullscreenController exitFullscreenOnMain];
    });
}

void
cdpFullscreenClearGeneration(void)
{
    XQuartzPerformOnMainThread(^{
        if (gCdpFullscreenController)
            [gCdpFullscreenController clearGenerationOnMain];
    });
}
