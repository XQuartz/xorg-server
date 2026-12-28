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
#include "dix.h"
#include "dixstruct.h"
#include "quartzProperty.h"
#include "regionstr.h"
#include "scrnintstr.h"
#include "windowstr.h"

#import <QuartzCore/QuartzCore.h>
#include <X11/Xatom.h>
#include <X11/extensions/shapeconst.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

@class XQuartzCDPWindow;

/* Main-thread only: mutated on orderFront:/destroy, read by AppKit event handlers. */
static NSMutableSet<NSNumber *> *gCdpWindowNumbers = nil;

/* Main-thread only: live XQuartzCDPWindow instances in bottom-to-top Z-order. */
static NSMutableArray<XQuartzCDPWindow *> *gCdpMainWindows = nil;

/* X11-thread only: weak set of live windows for style refreshes. */
static NSHashTable<XQuartzCDPWindow *> *gCdpLiveWindows = nil;

/* X11-thread only: windows with coalesced updates awaiting cdpFrameFlushBatch(). */
static NSMutableSet<XQuartzCDPWindow *> *gCdpPendingWindows = nil;

/* X11-thread only: suppresses echoing AppKit-initiated configure back to setFrame:. */
static Bool gCdpInAppKitConfigure = FALSE;

typedef struct {
    ScreenBlockHandlerProcPtr BlockHandler;
    CloseScreenProcPtr CloseScreen;
} cdpFrameScreenRec, *cdpFrameScreenPtr;

static DevPrivateKeyRec cdpFrameScreenKey;

enum {
    CDP_DIRTY_FRAME  = 1u << 0,
    CDP_DIRTY_DAMAGE = 1u << 1,
    CDP_DIRTY_SHAPE  = 1u << 2,
    CDP_DIRTY_STYLE  = 1u << 3,
    CDP_DIRTY_TITLE  = 1u << 4,
};

/* Main writes, X11 reads: packed (x, y) stays tear-free without a lock. */
static _Atomic uint64_t gCdpGlobalPointerPacked = 0;
static _Atomic int gCdpHasGlobalPointer = 0;
static id gCdpGlobalPointerMonitor = nil;

CGFloat
cdpGetBackingScale(void)
{
    return (XQuartzUsingCDP && XQuartzHiDPIEnabled && XQuartzBackingScale > 1)
           ? (CGFloat)XQuartzBackingScale
           : 1.0;
}

static void
cdpTrackWindowNumber(NSInteger windowNumber)
{
    if (windowNumber <= 0)
        return;

    if (!gCdpWindowNumbers)
        gCdpWindowNumbers = [NSMutableSet set];
    [gCdpWindowNumbers addObject:@(windowNumber)];
}

static void
cdpUntrackWindowNumber(NSInteger windowNumber)
{
    if (windowNumber <= 0)
        return;

    [gCdpWindowNumbers removeObject:@(windowNumber)];
}

void
cdpFrameTrackExternalWindowNumber(NSInteger windowNumber, BOOL add)
{
    if (add)
        cdpTrackWindowNumber(windowNumber);
    else
        cdpUntrackWindowNumber(windowNumber);
}

Bool
cdpIsX11Window(int windowNumber)
{
    if (windowNumber <= 0)
        return FALSE;

    return [gCdpWindowNumbers containsObject:@(windowNumber)] ? TRUE : FALSE;
}

Bool
cdpIsPointInX11Window(int x, int y)
{
    CGPoint pt = CGPointMake((CGFloat)x, (CGFloat)y);
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly,
                                                 kCGNullWindowID);
    if (!list)
        return FALSE;

    Bool overX11 = FALSE;
    CFIndex count = CFArrayGetCount(list);
    for (CFIndex i = 0; i < count; i++) {
        NSDictionary *info = (__bridge NSDictionary *)CFArrayGetValueAtIndex(list, i);
        NSNumber *layerNum = info[(__bridge NSString *)kCGWindowLayer];
        if (!layerNum || layerNum.intValue != 0)
            continue;

        NSDictionary *boundsDict = info[(__bridge NSString *)kCGWindowBounds];
        CGRect bounds = CGRectZero;
        if (!boundsDict || !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)boundsDict, &bounds))
            continue;

        if (CGRectContainsPoint(bounds, pt)) {
            NSNumber *wid = info[(__bridge NSString *)kCGWindowNumber];
            overX11 = wid ? cdpIsX11Window(wid.intValue) : FALSE;
            break;
        }
    }

    CFRelease(list);
    return overX11;
}

static CGFloat
cdpPrimaryScreenHeight(void);

void
cdpStartGlobalPointerMonitor(void)
{
    /* Approach B groundwork: records global Quartz pointer without faking MotionNotify.
     * Follow-up: substitute into ProcVector[X_QueryPointer] when !cdpIsPointInX11Window().
     */
    XQuartzPerformOnMainThread(^{
        if (gCdpGlobalPointerMonitor)
            return;

        gCdpGlobalPointerMonitor = [NSEvent
            addGlobalMonitorForEventsMatchingMask:NSEventMaskMouseMoved
                                          handler:^(NSEvent *event) {
            (void)event;
            NSPoint loc = NSEvent.mouseLocation;
            CGFloat primaryH = cdpPrimaryScreenHeight();
            CGFloat s = cdpGetBackingScale();
            int gx = (int)llround(loc.x * s);
            int gy = (int)llround((primaryH - loc.y) * s);
            uint64_t packed = (uint64_t)(uint32_t)gx | ((uint64_t)(uint32_t)gy << 32);
            atomic_store_explicit(&gCdpGlobalPointerPacked, packed, memory_order_relaxed);
            atomic_store_explicit(&gCdpHasGlobalPointer, 1, memory_order_release);
        }];
    });
}

Bool
cdpGetGlobalPointer(int *x, int *y)
{
    if (!atomic_load_explicit(&gCdpHasGlobalPointer, memory_order_acquire))
        return FALSE;

    uint64_t packed = atomic_load_explicit(&gCdpGlobalPointerPacked, memory_order_relaxed);
    if (x)
        *x = (int)(uint32_t)(packed & 0xFFFFFFFFu);
    if (y)
        *y = (int)(uint32_t)(packed >> 32);
    return TRUE;
}

