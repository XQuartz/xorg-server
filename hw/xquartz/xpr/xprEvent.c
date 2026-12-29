/* Copyright (c) 2008-2012 Apple Inc.
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation files
 * (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT.  IN NO EVENT SHALL THE ABOVE LISTED COPYRIGHT
 * HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above
 * copyright holders shall not be used in advertising or otherwise to
 * promote the sale, use or other dealings in this Software without
 * prior written authorization.
 */

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include "xpr.h"

#include   <X11/X.h>
#include   <X11/Xmd.h>
#include   <X11/Xproto.h>
#include   "misc.h"
#include   "windowstr.h"
#include   "pixmapstr.h"
#include   "inputstr.h"
#include   "eventstr.h"
#include   "mi.h"
#include   "scrnintstr.h"
#include   "mipointer.h"

#include "quartz.h"
#include "quartzKeyboard.h"
#include "darwinEvents.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include <dispatch/dispatch.h>

#include "rootlessWindow.h"
#include "xprEvent.h"
#include "quartzAccessibility.h"
#include "dri.h"

/*
 * Xplugin delivers surface events on its own thread, so queue them for the
 * server thread. Consecutive Changed events for a surface coalesce into one
 * entry; if a coalesced post arrives after SURFACE_WAKEUP_REPEAT_NS, re-send
 * the wake-up in case an earlier one was dropped by the event queue.
 */
#define SURFACE_WAKEUP_REPEAT_NS UINT64_C(100000000)

typedef struct SurfaceEvent {
    struct SurfaceEvent *next;
    xp_surface_id surface_id;
    int kind;
} SurfaceEvent;

static pthread_mutex_t surface_events_lock = PTHREAD_MUTEX_INITIALIZER;
static SurfaceEvent *surface_events_head;
static SurfaceEvent **surface_events_tail = &surface_events_head;
static uint64_t surface_wakeup_time;    /* CLOCK_MONOTONIC timestamp (ns) of last wake-up */

void
xprPostSurfaceEvent(xp_surface_id surface_id, int kind)
{
    SurfaceEvent *e, *newest = NULL;
    Bool was_empty, added = FALSE, out_of_memory = FALSE, wake;
    uint64_t now;

    pthread_mutex_lock(&surface_events_lock);

    was_empty = (surface_events_head == NULL);

    /* Coalesce only with the newest entry so a Changed after Destroyed (reused id) is kept. */
    for (e = surface_events_head; e != NULL; e = e->next) {
        if (e->surface_id == surface_id)
            newest = e;
    }

    if (kind != AppleDRISurfaceNotifyChanged || newest == NULL || newest->kind != kind) {
        e = malloc(sizeof(*e));
        if (e == NULL) {
            out_of_memory = TRUE;
        }
        else {
            e->next = NULL;
            e->surface_id = surface_id;
            e->kind = kind;
            *surface_events_tail = e;
            surface_events_tail = &e->next;
            added = TRUE;
        }
    }

    now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
    wake = (added && was_empty) ||
           (surface_events_head != NULL &&
            now >= surface_wakeup_time &&
            now - surface_wakeup_time >= SURFACE_WAKEUP_REPEAT_NS);
    if (wake)
        surface_wakeup_time = now;

    pthread_mutex_unlock(&surface_events_lock);

    if (out_of_memory)
        ErrorFSigSafe("xprPostSurfaceEvent: out of memory, dropped event %d for surface %u\n",
                      kind, (unsigned int)surface_id);

    if (wake && !DarwinSendDDXEvent(kXquartzSurfaceNotify, 0)) {
        pthread_mutex_lock(&surface_events_lock);
        if (surface_wakeup_time == now)
            surface_wakeup_time = 0;
        pthread_mutex_unlock(&surface_events_lock);
    }
}

void
xprClearSurfaceEvents(void)
{
    SurfaceEvent *e;

    pthread_mutex_lock(&surface_events_lock);
    e = surface_events_head;
    surface_events_head = NULL;
    surface_events_tail = &surface_events_head;
    surface_wakeup_time = 0;
    pthread_mutex_unlock(&surface_events_lock);

    while (e != NULL) {
        SurfaceEvent *next = e->next;

        free(e);
        e = next;
    }
}

static void
HandleSurfaceEvents(void)
{
    SurfaceEvent *e;

    pthread_mutex_lock(&surface_events_lock);
    e = surface_events_head;
    surface_events_head = NULL;
    surface_events_tail = &surface_events_head;
    pthread_mutex_unlock(&surface_events_lock);

    while (e != NULL) {
        SurfaceEvent *next = e->next;

        DRISurfaceNotify(e->surface_id, e->kind);
        free(e);
        e = next;
    }
}

Bool
QuartzModeEventHandler(int screenNum, XQuartzEvent *e, DeviceIntPtr dev)
{
    switch (e->subtype) {
    case kXquartzWindowState:
        DEBUG_LOG("kXquartzWindowState\n");
        RootlessNativeWindowStateChanged(xprGetXWindow(e->data[0]),
                                         e->data[1]);
        return TRUE;

    case kXquartzWindowMoved:
        DEBUG_LOG("kXquartzWindowMoved\n");
        RootlessNativeWindowMoved(xprGetXWindow(e->data[0]));
        return TRUE;

    case kXquartzAccessibilityAction:
        DEBUG_LOG("kXquartzAccessibilityAction\n");
        QuartzAccessibilityPerformAction(e->data[0], e->data[1], (int32_t)e->data[2], (int32_t)e->data[3]);
        return TRUE;

    case kXquartzSurfaceNotify:
        DEBUG_LOG("kXquartzSurfaceNotify\n");
        HandleSurfaceEvents();
        return TRUE;

    case kXquartzBringAllToFront:
        DEBUG_LOG("kXquartzBringAllToFront\n");
        dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
            xp_window_bring_all_to_front();
        });

        return TRUE;

    default:
        return FALSE;
    }
}
