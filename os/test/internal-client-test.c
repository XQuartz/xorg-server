/* SPDX-License-Identifier: MIT
 *
 * Unit tests for OsCreateInternalClient / OsDestroyInternalClient / OS_COMM_INTERNAL.
 */

#undef NDEBUG

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dix.h"
#include "dixstruct.h"
#include "exevents.h"
#include "extension.h"
#include "input.h"
#include "opaque.h"
#include "os.h"
#include "osdep.h"
#include "resource.h"
#include "xfixesint.h"

/* Minimal DDX stubs so libxserver links cleanly. */
void ProcessInputEvents(void) {}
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

extern void Dispatch(void);

struct Capture {
    int calls;
    ClientPtr lastClient;
    unsigned char buf[128];
    int len;
};

static void
capture_write(ClientPtr client, int count, const void *buf, void *userdata)
{
    struct Capture *cap = userdata;
    cap->calls++;
    cap->lastClient = client;
    assert(count >= 0 && (size_t)count <= sizeof(cap->buf));
    memcpy(cap->buf, buf, (size_t)count);
    cap->len = count;
}

int
main(void)
{
    dixResetPrivates();
    assert(XFixesClientDisconnectInit() == TRUE);
    InitAtoms();
    /* Reset serverClient pointer if dix didn't allocate slot 0 yet. */
    ClientRec fakeServer = { 0 };
    if (!serverClient)
        serverClient = &fakeServer;
    InitClient(serverClient, 0, NULL);
    clients[0] = serverClient;
    currentMaxClients = 1;
    assert(InitClientResources(serverClient) == TRUE);

    /* Let dix/dispatch.c initialize nextFreeClientID = 1, nClients = 0, and client_ready. */
    dispatchException = DE_TERMINATE;
    Dispatch();
    dispatchException = 0;

    assert(OsIsInternalClient(NULL) == FALSE);
    assert(OsIsInternalClient(serverClient) == FALSE);

    struct Capture wmCap = { 0 };
    struct Capture pbCap = { 0 };

    ClientPtr wm = OsCreateInternalClient(capture_write, &wmCap);
    ClientPtr pb = OsCreateInternalClient(capture_write, &pbCap);
    assert(wm != NULL && pb != NULL);
    assert(wm != serverClient && pb != serverClient && wm != pb);
    assert(wm->clientAsMask != 0 && pb->clientAsMask != 0);
    assert(wm->clientAsMask != pb->clientAsMask);
    assert(wm->clientState == ClientStateRunning);
    assert(pb->clientState == ClientStateRunning);
    assert(OsIsInternalClient(wm) == TRUE);
    assert(OsIsInternalClient(pb) == TRUE);
    assert(ClientIsLocal(wm) == TRUE);
    assert(ClientIsLocal(pb) == TRUE);
    assert(DetermineClientPid(wm) == getpid());
    assert(DetermineClientPid(pb) == getpid());

    /* Independent synchronous delivery per client, zero output/input buffering. */
    const unsigned char msg1[4] = { 0x14, 0x00, 0x01, 0x00 };
    const unsigned char msg2[4] = { 0x1d, 0x00, 0x02, 0x00 };
    assert(WriteToClient(wm, sizeof(msg1), msg1) == (int)sizeof(msg1));
    assert(wmCap.calls == 1 && wmCap.lastClient == wm);
    assert(wmCap.len == (int)sizeof(msg1) && memcmp(wmCap.buf, msg1, sizeof(msg1)) == 0);
    assert(pbCap.calls == 0);
    assert(((OsCommPtr)wm->osPrivate)->output == NULL);
    assert(((OsCommPtr)wm->osPrivate)->input == NULL);

    assert(WriteToClient(pb, sizeof(msg2), msg2) == (int)sizeof(msg2));
    assert(pbCap.calls == 1 && pbCap.lastClient == pb);
    assert(pbCap.len == (int)sizeof(msg2) && memcmp(pbCap.buf, msg2, sizeof(msg2)) == 0);
    assert(wmCap.calls == 1);

    /* NULL callback drops cleanly without crashing. */
    ClientPtr sinkless = OsCreateInternalClient(NULL, NULL);
    assert(sinkless != NULL);
    assert(WriteToClient(sinkless, sizeof(msg1), msg1) == (int)sizeof(msg1));

    /* Safe no-op destroys. */
    OsDestroyInternalClient(NULL);
    OsDestroyInternalClient(serverClient);

    /* Teardown through REAL dix CloseDownClient() without crashing or underflowing nClients. */
    int wmIndex = wm->index;
    int pbIndex = pb->index;
    int sinklessIndex = sinkless->index;
    OsDestroyInternalClient(wm);
    assert(clients[wmIndex] == NullClient);
    assert((dispatchException & DE_RESET) == 0);

    OsDestroyInternalClient(pb);
    assert(clients[pbIndex] == NullClient);
    OsDestroyInternalClient(sinkless);
    assert(clients[sinklessIndex] == NullClient);
    assert((dispatchException & DE_RESET) == 0);

    return 0;
}
