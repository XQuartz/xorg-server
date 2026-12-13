/* xprDrag.h -- receive files that the Finder drags onto X11 windows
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

#ifndef XPR_DRAG_H
#define XPR_DRAG_H 1

#include <stdbool.h>

/* Registers a frame as a drop target. window is the libXplugin window id. Call from the server thread. */
extern void
xprDragFrameCreated(unsigned int window);

/* Ends a drag over the frame. libXplugin removes the registration with the window. Call from the server thread. */
extern void
xprDragFrameDestroyed(unsigned int window);

/*
 * Converts a global screen position to root window coordinates, as for a pointer event. Returns false if the server has
 * no screen. Defined with the server code, because the drag code cannot include the server headers.
 */
extern bool
xprDragGlobalToRoot(double globalX, double globalY, int *x, int *y);

#endif /* XPR_DRAG_H */
