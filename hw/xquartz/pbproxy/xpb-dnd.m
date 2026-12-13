/* xpb-dnd.m -- an XDND source for files dragged from the Finder
 *
 * Copyright (c) 2026 Apple Inc. All rights reserved.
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

#import "xpb-dnd.h"
#import "xpb-owner.h"
#import "xpb-types.h"

#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdatomic.h>

/* The newest XDND version that this source speaks. */
#define XDND_VERSION 5

/* Seconds to wait for XdndFinished after sending XdndDrop. */
#define XDND_FINISH_TIMEOUT 10.0

/* Seconds to wait for XdndStatus before continuing without a reply. */
#define XDND_STATUS_TIMEOUT 0.5

typedef NS_ENUM(NSInteger, XPBDragState) {
    XPBDragIdle,
    XPBDragActive,
    XPBDragDropped,
};

/* Shared atomically between xpb_queue (which handles XdndStatus) and the main thread (which updates the drag cursor). */
static atomic_bool drag_accepting;

bool
xpbproxy_drag_accepting(void)
{
    return atomic_load(&drag_accepting);
}

void
xpbproxy_drag_clear_accepting(void)
{
    atomic_store(&drag_accepting, false);
}

@interface XPBDnD () <XPBOwnerSource>
@property (nonatomic) BOOL accepting;
@end

@implementation XPBDnD {
    XPBDisplay *_display;
    Window _window;
    XPBOwner *_owner;
    XPBDragState _state;
    NSData *_uriList;
    Time _time;

    /* The XdndAware target window and the window receiving XDND messages (which may differ if XdndProxy is set). */
    Window _target;
    Window _destination;
    int _version;
    int _lastX, _lastY;
    dispatch_source_t _finishTimer;

    /* Flow control. The target answers each XdndPosition with an XdndStatus, and the source keeps one in flight. */
    BOOL _positionPending;
    BOOL _queuedPosition;
    BOOL _dropQueued;
    int _queuedX, _queuedY;
    BOOL _hasRectangle;
    BOOL _rectangleIgnored;
    int _rectX, _rectY, _rectWidth, _rectHeight;
    dispatch_source_t _statusTimer;

    Atom _XdndAware, _XdndEnter, _XdndPosition, _XdndStatus, _XdndLeave, _XdndDrop, _XdndFinished;
    Atom _XdndSelection, _XdndProxy, _XdndActionCopy, _uriListAtom;
}

- (void)setAccepting:(BOOL)accepting
{
    _accepting = accepting;
    atomic_store(&drag_accepting, accepting);
}

- (instancetype)initWithDisplay:(XPBDisplay *)display window:(Window)window
{
    self = [super init];
    if (!self)
        return nil;

    _display = display;
    _window = window;
    _XdndAware = [display atom:@"XdndAware"];
    _XdndEnter = [display atom:@"XdndEnter"];
    _XdndPosition = [display atom:@"XdndPosition"];
    _XdndStatus = [display atom:@"XdndStatus"];
    _XdndLeave = [display atom:@"XdndLeave"];
    _XdndDrop = [display atom:@"XdndDrop"];
    _XdndFinished = [display atom:@"XdndFinished"];
    _XdndSelection = [display atom:@"XdndSelection"];
    _XdndProxy = [display atom:@"XdndProxy"];
    _XdndActionCopy = [display atom:@"XdndActionCopy"];
    _uriListAtom = [display atom:@"text/uri-list"];

    _owner = [[XPBOwner alloc] initWithDisplay:display window:window selection:_XdndSelection];

    /* Another client took XdndSelection, so the drag has nothing to serve. */
    __weak XPBDnD *weakSelf = self;
    _owner.lostHandler = ^{
        XPBDnD *dnd = weakSelf;
        if (dnd && dnd->_state != XPBDragIdle) {
            if (dnd->_state == XPBDragActive)
                [dnd leaveTarget];
            [dnd reset];
        }
    };
    return self;
}

