/**************************************************************************

   Copyright 1998-1999 Precision Insight, Inc., Cedar Park, Texas.
   Copyright 2000 VA Linux Systems, Inc.
   Copyright (c) 2002, 2009-2012 Apple Inc.
   All Rights Reserved.

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the
   "Software"), to deal in the Software without restriction, including
   without limitation the rights to use, copy, modify, merge, publish,
   distribute, sub license, and/or sell copies of the Software, and to
   permit persons to whom the Software is furnished to do so, subject to
   the following conditions:

   The above copyright notice and this permission notice (including the
   next paragraph) shall be included in all copies or substantial portions
   of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
   OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
   IN NO EVENT SHALL PRECISION INSIGHT AND/OR ITS SUPPLIERS BE LIABLE FOR
   ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
   TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
   SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

**************************************************************************/

/*
 * Authors:
 *   Kevin E. Martin <martin@valinux.com>
 *   Jens Owen <jens@valinux.com>
 *   Rickard E. (Rik) Faith <faith@valinux.com>
 *   Jeremy Huddleston <jeremyhu@apple.com>
 *
 */

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <limits.h>

#include <X11/X.h>
#include <X11/Xproto.h>
#include "misc.h"
#include "dixstruct.h"
#include "os.h"
#include "extnsionst.h"
#include "colormapst.h"
#include "cursorstr.h"
#include "scrnintstr.h"
#include "servermd.h"
#define _APPLEDRI_SERVER_
#include "appledristr.h"
#include "swaprep.h"
#include "dri.h"
#include "dristruct.h"
#include "xpr.h"
#include "appledrihost.h"
#include "x-hash.h"
#include "protocol-versions.h"

static int DRIErrorBase = 0;

static void
AppleDRIResetProc(ExtensionEntry* extEntry);
static int
ProcAppleDRICreatePixmap(ClientPtr client);
static CARD32
AppleDRIServerCapabilities(void);

static unsigned char DRIReqCode = 0;
static int DRIEventBase = 0;

/* A repeated select asks for a resend. A client that asks more often than this gets no new resend. */
#define AppleDRIShapeResendIntervalMs 500

static void
SNotifyEvent(xAppleDRINotifyEvent *from, xAppleDRINotifyEvent *to);

typedef struct _DRIEvent *DRIEventPtr;
typedef struct _DRIEvent {
    DRIEventPtr next;
    ClientPtr client;
    XID clientResource;
    unsigned int mask;
} DRIEventRec;

/* Per-client state. surfaces maps a surface id to the number of creates that the client did not destroy yet. */
typedef struct {
    x_hash_table *surfaces;
    Bool shape_events;          /* the client asked for shape events */
    Bool resend_valid;          /* resend_time holds the time of the last resend for this client */
    CARD32 resend_time;         /* in ms, from GetTimeInMillis */
} AppleDRIClientRec, *AppleDRIClientPtr;

static DevPrivateKeyRec AppleDRIClientPrivKeyRec;
#define AppleDRIClientPrivKey (&AppleDRIClientPrivKeyRec)
static Bool AppleDRIClientPrivReady = FALSE;

static AppleDRIClientPtr
AppleDRIClientPriv(ClientPtr client)
{
    if (!AppleDRIClientPrivReady)
        return NULL;
    return dixGetPrivateAddr(&client->devPrivates, AppleDRIClientPrivKey);
}

static void
AppleDRIClientAddSurface(ClientPtr client, xp_surface_id sid)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);
    unsigned int count;

    if (priv == NULL)
        return;

    if (priv->surfaces == NULL) {
        priv->surfaces = x_hash_table_new(NULL, NULL, NULL, NULL);
        if (priv->surfaces == NULL)
            return;
    }

    count = x_cvt_vptr_to_uint(x_hash_table_lookup(priv->surfaces, x_cvt_uint_to_vptr(sid), NULL));

    /* A saturated count never reaches 0, so the notifier stays until the surface or the client goes away. */
    if (count < UINT_MAX)
        count++;

    x_hash_table_insert(priv->surfaces, x_cvt_uint_to_vptr(sid), x_cvt_uint_to_vptr(count));
}

/*
 * Return FALSE if the client holds no create of the surface, so it cannot release a reference of another client.
 * Set *last when this releases the last create of the client.
 */
static Bool
AppleDRIClientRemoveSurface(ClientPtr client, xp_surface_id sid, Bool *last)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);
    unsigned int count;

    *last = FALSE;

    if (priv == NULL || priv->surfaces == NULL || sid == 0)
        return FALSE;

    /* The table never stores 0, so 0 means no entry. A saturated count stays. */
    count = x_cvt_vptr_to_uint(x_hash_table_lookup(priv->surfaces, x_cvt_uint_to_vptr(sid), NULL));
    if (count == 0)
        return FALSE;
    if (count == UINT_MAX)
        return TRUE;

    if (--count == 0) {
        x_hash_table_remove(priv->surfaces, x_cvt_uint_to_vptr(sid));
        *last = TRUE;
    }
    else {
        x_hash_table_insert(priv->surfaces, x_cvt_uint_to_vptr(sid), x_cvt_uint_to_vptr(count));
    }

    return TRUE;
}

static void
AppleDRIClientForgetSurface(ClientPtr client, xp_surface_id sid)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);

    if (priv != NULL && priv->surfaces != NULL)
        x_hash_table_remove(priv->surfaces, x_cvt_uint_to_vptr(sid));
}

/*ARGSUSED*/
static void
AppleDRIResetProc(ExtensionEntry* extEntry)
{
    DRIReset();
}

