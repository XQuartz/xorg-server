/* SPDX-License-Identifier: MIT
 *
 * Unit tests for miext/rootcomp lifecycle and WM tracking edge cases.
 */

/* Test relies on assert() */
#undef NDEBUG

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "compint.h"
#include "damage.h"
#include "damagestr.h"
#include "dix.h"
#include "inputstr.h"
#include "pixmapstr.h"
#include "privates.h"
#include "resource.h"
#include "rootcomp.h"
#include "scrnintstr.h"
#include "windowstr.h"

#include "tests-common.h"

static PixmapPtr current_pixmap;
static Bool create_window_populate_child_damage;
static CloseScreenProcPtr rootcomp_close_screen_fn;

static PixmapPtr
fake_get_window_pixmap(WindowPtr pWin)
{
    return current_pixmap;
}

static void
fake_set_window_pixmap(WindowPtr pWin, PixmapPtr pPixmap)
{
    current_pixmap = pPixmap;
}

static Bool
fake_destroy_pixmap(PixmapPtr pPixmap)
{
    return TRUE;
}

static Bool
fake_destroy_window(WindowPtr pWin)
{
    return TRUE;
}

static Bool
fake_close_screen(ScreenPtr pScreen)
{
    return TRUE;
}

static void
fake_copy_window(WindowPtr pWin, DDXPointRec ptOldOrg, RegionPtr prgnSrc)
{
}

static Bool
fake_change_window_attributes(WindowPtr pWin, unsigned long mask)
{
    return TRUE;
}

static void
fake_source_validate_orig(DrawablePtr pDrawable, int x, int y, int w, int h,
                          unsigned int sub_window_mode)
{
}

static void
fake_source_validate_unwrapped(DrawablePtr pDrawable, int x, int y,
                               int w, int h, unsigned int sub_window_mode)
{
}

static void
fake_report_damage(RootcompWindowPtr pRcWin, int x1, int y1, int x2, int y2)
{
    BoxRec box = { .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2 };
    RegionRec region;

    RegionInit(&region, &box, 1);
    RegionUnion(DamageRegion(pRcWin->pDamage), DamageRegion(pRcWin->pDamage), &region);
    pRcWin->pDamage->damageReport(pRcWin->pDamage, &region, pRcWin->pDamage->closure);
    RegionUninit(&region);
}

static void *
failing_create_window(RootcompWindowPtr pRcWin)
{
    if (create_window_populate_child_damage) {
        RootcompEnableChildDamage(pRcWin);
        fake_report_damage(pRcWin, 0, 0, 10, 10);
    }
    return NULL;
}

static void
init_test_env(ScreenRec *pScreen,
              const RootcompConfigRec *config,
              const RootcompProcsRec *procs,
              WindowPtr *ppRoot,
              PixmapPtr *ppPix)
{
    memset(pScreen, 0, sizeof(*pScreen));

    dixResetPrivates();
    screenInfo.numScreens = 1;
    screenInfo.screens[0] = pScreen;
    assert(dixAllocatePrivates(&pScreen->devPrivates, PRIVATE_SCREEN));

    pScreen->GetWindowPixmap = fake_get_window_pixmap;
    pScreen->SetWindowPixmap = fake_set_window_pixmap;
    pScreen->DestroyPixmap = fake_destroy_pixmap;
    pScreen->DestroyWindow = fake_destroy_window;
    pScreen->CloseScreen = fake_close_screen;
    pScreen->CopyWindow = fake_copy_window;
    pScreen->ChangeWindowAttributes = fake_change_window_attributes;
    pScreen->SourceValidate = fake_source_validate_orig;

    assert(DamageSetup(pScreen));
    assert(RootcompScreenInit(pScreen, config, procs));
    rootcomp_close_screen_fn = pScreen->CloseScreen;
#ifdef COMPOSITE
    assert(compScreenInit(pScreen));
#endif

    *ppPix = dixAllocateScreenObjectWithPrivates(pScreen, PixmapRec, PRIVATE_PIXMAP);
    *ppRoot = dixAllocateScreenObjectWithPrivates(pScreen, WindowRec, PRIVATE_WINDOW);
    assert(*ppPix && *ppRoot);

    (*ppPix)->drawable.type = DRAWABLE_PIXMAP;
    (*ppPix)->drawable.pScreen = pScreen;

    (*ppRoot)->drawable.type = DRAWABLE_WINDOW;
    (*ppRoot)->drawable.pScreen = pScreen;
    (*ppRoot)->parent = NULL;
    pScreen->root = *ppRoot;

    current_pixmap = *ppPix;
    create_window_populate_child_damage = FALSE;
}

static void
teardown_test_env(ScreenRec *pScreen, WindowPtr pRoot, PixmapPtr pPix)
{
    dixFreeObjectWithPrivates(pRoot, PRIVATE_WINDOW);
    dixFreeObjectWithPrivates(pPix, PRIVATE_PIXMAP);
    pScreen->CloseScreen(pScreen);
    dixFreePrivates(pScreen->devPrivates, PRIVATE_SCREEN);
    screenInfo.numScreens = 0;
    screenInfo.screens[0] = NULL;
}

