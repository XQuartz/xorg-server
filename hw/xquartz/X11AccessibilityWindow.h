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

#ifndef X11ACCESSIBILITYWINDOW_H
#define X11ACCESSIBILITYWINDOW_H 1

#import "sanitizedCocoa.h"

#include "quartzAccessibility.h"

/* The state of one managed X11 window. The server thread makes it, and the main thread reads it. It never changes after
 * init, so both threads can use it without a lock.
 */
@interface X11AccessibilityWindowState : NSObject

@property (nonatomic, readonly) uint32_t native_id;
@property (nonatomic, readonly, copy) NSString *title;
@property (nonatomic, readonly) CGRect frame;     /* CG global coordinates, top-left origin */
@property (nonatomic, readonly) uint8_t subrole;
@property (nonatomic, readonly) uint32_t flags;

- (instancetype) initWithNativeID:(uint32_t)native_id
                           title:(NSString *)title
                           frame:(CGRect)frame
                         subrole:(uint8_t)subrole
                           flags:(uint32_t)flags;

@end

/* The AX element of one managed X11 window. One object stays with a window while it exists, because AX clients keep
 * element references. Main thread only.
 */
@interface X11AccessibilityWindow : NSAccessibilityElement

@property (nonatomic, readonly) uint32_t native_id;
@property (nonatomic, readonly, retain) X11AccessibilityWindowState *state;

- (instancetype) initWithState:(X11AccessibilityWindowState *)state;

/* Takes a new snapshot of the window and posts the AX notifications for what changed. */
- (void) updateState:(X11AccessibilityWindowState *)state;

/* Called before the element is released, because AX clients can keep its buttons. */
- (void) invalidate;

@end

#endif /* X11ACCESSIBILITYWINDOW_H */
