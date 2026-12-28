/* X11Application.m -- subclass of NSApplication to multiplex events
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

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#import "X11Application.h"
#import "X11AccessibilityWindow.h"
#import "NSUserDefaults+XQuartzDefaults.h"

#include "darwin.h"
#include "quartz.h"
#include "darwinEvents.h"
#include "quartzKeyboard.h"
#include <X11/extensions/applewmconst.h>
#include "applewmExt.h"
#include "micmap.h"
#include "exglobals.h"

#include <mach/mach.h>
#include <unistd.h>

#include <pthread.h>
#include <stdatomic.h>

// pbproxy/pbproxy.h
extern int
xpbproxy_run(void);

#ifndef XSERVER_VERSION
#define XSERVER_VERSION "?"
#endif

#include <dispatch/dispatch.h>

static dispatch_queue_t eventTranslationQueue;

/*
 * Set aquaMenuBarHeight to the height of the menu bar on the primary screen.  The height is 0 when the menu bar
 * auto-hides.  NSMenu.menuBarHeight reports the height of a visible bar even when the bar is hidden, so measure the
 * top inset of the visibleFrame instead.  The measurement is valid only while we do not hide the bar ourselves.
 * Call this on the main thread.  If notify is true and the height changed, tell the server thread.
 */
static void
RefreshMenuBarHeight(BOOL notify)
{
    NSScreen * const primaryScreen = NSScreen.screens.firstObject;
    SystemUIMode mode;

    GetSystemUIMode(&mode, NULL);
    if (!primaryScreen || mode != kUIModeNormal)
        return;

    const int height = MAX(0, lround(NSHeight(primaryScreen.frame) - NSMaxY(primaryScreen.visibleFrame)));
    if (height == aquaMenuBarHeight)
        return;

    aquaMenuBarHeight = height;
    if (notify)
        DarwinSendDisplayChanged();
}

#ifndef __has_feature
#define __has_feature(x) 0
#endif

#ifndef CF_RETURNS_RETAINED
#if __has_feature(attribute_cf_returns_retained)
#define CF_RETURNS_RETAINED __attribute__((cf_returns_retained))
#else
#define CF_RETURNS_RETAINED
#endif
#endif

#ifndef APPKIT_APPFLAGS_HACK
#define APPKIT_APPFLAGS_HACK 1
#endif

extern Bool noTestExtensions;
extern Bool noRenderExtension;

static TISInputSourceRef last_key_layout;

/* This preference is only tested on Lion or later as it's not relevant to
 * earlier OS versions.
 */
Bool XQuartzScrollInDeviceDirection = FALSE;

extern int darwinFakeButtons;

/* Store the mouse location while in the background, and update X11's pointer
 * location when we become the foreground application
 */
static NSPoint bgMouseLocation;
static BOOL bgMouseLocationUpdated = FALSE;

X11Application *X11App;

#define ALL_KEY_MASKS (NSShiftKeyMask | NSControlKeyMask | \
                       NSAlternateKeyMask | NSCommandKeyMask)

#if APPKIT_APPFLAGS_HACK && __MAC_OS_X_VERSION_MAX_ALLOWED >= 101500
// This was removed from the SDK in 10.15
@interface NSApplication () {
@protected
    /* All instance variables are private */
    short               _running;
    struct __appFlags {
        unsigned int        _hidden:1;
        unsigned int        _appleEventActivationInProgress:1;
        unsigned int        _active:1;
        unsigned int        _hasBeenRun:1;
        unsigned int        _doingUnhide:1;
        unsigned int        _delegateReturnsValidRequestor:1;
        unsigned int        _deactPending:1;
        unsigned int        _invalidState:1;
        unsigned int        _invalidEvent:1;
        unsigned int        _postedWindowsNeedUpdateNote:1;
        unsigned int        _wantsToActivate:1;
        unsigned int        _doingHide:1;
        unsigned int        _dontSendShouldTerminate:1;
        unsigned int        _ignoresFullScreen:1;
        unsigned int        _finishedLaunching:1;
        unsigned int        _hasEventDelegate:1;
        unsigned int        _appTerminating:1;
        unsigned int        _didNSOpenOrPrint:1;
        unsigned int        _inDealloc:1;
        unsigned int        _pendingDidFinish:1;
        unsigned int        _hasKeyFocus:1;
        unsigned int        _panelsNonactivating:1;
        unsigned int        _hiddenOnLaunch:1;
        unsigned int        _openStatus:2;
        unsigned int        _batchOrdering:1;
        unsigned int        _waitingForTerminationReply:1;
        unsigned int        _unused:1;
        unsigned int        _enumeratingMemoryPressureHandlers:1;
        unsigned int        _didTryRestoringPersistentState:1;
        unsigned int        _windowDragging:1;
        unsigned int        _mightBeSwitching:1;
    }                   _appFlags;
    id                  _mainMenu;
}
@end
#endif

@interface NSApplication (Internal)
- (void)_setKeyWindow:(id)window;
- (void)_setMainWindow:(id)window;
@end

@interface X11Application (Private)
- (void) sendX11NSEvent:(NSEvent *)e;
@end

@interface X11Application ()
@property (nonatomic, readwrite, assign) OSX_BOOL x_active;
@property (nonatomic, readwrite, strong) NSMutableArray<X11AccessibilityWindow *> *ax_windows;
@property (nonatomic, readwrite, strong) NSMutableDictionary<NSNumber *, X11AccessibilityWindow *> *ax_windows_by_id;
@property (nonatomic, readwrite, strong) id ax_main_element;
@property (nonatomic, readwrite, strong) id ax_focused_element;

/* The open Dock request. A request id is valid only until activation ends the request, and id 0 is valid, so a
 * separate flag tells whether a request is open.
 */
@property (nonatomic, readwrite, assign) NSInteger attention_request;
@property (nonatomic, readwrite, assign) OSX_BOOL attention_request_open;

- (void) set_user_attention:(int)level;

/* The open force quit alert, or nil. The alert is a window of its own, not a modal session, so X11 windows keep their
 * input and a cancel needs no modal loop. A new offer starts a new generation, so the timeout of an earlier alert
 * cannot close a later one. The owner is the index of the client that sent the offer.
 */
@property (nonatomic, readwrite, strong) NSAlert *force_quit_alert;
@property (nonatomic, readwrite, assign) unsigned long force_quit_window;
@property (nonatomic, readwrite, assign) int force_quit_owner;
@property (nonatomic, readwrite, assign) OSX_BOOL force_quit_x_was_active;
@property (nonatomic, readwrite, assign) NSUInteger force_quit_generation;

- (void) offer_force_quit:(unsigned long)xid flags:(unsigned int)flags title:(NSString *)title owner:(int)owner;
- (void) cancel_force_quit:(unsigned long)xid owner:(int)owner;
- (void) end_force_quit:(int)kind;
- (void) force_quit_button:(NSButton *)sender;
@end

@implementation X11Application

@dynamic delegate;

/* NSApplication.h does not declare these as IBOutlet. Interface Builder needs the declaration. */
@dynamic mainMenu;
@dynamic dockMenu;
@dynamic helpMenu;
@dynamic windowsMenu;
@dynamic servicesMenu;

- (instancetype) init
{
    self = [super init];
    if (self) {
        _controller = [X11Controller new];
        self.delegate = _controller;
    }
    return self;
}

- (void) orderFrontStandardAboutPanel: (id) sender
{
    NSMutableDictionary *dict;
    NSDictionary *infoDict;
    NSString *tem;

    dict = [NSMutableDictionary dictionaryWithCapacity:3];
    infoDict = [[NSBundle mainBundle] infoDictionary];

    [dict setObject: NSLocalizedString(@"The X Window System", @"About panel")
             forKey:@"ApplicationName"];

    tem = [infoDict objectForKey:@"CFBundleShortVersionString"];

    [dict setObject:[NSString stringWithFormat:@"XQuartz %@", tem]
             forKey:@"ApplicationVersion"];

    [dict setObject:[NSString stringWithFormat:@"xorg-server %s",
                     XSERVER_VERSION]
     forKey:@"Version"];

    [self orderFrontStandardAboutPanelWithOptions: dict];
}

static int
cdp_compute_max_backing_scale(void)
{
    int maxScale = 1;
    for (NSScreen *scr in NSScreen.screens) {
        int s = (int)ceil(scr.backingScaleFactor);
        if (s > maxScale)
            maxScale = s;
    }
    return maxScale;
}