static CGFloat
cdpPrimaryScreenHeight(void)
{
    NSScreen *primary = NSScreen.screens.firstObject;
    return primary ? primary.frame.size.height : 0.0;
}

void
cdpWindowRootRect(WindowPtr pWin, int *x, int *y,
                  unsigned int *w, unsigned int *h)
{
    if (!pWin || !pWin->drawable.pScreen) {
        *x = 0;
        *y = 0;
        *w = 0;
        *h = 0;
        return;
    }

    int bw = (int)pWin->borderWidth;
    ScreenPtr pScreen = pWin->drawable.pScreen;
    *x = pWin->drawable.x - bw + pScreen->x + darwinMainScreenX;
    *y = pWin->drawable.y - bw + pScreen->y + darwinMainScreenY;
    *w = (unsigned int)pWin->drawable.width + 2u * (unsigned int)bw;
    *h = (unsigned int)pWin->drawable.height + 2u * (unsigned int)bw;
}

NSRect
cdpX11RectToCocoa(int x, int y, unsigned int w, unsigned int h,
                  CGFloat primaryHeight)
{
    CGFloat s = cdpGetBackingScale();
    return NSMakeRect((CGFloat)x / s,
                      primaryHeight - ((CGFloat)y + (CGFloat)h) / s,
                      (CGFloat)w / s,
                      (CGFloat)h / s);
}

CGRect
cdpDamageBoxToLayerRect(const BoxRec *box, CGFloat surfaceHeight)
{
    CGFloat s = cdpGetBackingScale();
    return CGRectMake((CGFloat)box->x1 / s,
                      surfaceHeight - (CGFloat)box->y2 / s,
                      (CGFloat)(box->x2 - box->x1) / s,
                      (CGFloat)(box->y2 - box->y1) / s);
}

static Atom
cdpFindAtom(const char *name)
{
    return MakeAtom(name, strlen(name), FALSE);
}

unsigned long
cdpResolveWindowStyle(WindowPtr pWin, Bool nativeDecorations)
{
    /* shortcut: shaped windows keep native titlebar so xeyes is movable; revisit content transparency vs Ctrl+Option drag */
    if (!pWin || pWin->overrideRedirect || !nativeDecorations)
        return (unsigned long)NSWindowStyleMaskBorderless;

    Atom motifAtom = cdpFindAtom("_MOTIF_WM_HINTS");
    if (ValidAtom(motifAtom)) {
        PropertyPtr prop = QuartzReadProperty(pWin, motifAtom, None, 32);
        /* MWM_HINTS_DECORATIONS (1 << 1) with decorations == 0 indicates CSD. */
        if (prop && prop->size >= 3) {
            const CARD32 *hints = (const CARD32 *)prop->data;
            if ((hints[0] & 2u) && hints[2] == 0)
                return (unsigned long)NSWindowStyleMaskBorderless;
        }
    }

    Atom typeAtom = cdpFindAtom("_NET_WM_WINDOW_TYPE");
    QuartzAtomList types = { .count = 0 };
    if (ValidAtom(typeAtom)) {
        QuartzReadAtoms(pWin, typeAtom, &types);
        static const char *const borderlessTypes[] = {
            "_NET_WM_WINDOW_TYPE_DOCK",
            "_NET_WM_WINDOW_TYPE_SPLASH",
            "_NET_WM_WINDOW_TYPE_MENU",
            "_NET_WM_WINDOW_TYPE_TOOLTIP",
            "_NET_WM_WINDOW_TYPE_POPUP_MENU",
        };
        for (size_t i = 0; i < sizeof(borderlessTypes) / sizeof(borderlessTypes[0]); i++) {
            Atom a = cdpFindAtom(borderlessTypes[i]);
            if (ValidAtom(a) && QuartzHasAtom(&types, a))
                return (unsigned long)NSWindowStyleMaskBorderless;
        }
    }

    NSWindowStyleMask mask = NSWindowStyleMaskTitled |
                             NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable |
                             NSWindowStyleMaskResizable;

    CARD32 transient = 0;
    BOOL isDialog = QuartzReadCard32(pWin, XA_WM_TRANSIENT_FOR, XA_WINDOW, &transient);
    if (!isDialog && types.count > 0) {
        Atom dialogAtom = cdpFindAtom("_NET_WM_WINDOW_TYPE_DIALOG");
        Atom utilityAtom = cdpFindAtom("_NET_WM_WINDOW_TYPE_UTILITY");
        if ((ValidAtom(dialogAtom) && QuartzHasAtom(&types, dialogAtom)) ||
            (ValidAtom(utilityAtom) && QuartzHasAtom(&types, utilityAtom)))
            isDialog = YES;
    }
    if (isDialog)
        mask &= ~(NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);

    return (unsigned long)mask;
}

@interface XQuartzCDPWindow : NSObject <NSWindowDelegate> {
    BOOL _suppressDelegateUpdates;
}

/* Main-thread only */
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) CALayer *surfaceLayer;
@property (nonatomic, strong) CALayer *titlebarLayer;
@property (nonatomic, strong) CATextLayer *titlebarTextLayer;
@property (nonatomic, assign) BOOL destroyed;
@property (nonatomic, assign) BOOL inFullscreenHost;
@property (nonatomic, assign) BOOL lastMapped;
@property (nonatomic, assign) int lastRootX;
@property (nonatomic, assign) int lastRootY;
@property (nonatomic, assign) unsigned int lastRootW;
@property (nonatomic, assign) unsigned int lastRootH;
@property (nonatomic, assign) NSWindowStyleMask lastStyleMask;
@property (nonatomic, copy) NSString *lastTitle;

