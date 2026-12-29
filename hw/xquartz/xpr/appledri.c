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

#include <stddef.h>

#include <X11/X.h>
#include <X11/Xproto.h>
#include "misc.h"
#include "dixstruct.h"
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
#include "x-hash.h"
#include "protocol-versions.h"

static int DRIErrorBase = 0;

static void
AppleDRIResetProc(ExtensionEntry* extEntry);
static int
ProcAppleDRICreatePixmap(ClientPtr client);

static unsigned char DRIReqCode = 0;
static int DRIEventBase = 0;

static void
SNotifyEvent(xAppleDRINotifyEvent *from, xAppleDRINotifyEvent *to);

typedef struct _DRIEvent *DRIEventPtr;
typedef struct _DRIEvent {
    DRIEventPtr next;
    ClientPtr client;
    XID clientResource;
    unsigned int mask;
} DRIEventRec;

/* Maximum shape events batched per WriteEventsToClient call. */
#define AppleDRIShapeEventChunk 16

_Static_assert(sizeof(xAppleDRISelectSurfaceShapeReq) == sz_xAppleDRISelectSurfaceShapeReq,
               "xAppleDRISelectSurfaceShapeReq must match sz_xAppleDRISelectSurfaceShapeReq");
_Static_assert(sizeof(xAppleDRISurfaceShapeEvent) == sz_xAppleDRISurfaceShapeEvent,
               "xAppleDRISurfaceShapeEvent must match wire X event size");
_Static_assert(offsetof(xAppleDRISurfaceShapeEvent, arg) == offsetof(xAppleDRINotifyEvent, arg),
               "xAppleDRISurfaceShapeEvent.arg must match xAppleDRINotifyEvent.arg offset");
_Static_assert(SERVER_APPLEDRI_MAJOR_VERSION == APPLE_DRI_MAJOR_VERSION &&
               SERVER_APPLEDRI_MINOR_VERSION == APPLE_DRI_MINOR_VERSION &&
               SERVER_APPLEDRI_PATCH_VERSION == APPLE_DRI_PATCH_VERSION,
               "SERVER_APPLEDRI version must match APPLE_DRI version");

/* Last surface visible region sent to a client, in surface-local coordinates. */
typedef struct {
    int width, height;
    int count;                  /* number of boxes, or AppleDRISurfaceShapeUnknown */
    BoxRec boxes[];
} AppleDRIShapeRec, *AppleDRIShapePtr;

/*
 * Per-client state. surfaces maps each xp_surface_id to this client's active
 * reference count; shapes maps each xp_surface_id to the last region sent.
 */
typedef struct {
    x_hash_table *surfaces;
    x_hash_table *shapes;
    Bool shape_events;          /* client opted into surface shape events */
    Bool resend_valid;          /* resend_time is valid */
    CARD32 resend_time;         /* timestamp (ms) of last resend, from GetTimeInMillis() */
    Bool resend_pending;        /* deferred resend scheduled via timer or work proc */
    Bool resend_queued;         /* resend work proc queued for ProcessWorkQueue() */
    OsTimerPtr resend_timer;
} AppleDRIClientRec, *AppleDRIClientPtr;

static DevPrivateKeyRec AppleDRIClientPrivKeyRec;
#define AppleDRIClientPrivKey (&AppleDRIClientPrivKeyRec)

static AppleDRIClientPtr
AppleDRIClientPriv(ClientPtr client)
{
    return dixGetPrivateAddr(&client->devPrivates, AppleDRIClientPrivKey);
}

static Bool
AppleDRIClientHoldsSurface(ClientPtr client, xp_surface_id sid)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);

    return priv->surfaces != NULL && x_hash_table_lookup(priv->surfaces, x_cvt_uint_to_vptr(sid), NULL) != NULL;
}

/* Increment the client's reference count for sid; return FALSE on allocation failure. */
static Bool
AppleDRIClientAddSurface(ClientPtr client, xp_surface_id sid)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);
    void *key = x_cvt_uint_to_vptr(sid);
    unsigned int count;

    if (sid == 0)
        return FALSE;

    if (priv->surfaces == NULL) {
        priv->surfaces = x_hash_table_new(NULL, NULL, NULL, NULL);
        if (priv->surfaces == NULL)
            return FALSE;
    }

    count = x_cvt_vptr_to_uint(x_hash_table_lookup(priv->surfaces, key, NULL)) + 1;
    x_hash_table_insert(priv->surfaces, key, x_cvt_uint_to_vptr(count));

    return TRUE;
}

