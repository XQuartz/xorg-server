/*
 * Accessibility elements for the managed X11 windows
 *
 * Copyright (c) 2026 Apple Inc. All rights reserved.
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

#import "X11AccessibilityWindow.h"
#import "X11Application.h"

#include "darwin.h"
#include "darwinEvents.h"
#include "quartzAccessibility.h"

#include <objc/runtime.h>

static void
perform_ax_action(int action, uint32_t native_id, int32_t a, int32_t b)
{
    XQuartzPerformOnX11Thread(^{
        DEBUG_LOG("kXquartzAccessibilityAction\n");
        QuartzAccessibilityPerformAction(action, native_id, a, b);
    });
}

/* How long a requested minimized state overrides the snapshot. quartz-wm sets WM_STATE only after the Dock
 * animation.
 */
#define PENDING_MINIMIZED_SECONDS 2.0

/* How long a requested frame overrides the snapshot. quartz-wm moves the window later, in another process. */
#define PENDING_FRAME_SECONDS 1.0

/* X protocol coordinates are 16 bits, so a larger value from an AX client cannot be a real position or size. */
#define MAX_FRAME_VALUE 32767

static int32_t
clamp_frame_value(double value, double minimum)
{
    return (int32_t)lround(fmin(fmax(value, minimum), MAX_FRAME_VALUE));
}

/* Size hints and rounding can change a requested frame by a point. */
static OSX_BOOL
frames_match(CGRect a, CGRect b)
{
    return fabs(a.origin.x - b.origin.x) < 1 && fabs(a.origin.y - b.origin.y) < 1 &&
           fabs(a.size.width - b.size.width) < 1 && fabs(a.size.height - b.size.height) < 1;
}

@implementation X11AccessibilityWindowState

- (instancetype) initWithNativeID:(uint32_t)native_id
                           title:(NSString *)title
                           frame:(CGRect)frame
                         subrole:(uint8_t)subrole
                           flags:(uint32_t)flags
{
    self = [super init];
    if (!self)
        return nil;

    _native_id = native_id;
    _title = [(title ? title : @"") copy];
    _frame = frame;
    _subrole = subrole;
    _flags = flags;
    return self;
}

- (OSX_BOOL) isEqual:(id)object
{
    X11AccessibilityWindowState * const other = object;

    if (other == self)
        return YES;
    if (![object isKindOfClass:X11AccessibilityWindowState.class])
        return NO;
    return _native_id == other.native_id && CGRectEqualToRect(_frame, other.frame) && _subrole == other.subrole &&
           _flags == other.flags && [_title isEqualToString:other.title];
}

- (NSUInteger) hash
{
    return _native_id;
}

- (void) dealloc
{
    [_title release];
    [super dealloc];
}

@end

@interface X11AccessibilityWindow ()
- (void) requestMinimized:(OSX_BOOL)minimized;
@end

/* The close or minimize button of a window. The window retains its buttons, so a button does not retain the window.
 */
@interface X11AccessibilityWindowButton : NSAccessibilityElement

@property (nonatomic, readonly) uint32_t native_id;
@property (nonatomic, assign) X11AccessibilityWindow *window;

- (instancetype) initWithWindow:(X11AccessibilityWindow *)window subrole:(NSAccessibilitySubrole)subrole;

@end

/* Converts between CG global coordinates (top-left origin) and AppKit screen coordinates. The conversion is its own
 * inverse.
 */
static CGRect
flip_rect(CGRect r)
{
    NSScreen * const primary = NSScreen.screens.firstObject;
    CGFloat const height = primary ? primary.frame.size.height : 0;

    return NSMakeRect(r.origin.x, height - (r.origin.y + r.size.height), r.size.width, r.size.height);
}

@implementation X11AccessibilityWindowButton
{
    NSAccessibilitySubrole _subrole;
}

- (instancetype) initWithWindow:(X11AccessibilityWindow *)window subrole:(NSAccessibilitySubrole)subrole
{
    self = [super init];
    if (!self)
        return nil;

    _native_id = window.native_id;
    _window = window;
    _subrole = [subrole copy];
    return self;
}

- (void) dealloc
{
    [_subrole release];
    [super dealloc];
}

