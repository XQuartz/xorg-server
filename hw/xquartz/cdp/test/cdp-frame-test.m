/* SPDX-License-Identifier: MIT
 *
 * Unit tests for hw/xquartz/cdp frame coordinate math and RootcompProcs lifecycle.
 */

/* Test relies on assert() */
#undef NDEBUG

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <math.h>
#include <string.h>

#include "cdp.h"
#include "darwin.h"
#include "dix.h"
#include "fb.h"
#include "mi.h"
#include "property.h"
#include "regionstr.h"
#include "scrnintstr.h"
#include "windowstr.h"
#include <X11/Xatom.h>
#include <X11/extensions/shapeconst.h>

static void
assert_cgrect_equal(CGRect a, CGRect b)
{
    assert(fabs(a.origin.x - b.origin.x) < 0.001);
    assert(fabs(a.origin.y - b.origin.y) < 0.001);
    assert(fabs(a.size.width - b.size.width) < 0.001);
    assert(fabs(a.size.height - b.size.height) < 0.001);
}

static void
test_x11_rect_to_cocoa(void)
{
    /* Top-left of a 1440x900 primary screen */
    assert_cgrect_equal(cdpX11RectToCocoa(0, 0, 100, 50, 900.0),
                        NSMakeRect(0.0, 850.0, 100.0, 50.0));

    /* Offset window */
    assert_cgrect_equal(cdpX11RectToCocoa(120, 200, 640, 480, 900.0),
                        NSMakeRect(120.0, 220.0, 640.0, 480.0));

    /* Secondary display above primary (negative Quartz Y) */
    assert_cgrect_equal(cdpX11RectToCocoa(-1920, -200, 300, 100, 900.0),
                        NSMakeRect(-1920.0, 1000.0, 300.0, 100.0));

    /* 2x HiDPI scaling divides X11 pixel coords/sizes by backing scale */
    XQuartzBackingScale = 2;
    assert_cgrect_equal(cdpX11RectToCocoa(240, 400, 1280, 960, 900.0),
                        NSMakeRect(120.0, 220.0, 640.0, 480.0));
    XQuartzBackingScale = 1;
}

static void
test_damage_box_to_layer_rect(void)
{
    BoxRec topBand = { .x1 = 0, .y1 = 0, .x2 = 20, .y2 = 10 };
    BoxRec midRect = { .x1 = 5, .y1 = 25, .x2 = 45, .y2 = 65 };

    assert_cgrect_equal(cdpDamageBoxToLayerRect(&topBand, 100.0),
                        CGRectMake(0.0, 90.0, 20.0, 10.0));
    assert_cgrect_equal(cdpDamageBoxToLayerRect(&midRect, 100.0),
                        CGRectMake(5.0, 35.0, 40.0, 40.0));
}

static void
test_window_root_rect_includes_border_and_offsets(void)
{
    ScreenRec screen = { .x = 10, .y = 22 };
    WindowRec win = {
        .drawable = {
            .pScreen = &screen,
            .x = 100,
            .y = 50,
            .width = 400,
            .height = 300,
        },
        .borderWidth = 4,
    };
    int x = 0, y = 0;
    unsigned int w = 0, h = 0;

    darwinMainScreenX = -100;
    darwinMainScreenY = 30;

    cdpWindowRootRect(&win, &x, &y, &w, &h);
    assert(x == 100 - 4 + 10 - 100);
    assert(y == 50 - 4 + 22 + 30);
    assert(w == 408);
    assert(h == 308);
}

static void
test_fill_rootcomp_procs_registers_frame_callbacks(void)
{
    RootcompProcsRec procs = { 0 };

    cdpFrameFillRootcompProcs(&procs);
    assert(procs.CreateWindow != NULL);
    assert(procs.UnrealizeWindow != NULL);
    assert(procs.DestroyWindow != NULL);
    assert(procs.MoveWindow != NULL);
    assert(procs.ResizeWindow != NULL);
    assert(procs.RestackWindow != NULL);
    assert(procs.SetShape != NULL);
    assert(procs.FlushDamage != NULL);
}

static void
test_window_hit_test_and_global_pointer_defaults(void)
{
    int gx = -1, gy = -1;

    assert(cdpIsX11Window(0) == FALSE);
    assert(cdpIsX11Window(-1) == FALSE);
    assert(cdpIsX11Window(999999) == FALSE);
    assert(cdpIsPointInX11Window(-50000, -50000) == FALSE);
    assert(cdpGetGlobalPointer(&gx, &gy) == FALSE);
}