static int
ProcAppleDRIQueryVersion(register ClientPtr client)
{
    xAppleDRIQueryVersionReply rep;

    REQUEST_SIZE_MATCH(xAppleDRIQueryVersionReq);
    memset(&rep, 0, sizeof(rep));
    rep.type = X_Reply;
    rep.length = 0;
    rep.sequenceNumber = client->sequence;
    rep.majorVersion = SERVER_APPLEDRI_MAJOR_VERSION;
    rep.minorVersion = SERVER_APPLEDRI_MINOR_VERSION;
    rep.patchVersion = SERVER_APPLEDRI_PATCH_VERSION;
    rep.capabilities = AppleDRIServerCapabilities();
    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
        swaps(&rep.majorVersion);
        swaps(&rep.minorVersion);
        swapl(&rep.patchVersion);
        swapl(&rep.capabilities);
    }
    WriteToClient(client, sizeof(xAppleDRIQueryVersionReply), &rep);
    return Success;
}

/* surfaces */

static int
ProcAppleDRIQueryDirectRenderingCapable(register ClientPtr client)
{
    xAppleDRIQueryDirectRenderingCapableReply rep;
    Bool isCapable;

    REQUEST(xAppleDRIQueryDirectRenderingCapableReq);
    REQUEST_SIZE_MATCH(xAppleDRIQueryDirectRenderingCapableReq);
    rep.type = X_Reply;
    rep.length = 0;
    rep.sequenceNumber = client->sequence;

    if (stuff->screen >= screenInfo.numScreens) {
        return BadValue;
    }

    if (!DRIQueryDirectRenderingCapable(screenInfo.screens[stuff->screen],
                                        &isCapable)) {
        return BadValue;
    }
    rep.isCapable = isCapable;

    if (!client->local)
        rep.isCapable = 0;

    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
    }

    WriteToClient(client,
                  sizeof(xAppleDRIQueryDirectRenderingCapableReply),
                  &rep);
    return Success;
}

static int
ProcAppleDRIAuthConnection(register ClientPtr client)
{
    xAppleDRIAuthConnectionReply rep;

    REQUEST(xAppleDRIAuthConnectionReq);
    REQUEST_SIZE_MATCH(xAppleDRIAuthConnectionReq);

    rep.type = X_Reply;
    rep.length = 0;
    rep.sequenceNumber = client->sequence;
    rep.authenticated = 1;

    if (!DRIAuthConnection(screenInfo.screens[stuff->screen],
                           stuff->magic)) {
        ErrorF("Failed to authenticate %u\n", (unsigned int)stuff->magic);
        rep.authenticated = 0;
    }

    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
        swapl(&rep.authenticated); /* Yes, this is a CARD32 ... sigh */
    }

    WriteToClient(client, sizeof(xAppleDRIAuthConnectionReply), &rep);
    return Success;
}

static void
fill_notify_event(xAppleDRINotifyEvent *se, const DRISurfaceNotifyArg *arg)
{
    memset(se, 0, sizeof(*se));
    se->type = DRIEventBase + AppleDRISurfaceNotify;
    se->kind = arg->kind;
    se->arg = arg->id;
    if (arg->kind == AppleDRISurfaceNotifyChanged && arg->win_width > 0 && arg->win_width <= 0xffff &&
        arg->win_height > 0 && arg->win_height <= 0xffff) {
        se->width = arg->win_width;
        se->height = arg->win_height;
        se->display = arg->display;
        se->scale = arg->scale;
    }
    se->time = currentTime.milliseconds;
}

static Bool
shape_events_enabled(ClientPtr client)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);

    return priv != NULL && priv->shape_events;
}

/* Return the box count to send, or AppleDRISurfaceShapeUnknown when the client cannot get the region exactly. */
static int
surface_shape_count(const DRISurfaceNotifyArg *arg)
{
    const BoxRec *box = RegionRects(arg->shape);
    int count = RegionNumRects(arg->shape);
    int i;

    if (RegionNar(arg->shape) || count > AppleDRISurfaceShapeMaxBoxes)
        return AppleDRISurfaceShapeUnknown;

    if (arg->width <= 0 || arg->width > AppleDRISurfaceShapeMaxSize ||
        arg->height <= 0 || arg->height > AppleDRISurfaceShapeMaxSize)
        return AppleDRISurfaceShapeUnknown;

    for (i = 0; i < count; i++, box++) {
        int x1 = box->x1 - arg->origin_x, x2 = box->x2 - arg->origin_x;
        int y1 = box->y1 - arg->origin_y, y2 = box->y2 - arg->origin_y;

        if (x1 < 0 || x2 > arg->width || x1 > x2 || y1 < 0 || y2 > arg->height || y1 > y2)
            return AppleDRISurfaceShapeUnknown;
    }

    return count;
}

/*
 * SkyLight on macOS 26 and later does not apply the surface shape, so the client masks its surface layer. A reply
 * cannot be awaited in the event hook of the client, so the server pushes the region as a run of shape events and
 * ends the run with a Changed event. One write keeps the run together.
 */