/* NSAccessibilityElement stores every attribute that a client sets, so it reports each one as settable. */
- (OSX_BOOL) isAccessibilitySelectorAllowed:(SEL)selector
{
    if ([NSStringFromSelector(selector) hasPrefix:@"setAccessibility"])
        return NO;
    return [super isAccessibilitySelectorAllowed:selector];
}

- (OSX_BOOL) isAccessibilityElement
{
    return YES;
}

- (NSAccessibilityRole) accessibilityRole
{
    return NSAccessibilityButtonRole;
}

- (NSAccessibilitySubrole) accessibilitySubrole
{
    return _subrole;
}

- (id) accessibilityParent
{
    return _window;
}

- (id) accessibilityWindow
{
    return _window;
}

- (id) accessibilityTopLevelUIElement
{
    return _window;
}

- (OSX_BOOL) isAccessibilityEnabled
{
    uint32_t const flag = [_subrole isEqualToString:NSAccessibilityCloseButtonSubrole]
                              ? XQuartzAXWindowCanClose
                              : XQuartzAXWindowCanMinimize;

    return _window && (_window.state.flags & flag);
}

/* The frame has no drawn buttons, so the button is an empty rectangle at the top-left of the window. */
- (NSRect) accessibilityFrame
{
    NSRect frame;

    if (!_window)
        return NSZeroRect;
    frame = _window.accessibilityFrame;
    return NSMakeRect(NSMinX(frame), NSMaxY(frame), 0, 0);
}

- (OSX_BOOL) accessibilityPerformPress
{
    if (!self.isAccessibilityEnabled)
        return NO;
    if ([_subrole isEqualToString:NSAccessibilityCloseButtonSubrole])
        perform_ax_action(XQuartzAXActionClose, _native_id, 0, 0);
    else
        [_window requestMinimized:YES];
    return YES;
}

@end

@implementation X11AccessibilityWindow
{
    X11AccessibilityWindowButton *_close_button;
    X11AccessibilityWindowButton *_minimize_button;

    /* A minimize or restore that was sent, until a snapshot shows it or it expires */
    OSX_BOOL _has_pending_minimized;
    OSX_BOOL _pending_minimized;
    NSUInteger _minimized_requests;

    /* A move or resize that was sent, in CG global coordinates, until a snapshot shows it or it expires */
    OSX_BOOL _has_pending_frame;
    CGRect _pending_frame;
    NSUInteger _frame_requests;
}

- (instancetype) initWithState:(X11AccessibilityWindowState *)state
{
    self = [super init];
    if (!self)
        return nil;

    _native_id = state.native_id;
    _state = [state retain];
    _close_button = [[X11AccessibilityWindowButton alloc] initWithWindow:self
                                                                 subrole:NSAccessibilityCloseButtonSubrole];
    _minimize_button = [[X11AccessibilityWindowButton alloc] initWithWindow:self
                                                                    subrole:NSAccessibilityMinimizeButtonSubrole];
    return self;
}

- (void) dealloc
{
    [self invalidate];
    [_close_button release];
    [_minimize_button release];
    [_state release];
    [super dealloc];
}

- (void) invalidate
{
    _close_button.window = nil;
    _minimize_button.window = nil;
}

- (OSX_BOOL) snapshotMinimized
{
    return (_state.flags & XQuartzAXWindowMinimized) != 0;
}

- (void) postMinimizedNotification:(OSX_BOOL)minimized
{
    NSAccessibilityPostNotification(self, minimized ? NSAccessibilityWindowMiniaturizedNotification
                                                    : NSAccessibilityWindowDeminiaturizedNotification);
}

- (void) requestMinimized:(OSX_BOOL)minimized
{
    NSUInteger request;
    uint32_t const native_id = _native_id;

    if (minimized == self.isAccessibilityMinimized)
        return;

    /* Count the request only after the early return. A request that changes nothing must not cancel the expiry of a
     * request that is still pending.
     */
    request = ++_minimized_requests;
    _has_pending_minimized = YES;
    _pending_minimized = minimized;
    perform_ax_action(minimized ? XQuartzAXActionMinimize : XQuartzAXActionRestore,
                      native_id, 0, 0);

    /* A refused request changes nothing, so no snapshot ends the pending state. The block looks the element up
     * again, because the window can go away first.
     */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(PENDING_MINIMIZED_SECONDS * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
        X11AccessibilityWindow * const window = [X11App accessibility_window_for_native_id:native_id];
        [window expireMinimizedRequest:request];
    });
}

