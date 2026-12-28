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
#include "propertyst.h"
#include "quartzProperty.h"
#include "scrnintstr.h"
#include "windowstr.h"

#include <X11/X.h>
#include <X11/Xatom.h>
#include <X11/Xproto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Atom
cdpWmAtom(const char *name)
{
    return MakeAtom(name, strlen(name), TRUE);
}

static Atom
cdpWmFindAtom(const char *name)
{
    return MakeAtom(name, strlen(name), FALSE);
}

static void
cdpWmSetStringProp(ClientPtr client, WindowPtr pWin, Atom prop, Atom type, const char *str)
{
    if (!pWin || !ValidAtom(prop) || !ValidAtom(type) || !str)
        return;

    dixChangeWindowProperty(client, pWin, prop, type, 8, PropModeReplace,
                            (unsigned long)strlen(str), str, TRUE);
}

void
cdpWmSyncWindowTitle(WindowPtr pWin)
{
    if (!pWin)
        return;

    RootcompWindowPtr pRcWin = RootcompGetWindow(pWin);
    if (!pRcWin)
        return;

    Atom netWmName = cdpWmFindAtom("_NET_WM_NAME");
    Atom utf8String = cdpWmFindAtom("UTF8_STRING");
    PropertyPtr prop = NULL;
    if (ValidAtom(netWmName) && ValidAtom(utf8String))
        prop = QuartzReadProperty(pWin, netWmName, utf8String, 8);
    if (!prop)
        prop = QuartzReadProperty(pWin, XA_WM_NAME, XA_STRING, 8);

    if (!prop || !prop->data || prop->size == 0) {
        cdpFrameSetWindowTitle(pRcWin, "");
        return;
    }

    char *title = malloc((size_t)prop->size + 1u);
    if (!title)
        return;
    memcpy(title, prop->data, (size_t)prop->size);
    title[prop->size] = '\0';
    cdpFrameSetWindowTitle(pRcWin, title);
    free(title);
}

void
cdpWmSyncWindowTransient(WindowPtr pWin)
{
    if (!pWin)
        return;

    RootcompWindowPtr childRcw = RootcompGetWindow(pWin);
    if (!childRcw)
        return;

    CARD32 transientFor = None;
    RootcompWindowPtr parentRcw = NULL;
    if (QuartzReadCard32(pWin, XA_WM_TRANSIENT_FOR, XA_WINDOW, &transientFor) &&
        transientFor != None) {
        WindowPtr parentWin = NULL;
        ClientPtr wmClient = cdpWmGetClient();
        if (wmClient &&
            dixLookupWindow(&parentWin, transientFor, wmClient, DixReadAccess) == Success &&
            parentWin) {
            parentRcw = RootcompGetWindow(parentWin);
        }
    }

    cdpFrameAttachTransient(childRcw, parentRcw);
}

static void
cdpWmUpdateClientList(ScreenPtr pScreen, ClientPtr wmClient)
{
    if (!pScreen || !pScreen->root || !wmClient)
        return;

    Atom clientListAtom = cdpWmAtom("_NET_CLIENT_LIST");
    if (!ValidAtom(clientListAtom))
        return;

    CARD32 stackBuf[64];
    size_t cap = sizeof(stackBuf) / sizeof(stackBuf[0]);
    size_t count = 0;
    CARD32 *ids = stackBuf;

    for (WindowPtr pWin = pScreen->root->firstChild; pWin; pWin = pWin->nextSib) {
        if (!pWin->mapped || pWin->overrideRedirect || pWin->drawable.class == InputOnly)
            continue;
        if (count == cap) {
            size_t newCap = cap * 2u;
            CARD32 *grown = (ids == stackBuf) ? malloc(newCap * sizeof(CARD32))
                                              : realloc(ids, newCap * sizeof(CARD32));
            if (!grown)
                break;
            if (ids == stackBuf)
                memcpy(grown, stackBuf, count * sizeof(CARD32));
            ids = grown;
            cap = newCap;
        }
        ids[count++] = (CARD32)pWin->drawable.id;
    }

    dixChangeWindowProperty(wmClient, pScreen->root, clientListAtom, XA_WINDOW,
                            32, PropModeReplace, count, ids, TRUE);
    if (ids != stackBuf)
        free(ids);
}

