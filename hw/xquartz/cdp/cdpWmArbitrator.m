/*
 * Copyright (c) 2026 XQuartz Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE ABOVE LISTED COPYRIGHT HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include "cdp.h"
#include "dix.h"
#include "dixevents.h"
#include "dixstruct.h"
#include "inputstr.h"
#include "opaque.h"
#include "os.h"
#include "resource.h"
#include "scrnintstr.h"
#include "selection.h"
#include "windowstr.h"

#include <X11/X.h>
#include <X11/Xproto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    CloseScreenProcPtr CloseScreen;
} cdpWmScreenRec, *cdpWmScreenPtr;

static DevPrivateKeyRec cdpWmScreenKey;

static int (*gSavedProcChangeWindowAttributes)(ClientPtr client) = NULL;
static Bool gCdpWmProcHooked = FALSE;

static Bool gCdpWmEnabled = TRUE;
static Bool gCdpWmActive = FALSE;
static Bool gCdpWmTransitionInProgress = FALSE;
static Bool gCdpWmReengageQueued = FALSE;
static Bool gCdpWmStartQueued = FALSE;
static unsigned long gCdpWmCallbacksGen = 0;

static ClientPtr gCdpWmClient = NULL;
static WindowPtr gCdpWmSentinelWins[MAXSCREENS];

static Atom
cdpWmScreenSelectionAtom(int screenIndex)
{
    char name[32];
    int len = snprintf(name, sizeof(name), "WM_S%d", screenIndex);
    if (len <= 0)
        return None;
    return MakeAtom(name, (size_t)len, TRUE);
}

Bool
cdpWmIsActive(void)
{
    return gCdpWmActive;
}

Bool
cdpWmIsEnabled(void)
{
    return gCdpWmEnabled;
}

ClientPtr
cdpWmGetClient(void)
{
    return gCdpWmClient;
}

WindowPtr
cdpWmGetSentinelWindow(int screenIndex)
{
    if (screenIndex < 0 || screenIndex >= MAXSCREENS)
        return NULL;
    return gCdpWmSentinelWins[screenIndex];
}

static Bool
cdpWmAnyRootHasExternalRedirect(void)
{
    for (int i = 0; i < screenInfo.numScreens; i++) {
        ScreenPtr pScreen = screenInfo.screens[i];
        if (!pScreen || !pScreen->root)
            continue;
        WindowPtr pRoot = pScreen->root;
        OtherClientsPtr other;
        for (other = wOtherClients(pRoot); other; other = other->next) {
            if (gCdpWmClient && rClient(other) == gCdpWmClient)
                continue;
            if (other->mask & SubstructureRedirectMask)
                return TRUE;
        }
    }
    return FALSE;
}

static WindowPtr
cdpWmEnsureSentinelWindow(ScreenPtr pScreen)
{
    if (!pScreen || !pScreen->root || !gCdpWmClient)
        return NULL;

    int idx = pScreen->myNum;
    if (idx < 0 || idx >= MAXSCREENS)
        return NULL;

    if (gCdpWmSentinelWins[idx])
        return gCdpWmSentinelWins[idx];

    XID wid = FakeClientID(gCdpWmClient->index);
    int error = Success;
    WindowPtr pWin = CreateWindow(wid, pScreen->root, -1, -1, 1, 1, 0,
                                  InputOnly, 0, NULL, 0, gCdpWmClient,
                                  None, &error);
    if (!pWin || error != Success)
        return NULL;

    if (!AddResource(wid, RT_WINDOW, (void *)pWin))
        return NULL;

    gCdpWmSentinelWins[idx] = pWin;
    return pWin;
}

static void
cdpWmBroadcastManager(ScreenPtr pScreen, Atom wmAtom, Window sentinelId)
{
    Atom managerAtom = MakeAtom("MANAGER", 7, TRUE);
    if (!ValidAtom(managerAtom) || !pScreen || !pScreen->root)
        return;

    xEvent ev = { 0 };
    ev.u.u.type = ClientMessage;
    ev.u.u.detail = 32;
    ev.u.clientMessage.window = pScreen->root->drawable.id;
    ev.u.clientMessage.u.l.type = managerAtom;
    ev.u.clientMessage.u.l.longs0 = (INT32)currentTime.milliseconds;
    ev.u.clientMessage.u.l.longs1 = (INT32)wmAtom;
    ev.u.clientMessage.u.l.longs2 = (INT32)sentinelId;
    for (OtherClientsPtr other = wOtherClients(pScreen->root); other; other = other->next) {
        ClientPtr target = rClient(other);
        if ((other->mask & StructureNotifyMask) && target && target != gCdpWmClient)
            WriteEventsToClient(target, 1, &ev);
    }
}

Bool
cdpWmYieldNow(void)
{
    if (gCdpWmTransitionInProgress || !gCdpWmActive)
        return FALSE;

    gCdpWmTransitionInProgress = TRUE;
    gCdpWmActive = FALSE;

    /* Reset native decorations before the incoming WM executes requests so
     * reparenting WMs never get double titlebars. */
    cdpAppleWMSetNativeDecorations(FALSE);

    for (int i = 0; i < screenInfo.numScreens; i++) {
        ScreenPtr pScreen = screenInfo.screens[i];
        if (!pScreen || !pScreen->root)
            continue;

        if (gCdpWmClient) {
            cdpWmClearScreenProperties(pScreen, gCdpWmClient);

            Atom wmAtom = cdpWmScreenSelectionAtom(i);
            Selection *pSel = NULL;
            if (ValidAtom(wmAtom) &&
                dixLookupSelection(&pSel, wmAtom, gCdpWmClient, DixReadAccess) == Success &&
                pSel && pSel->pWin && pSel->pWin == gCdpWmSentinelWins[i]) {
                dixSetSelectionOwner(gCdpWmClient, wmAtom, None, currentTime);
            }

            EventSelectForWindow(pScreen->root, gCdpWmClient, 0);
        }
    }

    gCdpWmTransitionInProgress = FALSE;
    return TRUE;
}