- (void) expireMinimizedRequest:(NSUInteger)request
{
    if (request != _minimized_requests || !_has_pending_minimized)
        return;
    _has_pending_minimized = NO;
    if (self.snapshotMinimized != _pending_minimized)
        [self postMinimizedNotification:self.snapshotMinimized];
}

- (void) postFrameNotificationsFrom:(CGRect)from to:(CGRect)to
{
    if (!CGPointEqualToPoint(from.origin, to.origin))
        NSAccessibilityPostNotification(self, NSAccessibilityWindowMovedNotification);
    if (!CGSizeEqualToSize(from.size, to.size))
        NSAccessibilityPostNotification(self, NSAccessibilityWindowResizedNotification);
}

- (void) setAccessibilityFrame:(NSRect)cocoa_frame
{
    CGRect const current = _has_pending_frame ? _pending_frame : _state.frame;
    CGRect const requested = flip_rect(cocoa_frame);
    CGRect frame = current;
    NSUInteger request;
    uint32_t const native_id = _native_id;

    if (!isfinite(requested.origin.x) || !isfinite(requested.origin.y) || !isfinite(requested.size.width) ||
        !isfinite(requested.size.height))
        return;

    /* AppKit sets AXPosition and AXSize through this method, and keeps the other half of the frame. */
    BOOL const move = (_state.flags & XQuartzAXWindowCanMove) &&
                      (fabs(requested.origin.x - current.origin.x) >= 1 ||
                       fabs(requested.origin.y - current.origin.y) >= 1);
    BOOL const resize = (_state.flags & XQuartzAXWindowCanResize) &&
                        (fabs(requested.size.width - current.size.width) >= 1 ||
                         fabs(requested.size.height - current.size.height) >= 1);
    int32_t const x = clamp_frame_value(requested.origin.x, -MAX_FRAME_VALUE);
    int32_t const y = clamp_frame_value(requested.origin.y, -MAX_FRAME_VALUE);
    int32_t const width = clamp_frame_value(requested.size.width, 1);
    int32_t const height = clamp_frame_value(requested.size.height, 1);

    if (move)
        frame.origin = requested.origin;
    if (resize)
        frame.size = requested.size;

    /* One message for both, so the window manager changes the frame once. */
    if (move && resize)
        perform_ax_action(XQuartzAXActionMoveResize, native_id,
                          XQuartzAXPackPair(x, y), XQuartzAXPackPair(width, height));
    else if (move)
        perform_ax_action(XQuartzAXActionMove, native_id, x, y);
    else if (resize)
        perform_ax_action(XQuartzAXActionResize, native_id, width, height);
    if (CGRectEqualToRect(frame, current))
        return;

    /* Count the request only after the early return. A request that changes nothing must not cancel the expiry of a
     * request that is still pending.
     */
    request = ++_frame_requests;
    _has_pending_frame = YES;
    _pending_frame = frame;

    /* A refused request changes nothing, so no snapshot ends the pending state. */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(PENDING_FRAME_SECONDS * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
        X11AccessibilityWindow * const window = [X11App accessibility_window_for_native_id:native_id];
        [window expireFrameRequest:request];
    });
}

- (void) expireFrameRequest:(NSUInteger)request
{
    if (request != _frame_requests || !_has_pending_frame)
        return;
    _has_pending_frame = NO;
    [self postFrameNotificationsFrom:_pending_frame to:_state.frame];
}

- (void) updateState:(X11AccessibilityWindowState *)state
{
    X11AccessibilityWindowState * const old = [_state autorelease];
    OSX_BOOL const old_minimized = (old.flags & XQuartzAXWindowMinimized) != 0;

    _state = [state retain];

    if (![old.title isEqualToString:state.title])
        NSAccessibilityPostNotification(self, NSAccessibilityTitleChangedNotification);

    /* While a request is pending, the element reports the requested frame. The first change of the real frame ends
     * the request, because size hints can make the result differ from the request.
     */
    if (_has_pending_frame) {
        if (frames_match(state.frame, _pending_frame) || !CGRectEqualToRect(state.frame, old.frame)) {
            _has_pending_frame = NO;
            [self postFrameNotificationsFrom:old.frame to:state.frame];
        }
    } else {
        [self postFrameNotificationsFrom:old.frame to:state.frame];
    }

    /* While a request is pending, the element reports the requested state, so only its arrival is news. */
    if (_has_pending_minimized) {
        if (self.snapshotMinimized == _pending_minimized) {
            _has_pending_minimized = NO;
            [self postMinimizedNotification:_pending_minimized];
        }
    } else if (old_minimized != self.snapshotMinimized) {
        [self postMinimizedNotification:self.snapshotMinimized];
    }
}

