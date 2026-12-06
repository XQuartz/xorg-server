/* xpb-x11.m -- an Xlib connection driven by a dispatch queue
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

#import "xpb-x11.h"

#include <X11/Xatom.h>

@interface XPBDisplay ()
- (void)connectionBroke;
- (void)closeConnection;
- (void)drainOwnEvents;
@end

@implementation XPBDisplay {
    dispatch_source_t _source;
    NSMutableDictionary<NSString *, NSNumber *> *_atomsByName;
    NSMutableDictionary<NSNumber *, NSString *> *_namesByAtom;
    NSMutableDictionary<NSNumber *, NSNumber *> *_propertySelections;
    BOOL _closedHandlerCalled;
    BOOL _cancelHandlerRan;
    BOOL _closeRequested;
}

static int
io_error_handler(Display *dpy)
{
    xpbproxy_log(OS_LOG_TYPE_ERROR, "lost the connection to the X server");
    return 0;
}

/*
 * Xlib calls this instead of exit(). The connection is unusable from now on, but Xlib returns to its caller, so the
 * session can shut down in order.
 */
static void
io_error_exit_handler(Display *dpy, void *user_data)
{
    XPBDisplay *display = (__bridge XPBDisplay *)user_data;

    [display connectionBroke];
}

/* Installed for the close, so that an I/O error during XCloseDisplay does not call exit(). */
static void
ignore_io_error_exit(Display *dpy, void *user_data)
{
}

- (instancetype)initWithDisplay:(Display *)dpy queue:(dispatch_queue_t)queue name:(NSString *)name
{
    static dispatch_once_t once;

    self = [super init];
    if (!self)
        return nil;

    dispatch_once(&once, ^{
        XSetIOErrorHandler(io_error_handler);
    });

    _dpy = dpy;
    _queue = queue;
    _name = [name copy];
    _atomsByName = [NSMutableDictionary dictionary];
    _namesByAtom = [NSMutableDictionary dictionary];
    _propertySelections = [NSMutableDictionary dictionary];

    XSetIOErrorExitHandler(dpy, io_error_exit_handler, (__bridge void *)self);
    return self;
}

- (void)connectionBroke
{
    if (_closed)
        return;
    _closed = YES;

    if (_source)
        dispatch_source_cancel(_source);

    if (!_closedHandlerCalled && _closedHandler) {
        _closedHandlerCalled = YES;
        dispatch_block_t handler = _closedHandler;
        /* Let the Xlib call that failed return before the handler tears down. */
        dispatch_async(_queue, handler);
    }
}

- (void)setClosedHandler:(dispatch_block_t)closedHandler
{
    _closedHandler = [closedHandler copy];

    /* The connection can break before the owner sets the handler. Report that break now. */
    if (_closed && _closedHandler && !_closedHandlerCalled && _dpy) {
        _closedHandlerCalled = YES;
        dispatch_async(_queue, _closedHandler);
    }
}

- (void)start
{
    __weak XPBDisplay *weakSelf = self;

    /* A read source on a broken connection fires without end. */
    if (_closed)
        return;

    _source = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, ConnectionNumber(_dpy), 0, _queue);
    dispatch_source_set_event_handler(_source, ^{
        [weakSelf drain];
    });
    /*
     * libdispatch requires that the descriptor stays open until the cancel handler runs. The handler keeps self until
     * then, and libdispatch releases it after it runs.
     */
    dispatch_source_set_cancel_handler(_source, ^{
        self->_cancelHandlerRan = YES;
        if (self->_closeRequested)
            [self closeConnection];
    });
    dispatch_resume(_source);

    /* Setup round trips can queue events before the source exists. */
    [self drain];
}

- (void)close
{
    _closed = YES;
    _linkedDisplay = nil;

    if (_source && !_cancelHandlerRan) {
        /* The cancel handler closes the connection, so the descriptor stays open until then. */
        _closeRequested = YES;
        dispatch_source_cancel(_source);
        return;
    }
    [self closeConnection];
}

- (void)closeConnection
{
    if (!_dpy)
        return;
    XSetIOErrorExitHandler(_dpy, ignore_io_error_exit, NULL);
    XCloseDisplay(_dpy);
    _dpy = NULL;
}

- (void)dealloc
{
    if (_dpy)
        XSetIOErrorExitHandler(_dpy, ignore_io_error_exit, NULL);
}

- (void)perform:(dispatch_block_t)block
{
    [self perform:block fallback:nil];
}

- (void)perform:(dispatch_block_t)block fallback:(dispatch_block_t)fallback
{
    __weak XPBDisplay *weakSelf = self;

    dispatch_async(_queue, ^{
        XPBDisplay *display = weakSelf;
        if (!display || display.closed) {
            if (fallback)
                fallback();
            return;
        }
        block();
        [display drain];
    });
}