#pragma mark - Target lookup

/* Returns the window's XdndAware version (capped at XDND_VERSION), or 0 if not XDND-aware. */
- (int)awareVersionOfWindow:(Window)window
{
    Atom type;
    int format;
    unsigned long count, after;
    unsigned char *data = NULL;
    int version = 0;

    if (XGetWindowProperty(_display.dpy, window, _XdndAware, 0, 1, False, XA_ATOM, &type, &format, &count, &after,
                           &data) == Success &&
        data) {
        if (type == XA_ATOM && format == 32 && count == 1)
            version = (int)MIN(*(long *)data, (long)XDND_VERSION);
        XFree(data);
    }
    return version;
}

/* Returns the window's XdndProxy window, or None if not set. */
- (Window)proxyOfWindow:(Window)window
{
    Atom type;
    int format;
    unsigned long count, after;
    unsigned char *data = NULL;
    Window proxy = None;

    if (XGetWindowProperty(_display.dpy, window, _XdndProxy, 0, 1, False, XA_WINDOW, &type, &format, &count, &after,
                           &data) == Success &&
        data) {
        if (type == XA_WINDOW && format == 32 && count == 1)
            proxy = *(Window *)data;
        XFree(data);
    }
    return proxy;
}

/* Returns NO if the window's WM_CLIENT_MACHINE names a remote host. */
- (BOOL)clientIsLocal:(Window)window
{
    XTextProperty text = { 0 };
    BOOL local = YES;

    if (XGetWMClientMachine(_display.dpy, window, &text) && text.value) {
        local = XPBClientMachineIsLocal(@((const char *)text.value));
        XFree(text.value);
    }
    return local;
}

/*
 * Walks down from the root window to the deepest XdndAware window at (x, y) (XDND spec, "Finding the window").
 * Window manager frame windows do not set XdndAware, so the client window inside the frame is the deepest match.
 */
- (void)findTargetAtX:(int)x y:(int)y target:(Window *)target destination:(Window *)destination version:(int *)version
{
    Display *dpy = _display.dpy;
    Window root = DefaultRootWindow(dpy);
    Window current = root;

    *target = None;
    *destination = None;
    *version = 0;

    for (;;) {
        int lx, ly;
        Window child = None;

        if (!XTranslateCoordinates(dpy, root, current, x, y, &lx, &ly, &child) || child == None)
            break;
        current = child;

        int v = [self awareVersionOfWindow:current];
        if (v >= 2) {
            *target = current;
            *version = v;
        }
    }

    if (*target == None)
        return;

    *destination = *target;
    Window proxy = [self proxyOfWindow:*target];
    if (proxy != None && [self awareVersionOfWindow:proxy] >= 2 && [self proxyOfWindow:proxy] == proxy)
        *destination = proxy;

    if (![self clientIsLocal:*target]) {
        *target = None;
        *destination = None;
        *version = 0;
    }
}

#pragma mark - Messages

- (void)sendTo:(Window)destination type:(Atom)type l1:(long)l1 l2:(long)l2 l3:(long)l3 l4:(long)l4
{
    XEvent event = { 0 };

    event.xclient.type = ClientMessage;
    event.xclient.display = _display.dpy;
    event.xclient.window = _target;
    event.xclient.message_type = type;
    event.xclient.format = 32;
    event.xclient.data.l[0] = (long)_window;
    event.xclient.data.l[1] = l1;
    event.xclient.data.l[2] = l2;
    event.xclient.data.l[3] = l3;
    event.xclient.data.l[4] = l4;
    XSendEvent(_display.dpy, destination, False, NoEventMask, &event);
}

- (void)sendEnter
{
    [self sendTo:_destination type:_XdndEnter l1:((long)_version << 24) l2:(long)_uriListAtom l3:None l4:None];
}