- (OSX_BOOL) isAccessibilityElement
{
    return YES;
}

- (NSAccessibilityRole) accessibilityRole
{
    return NSAccessibilityWindowRole;
}

- (NSAccessibilitySubrole) accessibilitySubrole
{
    switch (_state.subrole) {
    case XQuartzAXSubroleDialog:
        return NSAccessibilityDialogSubrole;
    case XQuartzAXSubroleFloating:
        return NSAccessibilityFloatingWindowSubrole;
    default:
        return NSAccessibilityStandardWindowSubrole;
    }
}

- (NSString *) accessibilityTitle
{
    return _state.title;
}

- (NSRect) accessibilityFrame
{
    return flip_rect(_has_pending_frame ? _pending_frame : _state.frame);
}

- (id) accessibilityParent
{
    return NSApp;
}

- (id) accessibilityWindow
{
    return self;
}

- (id) accessibilityTopLevelUIElement
{
    return self;
}

- (NSArray *) accessibilityChildren
{
    return @[_close_button, _minimize_button];
}

- (id) accessibilityCloseButton
{
    return _close_button;
}

- (id) accessibilityMinimizeButton
{
    return _minimize_button;
}

- (OSX_BOOL) isAccessibilityMinimized
{
    return _has_pending_minimized ? _pending_minimized : self.snapshotMinimized;
}

- (OSX_BOOL) isAccessibilityMain
{
    return (_state.flags & XQuartzAXWindowMain) && X11App.mainWindow == nil;
}

- (OSX_BOOL) isAccessibilityFocused
{
    return (_state.flags & XQuartzAXWindowMain) && [X11App accessibility_x_focused];
}

/* AppKit answers _AXUIElementGetWindow() from the first element up the parent chain that responds to this selector.
 * Window switchers use it to match an element to its CGWindowID.
 */
- (NSInteger) accessibilityWindowNumber
{
    return _native_id;
}

- (OSX_BOOL) canRaise
{
    return (_state.flags & XQuartzAXWindowCanRaise) || self.isAccessibilityMinimized;
}

/* AXRaise does not activate XQuartz. Switchers activate the application themselves. */
- (OSX_BOOL) accessibilityPerformRaise
{
    if (!self.canRaise)
        return NO;
    perform_ax_action(XQuartzAXActionRaise, _native_id, 0, 0);
    return YES;
}

- (void) setAccessibilityMain:(OSX_BOOL)main
{
    if (main)
        [self accessibilityPerformRaise];
}

- (void) setAccessibilityFocused:(OSX_BOOL)focused
{
    if (focused)
        [self accessibilityPerformRaise];
}

/* A window that the window manager does not let the user minimize can still be minimized with its parent. */
- (void) setAccessibilityMinimized:(OSX_BOOL)minimized
{
    if ((_state.flags & XQuartzAXWindowCanMinimize) || (!minimized && self.isAccessibilityMinimized))
        [self requestMinimized:minimized];
}

/* NSAccessibilityElement stores every attribute that a client sets, so it reports each one as settable. */
- (OSX_BOOL) isAccessibilitySelectorAllowed:(SEL)selector
{
    if (sel_isEqual(selector, @selector(accessibilityPerformRaise)) ||
        sel_isEqual(selector, @selector(setAccessibilityMain:)) ||
        sel_isEqual(selector, @selector(setAccessibilityFocused:)))
        return self.canRaise;
    if (sel_isEqual(selector, @selector(setAccessibilityMinimized:)))
        return (_state.flags & XQuartzAXWindowCanMinimize) || self.isAccessibilityMinimized;
    if (sel_isEqual(selector, @selector(setAccessibilityFrame:)))
        return (_state.flags & (XQuartzAXWindowCanMove | XQuartzAXWindowCanResize)) &&
               !self.isAccessibilityMinimized;
    if ([NSStringFromSelector(selector) hasPrefix:@"setAccessibility"])
        return NO;
    return [super isAccessibilitySelectorAllowed:selector];
}

@end