static void
send_surface_shape(ClientPtr client, const DRISurfaceNotifyArg *arg)
{
    const BoxRec *boxes = RegionRects(arg->shape);
    int count = surface_shape_count(arg);
    int nshape = (count == 0 || count == AppleDRISurfaceShapeUnknown) ? 1 : (count + 1) / 2;
    xEvent *events;
    int i;

    events = calloc(nshape + 1, sizeof(xEvent));
    if (events == NULL) {
        xAppleDRINotifyEvent se;

        fill_notify_event(&se, arg);
        WriteEventsToClient(client, 1, (xEvent *)&se);

        /* The client got no region, so the next change must send a run again. */
        DRIInvalidateSurfaceShape(arg->id);
        return;
    }

    for (i = 0; i < nshape; i++) {
        xAppleDRISurfaceShapeEvent *se = (xAppleDRISurfaceShapeEvent *)&events[i];
        int first = 2 * i;

        se->type = DRIEventBase + AppleDRISurfaceNotify;
        se->kind = AppleDRISurfaceNotifyShape;
        se->count = count;
        se->arg = arg->id;
        if (arg->width > 0 && arg->width <= AppleDRISurfaceShapeMaxSize)
            se->width = arg->width;
        if (arg->height > 0 && arg->height <= AppleDRISurfaceShapeMaxSize)
            se->height = arg->height;

        if (count == AppleDRISurfaceShapeUnknown || count == 0)
            continue;

        se->first = first;
        se->x1_0 = boxes[first].x1 - arg->origin_x;
        se->y1_0 = boxes[first].y1 - arg->origin_y;
        se->x2_0 = boxes[first].x2 - arg->origin_x;
        se->y2_0 = boxes[first].y2 - arg->origin_y;
        if (first + 1 < count) {
            se->x1_1 = boxes[first + 1].x1 - arg->origin_x;
            se->y1_1 = boxes[first + 1].y1 - arg->origin_y;
            se->x2_1 = boxes[first + 1].x2 - arg->origin_x;
            se->y2_1 = boxes[first + 1].y2 - arg->origin_y;
        }
    }

    fill_notify_event((xAppleDRINotifyEvent *)&events[nshape], arg);
    WriteEventsToClient(client, nshape + 1, events);
    free(events);
}

static void
surface_notify(void *_arg,
               void *data)
{
    DRISurfaceNotifyArg *arg = _arg;
    int client_index = (int)x_cvt_vptr_to_uint(data);
    ClientPtr client;
    xAppleDRINotifyEvent se;

    if (client_index < 0 || client_index >= currentMaxClients)
        return;

    client = clients[client_index];
    if (client == NULL || client->clientGone)
        return;

    if (arg->kind == AppleDRISurfaceNotifyDestroyed)
        AppleDRIClientForgetSurface(client, arg->id);

    if (arg->kind == AppleDRISurfaceNotifyChanged && arg->shape != NULL && arg->shape_changed &&
        shape_events_enabled(client)) {
        send_surface_shape(client, arg);
        return;
    }

    fill_notify_event(&se, arg);
    WriteEventsToClient(client, 1, (xEvent *)&se);
}

static void
resend_surface_shape(DRISurfaceNotifyArg *arg, void *closure)
{
    if (arg->shape == NULL)
        return;

    send_surface_shape(closure, arg);

    /* The stored region can differ from the one this client got, so the next change sends a run again. */
    DRIInvalidateSurfaceShape(arg->id);
}

static int
ProcAppleDRISelectSurfaceShape(ClientPtr client)
{
    AppleDRIClientPtr priv;
    Bool was_enabled;

    REQUEST(xAppleDRISelectSurfaceShapeReq);
    REQUEST_SIZE_MATCH(xAppleDRISelectSurfaceShapeReq);

    if (stuff->enable != xFalse && stuff->enable != xTrue) {
        client->errorValue = stuff->enable;
        return BadValue;
    }

    priv = AppleDRIClientPriv(client);
    if (priv == NULL)
        return BadImplementation;

    if (priv->shape_events != stuff->enable)
        DRIAdjustShapeListeners(stuff->enable ? 1 : -1);
    was_enabled = priv->shape_events;
    priv->shape_events = stuff->enable;

    /* A client that lost a region asks again, and gets the current region of each of its surfaces. */
    if (priv->shape_events) {
        CARD32 now = GetTimeInMillis();

        if (!was_enabled || !priv->resend_valid || now - priv->resend_time >= AppleDRIShapeResendIntervalMs) {
            priv->resend_valid = TRUE;
            priv->resend_time = now;
            DRIForEachSurfaceNotifier(surface_notify, x_cvt_uint_to_vptr(client->index), resend_surface_shape,
                                      client);
        }
    }

    return Success;
}

/* The first configure of a surface ran before this client had a notifier, so send the region now. */
static void
send_initial_surface_shape(ClientPtr client, DrawablePtr pDrawable, xp_surface_id sid)
{
    DRISurfaceNotifyArg arg;

    if (pDrawable->type != DRAWABLE_WINDOW || !shape_events_enabled(client))
        return;

    arg.id = sid;
    arg.kind = AppleDRISurfaceNotifyChanged;
    DRISurfaceShape(pDrawable, &arg);
    send_surface_shape(client, &arg);

    /* The stored region can differ from the one this client got, so the next change sends a run again. */
    DRIInvalidateSurfaceShape(sid);
}

/* A client without shape events reads the window size from the Changed event.  A resize between the size query of the
 * client and this create sent no event for the new surface, so this event gives the client the size now.
 */
static void
send_initial_surface_size(ClientPtr client, DrawablePtr pDrawable, xp_surface_id sid)
{
    DRISurfaceNotifyArg arg;
    xAppleDRINotifyEvent se;

    if (pDrawable->type != DRAWABLE_WINDOW || shape_events_enabled(client))
        return;

    arg.id = sid;
    arg.kind = AppleDRISurfaceNotifyChanged;
    DRISurfaceShape(pDrawable, &arg);
    fill_notify_event(&se, &arg);
    WriteEventsToClient(client, 1, (xEvent *)&se);
}

