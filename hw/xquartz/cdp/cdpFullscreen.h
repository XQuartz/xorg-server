/*
 * Copyright (c) 2026 XQuartz Contributors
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
 */

#ifndef _CDP_FULLSCREEN_H_
#define _CDP_FULLSCREEN_H_

#include "dix.h"

#define CDP_FULLSCREEN_TITLEBAR_HEIGHT 24.0

typedef enum {
    CDPDisplayModeRootless = 0,
    CDPDisplayModeTransitioningToFullscreen,
    CDPDisplayModeNativeFullscreen,
    CDPDisplayModeTransitioningToRootless,
} CDPDisplayMode;

CDPDisplayMode cdpFullscreenGetMode(void);
Bool cdpFullscreenIsActive(void);
Bool cdpFullscreenCanTransition(CDPDisplayMode current, Bool toFullscreen);
CDPDisplayMode cdpFullscreenNextModeOnFailure(CDPDisplayMode current);

void cdpFullscreenEnter(void);
void cdpFullscreenExit(void);
void cdpFullscreenClearGeneration(void);

#ifdef __OBJC__
CALayer *cdpFullscreenHostLayer(void);
CGFloat cdpFullscreenHostHeight(void);
CGRect cdpFullscreenSurfaceFrame(int x, int y, unsigned int w, unsigned int h,
                                 CGFloat hostHeight);
CGRect cdpFullscreenTitlebarFrame(CGRect surfaceFrame, CGFloat titlebarHeight);
#endif

#endif /* _CDP_FULLSCREEN_H_ */