- (void)sendPositionX:(int)x y:(int)y
{
    [self sendTo:_destination
            type:_XdndPosition
              l1:0
              l2:(((long)x & 0xffff) << 16) | ((long)y & 0xffff)
              l3:(long)_time
              l4:(long)_XdndActionCopy];
}

- (void)sendLeave
{
    [self sendTo:_destination type:_XdndLeave l1:0 l2:0 l3:0 l4:0];
}

#pragma mark - Drag

- (void)dragPhase:(XPBDragPhase)phase x:(int)x y:(int)y fileURLs:(NSArray<NSString *> *)fileURLs
{
    switch (phase) {
    case XPBDragEnter:
        [self beginWithFileURLs:fileURLs];
        break;
    case XPBDragMove:
        if (_state == XPBDragActive)
            [self moveToX:x y:y];
        break;
    case XPBDragLeave:
        /* Ignore a leave that arrives while a drop is queued (waiting for XdndStatus) or already sent (waiting for XdndFinished). */
        if (_state == XPBDragActive && !_dropQueued) {
            [self leaveTarget];
            [self reset];
        }
        break;
    case XPBDragDrop:
        if (_state == XPBDragActive)
            [self dropAtX:x y:y];
        break;
    }
}

- (void)beginWithFileURLs:(NSArray<NSString *> *)fileURLs
{
    /* Ignore a new drag while the target of a previous drop may still be reading XdndSelection. */
    if (_state == XPBDragDropped)
        return;
    if (_state == XPBDragActive) {
        [self leaveTarget];
        [self reset];
    }
    if (fileURLs.count == 0)
        return;

    _uriList = XPBMakeURIList(fileURLs);
    _time = [_display serverTimeWithWindow:_window];
    if (![_owner acquireWithSource:self time:_time]) {
        XPB_LOG_ERROR("could not take XdndSelection for a drag");
        _uriList = nil;
        return;
    }
    _state = XPBDragActive;
    _lastX = _lastY = -1;
}

- (void)moveToX:(int)x y:(int)y
{
    Window target, destination;
    int version;

    if (x == _lastX && y == _lastY)
        return;
    _lastX = x;
    _lastY = y;

    [self findTargetAtX:x y:y target:&target destination:&destination version:&version];

    if (target != _target) {
        [self leaveTarget];
        _target = target;
        _destination = destination;
        _version = version;
        self.accepting = NO;
        if (_target != None)
            [self sendEnter];
    }
    if (_target != None)
        [self offerPositionX:x y:y];
}

/* Sends a position, or keeps the newest one until the target answers the one in flight. */
- (void)offerPositionX:(int)x y:(int)y
{
    if (_positionPending) {
        _queuedPosition = YES;
        _queuedX = x;
        _queuedY = y;
        return;
    }

    /* Suppress XdndPosition updates while the pointer stays inside the target's requested rectangle. */
    if (_hasRectangle && !_rectangleIgnored && x >= _rectX && x < _rectX + _rectWidth && y >= _rectY &&
        y < _rectY + _rectHeight)
        return;

    [self sendPositionX:x y:y];
    _positionPending = YES;

    __weak XPBDnD *weakSelf = self;
    _statusTimer = XPBMakeTimer(_display.queue, XDND_STATUS_TIMEOUT, ^{
        XPBDnD *dnd = weakSelf;
        if (dnd && dnd->_positionPending) {
            [dnd positionAnswered];
            [dnd->_display drain];
        }
    });
}

/* Called when XdndStatus arrives for the pending position, or when the status timeout fires. */
- (void)positionAnswered
{
    _positionPending = NO;
    if (_statusTimer) {
        dispatch_source_cancel(_statusTimer);
        _statusTimer = nil;
    }

    if (_dropQueued) {
        _dropQueued = NO;
        [self sendDrop];
    }
    else if (_queuedPosition && _target != None) {
        _queuedPosition = NO;
        [self offerPositionX:_queuedX y:_queuedY];
    }
}

