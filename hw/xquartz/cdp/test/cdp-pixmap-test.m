/* SPDX-License-Identifier: MIT
 *
 * Unit tests for hw/xquartz/cdp IOSurface-backed software fb pixmaps.
 */

/* Test relies on assert() */
#undef NDEBUG

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "cdp.h"
#include "fb.h"
#include "mi.h"
#include "pixmapstr.h"
#include "privates.h"
#include "scrnintstr.h"

static Bool
fake_close_screen(ScreenPtr pScreen)
{
    (void)pScreen;
    return TRUE;
}

static void
init_test_screen(ScreenRec *pScreen)
{
    memset(pScreen, 0, sizeof(*pScreen));
    dixResetPrivates();
    screenInfo.numScreens = 1;
    screenInfo.screens[0] = pScreen;

    /* Required by fbCreatePixmap for BitsPerPixel / AllocatePixmap */
    screenInfo.numPixmapFormats = 3;
    screenInfo.formats[0].depth = 8;
    screenInfo.formats[0].bitsPerPixel = 8;
    screenInfo.formats[0].scanlinePad = 32;
    screenInfo.formats[1].depth = 24;
    screenInfo.formats[1].bitsPerPixel = 32;
    screenInfo.formats[1].scanlinePad = 32;
    screenInfo.formats[2].depth = 32;
    screenInfo.formats[2].bitsPerPixel = 32;
    screenInfo.formats[2].scanlinePad = 32;

    pScreen->myNum = 0;
    pScreen->totalPixmapSize = BitmapBytePad(sizeof(PixmapRec) * 8);
    pScreen->CreatePixmap = fbCreatePixmap;
    pScreen->DestroyPixmap = fbDestroyPixmap;
    pScreen->ModifyPixmapHeader = miModifyPixmapHeader;
    pScreen->CloseScreen = fake_close_screen;
}

static void
test_get_iosurface_before_init_returns_null(void)
{
    PixmapRec dummy = { 0 };

    dixResetPrivates();
    assert(cdpPixmapGetIOSurface(NULL) == NULL);
    assert(cdpPixmapGetIOSurface(&dummy) == NULL);
}

static void
test_backing_pixmap_allocates_aligned_iosurface(void)
{
    ScreenRec screen;
    PixmapPtr pPix;
    IOSurfaceRef surface;
    size_t expectedBpr;
    uint32_t *pixels;
    int depths[2] = { 24, 32 };

    init_test_screen(&screen);
    assert(cdpPixmapScreenInit(&screen) == TRUE);

    for (int i = 0; i < 2; i++) {
        pPix = screen.CreatePixmap(&screen, 17, 13, depths[i],
                                   CREATE_PIXMAP_USAGE_BACKING_PIXMAP);
        assert(pPix != NULL);

        surface = cdpPixmapGetIOSurface(pPix);
        assert(surface != NULL);
        assert(IOSurfaceGetWidth(surface) == 17);
        assert(IOSurfaceGetHeight(surface) == 13);
        assert(IOSurfaceGetPixelFormat(surface) == 'BGRA');

        expectedBpr = IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, 17 * 4);
        assert(IOSurfaceGetBytesPerRow(surface) == expectedBpr);
        assert((size_t)pPix->devKind == expectedBpr);
        assert(pPix->drawable.width == 17);
        assert(pPix->drawable.height == 13);
        assert(pPix->drawable.depth == depths[i]);
        assert(pPix->drawable.bitsPerPixel == 32);
        assert(pPix->devPrivate.ptr == IOSurfaceGetBaseAddress(surface));

        /* Verify zero-copy: writing through pixmap mutates IOSurface directly */
        pixels = (uint32_t *)pPix->devPrivate.ptr;
        pixels[0] = 0x11223344u;
        assert(((uint32_t *)IOSurfaceGetBaseAddress(surface))[0] == 0x11223344u);

        assert(screen.DestroyPixmap(pPix) == TRUE);
    }

    assert(screen.CloseScreen(&screen) == TRUE);
}

