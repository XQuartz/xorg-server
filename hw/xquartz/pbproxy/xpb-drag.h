/* xpb-drag.h -- the interface between the Finder drag handlers and pbproxy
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

#ifndef XPB_DRAG_H
#define XPB_DRAG_H 1

#include <CoreFoundation/CoreFoundation.h>
#include <stdbool.h>

/* This header has no X11 types, so that the server code can include it. */

typedef enum {
    XPBDragEnter,   /* A drag entered an X11 window. fileURLs lists the dragged files. */
    XPBDragMove,    /* The drag moved. */
    XPBDragLeave,   /* The drag left the window, or ended. */
    XPBDragDrop,    /* The user dropped the files. */
} XPBDragPhase;

/*
 * Reports a Finder drag event over an X11 window. x and y are root window coordinates, and fileURLs is only used for
 * XPBDragEnter. Safe to call from any thread; work is dispatched asynchronously to the pbproxy queue.
 */
extern void
xpbproxy_drag(XPBDragPhase phase, int x, int y, CFArrayRef fileURLs);

/* Returns true if the X11 client at the last drag position accepted the drag. Safe to call from any thread. */
extern bool
xpbproxy_drag_accepting(void);

/* Clears any stale acceptance state from a previous drag. Call before reporting XPBDragEnter. */
extern void
xpbproxy_drag_clear_accepting(void);

#endif /* XPB_DRAG_H */