/* X11-thread only */
@property (nonatomic, assign) WindowPtr xWin;
@property (nonatomic, assign) BOOL mapped;
@property (nonatomic, assign) unsigned int pendingMask;
@property (nonatomic, assign) int pendingX;
@property (nonatomic, assign) int pendingY;
@property (nonatomic, assign) unsigned int pendingW;
@property (nonatomic, assign) unsigned int pendingH;
@property (nonatomic, assign) IOSurfaceRef pendingSurface;
@property (nonatomic, assign) BOOL pendingOrderFront;
@property (nonatomic, assign) CGPathRef pendingShapePath;
@property (nonatomic, assign) NSWindowStyleMask pendingStyleMask;
@property (nonatomic, copy) NSString *pendingTitle;

/* Immutable after init */
@property (nonatomic, assign, readonly) BOOL opaque;

- (instancetype)initWithXWindow:(WindowPtr)xWin mapped:(BOOL)mapped opaque:(BOOL)opaque;
- (void)createWindowOnMainWithRectX:(int)x y:(int)y width:(unsigned int)w height:(unsigned int)h
                          styleMask:(NSWindowStyleMask)mask
                             mapped:(BOOL)mapped;
- (void)applyFrameOnMainWithRectX:(int)x y:(int)y width:(unsigned int)w height:(unsigned int)h;
- (void)applyStyleMaskOnMain:(NSWindowStyleMask)newMask;
- (void)applyTitleOnMain:(NSString *)title;

@end

@implementation XQuartzCDPWindow

- (instancetype)initWithXWindow:(WindowPtr)xWin mapped:(BOOL)mapped opaque:(BOOL)opaque
{
    self = [super init];
    if (!self)
        return nil;

    _xWin = xWin;
    _mapped = mapped;
    _opaque = opaque;
    return self;
}

- (void)createWindowOnMainWithRectX:(int)x y:(int)y width:(unsigned int)w height:(unsigned int)h
                          styleMask:(NSWindowStyleMask)mask
                             mapped:(BOOL)mapped
{
    if (self.window || self.destroyed)
        return;

    _lastRootX = x;
    _lastRootY = y;
    _lastRootW = w;
    _lastRootH = h;
    _lastStyleMask = mask;
    _lastMapped = mapped;
    if (!gCdpMainWindows)
        gCdpMainWindows = [NSMutableArray array];
    if (![gCdpMainWindows containsObject:self])
        [gCdpMainWindows addObject:self];

    NSRect contentRect = cdpX11RectToCocoa(x, y, w, h, cdpPrimaryScreenHeight());
    NSWindow *nsWin = [[NSWindow alloc] initWithContentRect:contentRect
                                                  styleMask:mask
                                                    backing:NSBackingStoreBuffered
                                                      defer:YES];
    BOOL titled = (mask != NSWindowStyleMaskBorderless);
    nsWin.opaque = titled && self.opaque;
    nsWin.backgroundColor = titled ? NSColor.windowBackgroundColor : NSColor.clearColor;
    nsWin.hasShadow = titled;
    nsWin.releasedWhenClosed = NO;
    nsWin.delegate = self;

    NSView *contentView = nsWin.contentView;
    contentView.wantsLayer = YES;

    /* Dedicated child layer so native fullscreen can reparent it with zero copies. */
    CALayer *surfaceLayer = [CALayer layer];
    surfaceLayer.contentsGravity = kCAGravityTopLeft;
    surfaceLayer.contentsScale = cdpGetBackingScale();
    surfaceLayer.masksToBounds = YES;
    surfaceLayer.frame = contentView.bounds;
    [contentView.layer addSublayer:surfaceLayer];

    self.window = nsWin;
    self.surfaceLayer = surfaceLayer;

    CALayer *hostLayer = cdpFullscreenIsActive() ? cdpFullscreenHostLayer() : nil;
    if (hostLayer) {
        self.inFullscreenHost = YES;
        if (mapped)
            [self syncFullscreenLayersInHost:hostLayer hostHeight:cdpFullscreenHostHeight()];
    } else if (mapped) {
        [nsWin orderFront:nil];
        cdpTrackWindowNumber(nsWin.windowNumber);
    }
}

- (void)removeTitlebarLayerOnMain
{
    if (self.titlebarLayer) {
        [self.titlebarLayer removeFromSuperlayer];
        self.titlebarLayer = nil;
        self.titlebarTextLayer = nil;
    }
}

- (void)syncFullscreenLayersInHost:(CALayer *)hostLayer hostHeight:(CGFloat)hostHeight
{
    if (self.destroyed || !self.surfaceLayer || !hostLayer)
        return;

    if (!self.lastMapped) {
        [self.surfaceLayer removeFromSuperlayer];
        [self removeTitlebarLayerOnMain];
        return;
    }

    CGRect surfaceFrame = cdpFullscreenSurfaceFrame(self.lastRootX, self.lastRootY,
                                                    self.lastRootW, self.lastRootH,
                                                    hostHeight);
    self.surfaceLayer.contentsScale = cdpGetBackingScale();
    self.surfaceLayer.frame = surfaceFrame;
    if (self.surfaceLayer.superlayer != hostLayer)
        [hostLayer addSublayer:self.surfaceLayer];

    BOOL titled = (self.lastStyleMask != NSWindowStyleMaskBorderless);
    if (!titled) {
        [self removeTitlebarLayerOnMain];
        return;
    }

    /* shortcut: visual overlay titlebar CALayer; interactive drag/close hit-test deferred */
    if (!self.titlebarLayer) {
        CALayer *bar = [CALayer layer];
        bar.backgroundColor = NSColor.windowBackgroundColor.CGColor;
        bar.borderColor = NSColor.gridColor.CGColor;
        bar.borderWidth = 0.5;
        bar.maskedCorners = kCALayerMinXMaxYCorner | kCALayerMaxXMaxYCorner;
        bar.cornerRadius = 6.0;

        CATextLayer *text = [CATextLayer layer];
        text.alignmentMode = kCAAlignmentCenter;
        text.truncationMode = kCATruncationEnd;
        text.fontSize = 12.0;
        text.foregroundColor = NSColor.labelColor.CGColor;
        text.contentsScale = cdpGetBackingScale();
        [bar addSublayer:text];

        self.titlebarLayer = bar;
        self.titlebarTextLayer = text;
    }

    CGRect barFrame = cdpFullscreenTitlebarFrame(surfaceFrame, CDP_FULLSCREEN_TITLEBAR_HEIGHT);
    self.titlebarLayer.frame = barFrame;
    self.titlebarTextLayer.frame = CGRectMake(8.0, 4.0,
                                              barFrame.size.width > 16.0 ? barFrame.size.width - 16.0 : 0.0,
                                              barFrame.size.height - 6.0);
    self.titlebarTextLayer.string = self.lastTitle ?: @"";
    if (self.titlebarLayer.superlayer != hostLayer)
        [hostLayer addSublayer:self.titlebarLayer];
}