static void
test_non_backing_and_unsupported_depth_fallback(void)
{
    ScreenRec screen;
    PixmapPtr pPix;

    init_test_screen(&screen);
    assert(cdpPixmapScreenInit(&screen) == TRUE);

    /* Non-backing pixmap skips IOSurface allocation */
    pPix = screen.CreatePixmap(&screen, 16, 16, 24, 0);
    assert(pPix != NULL);
    assert(cdpPixmapGetIOSurface(pPix) == NULL);
    assert(screen.DestroyPixmap(pPix) == TRUE);

    /* Depth 8 backing pixmap falls back cleanly without IOSurface */
    pPix = screen.CreatePixmap(&screen, 16, 16, 8,
                               CREATE_PIXMAP_USAGE_BACKING_PIXMAP);
    assert(pPix != NULL);
    assert(cdpPixmapGetIOSurface(pPix) == NULL);
    assert(screen.DestroyPixmap(pPix) == TRUE);

    assert(screen.CloseScreen(&screen) == TRUE);
}

static void
test_refcount_keeps_iosurface_alive(void)
{
    ScreenRec screen;
    PixmapPtr pPix;
    IOSurfaceRef surface;

    init_test_screen(&screen);
    assert(cdpPixmapScreenInit(&screen) == TRUE);

    pPix = screen.CreatePixmap(&screen, 8, 8, 32,
                               CREATE_PIXMAP_USAGE_BACKING_PIXMAP);
    assert(pPix != NULL);
    surface = cdpPixmapGetIOSurface(pPix);
    assert(surface != NULL);

    CFRetain(surface);
    pPix->refcnt++;
    assert(screen.DestroyPixmap(pPix) == TRUE);
    assert(pPix->refcnt == 1);
    assert(cdpPixmapGetIOSurface(pPix) == surface);
    assert(CFGetRetainCount(surface) >= 2);

    assert(screen.DestroyPixmap(pPix) == TRUE);
    assert(CFGetRetainCount(surface) == 1);
    CFRelease(surface);

    assert(screen.CloseScreen(&screen) == TRUE);
}

static void
test_close_screen_restores_hooks(void)
{
    ScreenRec screen;

    init_test_screen(&screen);
    assert(cdpPixmapScreenInit(&screen) == TRUE);
    assert(screen.CreatePixmap != fbCreatePixmap);
    assert(screen.DestroyPixmap != fbDestroyPixmap);
    assert(screen.CloseScreen != fake_close_screen);

    assert(screen.CloseScreen(&screen) == TRUE);
    assert(screen.CreatePixmap == fbCreatePixmap);
    assert(screen.DestroyPixmap == fbDestroyPixmap);
    assert(screen.CloseScreen == fake_close_screen);
}

static Bool
fake_create_screen_resources(ScreenPtr pScreen)
{
    pScreen->devPrivate = NULL;
    return TRUE;
}

static void
test_create_screen_resources_allocates_root_pixmap(void)
{
    ScreenRec screen;

    init_test_screen(&screen);
    screen.rootDepth = 24;
    screen.CreateScreenResources = fake_create_screen_resources;
    assert(cdpPixmapScreenInit(&screen) == TRUE);

    assert(screen.CreateScreenResources(&screen) == TRUE);
    assert(screen.devPrivate != NULL);
    assert(cdpPixmapGetIOSurface((PixmapPtr)screen.devPrivate) == NULL);
    assert(screen.DestroyPixmap((PixmapPtr)screen.devPrivate) == TRUE);
    screen.devPrivate = NULL;

    assert(screen.CloseScreen(&screen) == TRUE);
    assert(screen.CreateScreenResources == fake_create_screen_resources);
}

int
main(void)
{
    test_get_iosurface_before_init_returns_null();
    test_backing_pixmap_allocates_aligned_iosurface();
    test_non_backing_and_unsupported_depth_fallback();
    test_refcount_keeps_iosurface_alive();
    test_close_screen_restores_hooks();
    test_create_screen_resources_allocates_root_pixmap();
    return 0;
}