static void
test_frame_lifecycle_and_flush_with_iosurface(void)
{
    ScreenRec screen = { 0 };
    WindowRec root = { 0 };
    WindowRec win = { 0 };
    RootcompWindowRec rcw = { 0 };
    RootcompProcsRec procs = { 0 };
    RegionRec region;
    BoxRec box = { .x1 = 0, .y1 = 0, .x2 = 16, .y2 = 16 };
    PixmapPtr pPix;

    dixResetPrivates();
    screenInfo.numScreens = 1;
    screenInfo.screens[0] = &screen;
    screenInfo.numPixmapFormats = 1;
    screenInfo.formats[0].depth = 32;
    screenInfo.formats[0].bitsPerPixel = 32;
    screenInfo.formats[0].scanlinePad = 32;

    screen.myNum = 0;
    screen.totalPixmapSize = BitmapBytePad(sizeof(PixmapRec) * 8);
    screen.CreatePixmap = fbCreatePixmap;
    screen.DestroyPixmap = fbDestroyPixmap;
    screen.ModifyPixmapHeader = miModifyPixmapHeader;
    assert(cdpPixmapScreenInit(&screen) == TRUE);

    darwinMainScreenX = 0;
    darwinMainScreenY = 0;

    win.parent = &root;
    win.drawable.pScreen = &screen;
    win.drawable.x = 10;
    win.drawable.y = 20;
    win.drawable.width = 64;
    win.drawable.height = 48;
    win.borderWidth = 2;
    win.mapped = FALSE;
    rcw.pWin = &win;

    cdpFrameFillRootcompProcs(&procs);
    rcw.ddx_priv = procs.CreateWindow(&rcw);
    assert(rcw.ddx_priv != NULL);

    procs.MoveWindow(&rcw, 30, 40);
    procs.ResizeWindow(&rcw, 30, 40, 80, 60);
    procs.RestackWindow(&rcw, NULL);
    procs.SetShape(&rcw, ShapeBounding);
    procs.UnrealizeWindow(&rcw);

    pPix = screen.CreatePixmap(&screen, 68, 52, 32,
                               CREATE_PIXMAP_USAGE_BACKING_PIXMAP);
    assert(pPix != NULL);
    IOSurfaceRef surface = cdpPixmapGetIOSurface(pPix);
    assert(surface != NULL);
    uint32_t seedBefore = IOSurfaceGetSeed(surface);

    RegionInit(&region, &box, 1);
    procs.FlushDamage(&rcw, pPix, &region);
    procs.FlushDamage(&rcw, pPix, NULL);
    /* Coalesced: seed does not bump until cdpFrameFlushBatch() runs in BlockHandler. */
    assert(IOSurfaceGetSeed(surface) == seedBefore);
    cdpFrameFlushBatch();
    uint32_t seedAfterFirst = IOSurfaceGetSeed(surface);
    assert(seedAfterFirst == seedBefore + 1);
    /* Second batch with no new damage is a no-op. */
    cdpFrameFlushBatch();
    assert(IOSurfaceGetSeed(surface) == seedAfterFirst);
    procs.FlushDamage(&rcw, NULL, NULL);
    RegionUninit(&region);

    /* Pending updates queued right before DestroyWindow are dropped safely. */
    procs.FlushDamage(&rcw, pPix, NULL);
    procs.MoveWindow(&rcw, 50, 60);
    procs.DestroyWindow(&rcw);
    assert(rcw.ddx_priv == NULL);
    cdpFrameFlushBatch();
    assert(IOSurfaceGetSeed(surface) == seedAfterFirst);

    assert(screen.DestroyPixmap(pPix) == TRUE);
    if (screen.CloseScreen)
        screen.CloseScreen(&screen);
}

static int gFakeBlockHandlerCalls = 0;

static void
fake_frame_block_handler(ScreenPtr pScreen, void *timeout)
{
    (void)pScreen;
    (void)timeout;
    gFakeBlockHandlerCalls++;
}

static Bool
fake_frame_close_screen(ScreenPtr pScreen)
{
    (void)pScreen;
    return TRUE;
}