- (void)applyFrameOnMainWithRectX:(int)x y:(int)y width:(unsigned int)w height:(unsigned int)h
{
    if (self.destroyed || !self.window)
        return;

    self.lastRootX = x;
    self.lastRootY = y;
    self.lastRootW = w;
    self.lastRootH = h;

    if (self.inFullscreenHost) {
        CALayer *hostLayer = cdpFullscreenHostLayer();
        if (hostLayer)
            [self syncFullscreenLayersInHost:hostLayer hostHeight:cdpFullscreenHostHeight()];
        return;
    }

    if (self.window.inLiveResize)
        return;

    NSRect contentRect = cdpX11RectToCocoa(x, y, w, h, cdpPrimaryScreenHeight());
    NSRect frame = [NSWindow frameRectForContentRect:contentRect
                                           styleMask:self.window.styleMask];
    NSRect current = self.window.frame;
    BOOL sameFrame = fabs(current.origin.x - frame.origin.x) < 0.5 &&
                     fabs(current.origin.y - frame.origin.y) < 0.5 &&
                     fabs(current.size.width - frame.size.width) < 0.5 &&
                     fabs(current.size.height - frame.size.height) < 0.5;
    if (sameFrame)
        return;

    BOOL prevSuppress = _suppressDelegateUpdates;
    _suppressDelegateUpdates = YES;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [self.window setFrame:frame display:NO];
    self.surfaceLayer.contentsScale = cdpGetBackingScale();
    self.surfaceLayer.frame = self.window.contentView.bounds;
    [CATransaction commit];
    _suppressDelegateUpdates = prevSuppress;
}

- (void)applyStyleMaskOnMain:(NSWindowStyleMask)newMask
{
    if (self.destroyed || !self.window)
        return;

    self.lastStyleMask = newMask;
    if (self.inFullscreenHost) {
        CALayer *hostLayer = cdpFullscreenHostLayer();
        if (hostLayer)
            [self syncFullscreenLayersInHost:hostLayer hostHeight:cdpFullscreenHostHeight()];
        return;
    }

    if (self.window.styleMask == newMask)
        return;

    BOOL prevSuppress = _suppressDelegateUpdates;
    _suppressDelegateUpdates = YES;
    NSRect contentRect = [self.window contentRectForFrameRect:self.window.frame];
    [self.window setStyleMask:newMask];
    NSRect newFrame = [NSWindow frameRectForContentRect:contentRect styleMask:newMask];
    [self.window setFrame:newFrame display:YES];
    BOOL titled = (newMask != NSWindowStyleMaskBorderless);
    self.window.opaque = titled && self.opaque;
    self.window.backgroundColor = titled ? NSColor.windowBackgroundColor : NSColor.clearColor;
    self.window.hasShadow = titled;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.surfaceLayer.frame = self.window.contentView.bounds;
    [CATransaction commit];
    _suppressDelegateUpdates = prevSuppress;
}

- (void)applyTitleOnMain:(NSString *)title
{
    if (self.destroyed || !self.window)
        return;

    self.lastTitle = title ?: @"";
    self.window.title = self.lastTitle;
    if (self.titlebarTextLayer)
        self.titlebarTextLayer.string = self.lastTitle;
}

- (void)dispatchConfigureToX11IncludeSize:(BOOL)includeSize
{
    if (!self.window)
        return;

    NSRect contentRect = [self.window contentRectForFrameRect:self.window.frame];
    CGFloat primaryH = cdpPrimaryScreenHeight();
    CGFloat s = cdpGetBackingScale();
    int qx = (int)llround(contentRect.origin.x * s);
    int qy = (int)llround((primaryH - contentRect.origin.y - contentRect.size.height) * s);
    unsigned int qw = (unsigned int)llround((contentRect.size.width > 1.0 ? contentRect.size.width : 1.0) * s);
    unsigned int qh = (unsigned int)llround((contentRect.size.height > 1.0 ? contentRect.size.height : 1.0) * s);
    unsigned long expectedGen = serverGeneration;

    XQuartzPerformOnX11Thread(^{
        WindowPtr pWin = self.xWin;
        if (expectedGen != serverGeneration || !pWin || !pWin->drawable.pScreen)
            return;

        int bw = (int)pWin->borderWidth;
        ScreenPtr pScreen = pWin->drawable.pScreen;
        XID vlist[4];
        int i = 0;
        Mask mask = CWX | CWY;
        vlist[i++] = (XID)(qx + bw - pScreen->x - darwinMainScreenX);
        vlist[i++] = (XID)(qy + bw - pScreen->y - darwinMainScreenY);
        if (includeSize) {
            int cw = (int)qw - 2 * bw;
            int ch = (int)qh - 2 * bw;
            if (cw < 1)
                cw = 1;
            if (ch < 1)
                ch = 1;
            vlist[i++] = (XID)cw;
            vlist[i++] = (XID)ch;
            mask |= CWWidth | CWHeight;
        }
        gCdpInAppKitConfigure = TRUE;
        ConfigureWindow(pWin, mask, vlist, serverClient);
        gCdpInAppKitConfigure = FALSE;
    });
}