static int
ProcAppleDRICreateSurface(ClientPtr client)
{
    xAppleDRICreateSurfaceReply rep;
    DrawablePtr pDrawable;
    xp_surface_id sid;
    unsigned int key[2];
    int rc;

    REQUEST(xAppleDRICreateSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRICreateSurfaceReq);
    rep.type = X_Reply;
    rep.length = 0;
    rep.sequenceNumber = client->sequence;

    if (stuff->screen >= screenInfo.numScreens) {
        client->errorValue = stuff->screen;
        return BadValue;
    }

    rc = dixLookupDrawable(&pDrawable, stuff->drawable, client, 0,
                           DixReadAccess);
    if (rc != Success)
        return rc;

    rep.key_0 = rep.key_1 = rep.uid = 0;

    if (!DRICreateSurface(screenInfo.screens[stuff->screen],
                          (Drawable)stuff->drawable, pDrawable,
                          stuff->client_id, &sid, key,
                          surface_notify,
                          x_cvt_uint_to_vptr(client->index))) {
        return BadValue;
    }

    AppleDRIClientAddSurface(client, sid);

    rep.key_0 = key[0];
    rep.key_1 = key[1];
    rep.uid = sid;

    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
        swapl(&rep.key_0);
        swapl(&rep.key_1);
        swapl(&rep.uid);
    }

    WriteToClient(client, sizeof(xAppleDRICreateSurfaceReply), &rep);

    send_initial_surface_shape(client, pDrawable, sid);

    return Success;
}

static int
ProcAppleDRIDestroySurface(register ClientPtr client)
{
    int rc;
    REQUEST(xAppleDRIDestroySurfaceReq);
    DrawablePtr pDrawable;
    void (*notify)(void *, void *) = NULL;
    void *notify_data = NULL;
    Bool last;
    REQUEST_SIZE_MATCH(xAppleDRIDestroySurfaceReq);

    if (stuff->screen >= screenInfo.numScreens) {
        client->errorValue = stuff->screen;
        return BadValue;
    }

    rc = dixLookupDrawable(&pDrawable, stuff->drawable, client, 0,
                           DixReadAccess);
    if (rc != Success)
        return rc;

    /* A client can only release a surface that it created, and keeps its notifier until its last destroy. */
    if (!AppleDRIClientRemoveSurface(client, DRIGetSurfaceID(pDrawable), &last)) {
        client->errorValue = stuff->drawable;
        return BadValue;
    }

    if (last) {
        notify = surface_notify;
        notify_data = x_cvt_uint_to_vptr(client->index);
    }

    if (!DRIDestroySurface(screenInfo.screens[stuff->screen],
                           (Drawable)stuff->drawable,
                           pDrawable, notify, notify_data)) {
        return BadValue;
    }

    return Success;
}

static int
ProcAppleDRICreatePixmap(ClientPtr client)
{
    REQUEST(xAppleDRICreatePixmapReq);
    DrawablePtr pDrawable;
    int rc;
    char path[PATH_MAX];
    xAppleDRICreatePixmapReply rep;
    int width, height, pitch, bpp;
    void *ptr;
    CARD32 stringLength;

    REQUEST_SIZE_MATCH(xAppleDRICreatePixmapReq);

    rc = dixLookupDrawable(&pDrawable, stuff->drawable, client, 0,
                           DixReadAccess);

    if (rc != Success)
        return rc;

    if (!DRICreatePixmap(screenInfo.screens[stuff->screen],
                         (Drawable)stuff->drawable,
                         pDrawable,
                         path, PATH_MAX)) {
        return BadValue;
    }

    if (!DRIGetPixmapData(pDrawable, &width, &height,
                          &pitch, &bpp, &ptr)) {
        return BadValue;
    }

    rep.stringLength = strlen(path) + 1;

    rep.type = X_Reply;
    rep.length = bytes_to_int32(rep.stringLength);
    rep.sequenceNumber = client->sequence;
    rep.width = width;
    rep.height = height;
    rep.pitch = pitch;
    rep.bpp = bpp;
    rep.size = pitch * height;

    if (sizeof(rep) != sz_xAppleDRICreatePixmapReply)
        ErrorF("error sizeof(rep) is %zu\n", sizeof(rep));

    stringLength = rep.stringLength;  /* save unswapped value */
    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
        swapl(&rep.stringLength);
        swapl(&rep.width);
        swapl(&rep.height);
        swapl(&rep.pitch);
        swapl(&rep.bpp);
        swapl(&rep.size);
    }

    WriteToClient(client, sizeof(rep), &rep);
    WriteToClient(client, stringLength, path);

    return Success;
}

static int
ProcAppleDRIDestroyPixmap(ClientPtr client)
{
    DrawablePtr pDrawable;
    int rc;
    REQUEST(xAppleDRIDestroyPixmapReq);
    REQUEST_SIZE_MATCH(xAppleDRIDestroyPixmapReq);

    rc = dixLookupDrawable(&pDrawable, stuff->drawable, client, 0,
                           DixReadAccess);

    if (rc != Success)
        return rc;

    DRIDestroyPixmap(pDrawable);

    return Success;
}

/* shared surfaces (protocol 1.2) */

/*
 * Capability bits for the version reply.  A bit is set only when the server implements the request behind it.  The
 * IOSurface transport needs the registry agent that hands over the surfaces.  Its plist is in the user domain of
 * launchd, so the lookup works before the first use, and it does not wait for the agent.
 */
static CARD32
AppleDRIServerCapabilities(void)
{
    CARD32 capabilities = 0;

    if (!AppleDRIIOSurfaceTransportAvailable())
        return capabilities;

    capabilities |= APPLE_DRI_CAP_IOSURFACE;

    /* Hosting needs libXplugin to host layers, and the registry to hand over the hosting token. */
    if (AppleDRIHostSupported())
        capabilities |= APPLE_DRI_CAP_CALAYERHOST;

    return capabilities;
}

