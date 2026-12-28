/* SPDX-License-Identifier: MIT
 *
 * Unit tests for hw/xquartz/cdp hardware NSCursor management.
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
#include "cursorstr.h"
#include "damage.h"
#include "privates.h"
#include "scrnintstr.h"

static Bool
fake_close_screen(ScreenPtr pScreen)
{
    (void)pScreen;
    return TRUE;
}

static void
test_cursor_init_wraps_display_cursor_and_restores(void)
{
    ScreenRec screen;
    VisualRec visual = { .vid = 1 };

    memset(&screen, 0, sizeof(screen));
    dixResetPrivates();
    screenInfo.numScreens = 1;
    screenInfo.screens[0] = &screen;
    screen.myNum = 0;
    screen.visuals = &visual;
    screen.numVisuals = 1;
    screen.rootVisual = 1;
    screen.CloseScreen = fake_close_screen;
    assert(DamageSetup(&screen) == TRUE);

    assert(cdpCursorInit(&screen) == TRUE);
    DisplayCursorProcPtr cdpDisplay = screen.DisplayCursor;
    assert(cdpDisplay != NULL);
    assert(screen.DeviceCursorInitialize != NULL);
    assert(screen.CloseScreen != fake_close_screen);

    /* NULL cursor falls back cleanly */
    assert(cdpDisplay(NULL, &screen, NULL) == TRUE);

    /* ARGB cursor converts cleanly */
    uint32_t pixels[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0x80FFFFFFu };
    CursorBits bits = {
        .width = 2,
        .height = 2,
        .xhot = 1,
        .yhot = 1,
        .argb = pixels,
    };
    CursorRec cursor = { .bits = &bits };
    assert(cdpDisplay(NULL, &screen, &cursor) == TRUE);

    /* 1-bit source/mask cursor converts cleanly */
    uint8_t src[8] = { 0x80, 0, 0, 0, 0x00, 0, 0, 0 };
    uint8_t mask[8] = { 0xC0, 0, 0, 0, 0xC0, 0, 0, 0 };
    CursorBits monoBits = {
        .width = 2,
        .height = 2,
        .xhot = 0,
        .yhot = 0,
        .source = src,
        .mask = mask,
        .emptyMask = FALSE,
    };
    CursorRec monoCursor = {
        .bits = &monoBits,
        .foreRed = 0xFFFF,
        .backRed = 0,
        .backGreen = 0,
        .backBlue = 0xFFFF,
    };
    assert(cdpDisplay(NULL, &screen, &monoCursor) == TRUE);

    assert(screen.CloseScreen(&screen) == TRUE);
    assert(screen.CloseScreen == fake_close_screen);
}

int
main(void)
{
    @autoreleasepool {
        test_cursor_init_wraps_display_cursor_and_restores();
    }
    return 0;
}