- (OSX_BOOL)windowShouldClose:(NSWindow *)sender
{
    (void)sender;
    unsigned long expectedGen = serverGeneration;
    XQuartzPerformOnX11Thread(^{
        WindowPtr pWin = self.xWin;
        if (expectedGen != serverGeneration || !pWin)
            return;

        ClientPtr owner = wClient(pWin);
        if (!owner || owner->clientGone || owner == serverClient)
            return;

        Atom wmProtocols = cdpFindAtom("WM_PROTOCOLS");
        Atom wmDelete = cdpFindAtom("WM_DELETE_WINDOW");
        if (ValidAtom(wmProtocols) && ValidAtom(wmDelete)) {
            QuartzAtomList protos = { .count = 0 };
            QuartzReadAtoms(pWin, wmProtocols, &protos);
            if (QuartzHasAtom(&protos, wmDelete)) {
                xEvent ev = { 0 };
                ev.u.u.type = ClientMessage | 0x80;
                ev.u.u.detail = 32;
                ev.u.clientMessage.window = pWin->drawable.id;
                ev.u.clientMessage.u.l.type = wmProtocols;
                ev.u.clientMessage.u.l.longs0 = (INT32)wmDelete;
                ev.u.clientMessage.u.l.longs1 = (INT32)currentTime.milliseconds;
                WriteEventsToClient(owner, 1, &ev);
                return;
            }
        }

        CloseDownClient(owner);
    });
    return NO;
}

- (void)windowDidMove:(NSNotification *)notification
{
    (void)notification;
    if (_suppressDelegateUpdates || self.destroyed)
        return;

    [self dispatchConfigureToX11IncludeSize:NO];
}

- (void)windowDidResize:(NSNotification *)notification
{
    (void)notification;
    if (_suppressDelegateUpdates || self.destroyed || !self.window)
        return;

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.surfaceLayer.frame = self.window.contentView.bounds;
    [CATransaction commit];
    [self dispatchConfigureToX11IncludeSize:YES];
}

- (void)windowDidEndLiveResize:(NSNotification *)notification
{
    (void)notification;
    if (_suppressDelegateUpdates || self.destroyed || !self.window)
        return;

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.surfaceLayer.frame = self.window.contentView.bounds;
    [CATransaction commit];
    [self dispatchConfigureToX11IncludeSize:YES];
}

@end

static void *
cdpFrameCreateWindow(RootcompWindowPtr pRcWin)
{
    if (!pRcWin || !pRcWin->pWin)
        return NULL;

    int x, y;
    unsigned int w, h;
    cdpWindowRootRect(pRcWin->pWin, &x, &y, &w, &h);
    unsigned long rawStyle = cdpResolveWindowStyle(
        pRcWin->pWin, cdpAppleWMGetNativeDecorations());
    NSWindowStyleMask styleMask = (NSWindowStyleMask)rawStyle;
    BOOL mapped = (pRcWin->pWin->mapped != 0);

    XQuartzCDPWindow *win = [[XQuartzCDPWindow alloc] initWithXWindow:pRcWin->pWin
                                                               mapped:mapped
                                                               opaque:(pRcWin->pWin->drawable.depth != 32)];
    if (!win)
        return NULL;

    if (!gCdpLiveWindows)
        gCdpLiveWindows = [NSHashTable weakObjectsHashTable];
    [gCdpLiveWindows addObject:win];

    XQuartzPerformOnMainThread(^{
        [win createWindowOnMainWithRectX:x y:y width:w height:h
                               styleMask:styleMask
                                  mapped:mapped];
    });

    return (__bridge_retained void *)win;
}

static void
cdpMarkPending(XQuartzCDPWindow *win, unsigned int flag)
{
    win.pendingMask |= flag;
    if (!gCdpPendingWindows)
        gCdpPendingWindows = [NSMutableSet set];
    [gCdpPendingWindows addObject:win];
}

static void
cdpClearPending(XQuartzCDPWindow *win)
{
    if (win.pendingSurface) {
        CFRelease(win.pendingSurface);
        win.pendingSurface = NULL;
    }
    if (win.pendingShapePath) {
        CGPathRelease(win.pendingShapePath);
        win.pendingShapePath = NULL;
    }
    win.pendingTitle = nil;
    win.pendingOrderFront = NO;
    win.pendingMask = 0;
    [gCdpPendingWindows removeObject:win];
}

static void
cdpFrameDestroyWindow(RootcompWindowPtr pRcWin)
{
    if (!pRcWin || !pRcWin->ddx_priv)
        return;

    XQuartzCDPWindow *win = (__bridge_transfer XQuartzCDPWindow *)pRcWin->ddx_priv;
    pRcWin->ddx_priv = NULL;
    win.xWin = NULL;
    cdpClearPending(win);
    [gCdpLiveWindows removeObject:win];

    /* Main-queue FIFO guarantees prior blocks finish before teardown and later blocks see destroyed = YES. */
    XQuartzPerformOnMainThread(^{
        win.destroyed = YES;
        if (win.window) {
            cdpUntrackWindowNumber(win.window.windowNumber);
            win.window.delegate = nil;
        }
        [win.window orderOut:nil];
        [win removeTitlebarLayerOnMain];
        [win.surfaceLayer removeFromSuperlayer];
        win.surfaceLayer = nil;
        win.window = nil;
        [gCdpMainWindows removeObject:win];
    });
}

static void
cdpFrameUnrealizeWindow(RootcompWindowPtr pRcWin)
{
    if (!pRcWin || !pRcWin->ddx_priv)
        return;

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    win.mapped = NO;
    win.pendingOrderFront = NO;
    XQuartzPerformOnMainThread(^{
        win.lastMapped = NO;
        if (win.inFullscreenHost) {
            [win.surfaceLayer removeFromSuperlayer];
            [win removeTitlebarLayerOnMain];
        } else {
            [win.window orderOut:nil];
        }
    });
}