Bool
cdpWmTryReengage(void)
{
    if (gCdpWmTransitionInProgress || gCdpWmActive || !gCdpWmEnabled)
        return FALSE;
    if (!gCdpWmClient || dispatchException != 0)
        return FALSE;
    if (cdpWmAnyRootHasExternalRedirect())
        return FALSE;

    gCdpWmTransitionInProgress = TRUE;

    for (int i = 0; i < screenInfo.numScreens; i++) {
        ScreenPtr pScreen = screenInfo.screens[i];
        if (!pScreen || !pScreen->root)
            continue;

        WindowPtr pSentinel = cdpWmEnsureSentinelWindow(pScreen);
        if (!pSentinel) {
            gCdpWmTransitionInProgress = FALSE;
            return FALSE;
        }

        int rc = EventSelectForWindow(pScreen->root, gCdpWmClient,
                                      SubstructureRedirectMask |
                                      SubstructureNotifyMask |
                                      PropertyChangeMask);
        if (rc != Success) {
            gCdpWmTransitionInProgress = FALSE;
            return FALSE;
        }

        Atom wmAtom = cdpWmScreenSelectionAtom(i);
        if (ValidAtom(wmAtom)) {
            dixSetSelectionOwner(gCdpWmClient, wmAtom,
                                 pSentinel->drawable.id, currentTime);
            cdpWmBroadcastManager(pScreen, wmAtom, pSentinel->drawable.id);
        }

        cdpWmAdoptScreen(pScreen, pSentinel, gCdpWmClient);
    }

    gCdpWmActive = TRUE;
    cdpAppleWMSetNativeDecorations(XQuartzIsRootless);
    gCdpWmTransitionInProgress = FALSE;
    return TRUE;
}

void
cdpWmSetEnabled(Bool enabled)
{
    Bool next = enabled ? TRUE : FALSE;
    if (gCdpWmEnabled == next)
        return;

    gCdpWmEnabled = next;
    if (!gCdpWmEnabled)
        cdpWmYieldNow();
    else
        cdpWmTryReengage();
}

static Bool
cdpWmDeferredReengageWorkProc(ClientPtr client, void *closure)
{
    (void)client;
    (void)closure;

    gCdpWmReengageQueued = FALSE;
    cdpWmTryReengage();
    return TRUE;
}