- (void) activateX:(OSX_BOOL)state
{
    OSX_BOOL const x_active = self.x_active;

    if (x_active == state)
        return;

    DEBUG_LOG("state=%d, x_active=%d, \n", state, x_active);
    if (state) {
        if (bgMouseLocationUpdated) {
            CGFloat s = (XQuartzUsingCDP && XQuartzBackingScale > 1) ? (CGFloat)XQuartzBackingScale : 1.0;
            DarwinSendPointerEvents(darwinPointer, MotionNotify, 0,
                                    bgMouseLocation.x * s, bgMouseLocation.y * s,
                                    0.0, 0.0);
            bgMouseLocationUpdated = FALSE;
        }
        XQuartzPerformOnX11Thread(^{
            DEBUG_LOG("kXquartzActivate\n");
            QuartzShow();
            AppleWMSendEvent(AppleWMActivationNotify,
                             AppleWMActivationNotifyMask,
                             AppleWMIsActive, 0);

			/* Clicking an X11 window activates X11 without posting
			 * NSApplicationDidBecomeActiveNotification.
			 */
			DarwinKeyboardReloadRepeat();
        });
    }
    else {

        if (darwin_all_modifier_flags)
            DarwinUpdateModKeys(0);

        DarwinInputReleaseButtonsAndKeys(darwinKeyboard);
        DarwinInputReleaseButtonsAndKeys(darwinPointer);
        DarwinInputReleaseButtonsAndKeys(darwinTabletCursor);
        DarwinInputReleaseButtonsAndKeys(darwinTabletStylus);
        DarwinInputReleaseButtonsAndKeys(darwinTabletEraser);

        XQuartzPerformOnX11Thread(^{
            DEBUG_LOG("kXquartzDeactivate\n");
            AppleWMSendEvent(AppleWMActivationNotify,
                             AppleWMActivationNotifyMask,
                             AppleWMIsInactive, 0);
            QuartzHide();
        });
    }

    self.x_active = state;
    [self update_accessibility_focus];
}

- (void) became_key:(NSNotification *)notification
{
    NSWindow *win = [notification object];
    if (win && quartzProcs && quartzProcs->IsX11Window &&
        quartzProcs->IsX11Window((int)win.windowNumber)) {
        [self activateX:YES];
        return;
    }
    [self activateX:NO];
}

- (void) screen_params_changed:(NSNotification *)notification
{
    /* Xplugin's XP_EVENT_DISPLAY_CHANGED covers changes to the display
     * configuration itself. Showing, hiding, moving or resizing the dock
     * never reaches the server, and therefore never reaches the window
     * manager -- which needs it to keep _NET_WORKAREA and window zooming
     * honest.  AppKit does tell us, so forward it down the same path a
     * display change takes.
     *
     * This has to happen here rather than in quartz-wm: xp_init() with
     * XP_DOCK_SUPPORT, which quartz-wm needs for minimize and restore,
     * leaves that process with no screen parameter notifications at all and
     * a permanently stale [NSScreen visibleFrame].
     */
    DarwinSendDisplayChanged();
}

/* macOS posts no notification when key repeat settings change. Switching to
 * System Settings deactivates XQuartz, so recheck them on activation.
 */
- (void) reload_key_repeat:(NSNotification *)notification
{
    XQuartzPerformOnX11Thread(^{
        DarwinKeyboardReloadRepeat();
    });
}

/* Symbolic hotkey IDs from com.apple.symbolichotkeys */
#define SYMBOLIC_HOTKEY_NEXT_WINDOW 27
#define SYMBOLIC_HOTKEY_PREVIOUS_WINDOW 28

/* Return YES if the key event matches the user's "Move focus to next window" or "Move focus to the previous window"
 * hotkey. The Window menu item has a fixed key equivalent, so it does not follow a custom hotkey.
 */
static BOOL
window_cycle_hotkey(NSEvent *e, int *request)
{
    static NSUserDefaults *hotkeyDefaults;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        hotkeyDefaults = [[NSUserDefaults alloc] initWithSuiteName:@"com.apple.symbolichotkeys"];
    });

    NSDictionary * const hotkeys = [hotkeyDefaults dictionaryForKey:@"AppleSymbolicHotKeys"];
    NSUInteger const mask = NSEventModifierFlagShift | NSEventModifierFlagControl | NSEventModifierFlagOption |
                            NSEventModifierFlagCommand;
    NSUInteger const flags = e.modifierFlags & mask;
    static const struct {
        int id;
        int request;
    } cycle_hotkeys[] = {
        { SYMBOLIC_HOTKEY_NEXT_WINDOW, AppleWMNextWindow },
        { SYMBOLIC_HOTKEY_PREVIOUS_WINDOW, AppleWMPreviousWindow },
    };

    for (size_t i = 0; i < sizeof(cycle_hotkeys) / sizeof(cycle_hotkeys[0]); i++) {
        NSDictionary * const hotkey = hotkeys[[NSString stringWithFormat:@"%d", cycle_hotkeys[i].id]];
        if (![hotkey isKindOfClass:NSDictionary.class] || ![hotkey[@"enabled"] boolValue])
            continue;

        NSDictionary * const value = hotkey[@"value"];
        NSArray * const parameters = [value isKindOfClass:NSDictionary.class] ? value[@"parameters"] : nil;
        if (![parameters isKindOfClass:NSArray.class] || parameters.count < 3)
            continue;

        /* Parameters are: character code, virtual key code, modifier flags */
        if ([parameters[1] unsignedIntegerValue] == e.keyCode &&
            ([parameters[2] unsignedIntegerValue] & mask) == flags) {
            *request = cycle_hotkeys[i].request;
            return YES;
        }
    }

    return NO;
}

