/* SPDX-License-Identifier: MIT
 *
 * Minimal DDX globals and stubs shared by hw/xquartz/cdp unit tests.
 */

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <pthread.h>
#include <stdarg.h>

#include "applewmExt.h"
#include "darwin.h"
#include "darwinEvents.h"
#include "exevents.h"
#include "extension.h"
#include "input.h"
#include "os.h"
#include "quartz.h"
#include "quartzRandR.h"

void ListStaticExtensions(void);

QuartzModeProcsRec cdpTestRegisteredProcs;
int cdpTestRegisterCalls = 0;

AppleWMProcsRec cdpTestAppleWMProcs;
int cdpTestAppleWMInitCalls = 0;

void
AppleWMExtensionInit(AppleWMProcsPtr procsPtr)
{
    cdpTestAppleWMInitCalls++;
    if (procsPtr)
        cdpTestAppleWMProcs = *procsPtr;
}

Bool XQuartzIsRootless = FALSE;
Bool XQuartzRootlessDefault = TRUE;
Bool XQuartzInternalWMEnabled = TRUE;
Bool XQuartzFullscreenVisible = FALSE;
Bool XQuartzUsingCDP = TRUE;
Bool XQuartzHiDPIEnabled = TRUE;
int XQuartzMaxBackingScale = 1;
int XQuartzBackingScale = 1;
DevPrivateKeyRec darwinScreenKeyRec;
int darwinScreensFound = 0;
int darwinDesiredDepth = 24;
int darwinMainScreenX = 0;
int darwinMainScreenY = 0;

Bool
QuartzRegisterModeProcs(const QuartzModeProcsRec *procs)
{
    cdpTestRegisterCalls++;
    if (!procs ||
        !procs->DisplayInit ||
        !procs->AddScreen ||
        !procs->SetupScreen ||
        !procs->InitCursor ||
        !procs->SuspendScreen ||
        !procs->ResumeScreen ||
        !procs->AddPseudoramiXScreens ||
        !procs->UpdateScreen)
        return FALSE;

    cdpTestRegisteredProcs = *procs;
    return TRUE;
}

void
xq_asl_log(int level, const char *subsystem, const char *file,
           const char *function, int line, const char *fmt, ...)
{
    (void)level;
    (void)subsystem;
    (void)file;
    (void)function;
    (void)line;
    (void)fmt;
}

void ProcessInputEvents(void) {}
void DeleteInputDeviceRequest(DeviceIntPtr dev) { (void)dev; }
void DDXRingBell(int volume, int pitch, int duration) { (void)volume; (void)pitch; (void)duration; }
int SetDeviceMode(ClientPtr client, DeviceIntPtr dev, int mode) { (void)client; (void)dev; (void)mode; return BadMatch; }
int SetDeviceValuators(ClientPtr client, DeviceIntPtr dev, int *valuators, int first, int num) { (void)client; (void)dev; (void)valuators; (void)first; (void)num; return BadMatch; }
int ChangeDeviceControl(ClientPtr client, DeviceIntPtr dev, xDeviceCtl *control) { (void)client; (void)dev; (void)control; return BadMatch; }
void OsVendorFatalError(const char *f, va_list args) { (void)f; (void)args; }
void OsVendorInit(void) {}
int ddxProcessArgument(int argc, char *argv[], int i) { (void)argc; (void)argv; (void)i; return 0; }
void ddxUseMsg(void) {}
void ddxGiveUp(enum ExitCode error) { (void)error; }
void ddxInputThreadInit(void) {}
Bool EnableDisableExtension(const char *name, Bool enable) { (void)name; (void)enable; return TRUE; }
void EnableDisableExtensionError(const char *name, Bool enable) { (void)name; (void)enable; }
void CloseInput(void) {}
void InitExtensions(int argc, char *argv[]) { (void)argc; (void)argv; }
void InitInput(int argc, char *argv[]) { (void)argc; (void)argv; }
void InitOutput(ScreenInfo *pScreenInfo, int argc, char *argv[]) { (void)pScreenInfo; (void)argc; (void)argv; }
void QuartzUpdateScreens(void) {}
QuartzDisplayInfo *
QuartzEnumerateDisplays(ScreenPtr pScreen, int *outCount,
                        int *outX, int *outY, int *outWidth, int *outHeight)
{
    (void)pScreen;
    *outCount = 0;
    *outX = 0;
    *outY = 0;
    *outWidth = 800;
    *outHeight = 600;
    return NULL;
}

void
QuartzAddPseudoramiXScreens(int *x, int *y, int *width, int *height,
                            ScreenPtr pScreen)
{
    (void)pScreen;
    *x = 0;
    *y = 0;
    *width = 800;
    *height = 600;
}

void
XQuartzPerformOnX11Thread(dispatch_block_t block)
{
    if (block)
        block();
}

void
XQuartzPerformOnMainThread(dispatch_block_t block)
{
    if (!block)
        return;

    if (pthread_main_np()) {
        block();
        return;
    }

    dispatch_async(dispatch_get_main_queue(), block);
}

void ListStaticExtensions(void) {}