/*
 * The caller has checked every field of the request, and that the client owns the window.  Redeem the cookie for the
 * IOSurfaces of the client and make them the shared surface of the window.  A surface that the window already has goes
 * away, so a client resizes with another create.  client_id is not used: the buffers reach the server through the
 * registry and not through libXplugin.  *uid is 0 when the transport fails at run time (the registry does not answer,
 * the cookie is unknown or the surfaces do not match the request), and the reply is then all zero.
 */
static int
AppleDRIServerCreateSharedSurface(ClientPtr client, ScreenPtr pScreen, DrawablePtr pDrawable, CARD32 client_id,
                                  const CARD8 cookie[QuartzDRISharedSurfaceCookieSize], unsigned int width,
                                  unsigned int height, unsigned int nbuffers, unsigned int format, xp_surface_id *uid)
{
    AppleDRIIOSurfaceSet *set;
    AppleDRIIOSurfaceResult result;
    xp_surface_id sid, old_id;

    (void)client_id;
    (void)format;

    *uid = 0;

    /* Check the window first, so that a window that cannot take the surface costs no round trip to the registry. */
    if (!DRIWindowCanHaveSharedSurface((WindowPtr)pDrawable))
        return Success;

    result = AppleDRIIOSurfaceSetFetch(cookie, width, height, nbuffers, &set);
    if (result != AppleDRIIOSurfaceOK) {
        /* An unknown cookie is the client's mistake, and the log needs no line for it. */
        if (result != AppleDRIIOSurfaceRefused)
            ErrorF("AppleDRI: no shared surface for window 0x%x: %s\n", (unsigned int)pDrawable->id,
                   AppleDRIIOSurfaceResultString(result));
        return Success;
    }

    if (!DRICreateSharedSurface(pScreen, pDrawable->id, (WindowPtr)pDrawable, set, width, height, nbuffers,
                                surface_notify, x_cvt_uint_to_vptr(client->index), &sid, &old_id)) {
        AppleDRIIOSurfaceSetFree(set);
        return Success;
    }

    if (old_id != 0)
        AppleDRIClientForgetSurface(client, old_id);
    AppleDRIClientAddSurface(client, sid);

    *uid = sid;
    return Success;
}

/*
 * The caller has checked every field of the request, and that the client owns the window.  Redeem the cookie for the
 * hosting token of the client and host its layer in the window.  A surface that the window already has goes away.
 * *uid is 0 when the transport fails at run time (libXplugin cannot host, the registry does not answer, the cookie is
 * unknown, the token is not a hosting token or libXplugin refuses it), and the reply is then all zero.
 */
static int
AppleDRIServerCreateHostedSurface(ClientPtr client, ScreenPtr pScreen, DrawablePtr pDrawable,
                                  const CARD8 cookie[QuartzDRISharedSurfaceCookieSize], unsigned int width,
                                  unsigned int height, xp_surface_id *uid)
{
    AppleDRIIOSurfaceResult result;
    xp_surface_id sid, old_id;
    void *token;

    *uid = 0;

    if (!AppleDRIHostSupported() || !DRIWindowCanHaveHostedSurface((WindowPtr)pDrawable))
        return Success;

    result = AppleDRIIOSurfaceTokenFetch(cookie, &token);
    if (result != AppleDRIIOSurfaceOK) {
        /* An unknown cookie is the client's mistake, and the log needs no line for it. */
        if (result != AppleDRIIOSurfaceRefused)
            ErrorF("AppleDRI: no hosted surface for window 0x%x: %s\n", (unsigned int)pDrawable->id,
                   AppleDRIIOSurfaceResultString(result));
        return Success;
    }

    if (!DRICreateHostedSurface(pScreen, pDrawable->id, (WindowPtr)pDrawable, token, width, height, surface_notify,
                                x_cvt_uint_to_vptr(client->index), &sid, &old_id)) {
        AppleDRIIOSurfaceTokenFree(token);
        return Success;
    }

    if (old_id != 0)
        AppleDRIClientForgetSurface(client, old_id);
    AppleDRIClientAddSurface(client, sid);

    *uid = sid;
    return Success;
}

/*
 * The caller has checked the window, the owner, flags, and that the damage is either all zero (damage_all) or a
 * non-empty box that fits in 16 bits.  The copy is synchronous, so the buffer is idle when this sends the event.
 */
static int
AppleDRIServerPresentSharedSurface(ClientPtr client, ScreenPtr pScreen, DrawablePtr pDrawable, unsigned int index,
                                   Bool damage_all, unsigned int x, unsigned int y, unsigned int width,
                                   unsigned int height)
{
    xp_surface_id uid;

    (void)pScreen;

    switch (DRIPresentSharedSurface((WindowPtr)pDrawable, index, damage_all, x, y, width, height, &uid)) {
    case DRIPresentDone:
        AppleDRISendBufferIdle(client, uid, index);
        return Success;

    case DRIPresentIgnored:
        return Success;

    case DRIPresentBadIndex:
        client->errorValue = index;
        return BadValue;

    case DRIPresentNoSurface:
    default:
        client->errorValue = pDrawable->id;
        return BadMatch;
    }
}

/* Tell the client that the server is done reading buffer index of the surface. */
void
AppleDRISendBufferIdle(ClientPtr client, xp_surface_id uid, unsigned int index)
{
    xAppleDRISurfaceBufferIdleEvent se;

    if (client == NULL || client->clientGone)
        return;

    memset(&se, 0, sizeof(se));
    se.type = DRIEventBase + AppleDRISurfaceNotify;
    se.kind = AppleDRISurfaceNotifyBufferIdle;
    se.index = index;
    se.arg = uid;
    WriteEventsToClient(client, 1, (xEvent *)&se);
}