- (void) sendEvent:(NSEvent *)e
{
    /* Don't try sending to X if we haven't initialized.  This can happen if AppKit takes over
     * (eg: uncaught exception) early in launch.
     */
    if (!eventTranslationQueue) {
        [super sendEvent:e];
        return;
    }

    OSX_BOOL for_appkit, for_x;
    OSX_BOOL const x_active = self.x_active;

    /* By default pass down the responder chain and to X. */
    for_appkit = YES;
    for_x = YES;

    switch ([e type]) {
    case NSLeftMouseDown:
    case NSRightMouseDown:
    case NSOtherMouseDown:
    case NSLeftMouseUp:
    case NSRightMouseUp:
    case NSOtherMouseUp:
    case NSScrollWheel:
    {
        NSWindow *ewin = [e window];
        BOOL isX11Win = (ewin != nil && quartzProcs && quartzProcs->IsX11Window &&
                         quartzProcs->IsX11Window((int)ewin.windowNumber));
        BOOL inX11Content = NO;
        if (isX11Win && ewin.contentView) {
            NSPoint pt = [ewin.contentView convertPoint:[e locationInWindow] fromView:nil];
            inX11Content = NSPointInRect(pt, ewin.contentView.bounds);
        }

        if (ewin != nil && !inX11Content) {
            /* Pointer event is on an AppKit window (or native X11 window chrome). */
            for_x = NO;
            if (!isX11Win && x_active) {
                /* Only a click on the alert may lead to the restore in end_force_quit. */
                self.force_quit_x_was_active = self.force_quit_alert != nil &&
                                               ewin == self.force_quit_alert.window;
                [self activateX:NO];
            }
        }
        else if ([self modalWindow] == nil) {
            /* Must be an X window (raw CGWindow in xpr, or content view in cdp). */
            if (!isX11Win)
                for_appkit = NO;

            if (!x_active && quartzProcs->IsX11Window([e windowNumber])) {
                if (!isX11Win) {
                    if ([self respondsToSelector:@selector(_setKeyWindow:)] && [self respondsToSelector:@selector(_setMainWindow:)]) {
                        NSWindow *keyWindow = [self keyWindow];
                        if (keyWindow) {
                            [self _setKeyWindow:nil];
                            [keyWindow resignKeyWindow];
                        }

                        NSWindow *mainWindow = [self mainWindow];
                        if (mainWindow) {
                            [self _setMainWindow:nil];
                            [mainWindow resignMainWindow];
                        }
                    } else {
                        /* This has a side effect of causing background apps to steal focus from XQuartz.
                         * Unfortunately, there is no public and stable API to do what we want, but this
                         * is a decent fallback in the off chance that the above selectors get dropped
                         * in the future.
                         */
                        [self deactivate];
                    }
                }

                [self activateX:YES];
            }
        }

        /* We want to force sending to appkit if we're over the menu bar */
        if (!for_appkit) {
            NSPoint NSlocation = [e locationInWindow];
            NSWindow *window = [e window];
            NSRect NSframe, NSvisibleFrame;
            CGRect CGframe, CGvisibleFrame;
            CGPoint CGlocation;

            if (window != nil) {
                NSRect frame = [window frame];
                NSlocation.x += frame.origin.x;
                NSlocation.y += frame.origin.y;
            }

            NSframe = [[NSScreen mainScreen] frame];
            NSvisibleFrame = [[NSScreen mainScreen] visibleFrame];

            CGframe = CGRectMake(NSframe.origin.x, NSframe.origin.y,
                                 NSframe.size.width, NSframe.size.height);
            CGvisibleFrame = CGRectMake(NSvisibleFrame.origin.x,
                                        NSvisibleFrame.origin.y,
                                        NSvisibleFrame.size.width,
                                        NSvisibleFrame.size.height);
            CGlocation = CGPointMake(NSlocation.x, NSlocation.y);

            if (CGRectContainsPoint(CGframe, CGlocation) &&
                !CGRectContainsPoint(CGvisibleFrame, CGlocation))
                for_appkit = YES;
        }

        break;
    }

    case NSKeyDown:
    case NSKeyUp:

        if (_x_active) {
            static BOOL do_swallow = NO;
            static int swallow_keycode;
            int cycle_request;

            if ([e type] == NSKeyDown) {
                /* Before that though, see if there are any global
                 * shortcuts bound to it. */

                if (darwinAppKitModMask &[e modifierFlags]) {
                    /* Override to force sending to Appkit */
                    swallow_keycode = [e keyCode];
                    do_swallow = YES;
                    for_x = NO;
                } else if (XQuartzEnableKeyEquivalents && window_cycle_hotkey(e, &cycle_request)) {
                    swallow_keycode = [e keyCode];
                    do_swallow = YES;
                    for_x = NO;
                    for_appkit = NO;
                    DarwinSendControllerNotify(cycle_request, 0);
                } else if (XQuartzEnableKeyEquivalents &&
                           quartzProcs->IsSymbolicHotkeyEvent([e eventRef])) {
                    swallow_keycode = [e keyCode];
                    do_swallow = YES;
                    for_x = NO;
                }
                else if (XQuartzEnableKeyEquivalents &&
                         [[self mainMenu] performKeyEquivalent:e]) {
                    swallow_keycode = [e keyCode];
                    do_swallow = YES;
                    for_appkit = NO;
                    for_x = NO;
                }
                else if (!XQuartzIsRootless
                         && ([e modifierFlags] & ALL_KEY_MASKS) ==
                         (NSCommandKeyMask | NSAlternateKeyMask)
                         && ([e keyCode] == 0 /*a*/ || [e keyCode] ==
                             53 /*Esc*/)) {
                    /* We have this here to force processing fullscreen
                     * toggle even if XQuartzEnableKeyEquivalents is disabled */
                    swallow_keycode = [e keyCode];
                    do_swallow = YES;
                    for_x = NO;
                    for_appkit = NO;
                    [self.controller toggle_fullscreen:nil];
                }
                else {
                    /* No kit window is focused, so send it to X. */
                    for_appkit = NO;

                    /* Reset our swallow state if we're seeing the same keyCode again.
                     * This can happen if we become !_x_active when the keyCode we
                     * intended to swallow is delivered.  See:
                     * https://bugs.freedesktop.org/show_bug.cgi?id=92648
                     */
                    if ([e keyCode] == swallow_keycode) {
                        do_swallow = NO;
                    }
                }
            }
            else {       /* KeyUp */
                /* If we saw a key equivalent on the down, don't pass
                 * the up through to X. */
                if (do_swallow && [e keyCode] == swallow_keycode) {
                    do_swallow = NO;
                    for_x = NO;
                }
            }
        }
        else {       /* !_x_active */
            for_x = NO;
        }
        break;

    case NSFlagsChanged:
        /* Don't tell X11 about modifiers changing while it's not active */
        if (!_x_active)
            for_x = NO;
        break;

    case NSAppKitDefined:
        switch ([e subtype]) {
            static BOOL x_was_active = NO;

        case NSApplicationActivatedEventType:
            for_x = NO;
            if ([e window] == nil && x_was_active) {
                BOOL order_all_windows = YES;
                for_appkit = NO;

#if APPKIT_APPFLAGS_HACK
                /* FIXME: This is a hack to avoid passing the event to AppKit which
                 *        would result in it raising one of its windows.
                 */
                _appFlags._active = YES;
#endif

                [self set_front_process:nil];

                /* Get the Spaces preference for SwitchOnActivate */
                BOOL const workspaces = [NSUserDefaults.dockDefaults boolForKey:@"workspaces"];
                if (workspaces) {
                    order_all_windows = [NSUserDefaults.globalDefaults boolForKey:@"AppleSpacesSwitchOnActivate"];
                }

                /* A click on the Dock icon also sends a reopen event. applicationShouldHandleReopen:hasVisibleWindows:
                 * forwards it to the window manager, which restores a minimized window if none is visible.
                 *
                 * TODO: In the workspaces && !AppleSpacesSwitchOnActivate case, the windows are ordered
                 *       correctly, but we need to activate the top window on this space if there is
                 *       none active.
                 */
                if ([e data2] & 0x10) {         // 0x10 (bfCPSOrderAllWindowsForward) is set when we use cmd-tab or the dock icon
                    XQuartzPerformOnX11Thread(^{
                        DEBUG_LOG("BringAllToFront\n");
                        if (quartzProcs && quartzProcs->BringAllToFront)
                            quartzProcs->BringAllToFront();
                    });
                }
            }
            break;

        case 18:         /* ApplicationDidReactivate */
            if (XQuartzFullscreenVisible) for_appkit = NO;
            break;

        case NSApplicationDeactivatedEventType:
            for_x = NO;

            x_was_active = _x_active;
            if (_x_active)
                [self activateX:NO];
            break;
        }
        break;

    default:
        break;          /* for gcc */
    }

    if (for_appkit) {
        [super sendEvent:e];
    }

    if (for_x) {
        dispatch_async(eventTranslationQueue, ^{
            [self sendX11NSEvent:e];
        });
    }
}

- (void) set_apps_menu:(NSArray *)list
{
    [self.controller set_apps_menu:list];
}

/* Return the native (CoreGraphics) window id of this process's frontmost
 * on-screen X11 window, or 0 if there is none. The window list is ordered
 * front-to-back, so the first of our X11 windows is the frontmost one.
 */
static int
x11_front_window_id(void)
{
    int ret = 0;
    CFArrayRef windows = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
        kCGNullWindowID);

    if (windows == NULL)
        return ret;

    for (CFIndex i = 0, count = CFArrayGetCount(windows); i < count; i++) {
        CFDictionaryRef info = CFArrayGetValueAtIndex(windows, i);
        CFNumberRef numRef = CFDictionaryGetValue(info, kCGWindowNumber);
        int num = 0;

        if (numRef != NULL && CFNumberGetValue(numRef, kCFNumberIntType, &num)
            && quartzProcs->IsX11Window(num)) {
            ret = num;
            break;
        }
    }

    CFRelease(windows);
    return ret;
}

- (void) set_front_process:unused
{
    OSX_BOOL activated = NO;

    /* -[NSApplication activateIgnoringOtherApps:] is no longer honored under the
     * macOS cooperative activation model (it defers and ultimately drops the
     * request), so let the display mode activate the frontmost X11 window where
     * supported.
     */
    int const wid = x11_front_window_id();
    if (wid != 0)
        activated = quartzProcs->ActivateWindow(wid);

    if (!activated)
        [NSApp activateIgnoringOtherApps:YES];

    if ([self modalWindow] == nil)
        [self activateX:YES];
}

- (void) show_hide_menubar:(NSNumber *)state
{
    /* Also shows/hides the dock */
    if ([state boolValue])
        SetSystemUIMode(kUIModeNormal, 0);
    else
        SetSystemUIMode(kUIModeAllHidden,
                        XQuartzFullscreenMenu ? kUIOptionAutoShowMenuBar : 0);                   // kUIModeAllSuppressed or kUIOptionAutoShowMenuBar can be used to allow "mouse-activation"

    RefreshMenuBarHeight(YES);
}

- (void) launch_client:(NSString *)cmd
{
    (void)[self.controller application:self openFile:cmd];
}