static void
cdpFrameSetShape(RootcompWindowPtr pRcWin, int kind)
{
    if (!pRcWin || !pRcWin->ddx_priv || !pRcWin->pWin || kind != ShapeBounding)
        return;

    WindowPtr pWin = pRcWin->pWin;
    int bw = (int)pWin->borderWidth;
    RegionPtr pShape = wBoundingShape(pWin);
    CGPathRef shapePath = NULL;
    if (pShape) {
        CGMutablePathRef path = CGPathCreateMutable();
        CGFloat height = (CGFloat)((unsigned int)pWin->drawable.height + 2u * (unsigned int)bw) / cdpGetBackingScale();
        int nrects = RegionNumRects(pShape);
        const BoxRec *boxes = RegionRects(pShape);
        for (int i = 0; i < nrects; i++) {
            BoxRec shifted = {
                .x1 = (short)(boxes[i].x1 + bw),
                .y1 = (short)(boxes[i].y1 + bw),
                .x2 = (short)(boxes[i].x2 + bw),
                .y2 = (short)(boxes[i].y2 + bw),
            };
            CGPathAddRect(path, NULL, cdpDamageBoxToLayerRect(&shifted, height));
        }
        shapePath = path;
    }

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    if (win.pendingShapePath)
        CGPathRelease(win.pendingShapePath);
    win.pendingShapePath = shapePath;
    cdpMarkPending(win, CDP_DIRTY_SHAPE);
}

static void
cdpFrameMoveWindow(RootcompWindowPtr pRcWin, int x, int y)
{
    (void)x;
    (void)y;
    if (gCdpInAppKitConfigure || !pRcWin || !pRcWin->ddx_priv || !pRcWin->pWin)
        return;

    int rx, ry;
    unsigned int rw, rh;
    cdpWindowRootRect(pRcWin->pWin, &rx, &ry, &rw, &rh);

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    win.pendingX = rx;
    win.pendingY = ry;
    win.pendingW = rw;
    win.pendingH = rh;
    cdpMarkPending(win, CDP_DIRTY_FRAME);
}

static void
cdpFrameResizeWindow(RootcompWindowPtr pRcWin, int x, int y,
                     unsigned int w, unsigned int h)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    if (gCdpInAppKitConfigure || !pRcWin || !pRcWin->ddx_priv || !pRcWin->pWin)
        return;

    int rx, ry;
    unsigned int rw, rh;
    cdpWindowRootRect(pRcWin->pWin, &rx, &ry, &rw, &rh);

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    win.pendingX = rx;
    win.pendingY = ry;
    win.pendingW = rw;
    win.pendingH = rh;
    cdpMarkPending(win, CDP_DIRTY_FRAME);
}

static void
cdpFrameRestackWindow(RootcompWindowPtr pRcWin, WindowPtr pOldNextSib)
{
    (void)pOldNextSib;
    if (!pRcWin || !pRcWin->ddx_priv || !pRcWin->pWin)
        return;

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    WindowPtr pNextSib = pRcWin->pWin->nextSib;
    BOOL hasNextSib = (pNextSib != NULL);
    RootcompWindowPtr belowRcWin = pNextSib ? RootcompGetWindow(pNextSib) : NULL;
    XQuartzCDPWindow *belowWin = (belowRcWin && belowRcWin->ddx_priv)
                                 ? (__bridge XQuartzCDPWindow *)belowRcWin->ddx_priv
                                 : nil;

    XQuartzPerformOnMainThread(^{
        if (win.destroyed || !win.window)
            return;
        if (win.inFullscreenHost) {
            CALayer *hostLayer = cdpFullscreenHostLayer();
            if (!hostLayer || !win.lastMapped || !win.surfaceLayer)
                return;
            [gCdpMainWindows removeObject:win];
            if (belowWin && [gCdpMainWindows containsObject:belowWin]) {
                NSUInteger idx = [gCdpMainWindows indexOfObject:belowWin];
                [gCdpMainWindows insertObject:win atIndex:idx + 1];
            } else if (!hasNextSib) {
                [gCdpMainWindows insertObject:win atIndex:0];
            } else {
                [gCdpMainWindows addObject:win];
            }
            [CATransaction begin];
            [CATransaction setDisableActions:YES];
            for (XQuartzCDPWindow *entry in gCdpMainWindows) {
                if (entry.lastMapped)
                    [entry syncFullscreenLayersInHost:hostLayer hostHeight:cdpFullscreenHostHeight()];
            }
            [CATransaction commit];
            return;
        }
        if (!win.window.isVisible)
            return;
        if (belowWin && belowWin.window && belowWin.window.isVisible)
            [win.window orderWindow:NSWindowAbove relativeTo:belowWin.window.windowNumber];
        else if (!hasNextSib)
            [win.window orderBack:nil];
    });
}

static void
cdpForceOpaqueAlpha(IOSurfaceRef surface, const BoxRec *boxes, int nrects)
{
    size_t width = IOSurfaceGetWidth(surface);
    size_t height = IOSurfaceGetHeight(surface);
    size_t stride = IOSurfaceGetBytesPerRow(surface) / 4;
    uint32_t *base = (uint32_t *)IOSurfaceGetBaseAddress(surface);
    if (!base || !width || !height || !stride)
        return;

    if (!boxes || nrects <= 0) {
        for (size_t y = 0; y < height; y++) {
            uint32_t *row = base + y * stride;
            for (size_t x = 0; x < width; x++)
                row[x] |= 0xFF000000u;
        }
        return;
    }

    for (int i = 0; i < nrects; i++) {
        int x1 = boxes[i].x1 < 0 ? 0 : boxes[i].x1;
        int y1 = boxes[i].y1 < 0 ? 0 : boxes[i].y1;
        int x2 = boxes[i].x2 > (int)width ? (int)width : boxes[i].x2;
        int y2 = boxes[i].y2 > (int)height ? (int)height : boxes[i].y2;
        for (int y = y1; y < y2; y++) {
            uint32_t *row = base + (size_t)y * stride;
            for (int x = x1; x < x2; x++)
                row[x] |= 0xFF000000u;
        }
    }
}

