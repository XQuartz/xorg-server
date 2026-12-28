/* SPDX-License-Identifier: MIT
 *
 * Unit tests for damageSetWindowPixmap list management.
 */

/* Test relies on assert() */
#undef NDEBUG

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "dix.h"
#include "damage.h"
#include "damagestr.h"
#include "pixmapstr.h"
#include "privates.h"
#include "scrnintstr.h"
#include "windowstr.h"

#include "tests-common.h"

static PixmapPtr current_pixmap;
static DamagePtr reentrant_damage;
static int reentrant_count;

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

static void
reentrant_set_window_pixmap(WindowPtr pWin, PixmapPtr pPixmap)
{
    current_pixmap = pPixmap;
    if (reentrant_damage && reentrant_count == 0) {
        reentrant_count++;
        /* Simulate a lower layer re-registering the damage onto pPixmap. */
        DamageUnregister(reentrant_damage);
        DamageRegister(&pWin->drawable, reentrant_damage);
    }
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

static void
damage_report_noop(DamagePtr pDamage, RegionPtr pRegion, void *closure)
{
}

static void
init_test_env(ScreenRec *pScreen, WindowPtr *ppWin,
              PixmapPtr *ppPixA, PixmapPtr *ppPixB,
              SetWindowPixmapProcPtr set_pixmap_fn)
{
    memset(pScreen, 0, sizeof(*pScreen));

    dixResetPrivates();
    screenInfo.numScreens = 1;
    screenInfo.screens[0] = pScreen;
    assert(dixAllocatePrivates(&pScreen->devPrivates, PRIVATE_SCREEN));

    pScreen->GetWindowPixmap = fake_get_window_pixmap;
    pScreen->SetWindowPixmap = set_pixmap_fn;
    pScreen->DestroyPixmap = fake_destroy_pixmap;
    pScreen->DestroyWindow = fake_destroy_window;
    pScreen->CloseScreen = fake_close_screen;
    pScreen->CopyWindow = fake_copy_window;

    assert(DamageSetup(pScreen));

    *ppPixA = dixAllocateScreenObjectWithPrivates(pScreen, PixmapRec, PRIVATE_PIXMAP);
    *ppPixB = dixAllocateScreenObjectWithPrivates(pScreen, PixmapRec, PRIVATE_PIXMAP);
    *ppWin = dixAllocateScreenObjectWithPrivates(pScreen, WindowRec, PRIVATE_WINDOW);
    assert(*ppPixA && *ppPixB && *ppWin);

    (*ppPixA)->drawable.type = DRAWABLE_PIXMAP;
    (*ppPixA)->drawable.pScreen = pScreen;
    (*ppPixB)->drawable.type = DRAWABLE_PIXMAP;
    (*ppPixB)->drawable.pScreen = pScreen;

    (*ppWin)->drawable.type = DRAWABLE_WINDOW;
    (*ppWin)->drawable.pScreen = pScreen;

    current_pixmap = *ppPixA;
    reentrant_damage = NULL;
    reentrant_count = 0;
}

static void
teardown_test_env(ScreenRec *pScreen, WindowPtr pWin,
                  PixmapPtr pPixA, PixmapPtr pPixB, DamagePtr pDamage)
{
    DamageUnregister(pDamage);
    DamageDestroy(pDamage);
    dixFreeObjectWithPrivates(pWin, PRIVATE_WINDOW);
    dixFreeObjectWithPrivates(pPixA, PRIVATE_PIXMAP);
    dixFreeObjectWithPrivates(pPixB, PRIVATE_PIXMAP);
    pScreen->CloseScreen(pScreen);
    dixFreePrivates(pScreen->devPrivates, PRIVATE_SCREEN);
    screenInfo.numScreens = 0;
    screenInfo.screens[0] = NULL;
}

static void
test_swap_and_same_pixmap(void)
{
    ScreenRec screen;
    WindowPtr pWin;
    PixmapPtr pPixA, pPixB;
    DamagePtr pDamage;

    init_test_env(&screen, &pWin, &pPixA, &pPixB, fake_set_window_pixmap);

    pDamage = DamageCreate(damage_report_noop, NULL, DamageReportNonEmpty,
                           FALSE, &screen, NULL);
    assert(pDamage != NULL);
    DamageRegister(&pWin->drawable, pDamage);
    assert(pDamage->pNext == NULL);

    /* Swap A -> B -> A and re-attach A -> A. */
    screen.SetWindowPixmap(pWin, pPixB);
    assert(pDamage->pNext == NULL);

    screen.SetWindowPixmap(pWin, pPixA);
    assert(pDamage->pNext == NULL);

    screen.SetWindowPixmap(pWin, pPixA);
    assert(pDamage->pNext == NULL);

    teardown_test_env(&screen, pWin, pPixA, pPixB, pDamage);
}

static void
test_reentrant_set_window_pixmap_no_cycle(void)
{
    ScreenRec screen;
    WindowPtr pWin;
    PixmapPtr pPixA, pPixB;
    DamagePtr pDamage;

    init_test_env(&screen, &pWin, &pPixA, &pPixB, reentrant_set_window_pixmap);

    pDamage = DamageCreate(damage_report_noop, NULL, DamageReportNonEmpty,
                           FALSE, &screen, NULL);
    assert(pDamage != NULL);
    DamageRegister(&pWin->drawable, pDamage);
    assert(pDamage->pNext == NULL);

    reentrant_damage = pDamage;
    screen.SetWindowPixmap(pWin, pPixB);
    reentrant_damage = NULL;

    /* Without the pListHead guard, damageInsertDamage creates a self-cycle. */
    assert(pDamage->pNext == NULL);

    teardown_test_env(&screen, pWin, pPixA, pPixB, pDamage);
}

const testfunc_t *
damage_pixmap_test(void)
{
    static const testfunc_t tests[] = {
        test_swap_and_same_pixmap,
        test_reentrant_set_window_pixmap_no_cycle,
        NULL,
    };

    return tests;
}