- (void) read_defaults
{
    NSUserDefaults * const defaults = NSUserDefaults.xquartzDefaults;

    XQuartzRootlessDefault = [defaults boolForKey:XQuartzPrefKeyRootless];
    XQuartzFullscreenMenu = [defaults boolForKey:XQuartzPrefKeyFullscreenMenu];
    XQuartzFullscreenDisableHotkeys = ![defaults boolForKey:XQuartzPrefKeyFullscreenHotkeys];

    darwinFakeButtons = [defaults boolForKey:XQuartzPrefKeyFakeButtons];
    XQuartzOptionSendsAlt = [defaults boolForKey:XQuartzPrefKeyOptionSendsAlt];

    if (darwinFakeButtons) {
        NSString * const fake2 = [defaults stringForKey:XQuartzPrefKeyFakeButton2];
        if (fake2) {
            darwinFakeMouse2Mask = DarwinParseModifierList(fake2.UTF8String, TRUE);
        }

        NSString * const fake3 = [defaults stringForKey:XQuartzPrefKeyFakeButton3];
        if (fake3) {
            darwinFakeMouse3Mask = DarwinParseModifierList(fake3.UTF8String, TRUE);
        }
    }

    NSString * const appKitModifiers = [defaults stringForKey:XQuartzPrefKeyAppKitModifiers];
    if (appKitModifiers) {
        darwinAppKitModMask = DarwinParseModifierList(appKitModifiers.UTF8String, TRUE);
    }

    NSString * const windowItemModifiers = [defaults stringForKey:XQuartzPrefKeyWindowItemModifiers];
    if (windowItemModifiers) {
        windowItemModMask = DarwinParseModifierList(windowItemModifiers.UTF8String, FALSE);
    }

    XQuartzEnableKeyEquivalents = [defaults boolForKey:XQuartzPrefKeyKeyEquivs];

    darwinSyncKeymap = [defaults boolForKey:XQuartzPrefKeySyncKeymap];

    /* OS X 10.8 removed 15-bit backing stores, so depth 15 cannot work.
     * Use the registered default (From Display).
     */
    if ([defaults integerForKey:XQuartzPrefKeyDepth] == 15) {
        [defaults removeObjectForKey:XQuartzPrefKeyDepth];
    }

    darwinDesiredDepth = [defaults integerForKey:XQuartzPrefKeyDepth];

    noTestExtensions = ![defaults boolForKey:XQuartzPrefKeyTESTExtension];
    noRenderExtension = ![defaults boolForKey:XQuartzPrefKeyRENDERExtension];

    XQuartzScrollInDeviceDirection = [defaults boolForKey:XQuartzPrefKeyScrollInDeviceDirection];
}

#pragma mark User attention

- (void) cancel_user_attention
{
    if (!self.attention_request_open)
        return;
    [self cancelUserAttentionRequest:self.attention_request];
    self.attention_request_open = NO;
}

- (void) set_user_attention:(int)level
{
    [self cancel_user_attention];

    /* AppKit does not bounce an active application, so a request then would only hold a stale id. */
    if (level == AppleWMAttentionNone || self.isActive)
        return;

    self.attention_request = [self requestUserAttention:level >= AppleWMAttentionCritical ? NSCriticalRequest
                                                                                          : NSInformationalRequest];
    self.attention_request_open = YES;
}

/* AppKit ends the request itself when the user activates X11. */
- (void) user_attention_became_active:(NSNotification *)notification
{
    self.attention_request_open = NO;
}

#pragma mark Force quit offer

/* The alert expires, so an alert that nobody answers cannot hold the one alert slot. */
#define FORCE_QUIT_TIMEOUT 300.0

/* The first limit counts composed characters. The second limit counts UTF-16 units, so combining marks cannot make the
 * title long.
 */
#define FORCE_QUIT_TITLE_MAX 100
#define FORCE_QUIT_TITLE_MAX_UNITS 300

