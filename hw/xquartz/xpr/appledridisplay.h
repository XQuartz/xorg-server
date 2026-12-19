/*
 * Copyright (c) 2026 Apple Inc.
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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

/*
 * The display that shows a window, for the Changed events of AppleDRI.  The interface uses plain C types, because the
 * implementation includes CoreGraphics and the X server headers must not meet it.
 */

#ifndef APPLEDRIDISPLAY_H
#define APPLEDRIDISPLAY_H

#include <stdint.h>

/*
 * Return the CGDirectDisplayID of the active display that holds the largest part of the rectangle, or 0 if the
 * rectangle touches no display.  The rectangle is in global coordinates of the window server: points, origin at the
 * top left of the main display.
 */
uint32_t
AppleDRIDisplayForRect(double x, double y, double width, double height);

#endif /* APPLEDRIDISPLAY_H */
