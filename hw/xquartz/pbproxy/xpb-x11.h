/* xpb-x11.h -- an Xlib connection driven by a dispatch queue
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

#ifndef XPB_X11_H
#define XPB_X11_H 1

#include "pbproxy.h"

NS_ASSUME_NONNULL_BEGIN

/*
 * Wraps an Xlib connection driven by a dispatch queue. All Xlib calls on it must run on its queue. Because Xlib buffers
 * events internally during any round trip (so the socket is no longer readable for them), every block that calls Xlib
 * must end with -drain. -perform: handles this automatically, as do caller timers.
 */
@interface XPBDisplay : NSObject

- (instancetype)initWithDisplay:(Display *)dpy queue:(dispatch_queue_t)queue name:(NSString *)name;

@property (nonatomic, readonly) Display *dpy;
@property (nonatomic, readonly) dispatch_queue_t queue;
@property (nonatomic, readonly) NSString *name;
@property (nonatomic, readonly, getter=isClosed) BOOL closed;

/* Called on the queue for each event. */
@property (nonatomic, copy, nullable) void (^eventHandler)(XEvent *event);

/* Called once, on the queue, when the connection to the server breaks. */
@property (nonatomic, copy, nullable) dispatch_block_t closedHandler;

/* Another connection on the same queue. -drain drains it too. */
@property (nonatomic, weak, nullable) XPBDisplay *linkedDisplay;

/* Starts the read source. Call on the queue. */
- (void)start;

/* Stops the read source and closes the connection. Call on the queue. */
- (void)close;

/* Runs a block on the queue, then drains. Drops the block if the connection is closed. */
- (void)perform:(dispatch_block_t)block;

/* Like -perform:, but runs fallback on the queue if the block is dropped. */
- (void)perform:(dispatch_block_t)block fallback:(nullable dispatch_block_t)fallback;

/* Processes every queued event and flushes. Call on the queue. */
- (void)drain;

/* Cached XInternAtom and XGetAtomName. Call on the queue. */
- (Atom)atom:(NSString *)name;
- (nullable NSString *)nameOfAtom:(Atom)atom;

/*
 * The current server time, from a zero-length property append on a window that selects PropertyChangeMask. Returns
 * CurrentTime on failure.
 */
- (Time)serverTimeWithWindow:(Window)window;

/* The largest property, in bytes, that one ChangeProperty request can carry. */
@property (nonatomic, readonly) NSUInteger maxPropertyBytes;

/*
 * Reference-counted PropertyChangeMask selection on another client's window, so concurrent transfers to the same window
 * from multiple owners on this connection do not clear each other's event mask.
 */
- (void)selectPropertyEventsOnWindow:(Window)window;
- (void)deselectPropertyEventsOnWindow:(Window)window;

@end

/* Server times are 32-bit milliseconds that wrap after 49.7 days, so compare them modulo 2^32. */
static inline BOOL
XPBTimeIsBefore(Time a, Time b)
{
    return (int32_t)((uint32_t)a - (uint32_t)b) < 0;
}

/* A dispatch timer on a queue. The handler runs on the queue. */
dispatch_source_t
XPBMakeTimer(dispatch_queue_t queue, double seconds, dispatch_block_t handler);

/* Restarts a timer from now. */
void
XPBRearmTimer(dispatch_source_t timer, double seconds);

/* The atoms in a format 32 property, which Xlib returns as an array of long. */
NSArray<NSNumber *> *
XPBAtomsFromData(NSData *data);

/* A format 32 property value for Xlib, from atoms. */
NSData *
XPBDataFromAtoms(NSArray<NSNumber *> *atoms);

NS_ASSUME_NONNULL_END

#endif /* XPB_X11_H */