/* Return YES if C is a control or bidirectional formatting character. */
static OSX_BOOL
force_quit_filtered_char(unichar c)
{
    if (c <= 0x001f || (c >= 0x007f && c <= 0x009f))
        return YES;
    if (c == 0x061c || c == 0x200e || c == 0x200f)
        return YES;
    if ((c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
        return YES;
    return NO;
}

/* The client controls the title. Keep it short, on one line, and without characters that reorder the text. */
static NSString *
force_quit_title(NSString *title)
{
    NSMutableString *out = [NSMutableString string];
    NSUInteger i = 0, len = [title length], n = 0;

    while (i < len) {
        NSRange r = [title rangeOfComposedCharacterSequenceAtIndex:i];
        unichar c = [title characterAtIndex:r.location];
        OSX_BOOL filtered = NO;
        NSUInteger j;

        i = NSMaxRange(r);

        if (n == FORCE_QUIT_TITLE_MAX || [out length] + r.length > FORCE_QUIT_TITLE_MAX_UNITS) {
            [out appendString:@"…"];
            break;
        }

        if (r.length == 1 && (c == '\n' || c == '\r' || c == '\t' || c == 0x2028 || c == 0x2029)) {
            [out appendString:@" "];
            n++;
            continue;
        }

        for (j = r.location; j < NSMaxRange(r); j++) {
            unichar u = [title characterAtIndex:j];

            if (u == '\n' || u == '\r' || u == '\t' || u == 0x2028 || u == 0x2029 || force_quit_filtered_char(u)) {
                filtered = YES;
                break;
            }
        }
        if (filtered)
            continue;

        [out appendString:[title substringWithRange:r]];
        n++;
    }

    return [out stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
}

/* KIND is the event kind to send, or -1 for no event. */
- (void) end_force_quit:(int)kind
{
    /* The property holds the only reference. Autoreleasing keeps the alert and its button alive until the click
     * that called this method ends.
     */
    NSAlert * __autoreleasing alert = self.force_quit_alert;
    unsigned long xid = self.force_quit_window;

    if (alert == nil)
        return;

    [alert.window orderOut:nil];
    self.force_quit_alert = nil;

    /* A click on the alert took the keyboard from the X11 windows. Give it back if nothing else took it since. */
    if (self.force_quit_x_was_active && !self.x_active && self.isActive && self.keyWindow == nil)
        [self activateX:YES];

    if (kind >= 0)
        DarwinSendControllerNotify(kind, (uint32_t)xid);
}

- (void) force_quit_button:(NSButton *)sender
{
    NSAlert *alert = self.force_quit_alert;

    /* A button of an alert that ended while the mouse was still down must not answer the next alert. */
    if (alert == nil || ![alert.buttons containsObject:sender])
        return;
    [self end_force_quit:sender == [alert.buttons objectAtIndex:1] ? AppleWMForceQuitAccepted
                                                                   : AppleWMForceQuitDeclined];
}

- (void) offer_force_quit:(unsigned long)xid flags:(unsigned int)flags title:(NSString *)raw_title owner:(int)owner
{
    NSString *title, *header, *message;
    NSAlert *alert;
    NSButton *button;
    NSUInteger generation;

    /* The window manager has no alert to wait for, so it learns at once that this offer ends. */
    if (self.force_quit_alert != nil) {
        DarwinSendControllerNotify(AppleWMForceQuitDeclined, (uint32_t)xid);
        return;
    }

    title = force_quit_title(raw_title != nil ? raw_title : @"");
    if ([title length] > 0)
        header = [NSString
            stringWithFormat:NSLocalizedString(@"“%@” is not responding.", @"Force quit alert title"), title];
    else
        header = NSLocalizedString(@"An X11 application is not responding.", @"Force quit alert title");

    if (flags & AppleWMForceQuitLocal)
        message = [NSString stringWithFormat:NSLocalizedString(
                                @"If you force it to quit, X11 closes all of its windows at once. You lose any unsaved "
                                @"changes. If it does not quit in %d seconds, X11 stops it.",
                                @"Force quit alert message"),
                            AppleWMForceQuitTermGrace];
    else
        message = NSLocalizedString(
            @"If you force it to quit, X11 disconnects the application and closes all of its windows. You lose any "
            @"unsaved changes.",
            @"Force quit alert message");

    alert = [[NSAlert alloc] init];
    alert.alertStyle = NSAlertStyleWarning;
    alert.messageText = header;
    alert.informativeText = message;
    [alert addButtonWithTitle:NSLocalizedString(@"Wait", @"Force quit alert button")];
    [alert addButtonWithTitle:NSLocalizedString(@"Force Quit", @"Force quit alert button")];

    /* Without runModal, the buttons need their own action. */
    for (button in alert.buttons) {
        button.target = self;
        button.action = @selector(force_quit_button:);
    }

    self.force_quit_alert = alert;
    self.force_quit_window = xid;
    self.force_quit_owner = owner;
    self.force_quit_x_was_active = NO;
    generation = ++self.force_quit_generation;

    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(FORCE_QUIT_TIMEOUT * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
        if (self.force_quit_alert != nil && self.force_quit_generation == generation)
            [self end_force_quit:AppleWMForceQuitDeclined];
    });

    /* The alert must show above every X11 window, in every Space, and must not take the keyboard from the window the
     * user types in. Rooted X11 windows sit at levels up to 23 unless RandR captures the display.
     */
    [alert layout];
    alert.window.level = XQuartzIsRootless ? NSModalPanelWindowLevel
                                           : MAX(NSMainMenuWindowLevel + 1, XQuartzShieldingWindowLevel + 2);
    alert.window.collectionBehavior = NSWindowCollectionBehaviorMoveToActiveSpace |
                                      NSWindowCollectionBehaviorFullScreenAuxiliary;
    if ([alert.window isKindOfClass:[NSPanel class]]) {
        NSPanel *panel = (NSPanel *)alert.window;

        panel.becomesKeyOnlyIfNeeded = YES;
    }
    [alert.window center];
    [alert.window orderFrontRegardless];
}

- (void) cancel_force_quit:(unsigned long)xid owner:(int)owner
{
    /* Only the client of the offer can close the alert. */
    if (self.force_quit_alert == nil || owner != self.force_quit_owner || (xid != 0 && xid != self.force_quit_window))
        return;
    [self end_force_quit:-1];
}

#pragma mark Accessibility

- (OSX_BOOL) accessibility_x_focused
{
    return self.x_active && self.isActive && self.keyWindow == nil;
}

- (X11AccessibilityWindow *) accessibility_window_for_native_id:(uint32_t)native_id
{
    return self.ax_windows_by_id[@(native_id)];
}

/* The X11 window that the window manager last activated, whether or not an AppKit window is main. */
- (X11AccessibilityWindow *) accessibility_main_x11_window
{
    for (X11AccessibilityWindow *window in self.ax_windows)
        if (window.state.flags & XQuartzAXWindowMain)
            return window;
    return nil;
}

/* The main and focused windows can change without a new snapshot: XQuartz activates or deactivates, or an AppKit
 * window becomes main or key. AppKit posts the notifications for changes between its own windows.
 */
- (void) update_accessibility_focus
{
    id const main = self.accessibilityMainWindow;
    id const focused = self.accessibilityFocusedWindow;
    Class const x11 = X11AccessibilityWindow.class;

    if (main != self.ax_main_element) {
        OSX_BOOL const involves_x11 = [main isKindOfClass:x11] || [self.ax_main_element isKindOfClass:x11];
        self.ax_main_element = main;
        if (involves_x11)
            NSAccessibilityPostNotification(main ?: self, NSAccessibilityMainWindowChangedNotification);
    }

    if (focused != self.ax_focused_element) {
        OSX_BOOL const involves_x11 = [focused isKindOfClass:x11] || [self.ax_focused_element isKindOfClass:x11];
        self.ax_focused_element = focused;
        if (involves_x11) {
            NSAccessibilityPostNotification(focused ?: self, NSAccessibilityFocusedWindowChangedNotification);
            NSAccessibilityPostNotification(focused ?: self, NSAccessibilityFocusedUIElementChangedNotification);
        }
    }
}

- (void) accessibility_focus_changed:(NSNotification *)notification
{
    [self update_accessibility_focus];
}

- (void) update_accessibility_windows:(NSArray<X11AccessibilityWindowState *> *)states
{
    NSMutableArray<X11AccessibilityWindow *> * const windows = [NSMutableArray arrayWithCapacity:states.count];
    NSMutableDictionary<NSNumber *, X11AccessibilityWindow *> * const by_id =
        [NSMutableDictionary dictionaryWithCapacity:states.count];
    NSMutableArray<X11AccessibilityWindow *> * const created = [NSMutableArray array];

    if (@available(macOS 10.10, *)) {
        for (X11AccessibilityWindowState *state in states) {
            NSNumber * const key = @(state.native_id);
            X11AccessibilityWindow *window = self.ax_windows_by_id[key];

            if (window) {
                [window updateState:state];
            } else {
                window = [[X11AccessibilityWindow alloc] initWithState:state];
                [created addObject:window];
            }
            [windows addObject:window];
            by_id[key] = window;
        }
    }

    for (NSNumber *key in self.ax_windows_by_id) {
        X11AccessibilityWindow * const window = self.ax_windows_by_id[key];

        if (!by_id[key]) {
            NSAccessibilityPostNotification(window, NSAccessibilityUIElementDestroyedNotification);
            [window invalidate];
        }
    }

    self.ax_windows = windows;
    self.ax_windows_by_id = by_id;

    for (X11AccessibilityWindow *window in created)
        NSAccessibilityPostNotification(window, NSAccessibilityWindowCreatedNotification);

    [self update_accessibility_focus];
}

- (NSArray *) accessibilityWindows
{
    NSArray * const windows = [super accessibilityWindows];

    return self.ax_windows.count ? [windows ?: @[] arrayByAddingObjectsFromArray:self.ax_windows] : windows;
}

- (NSArray *) accessibilityChildren
{
    NSArray * const children = [super accessibilityChildren];

    return self.ax_windows.count ? [children ?: @[] arrayByAddingObjectsFromArray:self.ax_windows] : children;
}

- (id) accessibilityMainWindow
{
    return self.mainWindow ? [super accessibilityMainWindow] : self.accessibility_main_x11_window;
}

- (id) accessibilityFocusedWindow
{
    if (self.keyWindow)
        return [super accessibilityFocusedWindow];
    return self.accessibility_x_focused ? self.accessibility_main_x11_window : nil;
}

- (id) accessibilityFocusedUIElement
{
    if (self.keyWindow)
        return [super accessibilityFocusedUIElement];
    return self.accessibility_x_focused ? self.accessibility_main_x11_window : nil;
}

/* point is in AppKit screen coordinates. Away from its windows, AppKit answers with the menu bar. */
- (id) accessibilityHitTest:(NSPoint)point
{
    id const hit = [super accessibilityHitTest:point];
    id const hit_window = [hit respondsToSelector:@selector(accessibilityWindow)] ? [hit accessibilityWindow] : nil;

    if ([hit isKindOfClass:NSWindow.class] || [hit_window isKindOfClass:NSWindow.class])
        return hit;
    for (X11AccessibilityWindow *window in self.ax_windows)
        if (!window.isAccessibilityMinimized && NSPointInRect(point, window.accessibilityFrame))
            return window;
    return hit;
}

/* This will end up at the end of the responder chain. */
- (void) copy:sender
{
    XQuartzPerformOnX11Thread(^{
        DEBUG_LOG("kXquartzPasteboardNotify\n");
        AppleWMSendEvent(AppleWMPasteboardNotify,
                         AppleWMPasteboardNotifyMask,
                         AppleWMCopyToPasteboard, 0);
    });
}

@end

void
X11ApplicationSetWindowMenu(int nitems, const char **items,
                            const char *shortcuts)
{
    @autoreleasepool {
        NSMutableArray <NSArray <NSString *> *> * const allMenuItems = [NSMutableArray array];

        for (int i = 0; i < nitems; i++) {
            NSMutableArray <NSString *> * const menuItem = [NSMutableArray array];
            [menuItem addObject:@(items[i])];

            if (shortcuts[i] == 0) {
                [menuItem addObject:@""];
            } else {
                [menuItem addObject:[NSString stringWithFormat:@"%d", shortcuts[i]]];
            }

            [allMenuItems addObject:menuItem];
        }

        dispatch_async(dispatch_get_main_queue(), ^{
            [X11App.controller set_window_menu:allMenuItems];
        });
    }
}

void
X11ApplicationSetWindowMenuCheck(int idx)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [X11App.controller set_window_menu_check:@(idx)];
    });
}

void
X11ApplicationSetFrontProcess(void)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [X11App set_front_process:nil];
    });
}

void
X11ApplicationSetCanQuit(int state)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        X11App.controller.can_quit = !!state;
    });
}

void
X11ApplicationSetUserAttention(int level)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [X11App set_user_attention:level];
    });
}

void
X11ApplicationOfferForceQuit(unsigned long xid, unsigned int flags, const char *title, unsigned int title_length,
                             int owner)
{
    NSString *string = [[NSString alloc] initWithBytes:title length:title_length encoding:NSUTF8StringEncoding];

    dispatch_async(dispatch_get_main_queue(), ^{
        [X11App offer_force_quit:xid flags:flags title:string owner:owner];
    });
}

void
X11ApplicationCancelForceQuit(unsigned long xid, int owner)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [X11App cancel_force_quit:xid owner:owner];
    });
}

void
X11ApplicationServerReady(void)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [X11App.controller server_ready];
    });
}

void
X11ApplicationShowHideMenubar(int state)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [X11App show_hide_menubar:@(state)];
    });
}

void
X11ApplicationLaunchClient(const char *cmd)
{
    @autoreleasepool {
        NSString *string = @(cmd);
        dispatch_async(dispatch_get_main_queue(), ^{
            [X11App launch_client:string];
        });
    }
}

static _Atomic unsigned accessibility_snapshot_serial;

void
X11ApplicationSetAccessibilityWindows(NSArray<X11AccessibilityWindowState *> *states)
{
    /* Each snapshot is complete, so the main thread takes only the newest one that is queued. */
    unsigned const serial = atomic_fetch_add(&accessibility_snapshot_serial, 1) + 1;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (serial != atomic_load(&accessibility_snapshot_serial))
            return;
        [X11App update_accessibility_windows:states];
    });
}

