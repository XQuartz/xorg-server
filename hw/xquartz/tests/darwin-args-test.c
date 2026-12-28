/* SPDX-License-Identifier: MIT
 *
 * Unit tests for XQuartz ddxProcessArgument() flag filtering.
 */

#undef NDEBUG

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdarg.h>
#include <string.h>

#include "darwin.h"
#include "darwinEvents.h"
#include "exevents.h"
#include "extension.h"
#include "input.h"
#include "os.h"
#include "quartz.h"
#include "quartzKeyboard.h"

/* Minimal stubs so darwin.c links without AppKit/Xplugin/GLX. */
char *bundle_id_prefix = NULL;
Bool XQuartzRootlessDefault = TRUE;
Bool XQuartzIsRootless = TRUE;
Bool XQuartzInternalWMEnabled = TRUE;
int darwin_all_modifier_flags = 0;

void QuartzInitOutput(int argc, char **argv) { (void)argc; (void)argv; }
void QuartzInitInput(int argc, char **argv) { (void)argc; (void)argv; }
Bool QuartzAddScreen(int index, ScreenPtr pScreen) { (void)index; (void)pScreen; return TRUE; }
Bool QuartzSetupScreen(int index, ScreenPtr pScreen) { (void)index; (void)pScreen; return TRUE; }
void QuartzGiveUp(void) {}
void DarwinKeyboardInit(DeviceIntPtr pDev) { (void)pDev; }
void DarwinKeyboardReloadHandler(void) {}
int DarwinModifierNXKeyToNXKeycode(int key, int side) { (void)key; (void)side; return 0; }
int DarwinModifierNXMaskToNXKey(int mask) { (void)mask; return 0; }
Bool DarwinEQInit(void) { return TRUE; }
void DarwinEQFini(void) {}
void DarwinInputReleaseButtonsAndKeys(DeviceIntPtr pDev) { (void)pDev; }
void ProcessInputEvents(void) {}
void xorgGlxCreateVendor(void);
void xorgGlxCreateVendor(void) {}
Bool EnableDisableExtension(const char *name, Bool enable) { (void)name; (void)enable; return TRUE; }
void EnableDisableExtensionError(const char *name, Bool enable) { (void)name; (void)enable; }
int DarwinModifierStringToNXMask(const char *str, int separatelr)
    { (void)str; (void)separatelr; return 0; }
void DeleteInputDeviceRequest(DeviceIntPtr dev) { (void)dev; }
void DDXRingBell(int volume, int pitch, int duration) { (void)volume; (void)pitch; (void)duration; }
int SetDeviceMode(ClientPtr client, DeviceIntPtr dev, int mode);
int SetDeviceMode(ClientPtr client, DeviceIntPtr dev, int mode) { (void)client; (void)dev; (void)mode; return BadMatch; }
int SetDeviceValuators(ClientPtr client, DeviceIntPtr dev, int *valuators, int first, int num);
int SetDeviceValuators(ClientPtr client, DeviceIntPtr dev, int *valuators, int first, int num)
    { (void)client; (void)dev; (void)valuators; (void)first; (void)num; return BadMatch; }
int ChangeDeviceControl(ClientPtr client, DeviceIntPtr dev, xDeviceCtl *control);
int ChangeDeviceControl(ClientPtr client, DeviceIntPtr dev, xDeviceCtl *control)
    { (void)client; (void)dev; (void)control; return BadMatch; }
void ListStaticExtensions(void);
void ListStaticExtensions(void) {}

int
main(void)
{
    char *randrUpper[] = { "X11", "-extension", "RANDR" };
    char *randrLower[] = { "X11", "-extension", "randr" };
    char *plusXinerama[] = { "X11", "+xinerama" };
    char *minusXinerama[] = { "X11", "-xinerama" };
    char *composite[] = { "X11", "-extension", "Composite" };
    char *damage[] = { "X11", "-extension", "DAMAGE" };

    /* Nonsensical options must be eaten (and logged). */
    assert(ddxProcessArgument(3, randrUpper, 1) == 2);
    assert(ddxProcessArgument(3, randrLower, 1) == 2);
    assert(ddxProcessArgument(2, plusXinerama, 1) == 1);
    assert(ddxProcessArgument(2, minusXinerama, 1) == 1);

    /* Composite/DAMAGE stay pass-through so cdp->xpr fallback continues to work. */
    assert(ddxProcessArgument(3, composite, 1) == 0);
    assert(ddxProcessArgument(3, damage, 1) == 0);

    char *noInternalWm[] = { "X11", "-no-internal-wm" };
    XQuartzInternalWMEnabled = TRUE;
    assert(ddxProcessArgument(2, noInternalWm, 1) == 1);
    assert(XQuartzInternalWMEnabled == FALSE);

    return 0;
}