static void
test_wm_client_id_zero_and_clear(void)
{
    ScreenRec screen;
    RootcompConfigRec config = { .track_wm_windows = TRUE };
    RootcompProcsRec procs = { 0 };
    WindowPtr pRoot, pServerWin, pWmWin, pClientWin;
    WindowOptRec root_opt = { 0 };
    OtherClients other = { 0 };
    PixmapPtr pPix;

    init_test_env(&screen, &config, &procs, &pRoot, &pPix);

    pServerWin = dixAllocateScreenObjectWithPrivates(&screen, WindowRec, PRIVATE_WINDOW);
    pWmWin = dixAllocateScreenObjectWithPrivates(&screen, WindowRec, PRIVATE_WINDOW);
    pClientWin = dixAllocateScreenObjectWithPrivates(&screen, WindowRec, PRIVATE_WINDOW);
    assert(pServerWin && pWmWin && pClientWin);

    pServerWin->drawable.type = DRAWABLE_WINDOW;
    pServerWin->drawable.pScreen = &screen;
    pServerWin->drawable.id = 1; /* CLIENT_ID == 0 (serverClient) */
    pServerWin->parent = pRoot;

    pWmWin->drawable.type = DRAWABLE_WINDOW;
    pWmWin->drawable.pScreen = &screen;
    pWmWin->drawable.id = (1u << CLIENTOFFSET) | 1; /* CLIENT_ID == 1 */
    pWmWin->parent = pRoot;

    pClientWin->drawable.type = DRAWABLE_WINDOW;
    pClientWin->drawable.pScreen = &screen;
    pClientWin->drawable.id = (2u << CLIENTOFFSET) | 1; /* CLIENT_ID == 2 */
    pClientWin->parent = pServerWin;

    /* With no WM redirect client (wm_client_id == 0), serverClient windows
     * must not be treated as WM wrapper windows. */
    assert(!RootcompIsToplevel(pClientWin));

    /* Register client 1 as the WM via SubstructureRedirectMask on root. */
    other.resource = (1u << CLIENTOFFSET) | 2;
    other.mask = SubstructureRedirectMask;
    root_opt.otherClients = &other;
    pRoot->optional = &root_opt;
    screen.ChangeWindowAttributes(pRoot, CWEventMask);

    pClientWin->parent = pWmWin;
    assert(RootcompIsToplevel(pClientWin));

    /* Clearing redirect masks on root must clear the stale WM client ID. */
    other.mask = 0;
    screen.ChangeWindowAttributes(pRoot, CWEventMask);
    assert(!RootcompIsToplevel(pClientWin));

    pRoot->optional = NULL;
    dixFreeObjectWithPrivates(pClientWin, PRIVATE_WINDOW);
    dixFreeObjectWithPrivates(pWmWin, PRIVATE_WINDOW);
    dixFreeObjectWithPrivates(pServerWin, PRIVATE_WINDOW);
    teardown_test_env(&screen, pRoot, pPix);
}

static void
test_create_window_failure_cleans_child_damage(void)
{
    ScreenRec screen;
    RootcompConfigRec config = { 0 };
    RootcompProcsRec procs = { .CreateWindow = failing_create_window };
    WindowPtr pRoot;
    PixmapPtr pPix;
    SourceValidateProcPtr saved_source_validate;

    init_test_env(&screen, &config, &procs, &pRoot, &pPix);
    saved_source_validate = screen.SourceValidate;
    create_window_populate_child_damage = TRUE;

    assert(RootcompEnableWindow(pRoot) == NULL);

    /* If CreateWindow cleanup failed to decrement need_source_validate,
     * SourceValidate remains wrapped after the failed creation. */
    assert(screen.SourceValidate == saved_source_validate);

    teardown_test_env(&screen, pRoot, pPix);
}

static void
test_close_screen_source_validate_unwrap(void)
{
    ScreenRec screen;
    RootcompConfigRec config = { 0 };
    RootcompProcsRec procs = { 0 };
    WindowPtr pRoot;
    PixmapPtr pPix;
    RootcompWindowPtr pRcWin;

    init_test_env(&screen, &config, &procs, &pRoot, &pPix);

    pRcWin = RootcompEnableWindow(pRoot);
    assert(pRcWin != NULL);
    RootcompEnableChildDamage(pRcWin);
    fake_report_damage(pRcWin, 0, 0, 16, 16);

    /* Simulate Composite unwrapping SourceValidate before rootcomp_close_screen
     * runs (so pScreen->SourceValidate != rootcomp_source_validate). */
    screen.SourceValidate = fake_source_validate_unwrapped;

    dixFreeObjectWithPrivates(pRoot, PRIVATE_WINDOW);
    dixFreeObjectWithPrivates(pPix, PRIVATE_PIXMAP);
    /* Call rootcomp_close_screen() directly, as happens after compCloseScreen()
     * has already unwrapped Composite's hooks and freed CompScreenRec. */
    rootcomp_close_screen_fn(&screen);
    assert(screen.SourceValidate == fake_source_validate_unwrapped);

    dixFreePrivates(screen.devPrivates, PRIVATE_SCREEN);
    screenInfo.numScreens = 0;
    screenInfo.screens[0] = NULL;
}

const testfunc_t *
rootcomp_test(void)
{
    static const testfunc_t tests[] = {
        test_wm_client_id_zero_and_clear,
        test_create_window_failure_cleans_child_damage,
        test_close_screen_source_validate_unwrap,
        NULL,
    };

    return tests;
}