/* This is a special function in that it is run from the *SERVER* thread and
 * not the AppKit thread.  We want to block entering a screen-capturing RandR
 * mode until we notify the user about how to get out if the X11 client crashes.
 */
Bool
X11ApplicationCanEnterRandR(void)
{
    NSString *title, *msg;
    NSUserDefaults * const defaults = NSUserDefaults.xquartzDefaults;

    if ([defaults boolForKey:XQuartzPrefKeyNoRANDRAlert] ||
        XQuartzShieldingWindowLevel != 0)
        return TRUE;

    title = NSLocalizedString(@"Enter RandR mode?",
                              @"Dialog title when switching to RandR");
    msg = NSLocalizedString(
        @"An application has requested X11 to change the resolution of your display.  X11 will restore the display to its previous state when the requesting application requests to return to the previous state.  Alternatively, you can use the ⌥⌘A key sequence to force X11 to return to the previous state.",
        @"Dialog when switching to RandR");

    if (!XQuartzIsRootless)
        QuartzShowFullscreen(FALSE);

    NSInteger __block alert_result;
    dispatch_sync(dispatch_get_main_queue(), ^{
        alert_result = NSRunAlertPanel(title, @"%@",
                                       NSLocalizedString(@"Allow", @""),
                                       NSLocalizedString(@"Cancel", @""),
                                       NSLocalizedString(@"Always Allow", @""), msg);
    });

    switch (alert_result) {
    case NSAlertOtherReturn:
        [defaults setBool:YES forKey:XQuartzPrefKeyNoRANDRAlert];

    case NSAlertDefaultReturn:
        return YES;

    default:
        return NO;
    }
}

static void
check_xinitrc(void)
{
    char *tem, buf[1024];
    NSString *msg;
    NSUserDefaults * const defaults = NSUserDefaults.xquartzDefaults;

    if ([defaults boolForKey:XQuartzPrefKeyDoneXinitCheck])
        return;

    tem = getenv("HOME");
    if (tem == NULL) goto done;

    snprintf(buf, sizeof(buf), "%s/.xinitrc", tem);
    if (access(buf, F_OK) != 0)
        goto done;

    msg =
        NSLocalizedString(
            @"You have an existing ~/.xinitrc file.\n\n\
                             Windows displayed by X11 applications may not have titlebars, or may look \
                             different to windows displayed by native applications.\n\n\
                             Would you like to move aside the existing file and use the standard X11 \
                             environment the next time you start X11?"                                                                                                                                                                                                                                                                                                                                                                  ,
            @"Startup xinitrc dialog");

    if (NSAlertDefaultReturn ==
        NSRunAlertPanel(nil, @"%@", NSLocalizedString(@"Yes", @""),
                        NSLocalizedString(@"No", @""), nil, msg)) {
        char buf2[1024];
        int i = -1;

        snprintf(buf2, sizeof(buf2), "%s.old", buf);

        for (i = 1; access(buf2, F_OK) == 0; i++)
            snprintf(buf2, sizeof(buf2), "%s.old.%d", buf, i);

        rename(buf, buf2);
    }

done:
    [defaults setBool:YES forKey:XQuartzPrefKeyDoneXinitCheck];
}

static inline pthread_t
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

static void *
xpbproxy_x_thread(void *args)
{
    xpbproxy_run();

    ErrorF("xpbproxy thread is terminating unexpectedly.\n");
    return NULL;
}

int
X11ApplicationMain(int argc, char **argv, char **envp)
{
#ifdef DEBUG
    while (access("/tmp/x11-block", F_OK) == 0) sleep(1);
#endif

    @autoreleasepool {
        X11App = (X11Application *)[X11Application sharedApplication];
        [X11App read_defaults];

        [NSBundle loadNibNamed:@"main" owner:X11App.controller];
        [NSNotificationCenter.defaultCenter addObserver:X11App
                                               selector:@selector (became_key:)
                                                   name:NSWindowDidBecomeKeyNotification
                                                 object:nil];
        [NSNotificationCenter.defaultCenter addObserver:NSApp
                                               selector:@selector (screen_params_changed:)
                                                   name:NSApplicationDidChangeScreenParametersNotification
                                                 object:nil];
        [NSNotificationCenter.defaultCenter addObserver:NSApp
                                               selector:@selector (user_attention_became_active:)
                                                   name:NSApplicationDidBecomeActiveNotification
                                                 object:nil];
        [NSNotificationCenter.defaultCenter addObserver:NSApp
                                               selector:@selector (reload_key_repeat:)
                                                   name:NSApplicationDidBecomeActiveNotification
                                                 object:nil];
        for (NSNotificationName name in @[NSApplicationDidBecomeActiveNotification,
                                          NSApplicationDidResignActiveNotification,
                                          NSWindowDidBecomeMainNotification,
                                          NSWindowDidResignMainNotification,
                                          NSWindowDidBecomeKeyNotification,
                                          NSWindowDidResignKeyNotification]) {
            [NSNotificationCenter.defaultCenter addObserver:NSApp
                                                   selector:@selector (accessibility_focus_changed:)
                                                       name:name
                                                     object:nil];
        }

        /*
         * Select the statically linked Quartz backend (xpr by default, or cdp
         * when opted in via compositeDamagePresent, with fallback to xpr if available).
         */
        if (XQuartzInternalWMEnabled)
            XQuartzInternalWMEnabled = [NSUserDefaults.xquartzDefaults boolForKey:XQuartzPrefKeyInternalWM];
        XQuartzHiDPIEnabled = [NSUserDefaults.xquartzDefaults boolForKey:XQuartzPrefKeyHiDPI];
        BOOL useCDP = [NSUserDefaults.xquartzDefaults boolForKey:XQuartzPrefKeyUseCDPBackend];
        if (!QuartzSelectModeBundle(useCDP))
            FatalError("Could not initialize Quartz display mode.\n");

        /* Calculate the height of the menubar so we can avoid it. */
        if (XQuartzUsingCDP) {
            XQuartzMaxBackingScale = cdp_compute_max_backing_scale();
            XQuartzBackingScale = XQuartzHiDPIEnabled ? XQuartzMaxBackingScale : 1;
        }
        RefreshMenuBarHeight(NO);

        /* The user can change the menu bar auto-hide setting while we run. */
        [NSNotificationCenter.defaultCenter
            addObserverForName:NSApplicationDidChangeScreenParametersNotification
                        object:nil
                         queue:NSOperationQueue.mainQueue
                    usingBlock:^(NSNotification *note) {
            if (XQuartzUsingCDP)
                XQuartzMaxBackingScale = cdp_compute_max_backing_scale();
            RefreshMenuBarHeight(YES);
        }];

        eventTranslationQueue = dispatch_queue_create(BUNDLE_ID_PREFIX ".X11.NSEventsToX11EventsQueue", NULL);
        assert(eventTranslationQueue != NULL);

        /* Set the key layout seed before we start the server */
        last_key_layout = TISCopyCurrentKeyboardLayoutInputSource();

        if (!last_key_layout) {
            ErrorF("X11ApplicationMain: Unable to determine TISCopyCurrentKeyboardLayoutInputSource() at startup.\n");
        }

        if (!QuartsResyncKeymap(FALSE)) {
            ErrorF("X11ApplicationMain: Could not build a valid keymap.\n");
        }

        /* Tell the server thread that it can proceed */
        QuartzInitServer(argc, argv, envp);

        /* This must be done after QuartzInitServer because it can result in
         * an mieqEnqueue() - <rdar://problem/6300249>
         */
        check_xinitrc();

        create_thread(xpbproxy_x_thread, NULL);

#if XQUARTZ_SPARKLE
        [[X11App controller] setup_sparkle];
        [[SUUpdater sharedUpdater] resetUpdateCycle];
        //    [[SUUpdater sharedUpdater] checkForUpdates:X11App];
#endif
    }

    [NSApp run];
    /* not reached */
    exit(EXIT_SUCCESS);
}

@implementation X11Application (Private)

#ifdef NX_DEVICELCMDKEYMASK
/* This is to workaround a bug in the VNC server where we sometimes see the L
 * modifier and sometimes see no "side"
 */
static inline int
ensure_flag(int flags, int device_independent, int device_dependents,
            int device_dependent_default)
{
    if ((flags & device_independent) &&
        !(flags & device_dependents))
        flags |= device_dependent_default;
    return flags;
}
#endif