static void
test_frame_screen_init_wraps_and_restores_block_handler(void)
{
    ScreenRec screen = { 0 };
    dixResetPrivates();
    screen.BlockHandler = fake_frame_block_handler;
    screen.CloseScreen = fake_frame_close_screen;

    assert(cdpFrameScreenInit(&screen) == TRUE);
    assert(screen.BlockHandler != fake_frame_block_handler);
    assert(screen.CloseScreen != fake_frame_close_screen);

    gFakeBlockHandlerCalls = 0;
    screen.BlockHandler(&screen, NULL);
    assert(gFakeBlockHandlerCalls == 1);

    assert(screen.CloseScreen(&screen) == TRUE);
    assert(screen.BlockHandler == fake_frame_block_handler);
    assert(screen.CloseScreen == fake_frame_close_screen);
}

static Atom
intern_test_atom(const char *name)
{
    return MakeAtom(name, strlen(name), TRUE);
}

static void
set_card32_prop(WindowPtr pWin, Atom name, Atom type, const CARD32 *vals, unsigned long count)
{
    assert(dixChangeWindowProperty(serverClient, pWin, name, type, 32,
                                   PropModeReplace, count, vals, FALSE) == Success);
}

static void
test_resolve_window_style(void)
{
    const NSWindowStyleMask standardMask =
        NSWindowStyleMaskTitled |
        NSWindowStyleMaskClosable |
        NSWindowStyleMaskMiniaturizable |
        NSWindowStyleMaskResizable;
    const NSWindowStyleMask dialogMask =
        NSWindowStyleMaskTitled |
        NSWindowStyleMaskClosable;

    InitAtoms();

    ClientRec fakeServerClient = { 0 };
    ClientPtr savedServerClient = serverClient;
    serverClient = &fakeServerClient;

    WindowRec win = { 0 };
    WindowOptRec opt = { 0 };
    win.optional = &opt;

    /* Native decorations disabled -> always borderless */
    assert(cdpResolveWindowStyle(NULL, TRUE) == NSWindowStyleMaskBorderless);
    assert(cdpResolveWindowStyle(&win, FALSE) == NSWindowStyleMaskBorderless);

    /* Normal mapped top-level window with native decorations */
    assert(cdpResolveWindowStyle(&win, TRUE) == standardMask);

    /* Override-redirect -> borderless */
    win.overrideRedirect = TRUE;
    assert(cdpResolveWindowStyle(&win, TRUE) == NSWindowStyleMaskBorderless);
    win.overrideRedirect = FALSE;

    /* Shaped window -> keeps native titlebar so apps like xeyes remain movable */
    RegionRec shape;
    BoxRec box = { .x1 = 0, .y1 = 0, .x2 = 10, .y2 = 10 };
    RegionInit(&shape, &box, 1);
    opt.boundingShape = &shape;
    assert(cdpResolveWindowStyle(&win, TRUE) == standardMask);
    opt.boundingShape = NULL;
    RegionUninit(&shape);

    /* _MOTIF_WM_HINTS with MWM_HINTS_DECORATIONS (2) and decorations = 0 -> borderless (CSD) */
    Atom motifAtom = intern_test_atom("_MOTIF_WM_HINTS");
    CARD32 csdHints[5] = { 2, 0, 0, 0, 0 };
    set_card32_prop(&win, motifAtom, motifAtom, csdHints, 5);
    assert(cdpResolveWindowStyle(&win, TRUE) == NSWindowStyleMaskBorderless);

    /* _MOTIF_WM_HINTS with decorations != 0 -> standard */
    CARD32 decoratedHints[5] = { 2, 0, 1, 0, 0 };
    set_card32_prop(&win, motifAtom, motifAtom, decoratedHints, 5);
    assert(cdpResolveWindowStyle(&win, TRUE) == standardMask);
    DeleteAllWindowProperties(&win);

    /* _NET_WM_WINDOW_TYPE borderless types */
    Atom typeAtom = intern_test_atom("_NET_WM_WINDOW_TYPE");
    const char *borderlessTypes[] = {
        "_NET_WM_WINDOW_TYPE_DOCK",
        "_NET_WM_WINDOW_TYPE_SPLASH",
        "_NET_WM_WINDOW_TYPE_MENU",
        "_NET_WM_WINDOW_TYPE_TOOLTIP",
        "_NET_WM_WINDOW_TYPE_POPUP_MENU",
    };
    for (size_t i = 0; i < sizeof(borderlessTypes) / sizeof(borderlessTypes[0]); i++) {
        CARD32 t = (CARD32)intern_test_atom(borderlessTypes[i]);
        set_card32_prop(&win, typeAtom, XA_ATOM, &t, 1);
        assert(cdpResolveWindowStyle(&win, TRUE) == NSWindowStyleMaskBorderless);
    }

    /* _NET_WM_WINDOW_TYPE dialog / utility -> titled + closable only */
    CARD32 dialogType = (CARD32)intern_test_atom("_NET_WM_WINDOW_TYPE_DIALOG");
    set_card32_prop(&win, typeAtom, XA_ATOM, &dialogType, 1);
    assert(cdpResolveWindowStyle(&win, TRUE) == dialogMask);

    CARD32 utilityType = (CARD32)intern_test_atom("_NET_WM_WINDOW_TYPE_UTILITY");
    set_card32_prop(&win, typeAtom, XA_ATOM, &utilityType, 1);
    assert(cdpResolveWindowStyle(&win, TRUE) == dialogMask);
    DeleteAllWindowProperties(&win);

    /* WM_TRANSIENT_FOR -> titled + closable only */
    CARD32 transient = 42;
    set_card32_prop(&win, XA_WM_TRANSIENT_FOR, XA_WINDOW, &transient, 1);
    assert(cdpResolveWindowStyle(&win, TRUE) == dialogMask);
    DeleteAllWindowProperties(&win);

    serverClient = savedServerClient;
}