/*
 * Decrement the client's reference count for sid, setting *last if it reaches
 * zero. Return FALSE if the client holds no reference to sid.
 */
static Bool
AppleDRIClientRemoveSurface(ClientPtr client, xp_surface_id sid, Bool *last)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);
    unsigned int count;

    *last = FALSE;

    if (priv->surfaces == NULL || sid == 0)
        return FALSE;

    /* Entries are removed at zero, so a lookup of 0 means not present. */
    count = x_cvt_vptr_to_uint(x_hash_table_lookup(priv->surfaces, x_cvt_uint_to_vptr(sid), NULL));
    if (count == 0)
        return FALSE;

    if (--count == 0) {
        x_hash_table_remove(priv->surfaces, x_cvt_uint_to_vptr(sid));
        if (priv->shapes != NULL)
            x_hash_table_remove(priv->shapes, x_cvt_uint_to_vptr(sid));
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

    if (priv->surfaces != NULL)
        x_hash_table_remove(priv->surfaces, x_cvt_uint_to_vptr(sid));
    if (priv->shapes != NULL)
        x_hash_table_remove(priv->shapes, x_cvt_uint_to_vptr(sid));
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
    rep.type = X_Reply;
    rep.length = 0;
    rep.sequenceNumber = client->sequence;
    rep.majorVersion = SERVER_APPLEDRI_MAJOR_VERSION;
    rep.minorVersion = SERVER_APPLEDRI_MINOR_VERSION;
    rep.patchVersion = SERVER_APPLEDRI_PATCH_VERSION;
    if (client->swapped) {
        swaps(&rep.sequenceNumber);
        swapl(&rep.length);
        swaps(&rep.majorVersion);
        swaps(&rep.minorVersion);
        swapl(&rep.patchVersion);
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
        client->errorValue = stuff->screen;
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

    if (stuff->screen >= screenInfo.numScreens) {
        client->errorValue = stuff->screen;
        return BadValue;
    }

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
fill_notify_event(xAppleDRINotifyEvent *se, xp_surface_id id, int kind)
{
    memset(se, 0, sizeof(*se));
    se->type = DRIEventBase + AppleDRISurfaceNotify;
    se->kind = kind;
    se->arg = id;
    se->time = currentTime.milliseconds;
}

static void
shape_free(void *shape)
{
    free(shape);
}

static Bool
shape_events_enabled(ClientPtr client)
{
    return AppleDRIClientPriv(client)->shape_events;
}

/* Return the box count to send, or AppleDRISurfaceShapeUnknown if the region cannot be represented exactly. */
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

static int
surface_shape_dim(int dim)
{
    return (dim > 0 && dim <= AppleDRISurfaceShapeMaxSize) ? dim : 0;
}

/* Return TRUE if the client already received this exact region and size. */
static Bool
client_has_shape(AppleDRIClientPtr priv, const DRISurfaceNotifyArg *arg, int count)
{
    AppleDRIShapePtr shape = NULL;
    const BoxRec *box = RegionRects(arg->shape);
    int width = surface_shape_dim(arg->width);
    int height = surface_shape_dim(arg->height);
    int i;

    if (priv->shapes != NULL)
        shape = x_hash_table_lookup(priv->shapes, x_cvt_uint_to_vptr(arg->id), NULL);

    if (shape == NULL || shape->width != width || shape->height != height || shape->count != count)
        return FALSE;

    if (count == AppleDRISurfaceShapeUnknown)
        return TRUE;

    for (i = 0; i < count; i++) {
        if (shape->boxes[i].x1 != box[i].x1 - arg->origin_x || shape->boxes[i].y1 != box[i].y1 - arg->origin_y ||
            shape->boxes[i].x2 != box[i].x2 - arg->origin_x || shape->boxes[i].y2 != box[i].y2 - arg->origin_y)
            return FALSE;
    }

    return TRUE;
}

/* Cache the last region sent; on allocation failure, invalidate so the next update resends. */
static void
store_client_shape(AppleDRIClientPtr priv, const DRISurfaceNotifyArg *arg, int count)
{
    void *key = x_cvt_uint_to_vptr(arg->id);
    int nboxes = count == AppleDRISurfaceShapeUnknown ? 0 : count;
    const BoxRec *box = RegionRects(arg->shape);
    AppleDRIShapePtr shape;
    int i;

    if (priv->shapes == NULL) {
        priv->shapes = x_hash_table_new(NULL, NULL, NULL, shape_free);
        if (priv->shapes == NULL)
            return;
    }

    shape = malloc(sizeof(*shape) + nboxes * sizeof(BoxRec));
    if (shape == NULL) {
        x_hash_table_remove(priv->shapes, key);
        return;
    }

    shape->width = surface_shape_dim(arg->width);
    shape->height = surface_shape_dim(arg->height);
    shape->count = count;
    for (i = 0; i < nboxes; i++) {
        shape->boxes[i].x1 = box[i].x1 - arg->origin_x;
        shape->boxes[i].y1 = box[i].y1 - arg->origin_y;
        shape->boxes[i].x2 = box[i].x2 - arg->origin_x;
        shape->boxes[i].y2 = box[i].y2 - arg->origin_y;
    }

    x_hash_table_insert(priv->shapes, key, shape);
}

/* Caller must zero-initialize *se before calling. */
static void
fill_shape_event(xAppleDRISurfaceShapeEvent *se, const DRISurfaceNotifyArg *arg, int count, int first)
{
    const BoxRec *boxes = RegionRects(arg->shape);

    se->type = DRIEventBase + AppleDRISurfaceNotify;
    se->kind = AppleDRISurfaceNotifyShape;
    se->count = count;
    se->arg = arg->id;

    /* Include valid dimensions even when the box list is unknown or empty. */
    se->width = surface_shape_dim(arg->width);
    se->height = surface_shape_dim(arg->height);

    if (count == AppleDRISurfaceShapeUnknown || count == 0)
        return;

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

/*
 * Push a surface's visible region as a sequence of Shape events terminated by
 * a Changed event, so clients can update their layer mask directly from the
 * event handler without a round-trip request.
 */
static void
send_surface_shape(ClientPtr client, const DRISurfaceNotifyArg *arg, int count)
{
    int nshape = (count == 0 || count == AppleDRISurfaceShapeUnknown) ? 1 : (count + 1) / 2;
    xAppleDRINotifyEvent changed;
    xEvent events[AppleDRIShapeEventChunk];
    int i = 0;

    while (i < nshape) {
        int n = 0;

        if (client->noClientException != Success)
            return;

        memset(events, 0, sizeof(events));
        for (; i < nshape && n < AppleDRIShapeEventChunk; i++, n++)
            fill_shape_event((xAppleDRISurfaceShapeEvent *)&events[n], arg, count, 2 * i);
        WriteEventsToClient(client, n, events);
    }

    if (client->noClientException != Success)
        return;

    fill_notify_event(&changed, arg->id, AppleDRISurfaceNotifyChanged);
    WriteEventsToClient(client, 1, (xEvent *)&changed);

    if (client->noClientException != Success)
        return;

    store_client_shape(AppleDRIClientPriv(client), arg, count);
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
    if (client == NULL)
        return;

    /* Drop destroyed surface ids even if the client is closing, before its table is freed. */
    if (arg->kind == AppleDRISurfaceNotifyDestroyed)
        AppleDRIClientForgetSurface(client, arg->id);

    if (client->clientGone)
        return;

    if (arg->kind == AppleDRISurfaceNotifyChanged && arg->shape != NULL && shape_events_enabled(client)) {
        int count = surface_shape_count(arg);

        if (!client_has_shape(AppleDRIClientPriv(client), arg, count)) {
            send_surface_shape(client, arg, count);
            return;
        }
    }

    fill_notify_event(&se, arg->id, arg->kind);
    WriteEventsToClient(client, 1, (xEvent *)&se);
}

static void
resend_surface_shape(void *key, void *value, void *data)
{
    ClientPtr client = data;
    DRISurfaceNotifyArg arg;

    if (client->noClientException != Success)
        return;

    if (DRIGetSurfaceShape((xp_surface_id)x_cvt_vptr_to_uint(key), &arg) && arg.shape != NULL)
        send_surface_shape(client, &arg, surface_shape_count(&arg));
}

/* Unconditionally resend the current region for all of this client's surfaces. */
static void
resend_client_shapes(ClientPtr client, CARD32 now)
{
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);

    if (priv->surfaces == NULL || x_hash_table_size(priv->surfaces) == 0)
        return;

    priv->resend_valid = TRUE;
    priv->resend_time = now;

    x_hash_table_foreach(priv->surfaces, resend_surface_shape, client);
}

static Bool
resend_work_proc(ClientPtr client, void *closure)
{
    if (!client->clientGone) {
        AppleDRIClientPtr priv = AppleDRIClientPriv(client);

        if (priv->resend_queued) {
            priv->resend_queued = FALSE;
            priv->resend_pending = FALSE;
            if (shape_events_enabled(client))
                resend_client_shapes(client, GetTimeInMillis());
        }
    }

    return TRUE;
}

static CARD32
resend_timer_cb(OsTimerPtr timer, CARD32 now, void *arg)
{
    int client_index = (int)x_cvt_vptr_to_uint(arg);
    ClientPtr client = (client_index >= 0 && client_index < currentMaxClients) ? clients[client_index] : NULL;

    /* AppleDRIClientState frees this timer before the slot is reused. */
    if (client != NULL) {
        AppleDRIClientPtr priv = AppleDRIClientPriv(client);

        if (!client->clientGone && priv->resend_pending && shape_events_enabled(client)) {
            /* DoTimers() holds input_lock(); defer client I/O to ProcessWorkQueue(). */
            if (QueueWorkProc(resend_work_proc, client, NULL)) {
                priv->resend_queued = TRUE;
                return 0;
            }
            /* Retry on the next interval if the work queue allocation fails. */
            return AppleDRISurfaceShapeResendMs;
        }
        else {
            priv->resend_pending = FALSE;
        }
    }

    return 0;
}

static int
ProcAppleDRISelectSurfaceShape(ClientPtr client)
{
    REQUEST(xAppleDRISelectSurfaceShapeReq);
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);
    CARD32 now, elapsed;

    REQUEST_SIZE_MATCH(xAppleDRISelectSurfaceShapeReq);

    if (stuff->enable != xFalse && stuff->enable != xTrue) {
        client->errorValue = stuff->enable;
        return BadValue;
    }

    priv->shape_events = stuff->enable;

    if (!priv->shape_events) {
        /* Clear cached regions so re-enabling sends fresh shapes for all surfaces. */
        if (priv->shapes != NULL) {
            x_hash_table_free(priv->shapes);
            priv->shapes = NULL;
        }
        if (priv->resend_timer != NULL)
            TimerCancel(priv->resend_timer);
        priv->resend_pending = FALSE;
        priv->resend_queued = FALSE;
        return Success;
    }

    /*
     * Re-selecting resends all surface regions for this client, rate-limited
     * to at most one resend per AppleDRISurfaceShapeResendMs interval.
     */
    if (priv->resend_pending || priv->surfaces == NULL || x_hash_table_size(priv->surfaces) == 0)
        return Success;

    now = GetTimeInMillis();
    elapsed = now - priv->resend_time;
    if (priv->resend_valid && elapsed < AppleDRISurfaceShapeResendMs) {
        priv->resend_pending = TRUE;
        priv->resend_timer = TimerSet(priv->resend_timer, 0, AppleDRISurfaceShapeResendMs - elapsed, resend_timer_cb,
                                      x_cvt_uint_to_vptr(client->index));
        if (priv->resend_timer == NULL) {
            /* Fall back to an immediate resend if timer allocation fails. */
            priv->resend_pending = FALSE;
            resend_client_shapes(client, now);
        }
    }
    else {
        resend_client_shapes(client, now);
    }

    return Success;
}

static int
ProcAppleDRICreateSurface(ClientPtr client)
{
    xAppleDRICreateSurfaceReply rep;
    DrawablePtr pDrawable;
    xp_surface_id sid;
    unsigned int key[2];
    Bool first;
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

    if (pDrawable->pScreen != screenInfo.screens[stuff->screen])
        return BadMatch;

    rep.key_0 = rep.key_1 = rep.uid = 0;

    if (!DRICreateSurface(screenInfo.screens[stuff->screen],
                          (Drawable)stuff->drawable, pDrawable,
                          stuff->client_id, &sid, key,
                          surface_notify,
                          x_cvt_uint_to_vptr(client->index))) {
        return BadValue;
    }

    /* Preserve the existing notifier on rollback if the client already holds this surface. */
    first = !AppleDRIClientHoldsSurface(client, sid);

    if (!AppleDRIClientAddSurface(client, sid)) {
        /* Roll back the DRI reference since it could not be tracked for this client. */
        DRIDestroySurface(screenInfo.screens[stuff->screen], (Drawable)stuff->drawable, pDrawable,
                          first ? surface_notify : NULL, x_cvt_uint_to_vptr(client->index));
        return BadAlloc;
    }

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

    /* Send the initial shape after the reply, since the first configure ran before the notifier was added. */
    if (shape_events_enabled(client)) {
        DRISurfaceNotifyArg arg;

        if (DRIGetSurfaceShape(sid, &arg) && arg.shape != NULL)
            send_surface_shape(client, &arg, surface_shape_count(&arg));
    }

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
    xp_surface_id sid;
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

    if (pDrawable->pScreen != screenInfo.screens[stuff->screen])
        return BadMatch;

    /* Surface is already gone (e.g., destroyed by Xplugin); nothing to release. */
    sid = DRIGetSurfaceID(pDrawable);
    if (sid == 0)
        return Success;

    /* Only release references owned by this client; remove the notifier on the last one. */
    if (!AppleDRIClientRemoveSurface(client, sid, &last))
        return Success;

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

    if (stuff->screen >= screenInfo.numScreens) {
        client->errorValue = stuff->screen;
        return BadValue;
    }

    rc = dixLookupDrawable(&pDrawable, stuff->drawable, client, 0,
                           DixReadAccess);

    if (rc != Success)
        return rc;

    if (pDrawable->pScreen != screenInfo.screens[stuff->screen])
        return BadMatch;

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

    default:
        return BadRequest;
    }
}