#ifdef DEBUG_UNTRUSTED_POINTER_DELTA
static const char *
untrusted_str(NSEvent *e)
{
    switch ([e type]) {
    case NSScrollWheel:
        return "NSScrollWheel";

    case NSTabletPoint:
        return "NSTabletPoint";

    case NSOtherMouseDown:
        return "NSOtherMouseDown";

    case NSOtherMouseUp:
        return "NSOtherMouseUp";

    case NSLeftMouseDown:
        return "NSLeftMouseDown";

    case NSLeftMouseUp:
        return "NSLeftMouseUp";

    default:
        switch ([e subtype]) {
        case NSTabletPointEventSubtype:
            return "NSTabletPointEventSubtype";

        case NSTabletProximityEventSubtype:
            return "NSTabletProximityEventSubtype";

        default:
            return "Other";
        }
    }
}
#endif

extern void
wait_for_mieq_init(void);

- (void) sendX11NSEvent:(NSEvent *)e
{
    NSPoint location = NSZeroPoint;
    int ev_button, ev_type;
    static float pressure = 0.0;       // static so ProximityOut will have the value from the previous tablet event
    static NSPoint tilt;               // static so ProximityOut will have the value from the previous tablet event
    static DeviceIntPtr darwinTabletCurrent = NULL;
    static BOOL needsProximityIn = NO; // Do we do need to handle a pending ProximityIn once we have pressure/tilt?
    DeviceIntPtr pDev;
    int modifierFlags;
    BOOL isMouseOrTabletEvent, isTabletEvent;

    if (!darwinTabletCurrent) {
        /* Ensure that the event system is initialized */
        wait_for_mieq_init();
        assert(darwinTabletStylus);

        tilt = NSZeroPoint;
        darwinTabletCurrent = darwinTabletStylus;
    }

    isMouseOrTabletEvent = [e type] == NSLeftMouseDown ||
                           [e type] == NSOtherMouseDown ||
                           [e type] == NSRightMouseDown ||
                           [e type] == NSLeftMouseUp ||
                           [e type] == NSOtherMouseUp ||
                           [e type] == NSRightMouseUp ||
                           [e type] == NSLeftMouseDragged ||
                           [e type] == NSOtherMouseDragged ||
                           [e type] == NSRightMouseDragged ||
                           [e type] == NSMouseMoved ||
                           [e type] == NSTabletPoint ||
                           [e type] == NSScrollWheel;

    isTabletEvent = ([e type] == NSTabletPoint) ||
                    (isMouseOrTabletEvent &&
                     ([e subtype] == NSTabletPointEventSubtype ||
                      [e subtype] == NSTabletProximityEventSubtype));

    if (isMouseOrTabletEvent) {
        static NSPoint lastpt;
        NSWindow *window = [e window];
        NSRect screen = [[[NSScreen screens] objectAtIndex:0] frame];
        BOOL hasUntrustedPointerDelta;

        // NSEvents for tablets are not consistent wrt deltaXY between events, so we cannot rely on that
        // Thus tablets will be subject to the warp-pointer bug worked around by the delta, but tablets
        // are not normally used in cases where that bug would present itself, so this is a fair tradeoff
        // <rdar://problem/7111003> deltaX and deltaY are incorrect for NSMouseMoved, NSTabletPointEventSubtype
        // http://xquartz.macosforge.org/trac/ticket/288
        hasUntrustedPointerDelta = isTabletEvent;

        // The deltaXY for middle click events also appear erroneous after fast user switching
        // <rdar://problem/7979468> deltaX and deltaY are incorrect for NSOtherMouseDown and NSOtherMouseUp after FUS
        // http://xquartz.macosforge.org/trac/ticket/389
        hasUntrustedPointerDelta |= [e type] == NSOtherMouseDown ||
                                    [e type] == NSOtherMouseUp;

        // The deltaXY for scroll events correspond to the scroll delta, not the pointer delta
        // <rdar://problem/7989690> deltaXY for wheel events are being sent as mouse movement
        hasUntrustedPointerDelta |= [e type] == NSScrollWheel;

#ifdef DEBUG_UNTRUSTED_POINTER_DELTA
        hasUntrustedPointerDelta |= [e type] == NSLeftMouseDown ||
                                    [e type] == NSLeftMouseUp;
#endif

        if (window != nil) {
            NSRect frame = [window frame];
            location = [e locationInWindow];
            location.x += frame.origin.x;
            location.y += frame.origin.y;
            lastpt = location;
        }
        else if (hasUntrustedPointerDelta) {
#ifdef DEBUG_UNTRUSTED_POINTER_DELTA
            ErrorF("--- Begin Event Debug ---\n");
            ErrorF("Event type: %s\n", untrusted_str(e));
            ErrorF("old lastpt: (%0.2f, %0.2f)\n", lastpt.x, lastpt.y);
            ErrorF("     delta: (%0.2f, %0.2f)\n", [e deltaX], -[e deltaY]);
            ErrorF("  location: (%0.2f, %0.2f)\n", lastpt.x + [e deltaX],
                   lastpt.y - [e deltaY]);
            ErrorF("workaround: (%0.2f, %0.2f)\n", [e locationInWindow].x,
                   [e locationInWindow].y);
            ErrorF("--- End Event Debug ---\n");

            location.x = lastpt.x + [e deltaX];
            location.y = lastpt.y - [e deltaY];
            lastpt = [e locationInWindow];
#else
            location = [e locationInWindow];
            lastpt = location;
#endif
        }
        else {
            location.x = lastpt.x + [e deltaX];
            location.y = lastpt.y - [e deltaY];
            lastpt = [e locationInWindow];
        }

        /* Convert coordinate system */
        location.y = (screen.origin.y + screen.size.height) - location.y;
    }

    modifierFlags = [e modifierFlags];

#ifdef NX_DEVICELCMDKEYMASK
    /* This is to workaround a bug in the VNC server where we sometimes see the L
     * modifier and sometimes see no "side"
     */
    modifierFlags = ensure_flag(modifierFlags, NX_CONTROLMASK,
                                NX_DEVICELCTLKEYMASK | NX_DEVICERCTLKEYMASK,
                                NX_DEVICELCTLKEYMASK);
    modifierFlags = ensure_flag(modifierFlags, NX_SHIFTMASK,
                                NX_DEVICELSHIFTKEYMASK | NX_DEVICERSHIFTKEYMASK,
                                NX_DEVICELSHIFTKEYMASK);
    modifierFlags = ensure_flag(modifierFlags, NX_COMMANDMASK,
                                NX_DEVICELCMDKEYMASK | NX_DEVICERCMDKEYMASK,
                                NX_DEVICELCMDKEYMASK);
    modifierFlags = ensure_flag(modifierFlags, NX_ALTERNATEMASK,
                                NX_DEVICELALTKEYMASK | NX_DEVICERALTKEYMASK,
                                NX_DEVICELALTKEYMASK);
#endif

    modifierFlags &= darwin_all_modifier_mask;

    /* We don't receive modifier key events while out of focus, and 3button
     * emulation mucks this up, so we need to check our modifier flag state
     * on every event... ugg
     */

    if (darwin_all_modifier_flags != modifierFlags)
        DarwinUpdateModKeys(modifierFlags);

    switch ([e type]) {
    case NSLeftMouseDown:
        ev_button = 1;
        ev_type = ButtonPress;
        goto handle_mouse;

    case NSOtherMouseDown:
        // Get the AppKit button number, and convert it from 0-based to 1-based
        ev_button = [e buttonNumber] + 1;

        /* Translate middle mouse button (3 in AppKit) to button 2 in X11,
         * and translate additional mouse buttons (4 and higher in AppKit)
         * to buttons 8 and higher in X11, to match default behavior of X11
         * on other platforms
         */
        ev_button = (ev_button == 3) ? 2 : (ev_button + 4);

        ev_type = ButtonPress;
        goto handle_mouse;

    case NSRightMouseDown:
        ev_button = 3;
        ev_type = ButtonPress;
        goto handle_mouse;

    case NSLeftMouseUp:
        ev_button = 1;
        ev_type = ButtonRelease;
        goto handle_mouse;

    case NSOtherMouseUp:
        // See above comments for NSOtherMouseDown
        ev_button = [e buttonNumber] + 1;
        ev_button = (ev_button == 3) ? 2 : (ev_button + 4);
        ev_type = ButtonRelease;
        goto handle_mouse;

    case NSRightMouseUp:
        ev_button = 3;
        ev_type = ButtonRelease;
        goto handle_mouse;

    case NSLeftMouseDragged:
        ev_button = 1;
        ev_type = MotionNotify;
        goto handle_mouse;

    case NSOtherMouseDragged:
        // See above comments for NSOtherMouseDown
        ev_button = [e buttonNumber] + 1;
        ev_button = (ev_button == 3) ? 2 : (ev_button + 4);
        ev_type = MotionNotify;
        goto handle_mouse;

    case NSRightMouseDragged:
        ev_button = 3;
        ev_type = MotionNotify;
        goto handle_mouse;

    case NSMouseMoved:
        ev_button = 0;
        ev_type = MotionNotify;
        goto handle_mouse;

    case NSTabletPoint:
        ev_button = 0;
        ev_type = MotionNotify;
        goto handle_mouse;

handle_mouse:
        pDev = darwinPointer;

        /* NSTabletPoint can have no subtype */
        if ([e type] != NSTabletPoint &&
            [e subtype] == NSTabletProximityEventSubtype) {
            switch ([e pointingDeviceType]) {
            case NSEraserPointingDevice:
                darwinTabletCurrent = darwinTabletEraser;
                break;

            case NSPenPointingDevice:
                darwinTabletCurrent = darwinTabletStylus;
                break;

            case NSCursorPointingDevice:
            case NSUnknownPointingDevice:
            default:
                darwinTabletCurrent = darwinTabletCursor;
                break;
            }

            if ([e isEnteringProximity])
                needsProximityIn = YES;
            else
                DarwinSendTabletEvents(darwinTabletCurrent, ProximityOut, 0,
                                       location.x, location.y, pressure,
                                       tilt.x, -tilt.y);
            return;
        }

        if ([e type] == NSTabletPoint ||
            [e subtype] == NSTabletPointEventSubtype) {
            pressure = [e pressure];
            tilt = [e tilt];

            pDev = darwinTabletCurrent;

            if (needsProximityIn) {
                DarwinSendTabletEvents(darwinTabletCurrent, ProximityIn, 0,
                                       location.x, location.y, pressure,
                                       tilt.x, -tilt.y);

                needsProximityIn = NO;
            }
        }

        if (!XQuartzServerVisible && noTestExtensions) {
            /* Sigh. Need to check that we're really over one of
             * our windows. (We need to receive pointer events while
             * not in the foreground, but we don't want to receive them
             * when another window is over us or we might show a tooltip)
             */

            if (!quartzProcs->IsPointInX11Window(location.x, location.y))
            {
                bgMouseLocation = location;
                bgMouseLocationUpdated = TRUE;
                return;
            }
        }

        CGFloat s = (XQuartzUsingCDP && XQuartzBackingScale > 1) ? (CGFloat)XQuartzBackingScale : 1.0;
        if (bgMouseLocationUpdated) {
            if (!(ev_type == MotionNotify && ev_button == 0)) {
                DarwinSendPointerEvents(darwinPointer, MotionNotify, 0,
                                        location.x * s, location.y * s,
                                        0.0, 0.0);
            }
            bgMouseLocationUpdated = FALSE;
        }

        if (pDev == darwinPointer) {
            DarwinSendPointerEvents(pDev, ev_type, ev_button,
                                    location.x * s, location.y * s,
                                    [e deltaX] * s, [e deltaY] * s);
        } else {
            DarwinSendTabletEvents(pDev, ev_type, ev_button,
                                   location.x * s, location.y * s, pressure,
                                   tilt.x, -tilt.y);
        }

        break;

    case NSTabletProximity:
        switch ([e pointingDeviceType]) {
        case NSEraserPointingDevice:
            darwinTabletCurrent = darwinTabletEraser;
            break;

        case NSPenPointingDevice:
            darwinTabletCurrent = darwinTabletStylus;
            break;

        case NSCursorPointingDevice:
        case NSUnknownPointingDevice:
        default:
            darwinTabletCurrent = darwinTabletCursor;
            break;
        }

        if ([e isEnteringProximity])
            needsProximityIn = YES;
        else
            DarwinSendTabletEvents(darwinTabletCurrent, ProximityOut, 0,
                                   location.x, location.y, pressure,
                                   tilt.x, -tilt.y);
        break;

    case NSScrollWheel:
    {
        CGFloat deltaX = [e deltaX];
        CGFloat deltaY = [e deltaY];
        CGEventRef cge = [e CGEvent];
        BOOL isContinuous =
            CGEventGetIntegerValueField(cge, kCGScrollWheelEventIsContinuous);

#if 0
        /* Scale the scroll value by line height */
        CGEventSourceRef source = CGEventCreateSourceFromEvent(cge);
        if (source) {
            double lineHeight = CGEventSourceGetPixelsPerLine(source);
            CFRelease(source);

            /* There's no real reason for the 1/5 ratio here other than that
             * it feels like a good ratio after some testing.
             */

            deltaX *= lineHeight / 5.0;
            deltaY *= lineHeight / 5.0;
        }
#endif

        if (XQuartzScrollInDeviceDirection &&
            [e isDirectionInvertedFromDevice]) {
            deltaX *= -1;
            deltaY *= -1;
        }
        /* This hack is in place to better deal with "clicky" scroll wheels:
         * http://xquartz.macosforge.org/trac/ticket/562
         */
        if (!isContinuous) {
            static NSTimeInterval lastScrollTime = 0.0;

            /* These store how much extra we have already scrolled.
             * ie, this is how much we ignore on the next event.
             */
            static double deficit_x = 0.0;
            static double deficit_y = 0.0;

            /* If we have past a second since the last scroll, wipe the slate
             * clean
             */
            if ([e timestamp] - lastScrollTime > 1.0) {
                deficit_x = deficit_y = 0.0;
            }
            lastScrollTime = [e timestamp];

            if (deltaX != 0.0) {
                /* If we changed directions, wipe the slate clean */
                if ((deficit_x < 0.0 && deltaX > 0.0) ||
                    (deficit_x > 0.0 && deltaX < 0.0)) {
                    deficit_x = 0.0;
                }

                /* Eat up the deficit, but ensure that something is
                 * always sent
                 */
                if (fabs(deltaX) > fabs(deficit_x)) {
                    deltaX -= deficit_x;

                    if (deltaX > 0.0) {
                        deficit_x = ceil(deltaX) - deltaX;
                        deltaX = ceil(deltaX);
                    } else {
                        deficit_x = floor(deltaX) - deltaX;
                        deltaX = floor(deltaX);
                    }
                } else {
                    deficit_x -= deltaX;

                    if (deltaX > 0.0) {
                        deltaX = 1.0;
                    } else {
                        deltaX = -1.0;
                    }

                    deficit_x += deltaX;
                }
            }

            if (deltaY != 0.0) {
                /* If we changed directions, wipe the slate clean */
                if ((deficit_y < 0.0 && deltaY > 0.0) ||
                    (deficit_y > 0.0 && deltaY < 0.0)) {
                    deficit_y = 0.0;
                }

                /* Eat up the deficit, but ensure that something is
                 * always sent
                 */
                if (fabs(deltaY) > fabs(deficit_y)) {
                    deltaY -= deficit_y;

                    if (deltaY > 0.0) {
                        deficit_y = ceil(deltaY) - deltaY;
                        deltaY = ceil(deltaY);
                    } else {
                        deficit_y = floor(deltaY) - deltaY;
                        deltaY = floor(deltaY);
                    }
                } else {
                    deficit_y -= deltaY;

                    if (deltaY > 0.0) {
                        deltaY = 1.0;
                    } else {
                        deltaY = -1.0;
                    }

                    deficit_y += deltaY;
                }
            }
        }

        DarwinSendScrollEvents(deltaX, deltaY);
        break;
    }

    case NSKeyDown:
    case NSKeyUp:
    {
        /* XKB clobbers our keymap at startup, so we need to force it on the first keypress.
         * TODO: Make this less of a kludge.
         */
        static int force_resync_keymap = YES;
        if (force_resync_keymap) {
            XQuartzPerformOnX11Thread(^{
                DarwinKeyboardReloadHandler();
            });
            force_resync_keymap = NO;
        }
    }

        if (darwinSyncKeymap) {
            __block TISInputSourceRef key_layout;
            dispatch_block_t copyCurrentKeyboardLayoutInputSource = ^{
                key_layout = TISCopyCurrentKeyboardLayoutInputSource();
            };
            /* This is an ugly ant-pattern, but it is more expedient to address the problem right now. */
            if (pthread_main_np()) {
                copyCurrentKeyboardLayoutInputSource();
            } else {
                dispatch_sync(dispatch_get_main_queue(), copyCurrentKeyboardLayoutInputSource);
            }

            TISInputSourceRef clear;
            if (CFEqual(key_layout, last_key_layout)) {
                CFRelease(key_layout);
            }
            else {
                /* Swap/free thread-safely */
                clear = last_key_layout;
                last_key_layout = key_layout;
                CFRelease(clear);

                /* Update keyInfo */
                if (!QuartsResyncKeymap(TRUE)) {
                    ErrorF(
                        "sendX11NSEvent: Could not build a valid keymap.\n");
                }
            }
        }

        ev_type = ([e type] == NSKeyDown) ? KeyPress : KeyRelease;
        DarwinSendKeyboardEvents(ev_type, [e keyCode]);
        break;

    default:
        break;              /* for gcc */
    }
}
@end
