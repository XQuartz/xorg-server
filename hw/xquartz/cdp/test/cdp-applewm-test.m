/* SPDX-License-Identifier: MIT
 *
 * Unit tests for hw/xquartz/cdp AppleWM support and decoration mode state.
 */

/* Test relies on assert() */
#undef NDEBUG

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <string.h>

#include "applewmExt.h"
#include "cdp.h"
#include <CoreGraphics/CoreGraphics.h>
#include <X11/X.h>
#include <X11/extensions/applewmconst.h>

extern int cdpTestAppleWMInitCalls;
extern AppleWMProcsRec cdpTestAppleWMProcs;

static void
test_applewm_init_registers_all_procs(void)
{
    cdpTestAppleWMInitCalls = 0;
    memset(&cdpTestAppleWMProcs, 0, sizeof(cdpTestAppleWMProcs));

    cdpAppleWMInit();
    assert(cdpTestAppleWMInitCalls == 1);
    assert(cdpTestAppleWMProcs.DisableUpdate != NULL);
    assert(cdpTestAppleWMProcs.EnableUpdate != NULL);
    assert(cdpTestAppleWMProcs.SetWindowLevel != NULL);
    assert(cdpTestAppleWMProcs.FrameGetRect != NULL);
    assert(cdpTestAppleWMProcs.FrameHitTest != NULL);
    assert(cdpTestAppleWMProcs.FrameDraw != NULL);
    assert(cdpTestAppleWMProcs.SendPSN != NULL);
    assert(cdpTestAppleWMProcs.AttachTransient != NULL);
}

static void
test_applewm_window_level_mapping_and_validation(void)
{
    AppleWMProcsRec procs;

    cdpAppleWMFillProcs(&procs);
    assert(cdpAppleWMWindowLevel(AppleWMWindowLevelNormal) == (long)NSNormalWindowLevel);
    assert(cdpAppleWMWindowLevel(AppleWMWindowLevelFloating) == (long)NSFloatingWindowLevel);
    assert(cdpAppleWMWindowLevel(AppleWMWindowLevelTornOff) == (long)NSSubmenuWindowLevel);
    assert(cdpAppleWMWindowLevel(AppleWMWindowLevelDock) == (long)CGWindowLevelForKey(kCGDockWindowLevelKey));
    assert(cdpAppleWMWindowLevel(AppleWMWindowLevelDesktop) == (long)CGWindowLevelForKey(kCGDesktopWindowLevelKey));

    assert(procs.SetWindowLevel(NULL, -1) == BadValue);
    assert(procs.SetWindowLevel(NULL, AppleWMNumWindowLevels) == BadValue);
    assert(procs.SetWindowLevel(NULL, AppleWMWindowLevelNormal) == BadWindow);
}

static void
test_applewm_frame_get_rect_native_vs_legacy(void)
{
    AppleWMProcsRec procs;
    BoxRec outer = { .x1 = 0, .y1 = 0, .x2 = 200, .y2 = 228 };
    BoxRec inner = { .x1 = 0, .y1 = 28, .x2 = 200, .y2 = 228 };
    BoxRec ret = { 0 };

    cdpAppleWMFillProcs(&procs);

    cdpAppleWMSetNativeDecorations(FALSE);
    assert(cdpAppleWMGetNativeDecorations() == FALSE);
    assert(procs.FrameGetRect(0, 0, &outer, &inner, &ret) == Success);
    assert(ret.y1 == outer.y1 && ret.y2 == outer.y2);

    cdpAppleWMSetNativeDecorations(TRUE);
    assert(cdpAppleWMGetNativeDecorations() == TRUE);
    assert(procs.FrameGetRect(0, 0, &outer, &inner, &ret) == Success);
    assert(ret.y1 == inner.y1 && ret.y2 == inner.y2);

    assert(procs.FrameGetRect(0, 0, &outer, &inner, NULL) == BadValue);
    assert(procs.FrameGetRect(0, 0, &outer, NULL, &ret) == BadValue);
    cdpAppleWMSetNativeDecorations(FALSE);
}

int
main(void)
{
    @autoreleasepool {
        test_applewm_init_registers_all_procs();
        test_applewm_window_level_mapping_and_validation();
        test_applewm_frame_get_rect_native_vs_legacy();
    }
    return 0;
}