/*
 * Find the window of a shared surface request.  The client must own it: the resource id has the index of the client,
 * so the root window and the windows of other clients are out.  Return an X error code on failure.
 */
static int
lookup_shared_window(ClientPtr client, CARD32 screen, CARD32 drawable, DrawablePtr *ppDrawable)
{
    int rc;

    if (screen >= screenInfo.numScreens) {
        client->errorValue = screen;
        return BadValue;
    }

    if (CLIENT_ID(drawable) != client->index) {
        client->errorValue = drawable;
        return BadAccess;
    }

    rc = dixLookupDrawable(ppDrawable, drawable, client, 0, DixReadAccess);
    if (rc != Success) {
        client->errorValue = drawable;
        return rc;
    }

    if ((*ppDrawable)->type != DRAWABLE_WINDOW || (*ppDrawable)->pScreen != screenInfo.screens[screen]) {
        client->errorValue = drawable;
        return BadMatch;
    }

    return Success;
}

static int
ProcAppleDRICreateSharedSurface(ClientPtr client)
{
    xAppleDRICreateSharedSurfaceReply rep;
    DrawablePtr pDrawable;
    xp_surface_id uid = 0;
    int rc;

    REQUEST(xAppleDRICreateSharedSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRICreateSharedSurfaceReq);

    rc = lookup_shared_window(client, stuff->screen, stuff->drawable, &pDrawable);
    if (rc != Success)
        return rc;

    if (stuff->width == 0 || stuff->height == 0) {
        client->errorValue = stuff->width ? stuff->height : stuff->width;
        return BadValue;
    }

    if (stuff->nbuffers < QuartzDRISharedSurfaceMinBuffers || stuff->nbuffers > QuartzDRISharedSurfaceMaxBuffers) {
        client->errorValue = stuff->nbuffers;
        return BadValue;
    }

    if (stuff->format != QuartzDRISharedSurfaceFormatBGRA8) {
        client->errorValue = stuff->format;
        return BadValue;
    }

    rc = AppleDRIServerCreateSharedSurface(client, screenInfo.screens[stuff->screen], pDrawable, stuff->client_id,
                                           stuff->cookie, stuff->width, stuff->height, stuff->nbuffers,
                                           stuff->format, &uid);
    if (rc != Success)
        return rc;

    memset(&rep, 0, sizeof(rep));
    rep.type = X_Reply;
    rep.sequenceNumber = client->sequence;
    rep.uid = uid;

    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
        swapl(&rep.uid);
    }

    WriteToClient(client, sizeof(xAppleDRICreateSharedSurfaceReply), &rep);

    if (uid != 0) {
        send_initial_surface_shape(client, pDrawable, uid);
        send_initial_surface_size(client, pDrawable, uid);
    }

    return Success;
}

static int
ProcAppleDRICreateHostedSurface(ClientPtr client)
{
    xAppleDRICreateHostedSurfaceReply rep;
    DrawablePtr pDrawable;
    xp_surface_id uid = 0;
    int rc;

    REQUEST(xAppleDRICreateHostedSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRICreateHostedSurfaceReq);

    rc = lookup_shared_window(client, stuff->screen, stuff->drawable, &pDrawable);
    if (rc != Success)
        return rc;

    if (stuff->width == 0 || stuff->height == 0) {
        client->errorValue = stuff->width ? stuff->height : stuff->width;
        return BadValue;
    }

    /* A hosted layer has no buffers and no format. */
    if (stuff->nbuffers != 0 || stuff->format != 0) {
        client->errorValue = stuff->nbuffers ? stuff->nbuffers : stuff->format;
        return BadValue;
    }

    rc = AppleDRIServerCreateHostedSurface(client, screenInfo.screens[stuff->screen], pDrawable, stuff->cookie,
                                           stuff->width, stuff->height, &uid);
    if (rc != Success)
        return rc;

    memset(&rep, 0, sizeof(rep));
    rep.type = X_Reply;
    rep.sequenceNumber = client->sequence;
    rep.uid = uid;

    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
        swapl(&rep.uid);
    }

    WriteToClient(client, sizeof(xAppleDRICreateHostedSurfaceReply), &rep);

    if (uid != 0) {
        send_initial_surface_shape(client, pDrawable, uid);
        send_initial_surface_size(client, pDrawable, uid);
    }

    return Success;
}

static int
ProcAppleDRIPresentSharedSurface(ClientPtr client)
{
    DrawablePtr pDrawable;
    Bool damage_all;
    int rc;

    REQUEST(xAppleDRIPresentSharedSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRIPresentSharedSurfaceReq);

    rc = lookup_shared_window(client, stuff->screen, stuff->drawable, &pDrawable);
    if (rc != Success)
        return rc;

    if (stuff->index >= QuartzDRISharedSurfaceMaxBuffers) {
        client->errorValue = stuff->index;
        return BadValue;
    }

    if (stuff->flags != 0) {
        client->errorValue = stuff->flags;
        return BadValue;
    }

    /* All zero is the whole surface.  Any other damage is a box that is not empty. */
    damage_all = (stuff->x == 0 && stuff->y == 0 && stuff->width == 0 && stuff->height == 0);
    if (!damage_all && (stuff->width == 0 || stuff->height == 0)) {
        client->errorValue = stuff->width ? stuff->height : stuff->width;
        return BadValue;
    }

    return AppleDRIServerPresentSharedSurface(client, screenInfo.screens[stuff->screen], pDrawable, stuff->index,
                                              damage_all, stuff->x, stuff->y, stuff->width, stuff->height);
}

/* dispatch */