static void
cdpFrameFlushDamage(RootcompWindowPtr pRcWin, PixmapPtr pPixmap, RegionPtr pRegion)
{
    if (!pRcWin || !pRcWin->ddx_priv || !pPixmap)
        return;

    IOSurfaceRef surface = cdpPixmapGetIOSurface(pPixmap);
    if (!surface)
        return;

    BOOL fullFlush = (pRegion == NULL);
    if (pRegion && RegionNumRects(pRegion) <= 0)
        return;

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    if (win.opaque) {
        /* X11 depth-24 fb drawing leaves the top byte clear; CoreAnimation needs opaque alpha. */
        if (fullFlush)
            cdpForceOpaqueAlpha(surface, NULL, 0);
        else
            cdpForceOpaqueAlpha(surface,
                                RegionRects(pRegion),
                                RegionNumRects(pRegion));
    }

    if (win.pendingSurface != surface) {
        if (win.pendingSurface)
            CFRelease(win.pendingSurface);
        CFRetain(surface);
        win.pendingSurface = surface;
    }

    if (pRcWin->pWin && pRcWin->pWin->mapped != 0 && !win.mapped) {
        win.mapped = YES;
        win.pendingOrderFront = YES;
    }
    cdpMarkPending(win, CDP_DIRTY_DAMAGE);
}

void
cdpFrameFlushBatch(void)
{
    if (!gCdpPendingWindows || gCdpPendingWindows.count == 0)
        return;

    NSArray<XQuartzCDPWindow *> *batch = gCdpPendingWindows.allObjects;
    [gCdpPendingWindows removeAllObjects];

    NSMutableArray<dispatch_block_t> *ops = [NSMutableArray arrayWithCapacity:batch.count];
    for (XQuartzCDPWindow *win in batch) {
        unsigned int mask = win.pendingMask;
        if (!mask)
            continue;

        int rx = win.pendingX;
        int ry = win.pendingY;
        unsigned int rw = win.pendingW;
        unsigned int rh = win.pendingH;
        IOSurfaceRef surface = win.pendingSurface;
        BOOL orderFront = win.pendingOrderFront;
        CGPathRef shapePath = win.pendingShapePath;
        NSWindowStyleMask styleMask = win.pendingStyleMask;
        NSString *title = win.pendingTitle;

        win.pendingMask = 0;
        win.pendingSurface = NULL;
        win.pendingOrderFront = NO;
        win.pendingShapePath = NULL;
        win.pendingTitle = nil;

        if ((mask & CDP_DIRTY_DAMAGE) && surface) {
            /* Unlock/relock once per window per X11 turn to bump the IOSurface seed. */
            IOSurfaceUnlock(surface, 0, NULL);
            IOSurfaceLock(surface, 0, NULL);
        }

        [ops addObject:^{
            if (!win.destroyed && win.window) {
                if (mask & CDP_DIRTY_STYLE)
                    [win applyStyleMaskOnMain:styleMask];
                if (mask & CDP_DIRTY_TITLE)
                    [win applyTitleOnMain:title];
                if (mask & CDP_DIRTY_FRAME)
                    [win applyFrameOnMainWithRectX:rx y:ry width:rw height:rh];
                if ((mask & CDP_DIRTY_SHAPE) && win.surfaceLayer) {
                    if (!shapePath) {
                        win.surfaceLayer.mask = nil;
                    } else {
                        CAShapeLayer *shapeLayer = [CAShapeLayer layer];
                        shapeLayer.path = shapePath;
                        win.surfaceLayer.mask = shapeLayer;
                    }
                }
                if ((mask & CDP_DIRTY_DAMAGE) && surface) {
                    if (orderFront) {
                        win.lastMapped = YES;
                        if (win.inFullscreenHost) {
                            CALayer *hostLayer = cdpFullscreenHostLayer();
                            if (hostLayer)
                                [win syncFullscreenLayersInHost:hostLayer hostHeight:cdpFullscreenHostHeight()];
                        } else {
                            [win.window orderFront:nil];
                            cdpTrackWindowNumber(win.window.windowNumber);
                        }
                    }
                    CALayer *layer = win.surfaceLayer;
                    if (layer) {
                        layer.contentsScale = cdpGetBackingScale();
                        if (!win.inFullscreenHost)
                            layer.frame = win.window.contentView.bounds;
                        /* Required so CoreAnimation re-samples the same IOSurfaceRef after seed bump. */
                        layer.contents = nil;
                        layer.contents = (__bridge id)surface;
                    }
                }
            }
            if (shapePath)
                CGPathRelease(shapePath);
            if (surface)
                CFRelease(surface);
        }];
    }

    if (ops.count == 0)
        return;

    XQuartzPerformOnMainThread(^{
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        for (dispatch_block_t op in ops)
            op();
        [CATransaction commit];
    });
}

static void
cdpFrameBlockHandler(ScreenPtr pScreen, void *pTimeout)
{
    cdpFrameScreenPtr pCdp = dixLookupPrivate(&pScreen->devPrivates, &cdpFrameScreenKey);
    if (pCdp && pCdp->BlockHandler) {
        pScreen->BlockHandler = pCdp->BlockHandler;
        pCdp->BlockHandler(pScreen, pTimeout);
        pScreen->BlockHandler = cdpFrameBlockHandler;
    }
    cdpFrameFlushBatch();
}

static Bool
cdpFrameCloseScreen(ScreenPtr pScreen)
{
    cdpFrameScreenPtr pCdp = dixLookupPrivate(&pScreen->devPrivates, &cdpFrameScreenKey);
    CloseScreenProcPtr origClose = pCdp ? pCdp->CloseScreen : NULL;

    if (pCdp) {
        pScreen->BlockHandler = pCdp->BlockHandler;
        pScreen->CloseScreen = pCdp->CloseScreen;
        dixSetPrivate(&pScreen->devPrivates, &cdpFrameScreenKey, NULL);
        free(pCdp);
    }

    cdpFullscreenClearGeneration();
    return origClose ? origClose(pScreen) : TRUE;
}

void
cdpFrameAttachAllToFullscreenHost(CALayer *hostLayer, CGFloat hostHeight)
{
    if (!hostLayer)
        return;

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    for (XQuartzCDPWindow *win in [gCdpMainWindows copy]) {
        if (win.destroyed)
            continue;
        win.inFullscreenHost = YES;
        if (win.window) {
            cdpUntrackWindowNumber(win.window.windowNumber);
            [win.window orderOut:nil];
        }
        [win syncFullscreenLayersInHost:hostLayer hostHeight:hostHeight];
    }
    [CATransaction commit];
}