- (void)clearPositionState
{
    _positionPending = NO;
    _queuedPosition = NO;
    _dropQueued = NO;
    _hasRectangle = NO;
    if (_statusTimer) {
        dispatch_source_cancel(_statusTimer);
        _statusTimer = nil;
    }
}

- (void)leaveTarget
{
    if (_target != None)
        [self sendLeave];
    _target = None;
    _destination = None;
    [self clearPositionState];
    self.accepting = NO;
}

- (void)dropAtX:(int)x y:(int)y
{
    if (_target == None) {
        [self leaveTarget];
        [self reset];
        return;
    }

    /* Wait for the pending XdndStatus before deciding whether to send XdndDrop. */
    if (_positionPending) {
        _dropQueued = YES;
        return;
    }
    [self sendDrop];
}

- (void)sendDrop
{
    if (_target == None || !self.accepting) {
        [self leaveTarget];
        [self reset];
        return;
    }

    [self sendTo:_destination type:_XdndDrop l1:0 l2:(long)_time l3:0 l4:0];
    _state = XPBDragDropped;
    [self clearPositionState];

    /* The client reads the selection after the drop, so the ownership must outlast this call. */
    __weak XPBDnD *weakSelf = self;
    _finishTimer = XPBMakeTimer(_display.queue, XDND_FINISH_TIMEOUT, ^{
        XPBDnD *dnd = weakSelf;
        if (dnd && dnd->_state == XPBDragDropped) {
            XPB_LOG("client 0x%lx did not finish a drop", dnd->_target);
            [dnd reset];
            [dnd->_display drain];
        }
    });

    /* Clear the acceptance flag now that the drop has been sent, so the next drag starts clean. */
    self.accepting = NO;
}

/* Ends the drag and relinquishes XdndSelection. */
- (void)reset
{
    if (_finishTimer) {
        dispatch_source_cancel(_finishTimer);
        _finishTimer = nil;
    }
    [self clearPositionState];
    if (!_display.closed)
        [_owner relinquish];
    _uriList = nil;
    _target = None;
    _destination = None;
    _state = XPBDragIdle;
    self.accepting = NO;
}

- (void)stop
{
    if (_state == XPBDragActive && !_display.closed)
        [self leaveTarget];
    [self reset];
}

#pragma mark - Events

- (BOOL)handleEvent:(XEvent *)event
{
    if ([_owner handleEvent:event])
        return YES;

    if (event->type != ClientMessage || event->xclient.window != _window)
        return NO;

    XClientMessageEvent *message = &event->xclient;

    if (message->message_type == _XdndStatus) {
        if (_state != XPBDragActive || (Window)message->data.l[0] != _target)
            return YES;
        self.accepting = (message->data.l[1] & 1) != 0;
        _rectangleIgnored = (message->data.l[1] & 2) != 0;
        _rectX = (int)((message->data.l[2] >> 16) & 0xffff);
        _rectY = (int)(message->data.l[2] & 0xffff);
        _rectWidth = (int)((message->data.l[3] >> 16) & 0xffff);
        _rectHeight = (int)(message->data.l[3] & 0xffff);
        _hasRectangle = _rectWidth > 0 && _rectHeight > 0;
        [self positionAnswered];
        return YES;
    }
    if (message->message_type == _XdndFinished) {
        if (_state == XPBDragDropped && (Window)message->data.l[0] == _target)
            [self reset];
        return YES;
    }
    return NO;
}

#pragma mark - XPBOwnerSource

- (void)owner:(XPBOwner *)owner targetsWithCompletion:(void (^)(NSArray<NSString *> *))completion
{
    completion(@[ @"text/uri-list" ]);
}

- (void)owner:(XPBOwner *)owner
    dataForTarget:(NSString *)target
       completion:(void (^)(NSData *, NSString *, int))completion
{
    if (![target isEqualToString:@"text/uri-list"] || !_uriList) {
        completion(nil, nil, 0);
        return;
    }
    completion(_uriList, nil, 8);
}

@end