static void
cdpWmSeedXftDpi(ScreenPtr pScreen, ClientPtr wmClient)
{
    CGFloat s = cdpGetBackingScale();
    int scale = (int)s;
    if (!pScreen || !pScreen->root || !wmClient || scale <= 1)
        return;

    PropertyPtr existing = QuartzReadProperty(pScreen->root, XA_RESOURCE_MANAGER,
                                              XA_STRING, 8);
    if (existing && existing->data && existing->size > 0) {
        char *cur = malloc((size_t)existing->size + 1u);
        if (!cur)
            return;
        memcpy(cur, existing->data, (size_t)existing->size);
        cur[existing->size] = '\0';
        Bool hasXftDpi = (strstr(cur, "Xft.dpi:") != NULL);
        free(cur);
        if (hasXftDpi)
            return;

        char entry[32];
        int elen = snprintf(entry, sizeof(entry), "\nXft.dpi:\t%d\n", 96 * scale);
        if (elen > 0) {
            dixChangeWindowProperty(wmClient, pScreen->root, XA_RESOURCE_MANAGER,
                                    XA_STRING, 8, PropModeAppend,
                                    (unsigned long)elen, entry, TRUE);
        }
        return;
    }

    char entry[32];
    int elen = snprintf(entry, sizeof(entry), "Xft.dpi:\t%d\n", 96 * scale);
    if (elen > 0) {
        dixChangeWindowProperty(wmClient, pScreen->root, XA_RESOURCE_MANAGER,
                                XA_STRING, 8, PropModeReplace,
                                (unsigned long)elen, entry, TRUE);
    }
}

void
cdpWmAdoptScreen(ScreenPtr pScreen, WindowPtr pSentinel, ClientPtr wmClient)
{
    if (!pScreen || !pScreen->root || !pSentinel || !wmClient)
        return;

    cdpWmSeedXftDpi(pScreen, wmClient);

    Atom supportingAtom = cdpWmAtom("_NET_SUPPORTING_WM_CHECK");
    Atom netWmNameAtom = cdpWmAtom("_NET_WM_NAME");
    Atom utf8Atom = cdpWmAtom("UTF8_STRING");
    Atom netSupportedAtom = cdpWmAtom("_NET_SUPPORTED");

    CARD32 sentinelId = (CARD32)pSentinel->drawable.id;
    dixChangeWindowProperty(wmClient, pSentinel, supportingAtom, XA_WINDOW,
                            32, PropModeReplace, 1, &sentinelId, TRUE);
    cdpWmSetStringProp(wmClient, pSentinel, netWmNameAtom, utf8Atom, "XQuartz-cdpWM");
    dixChangeWindowProperty(wmClient, pScreen->root, supportingAtom, XA_WINDOW,
                            32, PropModeReplace, 1, &sentinelId, TRUE);

    Atom supported[] = {
        supportingAtom,
        netWmNameAtom,
        cdpWmAtom("_NET_CLIENT_LIST"),
        cdpWmAtom("_NET_ACTIVE_WINDOW"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE_DIALOG"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE_UTILITY"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE_DOCK"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE_SPLASH"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE_MENU"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE_TOOLTIP"),
        cdpWmAtom("_NET_WM_WINDOW_TYPE_POPUP_MENU"),
        cdpWmAtom("_NET_WM_STATE"),
        cdpWmAtom("_NET_WM_STATE_ABOVE"),
    };
    dixChangeWindowProperty(wmClient, pScreen->root, netSupportedAtom, XA_ATOM,
                            32, PropModeReplace,
                            sizeof(supported) / sizeof(supported[0]),
                            supported, TRUE);

    for (WindowPtr pWin = pScreen->root->firstChild; pWin; pWin = pWin->nextSib) {
        if (pWin == pSentinel || pWin->drawable.class == InputOnly || pWin->overrideRedirect)
            continue;
        if (!pWin->mapped)
            continue;

        EventSelectForWindow(pWin, wmClient, PropertyChangeMask);
        cdpWmSyncWindowTitle(pWin);
        cdpWmSyncWindowTransient(pWin);
    }

    cdpWmUpdateClientList(pScreen, wmClient);
}

