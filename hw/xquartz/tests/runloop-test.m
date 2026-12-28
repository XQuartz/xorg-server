/* SPDX-License-Identifier: MIT
 *
 * Unit tests for XQuartzInitRunLoop, XQuartzPerformOnX11Thread,
 * XQuartzPumpRunLoop, and XQuartzPerformOnMainThread.
 */

#undef NDEBUG

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include "applewmExt.h"
#include "darwin.h"
#include "darwinEvents.h"
#include "exevents.h"
#include "extension.h"
#include "input.h"
#include "os.h"
#include "quartz.h"
#include "quartzKeyboard.h"
#include "quartzRandR.h"

/* Minimal DDX stubs so darwinEvents.c links cleanly without AppKit/Xplugin. */
int darwinEventWriteFD = -1;
int darwinEventReadFD = -1;
Bool XQuartzUsingCDP = FALSE;
static QuartzModeProcsRec gFakeQuartzProcs;
QuartzModeProcsPtr quartzProcs = &gFakeQuartzProcs;
DeviceIntPtr darwinPointer = NULL;
DeviceIntPtr darwinKeyboard = NULL;
int darwinMainScreenX = 0;
int darwinMainScreenY = 0;
int darwinFakeButtons = 0;
int darwinFakeMouse2Mask = 0;
int darwinFakeMouse3Mask = 0;

void AppleWMSendEvent(int type, unsigned int mask, int which, int arg)
    { (void)type; (void)mask; (void)which; (void)arg; }
void DarwinKeyboardReloadRepeat(void) {}
int DarwinModifierNXKeyToNXKeycode(int key, int side) { (void)key; (void)side; return 0; }
int DarwinModifierNXMaskToNXKey(int mask) { (void)mask; return 0; }
Bool QuartzModeEventHandler(int screenNum, struct _XQuartzEvent *e, DeviceIntPtr dev);
Bool QuartzModeEventHandler(int screenNum, struct _XQuartzEvent *e, DeviceIntPtr dev)
    { (void)screenNum; (void)e; (void)dev; return FALSE; }
Bool QuartzRandRUpdateFakeModes(BOOL force_update) { (void)force_update; return TRUE; }
void QuartzSetRootClip(int mode) { (void)mode; }
void QuartzUpdateScreens(void) {}
void xq_asl_log(int level, const char *subsystem, const char *file,
                const char *function, int line, const char *fmt, ...)
    { (void)level; (void)subsystem; (void)file; (void)function; (void)line; (void)fmt; }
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

static int gExecuted = 0;

static void *
run_bg_thread(void *ctx)
{
    dispatch_semaphore_t done = (__bridge dispatch_semaphore_t)ctx;
    XQuartzPerformOnX11Thread(^{
        gExecuted++;
    });
    dispatch_semaphore_signal(done);
    return NULL;
}

int
main(void)
{
    @autoreleasepool {
        int fds[2];
        assert(pipe(fds) == 0);
        darwinEventReadFD = fds[0];
        darwinEventWriteFD = fds[1];
        fcntl(darwinEventReadFD, F_SETFL, O_NONBLOCK);

        XQuartzInitRunLoop();

        /* NULL blocks are safe no-ops */
        XQuartzPerformOnX11Thread(NULL);
        XQuartzPerformOnMainThread(NULL);

        /* Same-thread execution is synchronous */
        gExecuted = 0;
        XQuartzPerformOnX11Thread(^{ gExecuted += 1; });
        assert(gExecuted == 1);

        XQuartzPerformOnMainThread(^{ gExecuted += 10; });
        assert(gExecuted == 11);

        /* Cross-thread X11 dispatch queues until XQuartzPumpRunLoop drains it */
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        pthread_t tid;
        assert(pthread_create(&tid, NULL, run_bg_thread, (__bridge void *)done) == 0);
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        pthread_join(tid, NULL);

        XQuartzPumpRunLoop();
        assert(gExecuted == 12);

        close(fds[0]);
        close(fds[1]);
    }
    return 0;
}
