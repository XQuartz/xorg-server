/* xpb-dnd.h -- an XDND source for files dragged from the Finder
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

#ifndef XPB_DND_H
#define XPB_DND_H 1

#import "xpb-drag.h"
#import "xpb-x11.h"

NS_ASSUME_NONNULL_BEGIN

/*
 * Speaks the XDND protocol (version 5) for files dragged from the Finder. The Mac side calls -dragPhase:... for each
 * step of the drag. The X11 client under the pointer receives XdndEnter, XdndPosition, XdndLeave, and XdndDrop, and
 * reads the files as text/uri-list from the XdndSelection owner. All methods must be called on the display's queue.
 */
@interface XPBDnD : NSObject

- (instancetype)initWithDisplay:(XPBDisplay *)display window:(Window)window;

/* YES if the target client accepted the last drag position. Mirrored atomically for xpbproxy_drag_accepting(). */
@property (nonatomic, readonly) BOOL accepting;

/* x and y are root window coordinates; fileURLs is only used for XPBDragEnter. */
- (void)dragPhase:(XPBDragPhase)phase x:(int)x y:(int)y fileURLs:(nullable NSArray<NSString *> *)fileURLs;

/* Returns YES if the event belongs to the drag. */
- (BOOL)handleEvent:(XEvent *)event;

/* Ends a drag in progress. Call when the session ends. */
- (void)stop;

@end

NS_ASSUME_NONNULL_END

#endif /* XPB_DND_H */