void
cdpWmClearScreenProperties(ScreenPtr pScreen, ClientPtr wmClient)
{
    if (!pScreen || !pScreen->root || !wmClient)
        return;

    Atom supportingAtom = cdpWmFindAtom("_NET_SUPPORTING_WM_CHECK");
    Atom netSupportedAtom = cdpWmFindAtom("_NET_SUPPORTED");
    Atom clientListAtom = cdpWmFindAtom("_NET_CLIENT_LIST");
    if (ValidAtom(supportingAtom))
        DeleteProperty(wmClient, pScreen->root, supportingAtom);
    if (ValidAtom(netSupportedAtom))
        DeleteProperty(wmClient, pScreen->root, netSupportedAtom);
    if (ValidAtom(clientListAtom))
        DeleteProperty(wmClient, pScreen->root, clientListAtom);
}

static void
cdpWmHandleMapRequest(ClientPtr client, const xEvent *ev)
{
    WindowPtr pWin = NULL;
    if (dixLookupWindow(&pWin, ev->u.mapRequest.window, client, DixSetAttrAccess) != Success || !pWin)
        return;

    MapWindow(pWin, client);
    if (!pWin->overrideRedirect && pWin->drawable.class != InputOnly) {
        EventSelectForWindow(pWin, client, PropertyChangeMask);
        cdpWmSyncWindowTitle(pWin);
        cdpWmSyncWindowTransient(pWin);
    }
    if (pWin->drawable.pScreen)
        cdpWmUpdateClientList(pWin->drawable.pScreen, client);
}

static void
cdpWmHandleConfigureRequest(ClientPtr client, const xEvent *ev)
{
    WindowPtr pWin = NULL;
    if (dixLookupWindow(&pWin, ev->u.configureRequest.window, client, DixSetAttrAccess) != Success || !pWin)
        return;

    CARD16 valueMask = ev->u.configureRequest.valueMask;
    XID vlist[7];
    int i = 0;

    if (valueMask & CWX)
        vlist[i++] = (XID)(INT32)ev->u.configureRequest.x;
    if (valueMask & CWY)
        vlist[i++] = (XID)(INT32)ev->u.configureRequest.y;
    if (valueMask & CWWidth)
        vlist[i++] = (XID)ev->u.configureRequest.width;
    if (valueMask & CWHeight)
        vlist[i++] = (XID)ev->u.configureRequest.height;
    if (valueMask & CWBorderWidth)
        vlist[i++] = (XID)ev->u.configureRequest.borderWidth;
    if (valueMask & CWSibling)
        vlist[i++] = (XID)ev->u.configureRequest.sibling;
    if (valueMask & CWStackMode)
        vlist[i++] = (XID)ev->u.u.detail;

    if (i > 0)
        ConfigureWindow(pWin, (Mask)valueMask, vlist, client);
}

