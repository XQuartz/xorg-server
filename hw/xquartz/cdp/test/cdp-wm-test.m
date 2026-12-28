/* SPDX-License-Identifier: MIT
 *
 * Unit tests for hw/xquartz/cdp internal threadless WM (cdpWM.m + cdpWmArbitrator.m).
 */

/* Test relies on assert() */
#undef NDEBUG

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "cdp.h"
#include "dix.h"
#include "dixevents.h"
#include "dixstruct.h"
#include "fb.h"
#include "inputstr.h"
#include "mi.h"
#include "opaque.h"
#include "os.h"
#include "property.h"
#include "quartzProperty.h"
#include "regionstr.h"
#include "resource.h"
#include "scrnintstr.h"
#include "selection.h"
#include "windowstr.h"
#include "xfixesint.h"
#include "xkbsrv.h"
#include <X11/X.h>
#include <X11/Xatom.h>
#include <X11/Xproto.h>

extern void Dispatch(void);

static ScreenRec gTestScreen;
static WindowRec gRootWin;
static WindowRec gClientWin;
static RootcompWindowRec gClientRcWin;

static void
fake_write(ClientPtr client, int count, const void *buf, void *userdata)
{
    (void)client;
    (void)count;
    (void)buf;
    (void)userdata;
}

static Bool
stub_create_window(WindowPtr pWin)
{
    (void)pWin;
    return TRUE;
}

static Bool
stub_realize_window(WindowPtr pWin)
{
    (void)pWin;
    return TRUE;
}

static Bool
stub_unrealize_window(WindowPtr pWin)
{
    (void)pWin;
    return TRUE;
}

static Bool
stub_destroy_window(WindowPtr pWin)
{
    (void)pWin;
    return TRUE;
}

static Bool
stub_change_window_attributes(WindowPtr pWin, unsigned long mask)
{
    (void)pWin;
    (void)mask;
    return TRUE;
}

static Bool
stub_position_window(WindowPtr pWin, int x, int y)
{
    (void)pWin;
    (void)x;
    (void)y;
    return TRUE;
}

static void
stub_resize_window(WindowPtr pWin, int x, int y, unsigned int w, unsigned int h, WindowPtr pSib)
{
    (void)pWin;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)pSib;
}

static void
stub_clip_notify(WindowPtr pWin, int dx, int dy)
{
    (void)pWin;
    (void)dx;
    (void)dy;
}

static int
fake_ChangeWindowAttributes(ClientPtr client, WindowPtr pWin, Mask mask, XID *vlist)
{
    xChangeWindowAttributesReq *req = calloc(1, sizeof(*req) + sizeof(CARD32));
    assert(req != NULL);
    req->reqType = X_ChangeWindowAttributes;
    req->length = (sizeof(*req) + sizeof(CARD32)) / 4;
    req->window = pWin->drawable.id;
    req->valueMask = mask;
    CARD32 *vals = (CARD32 *)(req + 1);
    vals[0] = (CARD32)vlist[0];

    void *oldBuf = client->requestBuffer;
    size_t oldLen = client->req_len;
    client->requestBuffer = req;
    client->req_len = req->length;
    int rc = ProcVector[X_ChangeWindowAttributes](client);
    client->requestBuffer = oldBuf;
    client->req_len = oldLen;
    free(req);
    return rc;
}

