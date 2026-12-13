/* xpb-sync.h -- synchronizes X11 selections with the pasteboard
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

#ifndef XPB_SYNC_H
#define XPB_SYNC_H 1

#import "xpb-drag.h"
#import "xpb-x11.h"

NS_ASSUME_NONNULL_BEGIN

/*
 * Keeps CLIPBOARD and PRIMARY in sync with the general pasteboard. X11 state lives on the display's queue, and
 * pasteboard state on the main thread. The queue never waits for the main thread, so a paste that waits on X11 from the
 * main thread cannot deadlock. That wait blocks the main thread for at most XPBPromiseTimeout. In X11.bin the X server
 * thread can dispatch_sync to the main thread, so that thread can also block for XPBPromiseTimeout.
 */
@interface XPBSync : NSObject

/*
 * Call on the display's queue. requestorDisplay is a second connection that untrusted owners can answer on, or nil.
 * pbproxy asks on display first and uses requestorDisplay only for an owner that does not answer there. Returns nil if
 * the server lacks XFixes.
 */
- (nullable instancetype)initWithDisplay:(XPBDisplay *)display
                        requestorDisplay:(nullable XPBDisplay *)requestorDisplay;

/* The trusted connection. */
@property (nonatomic, readonly) XPBDisplay *display;

/* Called on the queue when a connection breaks. */
@property (nonatomic, copy, nullable) dispatch_block_t closedHandler;

/* Call these on the queue. */
- (void)start;
- (void)stop;
- (void)reloadPreferences;

/* Forwards a Finder drag over an X11 window to the XDND source. Call on the queue. */
- (void)dragPhase:(XPBDragPhase)phase x:(int)x y:(int)y fileURLs:(nullable NSArray<NSString *> *)fileURLs;

@end

NS_ASSUME_NONNULL_END

#endif /* XPB_SYNC_H */