static Bool
cdpWmRequestUsesSubstructureRedirect(ClientPtr client, WindowPtr *outWin,
                                       Bool *outHasEventMask, Mask *outEventMask)
{
    REQUEST(xChangeWindowAttributesReq);
    if (!client->requestBuffer)
        return FALSE;

    size_t reqBytes = (size_t)stuff->length * 4u;
    if (reqBytes < sizeof(xChangeWindowAttributesReq))
        return FALSE;

    WindowPtr pWin = NULL;
    if (dixLookupWindow(&pWin, stuff->window, client, DixSetAttrAccess) != Success || !pWin)
        return FALSE;

    if (outWin)
        *outWin = pWin;

    if (!(stuff->valueMask & CWEventMask)) {
        if (outHasEventMask)
            *outHasEventMask = FALSE;
        return TRUE;
    }

    int idx = __builtin_popcount((unsigned int)(stuff->valueMask & (CWEventMask - 1)));
    size_t needed = sizeof(xChangeWindowAttributesReq) + ((size_t)idx + 1u) * sizeof(CARD32);
    if (reqBytes < needed)
        return FALSE;

    const CARD32 *vlist = (const CARD32 *)(stuff + 1);
    if (outHasEventMask)
        *outHasEventMask = TRUE;
    if (outEventMask)
        *outEventMask = (Mask)vlist[idx];
    return TRUE;
}

static int
cdpWmProcChangeWindowAttributes(ClientPtr client)
{
    WindowPtr pWin = NULL;
    Bool hasEventMask = FALSE;
    Mask eventMask = 0;
    Bool inspected = FALSE;

    if (gCdpWmClient && client != gCdpWmClient &&
        cdpWmRequestUsesSubstructureRedirect(client, &pWin, &hasEventMask, &eventMask)) {
        inspected = TRUE;
        if (pWin && pWin->parent == NULL && hasEventMask &&
            (eventMask & SubstructureRedirectMask) && gCdpWmActive) {
            /* Yield before DIX validates SubstructureRedirectMask so the first external WM succeeds. */
            cdpWmYieldNow();
        }
    }

    int rc = gSavedProcChangeWindowAttributes(client);

    if (rc == Success && inspected && !gCdpWmActive &&
        pWin && pWin->parent == NULL && hasEventMask &&
        !(eventMask & SubstructureRedirectMask)) {
        cdpWmTryReengage();
    }

    return rc;
}

static void
cdpWmSelectionCallback(CallbackListPtr *pcbl, void *closure, void *calldata)
{
    (void)pcbl;
    (void)closure;

    SelectionInfoRec *info = calldata;
    if (!info || !info->selection || info->kind != SelectionSetOwner)
        return;
    if (!gCdpWmActive || !gCdpWmClient || info->client == gCdpWmClient)
        return;

    for (int i = 0; i < screenInfo.numScreens; i++) {
        Atom wmAtom = cdpWmScreenSelectionAtom(i);
        if (ValidAtom(wmAtom) && info->selection->selection == wmAtom) {
            cdpWmYieldNow();
            return;
        }
    }
}

static void
cdpWmClientStateCallback(CallbackListPtr *pcbl, void *closure, void *calldata)
{
    (void)pcbl;
    (void)closure;

    NewClientInfoRec *info = calldata;
    if (!info || !info->client)
        return;
    if (info->client == gCdpWmClient) {
        if (info->client->clientState == ClientStateGone) {
            /* Clear dangling pointer before Dispatch()/KillAllClients() frees it. */
            gCdpWmClient = NULL;
            gCdpWmActive = FALSE;
            memset(gCdpWmSentinelWins, 0, sizeof(gCdpWmSentinelWins));
        }
        return;
    }
    if (dispatchException != 0 || gCdpWmActive || !gCdpWmEnabled)
        return;

    ClientState state = info->client->clientState;
    if ((state == ClientStateGone || state == ClientStateRetained) &&
        !gCdpWmReengageQueued) {
        /* Defer until after FreeClientResources/HandleSaveSet removes the dying WM's mask. */
        if (QueueWorkProc(cdpWmDeferredReengageWorkProc, serverClient, NULL))
            gCdpWmReengageQueued = TRUE;
    }
}