static int
ProcAppleDRIDispatch(register ClientPtr client)
{
    REQUEST(xReq);

    switch (stuff->data) {
    case X_AppleDRIQueryVersion:
        return ProcAppleDRIQueryVersion(client);

    case X_AppleDRIQueryDirectRenderingCapable:
        return ProcAppleDRIQueryDirectRenderingCapable(client);
    }

    if (!client->local)
        return DRIErrorBase + AppleDRIClientNotLocal;

    switch (stuff->data) {
    case X_AppleDRIAuthConnection:
        return ProcAppleDRIAuthConnection(client);

    case X_AppleDRICreateSurface:
        return ProcAppleDRICreateSurface(client);

    case X_AppleDRIDestroySurface:
        return ProcAppleDRIDestroySurface(client);

    case X_AppleDRICreatePixmap:
        return ProcAppleDRICreatePixmap(client);

    case X_AppleDRIDestroyPixmap:
        return ProcAppleDRIDestroyPixmap(client);

    case X_AppleDRISelectSurfaceShape:
        return ProcAppleDRISelectSurfaceShape(client);

    case X_AppleDRICreateSharedSurface:
        return ProcAppleDRICreateSharedSurface(client);

    case X_AppleDRIPresentSharedSurface:
        return ProcAppleDRIPresentSharedSurface(client);

    case X_AppleDRICreateHostedSurface:
        return ProcAppleDRICreateHostedSurface(client);

    default:
        return BadRequest;
    }
}

static void
SNotifyEvent(xAppleDRINotifyEvent *from,
             xAppleDRINotifyEvent *to)
{
    /* The dix reuses the buffer for swapped events, so clear the pads. */
    memset(to, 0, sizeof(*to));
    to->type = from->type;
    to->kind = from->kind;
    cpswaps(from->sequenceNumber, to->sequenceNumber);

    if (from->kind == AppleDRISurfaceNotifyBufferIdle) {
        xAppleDRISurfaceBufferIdleEvent *ifrom = (xAppleDRISurfaceBufferIdleEvent *)from;
        xAppleDRISurfaceBufferIdleEvent *ito = (xAppleDRISurfaceBufferIdleEvent *)to;

        ito->index = ifrom->index;
        cpswapl(ifrom->arg, ito->arg);
        return;
    }

    if (from->kind == AppleDRISurfaceNotifyShape) {
        xAppleDRISurfaceShapeEvent *sfrom = (xAppleDRISurfaceShapeEvent *)from;
        xAppleDRISurfaceShapeEvent *sto = (xAppleDRISurfaceShapeEvent *)to;

        cpswaps(sfrom->first, sto->first);
        cpswaps(sfrom->count, sto->count);
        cpswaps(sfrom->width, sto->width);
        cpswaps(sfrom->height, sto->height);
        cpswapl(sfrom->arg, sto->arg);
        cpswaps(sfrom->x1_0, sto->x1_0);
        cpswaps(sfrom->y1_0, sto->y1_0);
        cpswaps(sfrom->x2_0, sto->x2_0);
        cpswaps(sfrom->y2_0, sto->y2_0);
        cpswaps(sfrom->x1_1, sto->x1_1);
        cpswaps(sfrom->y1_1, sto->y1_1);
        cpswaps(sfrom->x2_1, sto->x2_1);
        cpswaps(sfrom->y2_1, sto->y2_1);
        return;
    }

    cpswapl(from->time, to->time);
    cpswapl(from->arg, to->arg);
    cpswaps(from->width, to->width);
    cpswaps(from->height, to->height);
    cpswapl(from->display, to->display);
    cpswaps(from->scale, to->scale);
}

static int
SProcAppleDRIQueryVersion(register ClientPtr client)
{
    REQUEST(xAppleDRIQueryVersionReq);
    return ProcAppleDRIQueryVersion(client);
}

static int
SProcAppleDRIQueryDirectRenderingCapable(register ClientPtr client)
{
    REQUEST(xAppleDRIQueryDirectRenderingCapableReq);
    REQUEST_SIZE_MATCH(xAppleDRIQueryDirectRenderingCapableReq);
    swapl(&stuff->screen);
    return ProcAppleDRIQueryDirectRenderingCapable(client);
}

static int
SProcAppleDRIAuthConnection(register ClientPtr client)
{
    REQUEST(xAppleDRIAuthConnectionReq);
    REQUEST_SIZE_MATCH(xAppleDRIAuthConnectionReq);
    swapl(&stuff->screen);
    swapl(&stuff->magic);
    return ProcAppleDRIAuthConnection(client);
}

static int
SProcAppleDRICreateSurface(register ClientPtr client)
{
    REQUEST(xAppleDRICreateSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRICreateSurfaceReq);
    swapl(&stuff->screen);
    swapl(&stuff->drawable);
    swapl(&stuff->client_id);
    return ProcAppleDRICreateSurface(client);
}

static int
SProcAppleDRIDestroySurface(register ClientPtr client)
{
    REQUEST(xAppleDRIDestroySurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRIDestroySurfaceReq);
    swapl(&stuff->screen);
    swapl(&stuff->drawable);
    return ProcAppleDRIDestroySurface(client);
}

static int
SProcAppleDRICreatePixmap(register ClientPtr client)
{
    REQUEST(xAppleDRICreatePixmapReq);
    REQUEST_SIZE_MATCH(xAppleDRICreatePixmapReq);
    swapl(&stuff->screen);
    swapl(&stuff->drawable);
    return ProcAppleDRICreatePixmap(client);
}

static int
SProcAppleDRIDestroyPixmap(register ClientPtr client)
{
    REQUEST(xAppleDRIDestroyPixmapReq);
    REQUEST_SIZE_MATCH(xAppleDRIDestroyPixmapReq);
    swapl(&stuff->drawable);
    return ProcAppleDRIDestroyPixmap(client);
}