static void
setup_test_server(void)
{
    dixResetPrivates();
    assert(XFixesClientDisconnectInit() == TRUE);
    InitAtoms();
    InitCallbackManager();

    static ClientRec fakeServer;
    memset(&fakeServer, 0, sizeof(fakeServer));
    serverClient = &fakeServer;
    InitClient(serverClient, 0, NULL);
    clients[0] = serverClient;
    currentMaxClients = 1;
    assert(InitClientResources(serverClient) == TRUE);

    dispatchException = DE_TERMINATE;
    Dispatch();
    dispatchException = 0;

    XQuartzIsRootless = TRUE;
    serverGeneration = 1;

    static DeviceIntRec fakeKbd;
    static FocusClassRec fakeFocus;
    static DeviceIntRec fakePtr;
    static SpriteInfoRec fakePtrSprite;
    static ValuatorClassRec fakeValuator;
    static KeyClassRec fakeKey;
    static XkbSrvInfoRec fakeXkbInfo;
    static XkbDescRec fakeXkbDesc;
    memset(&fakeKbd, 0, sizeof(fakeKbd));
    memset(&fakeFocus, 0, sizeof(fakeFocus));
    memset(&fakePtr, 0, sizeof(fakePtr));
    memset(&fakePtrSprite, 0, sizeof(fakePtrSprite));
    memset(&fakeValuator, 0, sizeof(fakeValuator));
    memset(&fakeKey, 0, sizeof(fakeKey));
    memset(&fakeXkbInfo, 0, sizeof(fakeXkbInfo));
    memset(&fakeXkbDesc, 0, sizeof(fakeXkbDesc));
    fakeXkbDesc.min_key_code = 8;
    fakeXkbDesc.max_key_code = 255;
    fakeXkbInfo.desc = &fakeXkbDesc;
    fakeKey.xkbInfo = &fakeXkbInfo;
    fakeFocus.win = PointerRootWin;
    fakeKbd.type = MASTER_KEYBOARD;
    fakeKbd.key = &fakeKey;
    fakeKbd.focus = &fakeFocus;
    fakePtr.type = MASTER_POINTER;
    fakePtr.valuator = &fakeValuator;
    fakePtrSprite.paired = &fakeKbd;
    fakePtrSprite.spriteOwner = TRUE;
    fakePtr.spriteInfo = &fakePtrSprite;
    fakePtr.next = &fakeKbd;
    inputInfo.devices = &fakePtr;
    inputInfo.keyboard = &fakeKbd;
    inputInfo.pointer = &fakePtr;

    memset(&gTestScreen, 0, sizeof(gTestScreen));
    gTestScreen.myNum = 0;
    gTestScreen.width = 1024;
    gTestScreen.height = 768;
    gTestScreen.CreateWindow = stub_create_window;
    gTestScreen.RealizeWindow = stub_realize_window;
    gTestScreen.UnrealizeWindow = stub_unrealize_window;
    gTestScreen.DestroyWindow = stub_destroy_window;
    gTestScreen.ChangeWindowAttributes = stub_change_window_attributes;
    gTestScreen.PositionWindow = stub_position_window;
    gTestScreen.ResizeWindow = stub_resize_window;
    gTestScreen.ClipNotify = stub_clip_notify;
    gTestScreen.root = &gRootWin;

    screenInfo.numScreens = 1;
    screenInfo.screens[0] = &gTestScreen;

    memset(&gRootWin, 0, sizeof(gRootWin));
    gRootWin.drawable.type = DRAWABLE_WINDOW;
    gRootWin.drawable.class = InputOutput;
    gRootWin.drawable.pScreen = &gTestScreen;
    gRootWin.drawable.id = 0x100;
    gRootWin.drawable.width = 1024;
    gRootWin.drawable.height = 768;
    gRootWin.parent = NULL;
    gRootWin.mapped = 1;
    gRootWin.realized = 1;
    gRootWin.borderIsPixel = TRUE;
    gRootWin.optional = calloc(1, sizeof(WindowOptRec));
    assert(gRootWin.optional != NULL);
    gRootWin.devPrivates = NULL;
    assert(AddResource(gRootWin.drawable.id, RT_WINDOW, &gRootWin) == TRUE);

    memset(&gClientWin, 0, sizeof(gClientWin));
    gClientWin.drawable.type = DRAWABLE_WINDOW;
    gClientWin.drawable.class = InputOutput;
    gClientWin.drawable.pScreen = &gTestScreen;
    gClientWin.drawable.id = 0x200;
    gClientWin.drawable.x = 50;
    gClientWin.drawable.y = 60;
    gClientWin.drawable.width = 300;
    gClientWin.drawable.height = 200;
    gClientWin.parent = &gRootWin;
    gClientWin.mapped = 0;
    gClientWin.overrideRedirect = 0;
    gClientWin.borderIsPixel = TRUE;
    gClientWin.optional = calloc(1, sizeof(WindowOptRec));
    assert(gClientWin.optional != NULL);
    gRootWin.firstChild = &gClientWin;
    gRootWin.lastChild = &gClientWin;
    assert(AddResource(gClientWin.drawable.id, RT_WINDOW, &gClientWin) == TRUE);

    memset(&gClientRcWin, 0, sizeof(gClientRcWin));
    gClientRcWin.pWin = &gClientWin;

    assert(cdpWmArbitratorScreenInit(&gTestScreen) == TRUE);
    cdpWmSetEnabled(TRUE);
}

