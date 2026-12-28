/* SPDX-License-Identifier: MIT
 *
 * Unit tests for hw/xquartz/cdp screen registration and RootcompScreenInit.
 */

/* Test relies on assert() */
#undef NDEBUG

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdarg.h>
#include <string.h>

#include "cdp.h"
#include "darwin.h"
#include "extinit.h"
#include "privates.h"
#include "quartz.h"
#include "scrnintstr.h"
#include "windowstr.h"

extern QuartzModeProcsRec cdpTestRegisteredProcs;
extern int cdpTestRegisterCalls;

static void
fake_block_handler(ScreenPtr pScreen, void *timeout)
{
    (void)pScreen;
    (void)timeout;
}

static Bool
fake_realize_window(WindowPtr pWin)
{
    (void)pWin;
    return TRUE;
}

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

    noCompositeExtension = FALSE;
    noDamageExtension = FALSE;

    pScreen->myNum = 0;
    pScreen->BlockHandler = fake_block_handler;
    pScreen->RealizeWindow = fake_realize_window;
    pScreen->CloseScreen = fake_close_screen;
}

static void
test_bundle_init_fails_without_required_extensions(void)
{
    cdpTestRegisterCalls = 0;
    noCompositeExtension = TRUE;
    noDamageExtension = FALSE;
    assert(CDPModeBundleInit() == FALSE);
    assert(cdpTestRegisterCalls == 0);

    noCompositeExtension = FALSE;
    noDamageExtension = TRUE;
    assert(CDPModeBundleInit() == FALSE);
    assert(cdpTestRegisterCalls == 0);
}

static void
test_bundle_init_registers_required_procs(void)
{
    cdpTestRegisterCalls = 0;
    memset(&cdpTestRegisteredProcs, 0, sizeof(cdpTestRegisteredProcs));
    noCompositeExtension = FALSE;
    noDamageExtension = FALSE;

    assert(CDPModeBundleInit() == TRUE);
    assert(cdpTestRegisterCalls == 1);
    assert(cdpTestRegisteredProcs.DisplayInit != NULL);
    assert(cdpTestRegisteredProcs.AddScreen != NULL);
    assert(cdpTestRegisteredProcs.SetupScreen != NULL);
    assert(cdpTestRegisteredProcs.InitCursor != NULL);
    assert(cdpTestRegisteredProcs.SuspendScreen != NULL);
    assert(cdpTestRegisteredProcs.ResumeScreen != NULL);
    assert(cdpTestRegisteredProcs.AddPseudoramiXScreens != NULL);
    assert(cdpTestRegisteredProcs.UpdateScreen != NULL);
}

static void
test_setup_screen_requires_composite_and_damage(void)
{
    ScreenRec screen;

    init_test_screen(&screen);
    noCompositeExtension = TRUE;
    assert(cdpModeProcs.SetupScreen != NULL);
    assert(cdpModeProcs.SetupScreen(0, &screen) == FALSE);
    assert(screen.BlockHandler == fake_block_handler);

    init_test_screen(&screen);
    noDamageExtension = TRUE;
    assert(cdpModeProcs.SetupScreen(0, &screen) == FALSE);
    assert(screen.BlockHandler == fake_block_handler);
}

static void
test_setup_screen_initializes_rootcomp(void)
{
    ScreenRec screen;

    init_test_screen(&screen);
    noCompositeExtension = FALSE;

    assert(cdpModeProcs.SetupScreen != NULL);
    assert(cdpModeProcs.SetupScreen(0, &screen) == TRUE);
    assert(screen.BlockHandler != fake_block_handler);
    assert(screen.RealizeWindow != fake_realize_window);
    assert(screen.CloseScreen != fake_close_screen);

    assert(screen.CloseScreen(&screen) == TRUE);
    assert(screen.BlockHandler == fake_block_handler);
    assert(screen.RealizeWindow == fake_realize_window);
    assert(screen.CloseScreen == fake_close_screen);
}

static void
test_should_manage_window_direct_root_children(void)
{
    WindowRec root = { 0 };
    WindowRec child = { .parent = &root };
    WindowRec grandchild = { .parent = &child };

    assert(cdpShouldManageWindow(NULL) == FALSE);
    assert(cdpShouldManageWindow(&root) == FALSE);
    assert(cdpShouldManageWindow(&child) == TRUE);
    assert(cdpShouldManageWindow(&grandchild) == FALSE);
}

int
main(void)
{
    test_bundle_init_fails_without_required_extensions();
    test_bundle_init_registers_required_procs();
    test_setup_screen_requires_composite_and_damage();
    test_setup_screen_initializes_rootcomp();
    test_should_manage_window_direct_root_children();
    return 0;
}