static int
SProcAppleDRISelectSurfaceShape(register ClientPtr client)
{
    /* The request has no field wider than a byte. */
    REQUEST_SIZE_MATCH(xAppleDRISelectSurfaceShapeReq);
    return ProcAppleDRISelectSurfaceShape(client);
}

static int
SProcAppleDRICreateSharedSurface(register ClientPtr client)
{
    REQUEST(xAppleDRICreateSharedSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRICreateSharedSurfaceReq);
    swapl(&stuff->screen);
    swapl(&stuff->drawable);
    swapl(&stuff->client_id);
    /* The cookie is raw bytes, so it stays as it is. */
    swaps(&stuff->width);
    swaps(&stuff->height);
    return ProcAppleDRICreateSharedSurface(client);
}

static int
SProcAppleDRICreateHostedSurface(register ClientPtr client)
{
    REQUEST(xAppleDRICreateHostedSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRICreateHostedSurfaceReq);
    swapl(&stuff->screen);
    swapl(&stuff->drawable);
    swapl(&stuff->client_id);
    /* The cookie is raw bytes, so it stays as it is. */
    swaps(&stuff->width);
    swaps(&stuff->height);
    return ProcAppleDRICreateHostedSurface(client);
}

static int
SProcAppleDRIPresentSharedSurface(register ClientPtr client)
{
    REQUEST(xAppleDRIPresentSharedSurfaceReq);
    REQUEST_SIZE_MATCH(xAppleDRIPresentSharedSurfaceReq);
    swapl(&stuff->screen);
    swapl(&stuff->drawable);
    swaps(&stuff->x);
    swaps(&stuff->y);
    swaps(&stuff->width);
    swaps(&stuff->height);
    return ProcAppleDRIPresentSharedSurface(client);
}

static int
SProcAppleDRIDispatch(register ClientPtr client)
{
    REQUEST(xReq);

    switch (stuff->data) {
    case X_AppleDRIQueryVersion:
        return SProcAppleDRIQueryVersion(client);

    case X_AppleDRIQueryDirectRenderingCapable:
        return SProcAppleDRIQueryDirectRenderingCapable(client);
    }

    if (!client->local)
        return DRIErrorBase + AppleDRIClientNotLocal;

    switch (stuff->data) {
    case X_AppleDRIAuthConnection:
        return SProcAppleDRIAuthConnection(client);

    case X_AppleDRICreateSurface:
        return SProcAppleDRICreateSurface(client);

    case X_AppleDRIDestroySurface:
        return SProcAppleDRIDestroySurface(client);

    case X_AppleDRICreatePixmap:
        return SProcAppleDRICreatePixmap(client);

    case X_AppleDRIDestroyPixmap:
        return SProcAppleDRIDestroyPixmap(client);

    case X_AppleDRISelectSurfaceShape:
        return SProcAppleDRISelectSurfaceShape(client);

    case X_AppleDRICreateSharedSurface:
        return SProcAppleDRICreateSharedSurface(client);

    case X_AppleDRIPresentSharedSurface:
        return SProcAppleDRIPresentSharedSurface(client);

    case X_AppleDRICreateHostedSurface:
        return SProcAppleDRICreateHostedSurface(client);

    default:
        return BadRequest;
    }
}

static void
release_client_surface(void *key, void *value, void *data)
{
    DRIReleaseSurface((xp_surface_id)x_cvt_vptr_to_uint(key), x_cvt_vptr_to_uint(value));
}

static void
AppleDRIClientState(CallbackListPtr *pcbl, void *unused, void *calldata)
{
    ClientPtr client = ((NewClientInfoRec *)calldata)->client;
    AppleDRIClientPtr priv;

    if (client->clientState != ClientStateGone)
        return;

    /* A later client in the same slot must not get the events of these surfaces. */
    DRIRemoveSurfaceNotifiers(surface_notify, x_cvt_uint_to_vptr(client->index));

    /*
     * The client cannot destroy its surfaces any more, so release its references here. The notifiers are gone, so
     * a surface that this frees does not reach the table that is walked.
     */
    priv = AppleDRIClientPriv(client);
    if (priv != NULL && priv->shape_events) {
        priv->shape_events = FALSE;
        DRIAdjustShapeListeners(-1);
    }

    if (priv != NULL && priv->surfaces != NULL) {
        x_hash_table *surfaces = priv->surfaces;

        priv->surfaces = NULL;
        x_hash_table_foreach(surfaces, release_client_surface, NULL);
        x_hash_table_free(surfaces);
    }
}

void
AppleDRIExtensionInit(void)
{
    ExtensionEntry* extEntry;

    AppleDRIHostInit();

    AppleDRIClientPrivReady = dixRegisterPrivateKey(&AppleDRIClientPrivKeyRec, PRIVATE_CLIENT,
                                                    sizeof(AppleDRIClientRec));

    /* dix frees the callback lists at each server reset. */
    AddCallback(&ClientStateCallback, AppleDRIClientState, NULL);

    if (DRIExtensionInit() &&
        (extEntry = AddExtension(APPLEDRINAME,
                                 AppleDRINumberEvents,
                                 AppleDRINumberErrors,
                                 ProcAppleDRIDispatch,
                                 SProcAppleDRIDispatch,
                                 AppleDRIResetProc,
                                 StandardMinorOpcode))) {
        size_t i;
        DRIReqCode = (unsigned char)extEntry->base;
        DRIErrorBase = extEntry->errorBase;
        DRIEventBase = extEntry->eventBase;
        for (i = 0; i < AppleDRINumberEvents; i++)
            EventSwapVector[DRIEventBase + i] = (EventSwapPtr)SNotifyEvent;
    }
}