static void
test_style_mask_title_and_refresh(void)
{
    ClientRec fakeServerClient = { 0 };
    ClientPtr savedServerClient = serverClient;
    serverClient = &fakeServerClient;

    ScreenRec screen = { 0 };
    WindowRec root = { 0 };
    WindowRec win = { 0 };
    RootcompWindowRec rcw = { 0 };
    RootcompProcsRec procs = { 0 };

    win.parent = &root;
    win.drawable.pScreen = &screen;
    win.drawable.x = 100;
    win.drawable.y = 100;
    win.drawable.width = 200;
    win.drawable.height = 150;
    win.mapped = FALSE;
    rcw.pWin = &win;

    cdpAppleWMSetNativeDecorations(FALSE);
    cdpFrameFillRootcompProcs(&procs);
    rcw.ddx_priv = procs.CreateWindow(&rcw);
    assert(rcw.ddx_priv != NULL);

    /* Verify title and style mask setters handle valid and NULL inputs cleanly */
    cdpFrameSetWindowTitle(&rcw, "Hello X11");
    cdpFrameSetWindowTitle(&rcw, NULL);
    cdpFrameSetWindowTitle(NULL, "Ignored");

    const NSWindowStyleMask titledMask =
        NSWindowStyleMaskTitled |
        NSWindowStyleMaskClosable |
        NSWindowStyleMaskMiniaturizable |
        NSWindowStyleMaskResizable;
    cdpFrameSetWindowStyleMask(&rcw, titledMask);
    cdpFrameSetWindowStyleMask(NULL, titledMask);

    /* Toggling native decorations refreshes live windows without crashing */
    cdpAppleWMSetNativeDecorations(TRUE);
    cdpFrameRefreshAllWindowStyles();
    cdpAppleWMSetNativeDecorations(FALSE);

    /* Shifting global screen origin queues reposition for all live windows */
    darwinMainScreenX = -200;
    darwinMainScreenY = 25;
    cdpFrameRepositionAllWindows();
    cdpFrameFlushBatch();
    darwinMainScreenX = 0;
    darwinMainScreenY = 0;

    procs.DestroyWindow(&rcw);
    assert(rcw.ddx_priv == NULL);
    serverClient = savedServerClient;
}

int
main(void)
{
    @autoreleasepool {
        test_x11_rect_to_cocoa();
        test_damage_box_to_layer_rect();
        test_window_root_rect_includes_border_and_offsets();
        test_fill_rootcomp_procs_registers_frame_callbacks();
        test_window_hit_test_and_global_pointer_defaults();
        test_frame_lifecycle_and_flush_with_iosurface();
        test_frame_screen_init_wraps_and_restores_block_handler();
        test_resolve_window_style();
        test_style_mask_title_and_refresh();
    }
    return 0;
}