int
main(void)
{
    @autoreleasepool {
        setup_test_server();

        /* 1. Start active, verify sentinel, SubstructureRedirectMask, WM_S0, EWMH root prop, and Xft.dpi. */
        XQuartzBackingScale = 2;
        assert(cdpWmArbitratorStartNow() == TRUE);
        assert(cdpWmIsActive() == TRUE);
        assert(cdpAppleWMGetNativeDecorations() == TRUE);

        PropertyPtr rmProp = QuartzReadProperty(&gRootWin, XA_RESOURCE_MANAGER, XA_STRING, 8);
        assert(rmProp != NULL && rmProp->data != NULL && rmProp->size > 0);
        assert(strncmp((const char *)rmProp->data, "Xft.dpi:\t192\n", (size_t)rmProp->size) == 0);
        XQuartzBackingScale = 1;

        ClientPtr wmClient = cdpWmGetClient();
        assert(wmClient != NULL && OsIsInternalClient(wmClient) == TRUE);

        WindowPtr sentinel = cdpWmGetSentinelWindow(0);
        assert(sentinel != NULL);
        assert(sentinel->drawable.class == InputOnly);
        assert(sentinel->mapped == 0 && sentinel->realized == 0);
        assert(wClient(sentinel) == wmClient);

        Atom wmS0 = MakeAtom("WM_S0", 5, FALSE);
        assert(ValidAtom(wmS0));
        Selection *sel = NULL;
        assert(dixLookupSelection(&sel, wmS0, serverClient, DixReadAccess) == Success);
        assert(sel != NULL && sel->pWin == sentinel && sel->client == wmClient);

        Atom supportingAtom = MakeAtom("_NET_SUPPORTING_WM_CHECK", 24, FALSE);
        CARD32 supportingId = 0;
        assert(QuartzReadCard32(&gRootWin, supportingAtom, XA_WINDOW, &supportingId) == TRUE);
        assert(supportingId == sentinel->drawable.id);

        /* 2. External WM claiming SubstructureRedirectMask triggers synchronous yield (no BadAccess). */
        ClientPtr extWm1 = OsCreateInternalClient(fake_write, NULL);
        ClientPtr extWm2 = OsCreateInternalClient(fake_write, NULL);
        assert(extWm1 != NULL && extWm2 != NULL);

        XID redirectMask = SubstructureRedirectMask;
        assert(fake_ChangeWindowAttributes(extWm1, &gRootWin, CWEventMask, &redirectMask) == Success);
        assert(cdpWmIsActive() == FALSE);
        assert(cdpAppleWMGetNativeDecorations() == FALSE);
        assert(QuartzReadCard32(&gRootWin, supportingAtom, XA_WINDOW, &supportingId) == FALSE);

        /* 3. Second external WM gets standard X11 BadAccess while extWm1 holds redirect. */
        assert(fake_ChangeWindowAttributes(extWm2, &gRootWin, CWEventMask, &redirectMask) == BadAccess);
        assert(cdpWmIsActive() == FALSE);

        /* 4. External WM disconnect defers re-arm via QueueWorkProc until after FreeClientResources. */
        OsDestroyInternalClient(extWm1);
        assert(cdpWmIsActive() == FALSE);
        ProcessWorkQueue();
        assert(cdpWmIsActive() == TRUE);
        assert(cdpAppleWMGetNativeDecorations() == TRUE);
        assert(dixLookupSelection(&sel, wmS0, serverClient, DixReadAccess) == Success);
        assert(sel->pWin == sentinel);

        /* 5. --replace via SetSelectionOwner(WM_S0) yields cleanly and clears native decorations. */
        dixSetSelectionOwner(extWm2, wmS0, gClientWin.drawable.id, currentTime);
        assert(cdpWmIsActive() == FALSE);
        assert(cdpAppleWMGetNativeDecorations() == FALSE);

        /* 6. Disconnecting extWm2 re-arms again; explicit disable yields and blocks re-arm. */
        OsDestroyInternalClient(extWm2);
        ProcessWorkQueue();
        assert(cdpWmIsActive() == TRUE);

        cdpWmSetEnabled(FALSE);
        assert(cdpWmIsActive() == FALSE);
        assert(cdpWmTryReengage() == FALSE);
        cdpWmSetEnabled(TRUE);
        assert(cdpWmIsActive() == TRUE);

        /* 7. Teardown resets cleanly for next serverGeneration. */
        cdpWmArbitratorTeardown();
        assert(cdpWmIsActive() == FALSE);
        assert(cdpWmGetClient() == NULL);
        assert(cdpWmGetSentinelWindow(0) == NULL);
        assert(cdpAppleWMGetNativeDecorations() == FALSE);

        /* 8. Regression: external KillAllClients()-style teardown before CloseScreen must not UAF. */
        assert(cdpWmArbitratorStartNow() == TRUE);
        ClientPtr doomedWm = cdpWmGetClient();
        assert(doomedWm != NULL);
        OsDestroyInternalClient(doomedWm);
        assert(cdpWmGetClient() == NULL);
        assert(cdpWmIsActive() == FALSE);
        cdpWmArbitratorTeardown();
        assert(cdpWmGetClient() == NULL);
        assert(cdpAppleWMGetNativeDecorations() == FALSE);
    }
    return 0;
}
