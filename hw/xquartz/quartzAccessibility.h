/*
 * Accessibility snapshot of the managed X11 windows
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

#ifndef QUARTZ_ACCESSIBILITY_H
#define QUARTZ_ACCESSIBILITY_H 1

#include <stdint.h>

/* Values of the subrole of an X11AccessibilityWindowState */
enum {
    XQuartzAXSubroleStandard,
    XQuartzAXSubroleDialog,
    XQuartzAXSubroleFloating,
};

/* Bits in the flags of an X11AccessibilityWindowState */
enum {
    XQuartzAXWindowMinimized   = 1 << 0,
    XQuartzAXWindowMain        = 1 << 1,
    XQuartzAXWindowCanRaise    = 1 << 2,
    XQuartzAXWindowCanClose    = 1 << 3,
    XQuartzAXWindowCanMinimize = 1 << 4,
    XQuartzAXWindowCanMove     = 1 << 5,
    XQuartzAXWindowCanResize   = 1 << 6,
};

/* Actions that the main thread asks the server thread to do, in kXquartzAccessibilityAction events. */
enum {
    XQuartzAXActionRaise,
    XQuartzAXActionMinimize,
    XQuartzAXActionRestore,
    XQuartzAXActionClose,
    XQuartzAXActionMove,        /* a, b: new top-left of the frame in CG global coordinates */
    XQuartzAXActionResize,      /* a, b: new frame width and height */
    XQuartzAXActionMoveResize,  /* a: new top-left, b: new size, each from XQuartzAXPackPair() */
};

/* An event carries four values, so a move with a resize packs each pair into one value. Both parts are 16 bits,
 * the range of X protocol coordinates.
 */
static inline int32_t
XQuartzAXPackPair(int32_t first, int32_t second)
{
    return (int32_t)((uint32_t)(uint16_t)first | ((uint32_t)(uint16_t)second << 16));
}

static inline int32_t
XQuartzAXPairFirst(int32_t pair)
{
    return (int16_t)((uint32_t)pair & 0xffff);
}

static inline int32_t
XQuartzAXPairSecond(int32_t pair)
{
    return (int16_t)((uint32_t)pair >> 16);
}

/* Server thread. Call once in each server generation. */
void
QuartzAccessibilityInit(void);

/* Server thread. A frame changed, so the next flush builds a new snapshot. */
void
QuartzAccessibilityWindowsChanged(void);

/* Server thread, from the block handler. Sends a new snapshot to the main thread when the windows changed. */
void
QuartzAccessibilityFlush(void *pTimeout);

/* Server thread, from a kXquartzAccessibilityAction event. Checks the current state of the window again, because the
 * main thread asked from an older snapshot.
 */
void
QuartzAccessibilityPerformAction(int action, uint32_t native_id, int32_t a, int32_t b);

#endif /* QUARTZ_ACCESSIBILITY_H */