void
cdpFrameLayoutFullscreenHost(CALayer *hostLayer, CGFloat hostHeight)
{
    if (!hostLayer)
        return;

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    for (XQuartzCDPWindow *win in [gCdpMainWindows copy]) {
        if (win.destroyed || !win.inFullscreenHost)
            continue;
        [win syncFullscreenLayersInHost:hostLayer hostHeight:hostHeight];
    }
    [CATransaction commit];
}

void
cdpFrameDetachAllFromFullscreenHost(void)
{
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    for (XQuartzCDPWindow *win in [gCdpMainWindows copy]) {
        if (win.destroyed || !win.inFullscreenHost)
            continue;
        win.inFullscreenHost = NO;
        [win removeTitlebarLayerOnMain];
        if (win.surfaceLayer && win.window && win.window.contentView.layer) {
            win.surfaceLayer.contentsScale = cdpGetBackingScale();
            win.surfaceLayer.frame = win.window.contentView.bounds;
            if (win.surfaceLayer.superlayer != win.window.contentView.layer)
                [win.window.contentView.layer addSublayer:win.surfaceLayer];
        }
        if (win.lastMapped && win.window) {
            [win.window orderFront:nil];
            cdpTrackWindowNumber(win.window.windowNumber);
        }
    }
    [CATransaction commit];
}

Bool
cdpFrameScreenInit(ScreenPtr pScreen)
{
    if (!pScreen)
        return FALSE;

    if (!dixRegisterPrivateKey(&cdpFrameScreenKey, PRIVATE_SCREEN, 0))
        return FALSE;

    cdpFrameScreenPtr pCdp = calloc(1, sizeof(*pCdp));
    if (!pCdp)
        return FALSE;

    pCdp->BlockHandler = pScreen->BlockHandler;
    pCdp->CloseScreen = pScreen->CloseScreen;
    dixSetPrivate(&pScreen->devPrivates, &cdpFrameScreenKey, pCdp);

    pScreen->BlockHandler = cdpFrameBlockHandler;
    pScreen->CloseScreen = cdpFrameCloseScreen;
    return TRUE;
}

void
cdpFrameSetWindowStyleMask(RootcompWindowPtr pRcWin, unsigned long styleMask)
{
    if (!pRcWin || !pRcWin->ddx_priv)
        return;

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    win.pendingStyleMask = (NSWindowStyleMask)styleMask;
    cdpMarkPending(win, CDP_DIRTY_STYLE);
}

void
cdpFrameSetWindowTitle(RootcompWindowPtr pRcWin, const char *title)
{
    if (!pRcWin || !pRcWin->ddx_priv)
        return;

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    win.pendingTitle = title ? ([NSString stringWithUTF8String:title] ?: @"") : @"";
    cdpMarkPending(win, CDP_DIRTY_TITLE);
}

void
cdpFrameRefreshAllWindowStyles(void)
{
    Bool nativeDecorations = cdpAppleWMGetNativeDecorations();
    for (XQuartzCDPWindow *win in gCdpLiveWindows.allObjects) {
        WindowPtr pWin = win.xWin;
        if (!pWin)
            continue;
        unsigned long rawStyle = cdpResolveWindowStyle(pWin, nativeDecorations);
        win.pendingStyleMask = (NSWindowStyleMask)rawStyle;
        cdpMarkPending(win, CDP_DIRTY_STYLE);
    }
}

void
cdpFrameRepositionAllWindows(void)
{
    for (XQuartzCDPWindow *win in gCdpLiveWindows.allObjects) {
        WindowPtr pWin = win.xWin;
        if (!pWin)
            continue;
        int rx, ry;
        unsigned int rw, rh;
        cdpWindowRootRect(pWin, &rx, &ry, &rw, &rh);
        win.pendingX = rx;
        win.pendingY = ry;
        win.pendingW = rw;
        win.pendingH = rh;
        cdpMarkPending(win, CDP_DIRTY_FRAME);
    }
}

void
cdpFrameSetWindowLevel(RootcompWindowPtr pRcWin, long level)
{
    if (!pRcWin || !pRcWin->ddx_priv)
        return;

    XQuartzCDPWindow *win = (__bridge XQuartzCDPWindow *)pRcWin->ddx_priv;
    XQuartzPerformOnMainThread(^{
        if (!win.destroyed)
            win.window.level = (NSWindowLevel)level;
    });
}

void
cdpFrameAttachTransient(RootcompWindowPtr child, RootcompWindowPtr parent)
{
    if (!child || !child->ddx_priv)
        return;

    XQuartzCDPWindow *childWin = (__bridge XQuartzCDPWindow *)child->ddx_priv;
    XQuartzCDPWindow *parentWin = (parent && parent->ddx_priv)
                                  ? (__bridge XQuartzCDPWindow *)parent->ddx_priv
                                  : nil;
    XQuartzPerformOnMainThread(^{
        if (childWin.destroyed || !childWin.window)
            return;
        NSWindow *existing = childWin.window.parentWindow;
        if (existing && existing != parentWin.window)
            [existing removeChildWindow:childWin.window];
        if (parentWin && !parentWin.destroyed && parentWin.window &&
            childWin.window.parentWindow != parentWin.window) {
            [parentWin.window addChildWindow:childWin.window ordered:NSWindowAbove];
        }
    });
}

void
cdpFrameFillRootcompProcs(RootcompProcsRec *procs)
{
    if (!procs)
        return;

    procs->CreateWindow = cdpFrameCreateWindow;
    procs->UnrealizeWindow = cdpFrameUnrealizeWindow;
    procs->DestroyWindow = cdpFrameDestroyWindow;
    procs->MoveWindow = cdpFrameMoveWindow;
    procs->ResizeWindow = cdpFrameResizeWindow;
    procs->RestackWindow = cdpFrameRestackWindow;
    procs->SetShape = cdpFrameSetShape;
    procs->FlushDamage = cdpFrameFlushDamage;
}
