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

#include "appledridisplay.h"

#include <CoreGraphics/CoreGraphics.h>

#define MAX_DISPLAYS 16

uint32_t
AppleDRIDisplayForRect(double x, double y, double width, double height)
{
    CGDirectDisplayID displays[MAX_DISPLAYS];
    uint32_t count = 0;
    CGRect frame = CGRectMake(x, y, width, height);
    CGDirectDisplayID best = 0;
    double best_area = 0;

    if (CGGetActiveDisplayList(MAX_DISPLAYS, displays, &count) != kCGErrorSuccess)
        return 0;

    for (uint32_t i = 0; i < count; i++) {
        CGRect overlap = CGRectIntersection(frame, CGDisplayBounds(displays[i]));
        double area = CGRectIsNull(overlap) ? 0 : overlap.size.width * overlap.size.height;

        if (area > best_area) {
            best_area = area;
            best = displays[i];
        }
    }

    return best;
}