static void
cdpWmHandlePropertyNotify(ClientPtr client, const xEvent *ev)
{
    WindowPtr pWin = NULL;
    if (dixLookupWindow(&pWin, ev->u.property.window, client, DixReadAccess) != Success || !pWin)
        return;
    if (!pWin->parent || pWin->drawable.class == InputOnly || pWin->overrideRedirect)
        return;

    Atom atom = ev->u.property.atom;
    Atom netWmName = cdpWmFindAtom("_NET_WM_NAME");
    if (atom == XA_WM_NAME || (ValidAtom(netWmName) && atom == netWmName)) {
        cdpWmSyncWindowTitle(pWin);
        return;
    }

    if (atom == XA_WM_TRANSIENT_FOR) {
        cdpWmSyncWindowTransient(pWin);
        RootcompWindowPtr pRcWin = RootcompGetWindow(pWin);
        if (pRcWin)
            cdpFrameSetWindowStyleMask(pRcWin, cdpResolveWindowStyle(pWin, cdpAppleWMGetNativeDecorations()));
        return;
    }

    Atom motifAtom = cdpWmFindAtom("_MOTIF_WM_HINTS");
    Atom typeAtom = cdpWmFindAtom("_NET_WM_WINDOW_TYPE");
    if ((ValidAtom(motifAtom) && atom == motifAtom) ||
        (ValidAtom(typeAtom) && atom == typeAtom)) {
        RootcompWindowPtr pRcWin = RootcompGetWindow(pWin);
        if (pRcWin)
            cdpFrameSetWindowStyleMask(pRcWin, cdpResolveWindowStyle(pWin, cdpAppleWMGetNativeDecorations()));
    }
}

static void
cdpWmHandleClientMessage(ClientPtr client, const xEvent *ev)
{
    if (ev->u.u.detail != 32)
        return;

    WindowPtr pWin = NULL;
    if (dixLookupWindow(&pWin, ev->u.clientMessage.window, client, DixSetAttrAccess) != Success || !pWin)
        return;

    Atom type = ev->u.clientMessage.u.l.type;
    Atom activeAtom = cdpWmFindAtom("_NET_ACTIVE_WINDOW");
    if (ValidAtom(activeAtom) && type == activeAtom) {
        XID mode = Above;
        ConfigureWindow(pWin, CWStackMode, &mode, client);
        return;
    }

    Atom wmStateAtom = cdpWmFindAtom("_NET_WM_STATE");
    Atom aboveAtom = cdpWmFindAtom("_NET_WM_STATE_ABOVE");
    if (ValidAtom(wmStateAtom) && type == wmStateAtom && ValidAtom(aboveAtom)) {
        INT32 action = ev->u.clientMessage.u.l.longs0;
        Atom prop1 = (Atom)ev->u.clientMessage.u.l.longs1;
        Atom prop2 = (Atom)ev->u.clientMessage.u.l.longs2;
        if (prop1 == aboveAtom || prop2 == aboveAtom) {
            RootcompWindowPtr pRcWin = RootcompGetWindow(pWin);
            if (pRcWin) {
                /* action: 0 = remove, 1 = add, 2 = toggle (shortcut: toggle sets floating) */
                long level = (action == 0) ? (long)NSNormalWindowLevel : (long)NSFloatingWindowLevel;
                cdpFrameSetWindowLevel(pRcWin, level);
            }
        }
    }
}

void
cdpWmDeliverEvent(ClientPtr client, int count, const void *buf, void *userdata)
{
    (void)userdata;
    if (!client || !buf || count < (int)sizeof(xEvent))
        return;

    const xEvent *events = (const xEvent *)buf;
    int n = count / (int)sizeof(xEvent);
    for (int i = 0; i < n; i++) {
        const xEvent *ev = &events[i];
        int type = ev->u.u.type & 0x7f;
        switch (type) {
        case MapRequest:
            cdpWmHandleMapRequest(client, ev);
            break;
        case ConfigureRequest:
            cdpWmHandleConfigureRequest(client, ev);
            break;
        case PropertyNotify:
            cdpWmHandlePropertyNotify(client, ev);
            break;
        case ClientMessage:
            cdpWmHandleClientMessage(client, ev);
            break;
        case SelectionClear:
            cdpWmYieldNow();
            break;
        default:
            break;
        }
    }
}