- (void)drain
{
    XPBDisplay *linked = _linkedDisplay;

    /*
     * A handler for one connection can make round trips on the other, which leaves events in its queue. Repeat until
     * neither queue holds an event.
     */
    do {
        [self drainOwnEvents];
        [linked drainOwnEvents];
    } while ((!_closed && _dpy && XQLength(_dpy) > 0) ||
             (linked && !linked.closed && linked.dpy && XQLength(linked.dpy) > 0));
}

- (void)drainOwnEvents
{
    if (_closed || !_dpy)
        return;

    /* XPending flushes, and reads what the server already sent. */
    while (!_closed && XPending(_dpy) > 0) {
        @autoreleasepool {
            XEvent event;

            XNextEvent(_dpy, &event);
            if (_eventHandler)
                _eventHandler(&event);
        }
    }

    if (!_closed)
        XFlush(_dpy);
}

- (Atom)atom:(NSString *)name
{
    NSNumber *cached = _atomsByName[name];
    if (cached)
        return cached.unsignedLongValue;
    if (!_dpy)
        return None;

    Atom atom = XInternAtom(_dpy, name.UTF8String, False);
    if (atom != None) {
        _atomsByName[name] = @(atom);
        _namesByAtom[@(atom)] = name;
    }
    return atom;
}

- (NSString *)nameOfAtom:(Atom)atom
{
    if (atom == None)
        return nil;

    NSString *cached = _namesByAtom[@(atom)];
    if (cached)
        return cached;
    if (!_dpy)
        return nil;

    char *raw = XGetAtomName(_dpy, atom);
    if (!raw)
        return nil;

    NSString *name = [NSString stringWithUTF8String:raw];
    XFree(raw);
    if (name) {
        _namesByAtom[@(atom)] = name;
        _atomsByName[name] = @(atom);
    }
    return name;
}

typedef struct {
    Window window;
    Atom atom;
} time_match;

static Bool
is_time_event(Display *dpy, XEvent *event, XPointer arg)
{
    time_match *match = (time_match *)arg;

    return event->type == PropertyNotify && event->xproperty.window == match->window &&
           event->xproperty.atom == match->atom;
}

- (Time)serverTimeWithWindow:(Window)window
{
    time_match match = { window, [self atom:@"_XQUARTZ_PBPROXY_TIME"] };
    XEvent event;

    XChangeProperty(_dpy, window, match.atom, XA_STRING, 8, PropModeAppend, NULL, 0);

    /* The server sends the PropertyNotify before it answers the sync. */
    XSync(_dpy, False);
    if (!_closed && XCheckIfEvent(_dpy, &event, is_time_event, (XPointer)&match))
        return event.xproperty.time;

    xpbproxy_log(OS_LOG_TYPE_ERROR, "could not read the server time");
    return CurrentTime;
}

- (void)selectPropertyEventsOnWindow:(Window)window
{
    NSUInteger count = _propertySelections[@(window)].unsignedIntegerValue;

    if (count == 0 && !_closed)
        XSelectInput(_dpy, window, PropertyChangeMask);
    _propertySelections[@(window)] = @(count + 1);
}

- (void)deselectPropertyEventsOnWindow:(Window)window
{
    NSUInteger count = _propertySelections[@(window)].unsignedIntegerValue;

    if (count > 1) {
        _propertySelections[@(window)] = @(count - 1);
        return;
    }
    [_propertySelections removeObjectForKey:@(window)];
    if (count == 1 && !_closed)
        XSelectInput(_dpy, window, NoEventMask);
}

- (NSUInteger)maxPropertyBytes
{
    long units = XExtendedMaxRequestSize(_dpy);

    if (units <= 0)
        units = XMaxRequestSize(_dpy);

    /* Leave room for the request header. */
    return (NSUInteger)units * 4 - 64;
}

@end

dispatch_source_t
XPBMakeTimer(dispatch_queue_t queue, double seconds, dispatch_block_t handler)
{
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);

    dispatch_source_set_event_handler(timer, handler);
    XPBRearmTimer(timer, seconds);
    dispatch_resume(timer);
    return timer;
}

void
XPBRearmTimer(dispatch_source_t timer, double seconds)
{
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)),
                              DISPATCH_TIME_FOREVER, NSEC_PER_SEC / 20);
}

NSArray<NSNumber *> *
XPBAtomsFromData(NSData *data)
{
    const long *values = data.bytes;
    NSUInteger count = data.length / sizeof(long);
    NSMutableArray<NSNumber *> *atoms = [NSMutableArray arrayWithCapacity:count];

    for (NSUInteger i = 0; i < count; i++)
        [atoms addObject:@((Atom)values[i])];
    return atoms;
}

NSData *
XPBDataFromAtoms(NSArray<NSNumber *> *atoms)
{
    NSMutableData *data = [NSMutableData dataWithLength:atoms.count * sizeof(long)];
    long *values = data.mutableBytes;

    for (NSUInteger i = 0; i < atoms.count; i++)
        values[i] = (long)atoms[i].unsignedLongValue;
    return data;
}