static void
cdpWmRegisterGenerationCallbacks(void)
{
    if (!gCdpWmProcHooked) {
        gSavedProcChangeWindowAttributes = ProcVector[X_ChangeWindowAttributes];
        ProcVector[X_ChangeWindowAttributes] = cdpWmProcChangeWindowAttributes;
        gCdpWmProcHooked = TRUE;
    }

    /* dix wipes all callbacks via DeleteCallbackManager() on every serverGeneration reset. */
    if (gCdpWmCallbacksGen != serverGeneration) {
        AddCallback(&ClientStateCallback, cdpWmClientStateCallback, NULL);
        AddCallback(&SelectionCallback, cdpWmSelectionCallback, NULL);
        gCdpWmCallbacksGen = serverGeneration;
    }
}

Bool
cdpWmArbitratorStartNow(void)
{
    cdpWmRegisterGenerationCallbacks();

    if (!gCdpWmClient) {
        gCdpWmClient = OsCreateInternalClient(cdpWmDeliverEvent, NULL);
        if (!gCdpWmClient)
            return FALSE;
    }

    if (!gCdpWmEnabled)
        return TRUE;

    return cdpWmTryReengage();
}

static Bool
cdpWmStartWorkProc(ClientPtr client, void *closure)
{
    (void)client;
    (void)closure;

    gCdpWmStartQueued = FALSE;
    if (dispatchException == 0)
        cdpWmArbitratorStartNow();
    return TRUE;
}

static void
cdpWmRootWindowFinalizeCallback(CallbackListPtr *pcbl, void *closure, void *calldata)
{
    (void)pcbl;
    (void)closure;
    (void)calldata;

    cdpWmRegisterGenerationCallbacks();

    /* OsCreateInternalClient must wait until Dispatch() sets nextFreeClientID = 1. */
    if (!gCdpWmStartQueued) {
        if (QueueWorkProc(cdpWmStartWorkProc, serverClient, NULL))
            gCdpWmStartQueued = TRUE;
    }
}

void
cdpWmArbitratorTeardown(void)
{
    gCdpWmActive = FALSE;
    gCdpWmTransitionInProgress = FALSE;
    gCdpWmReengageQueued = FALSE;
    gCdpWmStartQueued = FALSE;

    memset(gCdpWmSentinelWins, 0, sizeof(gCdpWmSentinelWins));

    if (gCdpWmClient) {
        ClientPtr client = gCdpWmClient;
        gCdpWmClient = NULL;
        if (OsIsInternalClient(client))
            OsDestroyInternalClient(client);
    }

    cdpAppleWMSetNativeDecorations(FALSE);
}

static Bool
cdpWmCloseScreen(ScreenPtr pScreen)
{
    cdpWmScreenPtr pWm = dixLookupPrivate(&pScreen->devPrivates, &cdpWmScreenKey);
    CloseScreenProcPtr origClose = pWm ? pWm->CloseScreen : NULL;

    cdpWmArbitratorTeardown();

    if (pWm) {
        pScreen->CloseScreen = origClose;
        dixSetPrivate(&pScreen->devPrivates, &cdpWmScreenKey, NULL);
        free(pWm);
    }

    return origClose ? origClose(pScreen) : TRUE;
}

Bool
cdpWmArbitratorScreenInit(ScreenPtr pScreen)
{
    if (!pScreen)
        return FALSE;

    if (!dixRegisterPrivateKey(&cdpWmScreenKey, PRIVATE_SCREEN, 0))
        return FALSE;

    cdpWmScreenPtr pWm = calloc(1, sizeof(*pWm));
    if (!pWm)
        return FALSE;

    pWm->CloseScreen = pScreen->CloseScreen;
    dixSetPrivate(&pScreen->devPrivates, &cdpWmScreenKey, pWm);
    pScreen->CloseScreen = cdpWmCloseScreen;

    AddCallback(&RootWindowFinalizeCallback, cdpWmRootWindowFinalizeCallback, NULL);
    return TRUE;
}
