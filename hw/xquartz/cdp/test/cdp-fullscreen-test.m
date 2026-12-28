/* SPDX-License-Identifier: MIT
 *
 * Unit tests for hw/xquartz/cdp native fullscreen Space controller and geometry math.
 */

/* Test relies on assert() */
#undef NDEBUG

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <math.h>

#include "cdp.h"
#include "cdpFullscreen.h"
#import <QuartzCore/QuartzCore.h>

static void
assert_rect_eq(CGRect a, CGRect b)
{
    assert(fabs(a.origin.x - b.origin.x) < 0.001);
    assert(fabs(a.origin.y - b.origin.y) < 0.001);
    assert(fabs(a.size.width - b.size.width) < 0.001);
    assert(fabs(a.size.height - b.size.height) < 0.001);
}

static void
test_fullscreen_state_transitions(void)
{
    assert(cdpFullscreenGetMode() == CDPDisplayModeRootless);
    assert(cdpFullscreenIsActive() == FALSE);

    assert(cdpFullscreenCanTransition(CDPDisplayModeRootless, TRUE) == TRUE);
    assert(cdpFullscreenCanTransition(CDPDisplayModeRootless, FALSE) == FALSE);

    assert(cdpFullscreenCanTransition(CDPDisplayModeTransitioningToFullscreen, TRUE) == FALSE);
    assert(cdpFullscreenCanTransition(CDPDisplayModeTransitioningToFullscreen, FALSE) == FALSE);

    assert(cdpFullscreenCanTransition(CDPDisplayModeNativeFullscreen, TRUE) == FALSE);
    assert(cdpFullscreenCanTransition(CDPDisplayModeNativeFullscreen, FALSE) == TRUE);

    assert(cdpFullscreenCanTransition(CDPDisplayModeTransitioningToRootless, TRUE) == FALSE);
    assert(cdpFullscreenCanTransition(CDPDisplayModeTransitioningToRootless, FALSE) == FALSE);

    assert(cdpFullscreenNextModeOnFailure(CDPDisplayModeTransitioningToFullscreen) == CDPDisplayModeRootless);
    assert(cdpFullscreenNextModeOnFailure(CDPDisplayModeTransitioningToRootless) == CDPDisplayModeNativeFullscreen);
    assert(cdpFullscreenNextModeOnFailure(CDPDisplayModeRootless) == CDPDisplayModeRootless);
    assert(cdpFullscreenNextModeOnFailure(CDPDisplayModeNativeFullscreen) == CDPDisplayModeNativeFullscreen);
}

static void
test_fullscreen_geometry_and_overlay_titlebar(void)
{
    CGRect surface = cdpFullscreenSurfaceFrame(100, 50, 400, 300, 900.0);
    assert_rect_eq(surface, CGRectMake(100.0, 550.0, 400.0, 300.0));

    CGRect titlebar = cdpFullscreenTitlebarFrame(surface, CDP_FULLSCREEN_TITLEBAR_HEIGHT);
    assert_rect_eq(titlebar, CGRectMake(100.0, 850.0, 400.0, 24.0));

    XQuartzBackingScale = 2;
    CGRect hiDpiSurface = cdpFullscreenSurfaceFrame(200, 100, 800, 600, 900.0);
    assert_rect_eq(hiDpiSurface, CGRectMake(100.0, 550.0, 400.0, 300.0));
    XQuartzBackingScale = 1;
}

static void
test_fullscreen_layer_attach_and_detach_preserves_surface_layer(void)
{
    CALayer *host = [CALayer layer];
    host.frame = CGRectMake(0, 0, 1280, 720);

    cdpFrameAttachAllToFullscreenHost(host, 720.0);
    cdpFrameLayoutFullscreenHost(host, 720.0);
    cdpFrameDetachAllFromFullscreenHost();
    cdpFullscreenClearGeneration();
    assert(host.sublayers.count == 0);
}

int
main(void)
{
    @autoreleasepool {
        test_fullscreen_state_transitions();
        test_fullscreen_geometry_and_overlay_titlebar();
        test_fullscreen_layer_attach_and_detach_preserves_surface_layer();
    }
    return 0;
}