static void
SNotifyEvent(xAppleDRINotifyEvent *from,
             xAppleDRINotifyEvent *to)
{
    /* Zero padding bytes in the uninitialized destination event. */
    memset(to, 0, sizeof(*to));
    to->type = from->type;
    to->kind = from->kind;
    cpswaps(from->sequenceNumber, to->sequenceNumber);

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
SProcAppleDRISelectSurfaceShape(ClientPtr client)
{
    REQUEST_SIZE_MATCH(xAppleDRISelectSurfaceShapeReq);
    return ProcAppleDRISelectSurfaceShape(client);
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

    default:
        return BadRequest;
    }
}

static void
release_client_surface(void *key, void *value, void *data)
{
    ClientPtr client = data;

    /* Remove the notifier before dropping references so destruction cannot re-enter this client. */
    DRIReleaseSurface((xp_surface_id)x_cvt_vptr_to_uint(key), x_cvt_vptr_to_uint(value), surface_notify,
                      x_cvt_uint_to_vptr(client->index));
}

static void
AppleDRIClientState(CallbackListPtr *pcbl, void *unused, void *calldata)
{
    ClientPtr client = ((NewClientInfoRec *)calldata)->client;
    AppleDRIClientPtr priv = AppleDRIClientPriv(client);

    if (client->clientState != ClientStateGone && client->clientState != ClientStateRetained)
        return;

    /* Event delivery stops as soon as the client disconnects (including retained clients). */
    if (priv->shapes != NULL) {
        x_hash_table_free(priv->shapes);
        priv->shapes = NULL;
    }
    if (priv->resend_timer != NULL) {
        TimerFree(priv->resend_timer);
        priv->resend_timer = NULL;
    }
    priv->shape_events = FALSE;
    priv->resend_pending = FALSE;
    priv->resend_queued = FALSE;
    priv->resend_valid = FALSE;

    if (client->clientState != ClientStateGone)
        return;

    /* Release remaining surface references and notifiers before this client slot is reused. */
    if (priv->surfaces != NULL) {
        x_hash_table *surfaces = priv->surfaces;

        priv->surfaces = NULL;
        x_hash_table_foreach(surfaces, release_client_surface, client);
        x_hash_table_free(surfaces);
    }
}

void
AppleDRIExtensionInit(void)
{
    ExtensionEntry* extEntry;

    if (!dixRegisterPrivateKey(&AppleDRIClientPrivKeyRec, PRIVATE_CLIENT, sizeof(AppleDRIClientRec)))
        return;

    /* dix frees the callback lists at each server reset. */
    if (!AddCallback(&ClientStateCallback, AppleDRIClientState, NULL))
        return;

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
    else {
        DeleteCallback(&ClientStateCallback, AppleDRIClientState, NULL);
    }
}
