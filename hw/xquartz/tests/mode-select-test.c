/* SPDX-License-Identifier: MIT
 *
 * Unit tests for QuartzSelectModeBundle() backend selection and fallback.
 */

#undef NDEBUG

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdarg.h>

#include "applewmExt.h"
#include "darwin.h"
#include "darwinEvents.h"
#include "exevents.h"
#include "extension.h"
#include "input.h"
#include "os.h"
#include "pseudoramiX.h"
#include "quartz.h"
#include "quartzRandR.h"
#include "X11Application.h"

static Bool gFakeCdpResult = FALSE;
static Bool gFakeXprResult = FALSE;
static int gCdpInitCalls = 0;
static int gXprInitCalls = 0;

Bool CDPModeBundleInit(void);
Bool
CDPModeBundleInit(void)
{
    gCdpInitCalls++;
    return gFakeCdpResult;
}

Bool
QuartzModeBundleInit(void)
{
    gXprInitCalls++;
    return gFakeXprResult;
}

/* Minimal stubs so quartz.c links without AppKit/Xplugin/GLX/PseudoramiX. */
int darwinMainScreenX = 0;
int darwinMainScreenY = 0;
Bool noPseudoramiXExtension = FALSE;

void X11ApplicationSetCanQuit(int can_quit) { (void)can_quit; }
void X11ApplicationServerReady(void) {}
void X11ApplicationShowHideMenubar(int state) { (void)state; }
void ProcessInputEvents(void) {}
void xq_asl_log(int level, const char *subsystem, const char *file,
                const char *function, int line, const char *fmt, ...)
    { (void)level; (void)subsystem; (void)file; (void)function; (void)line; (void)fmt; }
void XQuartzPumpRunLoop(void) {}
Bool QuartzRandRInit(ScreenPtr pScreen) { (void)pScreen; return TRUE; }
Bool QuartzRandR12Init(ScreenPtr pScreen) { (void)pScreen; return TRUE; }
Bool QuartzRandR12Update(ScreenPtr pScreen) { (void)pScreen; return TRUE; }
void PseudoramiXResetScreens(void) {}
void PseudoramiXAddScreen(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void DarwinAdjustScreenOrigins(ScreenInfo *s) { (void)s; }
void AppleWMSetScreenOrigin(WindowPtr pWin) { (void)pWin; }
void NSBeep(void);
void NSBeep(void) {}
void DeleteInputDeviceRequest(DeviceIntPtr dev) { (void)dev; }
int SetDeviceMode(ClientPtr client, DeviceIntPtr dev, int mode);
int SetDeviceMode(ClientPtr client, DeviceIntPtr dev, int mode) { (void)client; (void)dev; (void)mode; return BadMatch; }
int SetDeviceValuators(ClientPtr client, DeviceIntPtr dev, int *valuators, int first, int num);
int SetDeviceValuators(ClientPtr client, DeviceIntPtr dev, int *valuators, int first, int num)
    { (void)client; (void)dev; (void)valuators; (void)first; (void)num; return BadMatch; }
int ChangeDeviceControl(ClientPtr client, DeviceIntPtr dev, xDeviceCtl *control);
int ChangeDeviceControl(ClientPtr client, DeviceIntPtr dev, xDeviceCtl *control)
    { (void)client; (void)dev; (void)control; return BadMatch; }
void OsVendorFatalError(const char *f, va_list args) { (void)f; (void)args; }
void OsVendorInit(void) {}
int ddxProcessArgument(int argc, char *argv[], int i) { (void)argc; (void)argv; (void)i; return 0; }
void ddxUseMsg(void) {}
void ddxGiveUp(enum ExitCode error) { (void)error; }
void ddxInputThreadInit(void) {}
Bool EnableDisableExtension(const char *name, Bool enable) { (void)name; (void)enable; return TRUE; }
void EnableDisableExtensionError(const char *name, Bool enable) { (void)name; (void)enable; }
void ListStaticExtensions(void);
void ListStaticExtensions(void) {}

static void
reset_counts(Bool cdpResult, Bool xprResult)
{
    gFakeCdpResult = cdpResult;
    gFakeXprResult = xprResult;
    gCdpInitCalls = 0;
    gXprInitCalls = 0;
    XQuartzUsingCDP = FALSE;
}

int
main(void)
{
#if defined(HAVE_XQUARTZ_CDP) && defined(HAVE_XQUARTZ_XPR)
    /* preferCDP = TRUE, cdp succeeds */
    reset_counts(TRUE, TRUE);
    assert(QuartzSelectModeBundle(TRUE) == TRUE);
    assert(gCdpInitCalls == 1 && gXprInitCalls == 0);
    assert(XQuartzUsingCDP == TRUE);

    /* preferCDP = TRUE, cdp fails -> falls back to xpr */
    reset_counts(FALSE, TRUE);
    assert(QuartzSelectModeBundle(TRUE) == TRUE);
    assert(gCdpInitCalls == 1 && gXprInitCalls == 1);
    assert(XQuartzUsingCDP == FALSE);

    /* preferCDP = TRUE, both fail */
    reset_counts(FALSE, FALSE);
    assert(QuartzSelectModeBundle(TRUE) == FALSE);
    assert(gCdpInitCalls == 1 && gXprInitCalls == 1);
    assert(XQuartzUsingCDP == FALSE);

    /* preferCDP = FALSE -> goes straight to xpr */
    reset_counts(TRUE, TRUE);
    assert(QuartzSelectModeBundle(FALSE) == TRUE);
    assert(gCdpInitCalls == 0 && gXprInitCalls == 1);
    assert(XQuartzUsingCDP == FALSE);

    /* preferCDP = FALSE, xpr fails */
    reset_counts(TRUE, FALSE);
    assert(QuartzSelectModeBundle(FALSE) == FALSE);
    assert(gCdpInitCalls == 0 && gXprInitCalls == 1);
    assert(XQuartzUsingCDP == FALSE);
#elif defined(HAVE_XQUARTZ_CDP)
    reset_counts(TRUE, FALSE);
    assert(QuartzSelectModeBundle(FALSE) == TRUE);
    assert(gCdpInitCalls == 1 && XQuartzUsingCDP == TRUE);

    reset_counts(FALSE, FALSE);
    assert(QuartzSelectModeBundle(TRUE) == FALSE);
    assert(gCdpInitCalls == 1 && XQuartzUsingCDP == FALSE);
#elif defined(HAVE_XQUARTZ_XPR)
    reset_counts(FALSE, TRUE);
    assert(QuartzSelectModeBundle(TRUE) == TRUE);
    assert(gXprInitCalls == 1 && XQuartzUsingCDP == FALSE);

    reset_counts(FALSE, FALSE);
    assert(QuartzSelectModeBundle(FALSE) == FALSE);
    assert(gXprInitCalls == 1 && XQuartzUsingCDP == FALSE);
#else
    assert(QuartzSelectModeBundle(TRUE) == FALSE);
    assert(XQuartzUsingCDP == FALSE);
#endif
    return 0;
}
