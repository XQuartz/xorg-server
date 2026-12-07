/*
 * Accessibility snapshot of the managed X11 windows
 *
 * Copyright (c) 2026 Apple Inc. All rights reserved.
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
 *
 * Except as contained in this notice, the name(s) of the above copyright
 * holders shall not be used in advertising or otherwise to promote the sale,
 * use or other dealings in this Software without prior written authorization.
 */

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include "xpr.h"
#include "rootlessCommon.h"
#include <Xplugin.h>
#include "x-hash.h"

#include <X11/Xatom.h>
#include "dix.h"
#include "dixstruct.h"
#include "inputstr.h"
#include "propertyst.h"
#include "windowstr.h"
#include "scrnintstr.h"

#include "darwin.h"
#include "quartz.h"
#include "quartzAccessibility.h"
#include "quartzProperty.h"
#include "utf8Support.h"
#import "X11AccessibilityWindow.h"
#import "X11Application.h"

#include <stdlib.h>
#include <string.h>

/* At most 30 snapshots a second, whatever the number of changes. */
#define SNAPSHOT_INTERVAL_MS 33

/* Limit for a title that comes from a client */
#define MAX_TITLE_BYTES      1024

/* ICCCM WM_STATE values */
#define WM_STATE_NORMAL      1
#define WM_STATE_ICONIC      3

#define DEFINE_ATOM_HELPER(func, atom_name)                      \
    static Atom func(void) {                                       \
        static int generation;                                      \
        static Atom atom;                                           \
        if (generation != serverGeneration) {                       \
            generation = serverGeneration;                          \
            atom = MakeAtom(atom_name, strlen(atom_name), TRUE);  \
        }                                                           \
        return atom;                                                \
    }

DEFINE_ATOM_HELPER(xa_wm_state, "WM_STATE")
DEFINE_ATOM_HELPER(xa_wm_change_state, "WM_CHANGE_STATE")
DEFINE_ATOM_HELPER(xa_wm_transient_for, "WM_TRANSIENT_FOR")
DEFINE_ATOM_HELPER(xa_wm_protocols, "WM_PROTOCOLS")
DEFINE_ATOM_HELPER(xa_wm_delete_window, "WM_DELETE_WINDOW")
DEFINE_ATOM_HELPER(xa_utf8_string, "UTF8_STRING")
DEFINE_ATOM_HELPER(xa_net_wm_name, "_NET_WM_NAME")
DEFINE_ATOM_HELPER(xa_net_active_window, "_NET_ACTIVE_WINDOW")
DEFINE_ATOM_HELPER(xa_net_supported, "_NET_SUPPORTED")
DEFINE_ATOM_HELPER(xa_net_close_window, "_NET_CLOSE_WINDOW")
DEFINE_ATOM_HELPER(xa_net_moveresize_window, "_NET_MOVERESIZE_WINDOW")
DEFINE_ATOM_HELPER(xa_net_wm_window_type, "_NET_WM_WINDOW_TYPE")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_normal, "_NET_WM_WINDOW_TYPE_NORMAL")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_dialog, "_NET_WM_WINDOW_TYPE_DIALOG")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_utility, "_NET_WM_WINDOW_TYPE_UTILITY")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_toolbar, "_NET_WM_WINDOW_TYPE_TOOLBAR")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_menu, "_NET_WM_WINDOW_TYPE_MENU")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_dock, "_NET_WM_WINDOW_TYPE_DOCK")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_desktop, "_NET_WM_WINDOW_TYPE_DESKTOP")
DEFINE_ATOM_HELPER(xa_net_wm_window_type_splash, "_NET_WM_WINDOW_TYPE_SPLASH")
DEFINE_ATOM_HELPER(xa_net_wm_state, "_NET_WM_STATE")
DEFINE_ATOM_HELPER(xa_net_wm_state_skip_taskbar, "_NET_WM_STATE_SKIP_TASKBAR")
DEFINE_ATOM_HELPER(xa_net_wm_state_skip_pager, "_NET_WM_STATE_SKIP_PAGER")
DEFINE_ATOM_HELPER(xa_net_wm_allowed_actions, "_NET_WM_ALLOWED_ACTIONS")
DEFINE_ATOM_HELPER(xa_net_wm_action_close, "_NET_WM_ACTION_CLOSE")
DEFINE_ATOM_HELPER(xa_net_wm_action_minimize, "_NET_WM_ACTION_MINIMIZE")
DEFINE_ATOM_HELPER(xa_net_wm_action_move, "_NET_WM_ACTION_MOVE")
DEFINE_ATOM_HELPER(xa_net_wm_action_resize, "_NET_WM_ACTION_RESIZE")

/* Server thread state */
static Bool dirty;
static CARD32 last_snapshot_ms;
static NSArray<X11AccessibilityWindowState *> *last_states;

/* Copies a title property. Data that is not valid UTF-8 is taken as ISO Latin-1. */
static NSString *
copy_title(PropertyPtr pProp)
{
    const unsigned char *data = pProp->data;
    size_t len = pProp->size < MAX_TITLE_BYTES ? pProp->size : MAX_TITLE_BYTES;
    const unsigned char *nul = memchr(data, '\0', len);

    if (nul)
        len = nul - data;

    if (pProp->type == xa_utf8_string()) {
        /* The cut at MAX_TITLE_BYTES can split the last sequence, which is at most 4 bytes long. */
        size_t min_len = (len == MAX_TITLE_BYTES && pProp->size > MAX_TITLE_BYTES) ? len - 3 : len;
        for (size_t valid_len = len; valid_len >= min_len && valid_len > 0; valid_len--)
            if (UTF8IsValid(data, valid_len))
                return [[[NSString alloc] initWithBytes:data length:valid_len encoding:NSUTF8StringEncoding]
                           autorelease];
    }

    return [[[NSString alloc] initWithBytes:data length:len encoding:NSISOLatin1StringEncoding] autorelease];
}

static NSString *
window_title(WindowPtr pClient)
{
    PropertyPtr pProp = QuartzReadProperty(pClient, xa_net_wm_name(), xa_utf8_string(), 8);
    NSString *title;

    if (!pProp)
        pProp = QuartzReadProperty(pClient, XA_WM_NAME, None, 8);
    title = pProp ? copy_title(pProp) : nil;
    return title ? title : @"";
}

/* ICCCM defines a window manager as the client that selects SubstructureRedirect on the root window. quartz-wm does
 * not delete WM_STATE as it lets a window go, so WM_STATE alone does not prove that a window manager manages it.
 */
static Bool
has_window_manager(WindowPtr pRoot)
{
    return ((pRoot->eventMask | wOtherEventMasks(pRoot)) & SubstructureRedirectMask) != 0;
}

/* The ICCCM client window: the top-level itself, or the first descendant with WM_STATE (two levels). */
static WindowPtr
find_client(WindowPtr pTop)
{
    CARD32 state;

    if (QuartzReadCard32(pTop, xa_wm_state(), xa_wm_state(), &state))
        return pTop;
    for (WindowPtr pChild = pTop->firstChild; pChild; pChild = pChild->nextSib)
        if (QuartzReadCard32(pChild, xa_wm_state(), xa_wm_state(), &state))
            return pChild;
    for (WindowPtr pChild = pTop->firstChild; pChild; pChild = pChild->nextSib)
        for (WindowPtr pGrandchild = pChild->firstChild; pGrandchild; pGrandchild = pGrandchild->nextSib)
            if (QuartzReadCard32(pGrandchild, xa_wm_state(), xa_wm_state(), &state))
                return pGrandchild;
    return NULL;
}

/* The CGWindowID of the frame of a top-level window. It comes from the frame record, never from _NATIVE_WINDOW_ID,
 * because any client can set that property on its own windows.
 */
static Bool
frame_native_id(WindowPtr pTop, uint32_t *native_id)
{
    RootlessWindowRec *winRec = WINREC(pTop);
    unsigned int id;

    if (!winRec || !winRec->wid)
        return FALSE;
    if (xp_get_native_window(x_cvt_vptr_to_uint(winRec->wid), &id) != Success)
        return FALSE;
    *native_id = id;
    return TRUE;
}

/* Describes one top-level window, with a title only if want_title is set. Returns nil if the window does not belong in
 * the list.
 */
static X11AccessibilityWindowState *
describe_window(WindowPtr pTop, WindowPtr pClient, uint32_t native_id, CARD32 wm_state, CARD32 active,
                const QuartzAtomList *supported, Bool want_title)
{
    ScreenPtr pScreen = pTop->drawable.pScreen;
    int bw = wBorderWidth(pTop);
    QuartzAtomList list;
    Bool can_close, can_minimize, can_move, can_resize;
    uint8_t subrole = XQuartzAXSubroleStandard;
    uint32_t flags = 0;
    NSString *title;

    QuartzReadAtoms(pClient, xa_net_wm_state(), &list);
    if (QuartzHasAtom(&list, xa_net_wm_state_skip_taskbar()) || QuartzHasAtom(&list, xa_net_wm_state_skip_pager()))
        return nil;

    QuartzReadAtoms(pClient, xa_net_wm_window_type(), &list);
    for (int i = 0; i < list.count; i++) {
        Atom type = list.atoms[i];
        if (type == xa_net_wm_window_type_dock() || type == xa_net_wm_window_type_desktop() ||
            type == xa_net_wm_window_type_splash())
            return nil;
        if (type == xa_net_wm_window_type_normal())
            break;
        if (type == xa_net_wm_window_type_dialog()) {
            subrole = XQuartzAXSubroleDialog;
            break;
        }
        /* quartz-wm handles a torn-off menu as a toolbar. */
        if (type == xa_net_wm_window_type_utility() || type == xa_net_wm_window_type_toolbar() ||
            type == xa_net_wm_window_type_menu()) {
            subrole = XQuartzAXSubroleFloating;
            break;
        }
    }
    if (list.count == 0 && QuartzReadProperty(pClient, xa_wm_transient_for(), XA_WINDOW, 32))
        subrole = XQuartzAXSubroleDialog;

    title = want_title ? window_title(pClient) : nil;

    if (wm_state == WM_STATE_ICONIC)
        flags |= XQuartzAXWindowMinimized;
    if (active != None && (active == pClient->drawable.id || active == pTop->drawable.id))
        flags |= XQuartzAXWindowMain;

    /* A window without _NET_WM_ALLOWED_ACTIONS allows every action. */
    can_close = can_minimize = can_move = can_resize = TRUE;
    QuartzReadAtoms(pClient, xa_net_wm_allowed_actions(), &list);
    if (list.count > 0) {
        can_close = QuartzHasAtom(&list, xa_net_wm_action_close());
        can_minimize = QuartzHasAtom(&list, xa_net_wm_action_minimize());
        can_move = QuartzHasAtom(&list, xa_net_wm_action_move());
        can_resize = QuartzHasAtom(&list, xa_net_wm_action_resize());
    }

    if (QuartzHasAtom(supported, xa_net_active_window()))
        flags |= XQuartzAXWindowCanRaise;
    if (can_close) {
        QuartzAtomList protocols;
        QuartzReadAtoms(pClient, xa_wm_protocols(), &protocols);
        if (QuartzHasAtom(supported, xa_net_close_window()) || QuartzHasAtom(&protocols, xa_wm_delete_window()))
            flags |= XQuartzAXWindowCanClose;
    }
    /* WM_CHANGE_STATE is ICCCM, so every window manager handles it. */
    if (can_minimize)
        flags |= XQuartzAXWindowCanMinimize;
    if (QuartzHasAtom(supported, xa_net_moveresize_window())) {
        if (can_move)
            flags |= XQuartzAXWindowCanMove;
        if (can_resize)
            flags |= XQuartzAXWindowCanResize;
    }

    return [[[X11AccessibilityWindowState alloc]
        initWithNativeID:native_id
                   title:title
                   frame:CGRectMake(pTop->drawable.x - bw + pScreen->x + darwinMainScreenX,
                                    pTop->drawable.y - bw + pScreen->y + darwinMainScreenY,
                                    pTop->drawable.width + 2 * bw, pTop->drawable.height + 2 * bw)
                 subrole:subrole
                   flags:flags] autorelease];
}

/* Builds the list of managed windows, front first. */
static NSArray<X11AccessibilityWindowState *> *
build_snapshot(void)
{
    NSMutableArray<X11AccessibilityWindowState *> * const states = [NSMutableArray array];
    NSMutableIndexSet * const seen = [NSMutableIndexSet indexSet];

    if (!XQuartzIsRootless)
        return states;

    for (int s = 0; s < screenInfo.numScreens; s++) {
        WindowPtr pRoot = screenInfo.screens[s]->root;
        QuartzAtomList supported;
        CARD32 active = None;

        if (!pRoot || !has_window_manager(pRoot))
            continue;
        QuartzReadAtoms(pRoot, xa_net_supported(), &supported);
        QuartzReadCard32(pRoot, xa_net_active_window(), XA_WINDOW, &active);

        /* dix keeps the top of the stacking order first. */
        for (WindowPtr pTop = pRoot->firstChild; pTop; pTop = pTop->nextSib) {
            X11AccessibilityWindowState *state;
            WindowPtr pClient;
            CARD32 wm_state;
            uint32_t native_id;

            if (!frame_native_id(pTop, &native_id) || [seen containsIndex:native_id])
                continue;
            /* The window manager's frame is override-redirect, but the client window in it never is. */
            pClient = find_client(pTop);
            if (!pClient || pClient->overrideRedirect ||
                !QuartzReadCard32(pClient, xa_wm_state(), xa_wm_state(), &wm_state))
                continue;
            if (wm_state != WM_STATE_NORMAL && wm_state != WM_STATE_ICONIC)
                continue;

            state = describe_window(pTop, pClient, native_id, wm_state, active, &supported, TRUE);
            if (state) {
                [seen addIndex:native_id];
                [states addObject:state];
            }
        }
    }
    return states;
}

/* Atoms whose change on a client window can change the snapshot. */
static Bool
is_client_atom(Atom atom)
{
    return atom == xa_wm_state() || atom == XA_WM_NAME || atom == xa_net_wm_name() ||
           atom == xa_wm_transient_for() || atom == xa_wm_protocols() || atom == xa_net_wm_window_type() ||
           atom == xa_net_wm_state() || atom == xa_net_wm_allowed_actions();
}

/* find_client() looks at most two levels below a top-level window, so a client window is at most three levels below
 * the root.
 */
static Bool
may_be_client_window(WindowPtr pWin)
{
    for (int depth = 0; depth < 3 && pWin->parent; depth++, pWin = pWin->parent)
        if (!pWin->parent->parent)
            return TRUE;
    return FALSE;
}

static void
property_state_callback(CallbackListPtr *pcbl, void *unused, void *calldata)
{
    PropertyStateRec *rec = calldata;
    Atom atom = rec->prop->propertyName;

    if (!rec->win->parent) {
        if (atom == xa_net_active_window() || atom == xa_net_supported())
            dirty = TRUE;
    } else if (is_client_atom(atom) && may_be_client_window(rec->win)) {
        dirty = TRUE;
    }
}

void
QuartzAccessibilityInit(void)
{
    /* dix frees the callback lists at each server reset. */
    AddCallback(&PropertyStateCallback, property_state_callback, NULL);

    [last_states release];
    last_states = nil;
    last_snapshot_ms = 0;
    dirty = TRUE;

    /* The main thread drops the elements of the previous generation. */
    X11ApplicationSetAccessibilityWindows(@[]);
}

void
QuartzAccessibilityWindowsChanged(void)
{
    dirty = TRUE;
}

void
QuartzAccessibilityFlush(void *pTimeout)
{
    CARD32 now, elapsed;

    if (!dirty)
        return;

    now = GetTimeInMillis();
    elapsed = now - last_snapshot_ms;
    if (last_snapshot_ms != 0 && elapsed < SNAPSHOT_INTERVAL_MS) {
        /* The poll timeout is already set when the block handlers run, so a timer does not shorten it. */
        AdjustWaitForDelay(pTimeout, SNAPSHOT_INTERVAL_MS - elapsed);
        return;
    }

    dirty = FALSE;
    last_snapshot_ms = now ? now : 1;
    @autoreleasepool {
        NSArray<X11AccessibilityWindowState *> * const states = build_snapshot();

        if ([states isEqualToArray:last_states])
            return;

        X11ApplicationSetAccessibilityWindows(states);
        [last_states release];
        last_states = [states retain];
    }
}

/* Finds the managed window with this frame, as the snapshot lists it, and reads its flags. */
static Bool
find_managed_window(uint32_t native_id, WindowPtr *pTopOut, WindowPtr *pClientOut, CARD32 *wm_state, uint32_t *flags)
{
    if (!XQuartzIsRootless)
        return FALSE;

    for (int s = 0; s < screenInfo.numScreens; s++) {
        WindowPtr pRoot = screenInfo.screens[s]->root;
        QuartzAtomList supported;
        CARD32 active = None;

        if (!pRoot || !has_window_manager(pRoot))
            continue;

        for (WindowPtr pTop = pRoot->firstChild; pTop; pTop = pTop->nextSib) {
            WindowPtr pClient;
            uint32_t id;

            if (!frame_native_id(pTop, &id) || id != native_id)
                continue;
            pClient = find_client(pTop);
            if (!pClient || pClient->overrideRedirect ||
                !QuartzReadCard32(pClient, xa_wm_state(), xa_wm_state(), wm_state))
                return FALSE;
            if (*wm_state != WM_STATE_NORMAL && *wm_state != WM_STATE_ICONIC)
                return FALSE;

            QuartzReadAtoms(pRoot, xa_net_supported(), &supported);
            QuartzReadCard32(pRoot, xa_net_active_window(), XA_WINDOW, &active);
            @autoreleasepool {
                X11AccessibilityWindowState * const state =
                    describe_window(pTop, pClient, native_id, *wm_state, active, &supported, FALSE);

                if (!state)
                    return FALSE;
                *flags = state.flags;
            }
            *pTopOut = pTop;
            *pClientOut = pClient;
            return TRUE;
        }
    }
    return FALSE;
}

/* Sends a format 32 client message as SendEvent does, to the window with the event mask given. */
static void
send_client_message(WindowPtr pDest, Mask mask, WindowPtr pAbout, Atom type, CARD32 l0, CARD32 l1, CARD32 l2,
                    CARD32 l3, CARD32 l4)
{
    xEvent ev;
    DeviceIntPtr dev = PickPointer(serverClient);

    if (!dev)
        return;

    memset(&ev, 0, sizeof(ev));
    ev.u.u.type = ClientMessage | 0x80;     /* SEND_EVENT_BIT, as for SendEvent */
    ev.u.u.detail = 32;
    ev.u.clientMessage.window = pAbout->drawable.id;
    ev.u.clientMessage.u.l.type = type;
    ev.u.clientMessage.u.l.longs0 = l0;
    ev.u.clientMessage.u.l.longs1 = l1;
    ev.u.clientMessage.u.l.longs2 = l2;
    ev.u.clientMessage.u.l.longs3 = l3;
    ev.u.clientMessage.u.l.longs4 = l4;
    DeliverEventsToWindow(dev, pDest, &ev, 1, mask, NullGrab);
}

/* EWMH source indication for a request from a pager */
#define EWMH_SOURCE_PAGER 2

/* _NET_MOVERESIZE_WINDOW flags: the values that the message sets, and the source */
#define EWMH_MOVERESIZE_X            (1 << 8)
#define EWMH_MOVERESIZE_Y            (1 << 9)
#define EWMH_MOVERESIZE_WIDTH        (1 << 10)
#define EWMH_MOVERESIZE_HEIGHT       (1 << 11)
#define EWMH_MOVERESIZE_SOURCE_PAGER (EWMH_SOURCE_PAGER << 12)

/* X protocol coordinates are 16 bits. The values come from AX clients, so clamp them before the arithmetic. */
#define MAX_FRAME_VALUE 32767

static int32_t
clamp_int32(int32_t value, int32_t minimum, int32_t maximum)
{
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

void
QuartzAccessibilityPerformAction(int action, uint32_t native_id, int32_t a, int32_t b)
{
    WindowPtr pTop, pClient, pRoot;
    uint32_t flags;
    CARD32 wm_state, now;
    Mask const wm_mask = SubstructureRedirectMask | SubstructureNotifyMask;

    if (!find_managed_window(native_id, &pTop, &pClient, &wm_state, &flags))
        return;

    pRoot = pTop->drawable.pScreen->root;
    UpdateCurrentTimeIf();
    now = currentTime.milliseconds;

    /* Raise on a minimized window restores it. quartz-wm then activates the window. */
    if (action == XQuartzAXActionRaise && wm_state == WM_STATE_ICONIC)
        action = XQuartzAXActionRestore;

    switch (action) {
    case XQuartzAXActionRaise:
        if (flags & XQuartzAXWindowCanRaise)
            send_client_message(pRoot, wm_mask, pClient, xa_net_active_window(), EWMH_SOURCE_PAGER, now, None, 0, 0);
        break;

    case XQuartzAXActionMinimize:
        if (wm_state == WM_STATE_NORMAL && (flags & XQuartzAXWindowCanMinimize))
            send_client_message(pRoot, wm_mask, pClient, xa_wm_change_state(), WM_STATE_ICONIC, 0, 0, 0, 0);
        break;

    case XQuartzAXActionRestore:
        /* The window manager redirects the map to a MapRequest and restores the window, as ICCCM 4.1.4 says. */
        if (wm_state == WM_STATE_ICONIC && !pClient->mapped)
            MapWindow(pClient, serverClient);
        break;

    case XQuartzAXActionClose: {
        QuartzAtomList supported, protocols;

        if (!(flags & XQuartzAXWindowCanClose))
            break;
        QuartzReadAtoms(pRoot, xa_net_supported(), &supported);
        QuartzReadAtoms(pClient, xa_wm_protocols(), &protocols);
        if (QuartzHasAtom(&supported, xa_net_close_window()))
            send_client_message(pRoot, wm_mask, pClient, xa_net_close_window(), now, EWMH_SOURCE_PAGER, 0, 0, 0);
        else if (QuartzHasAtom(&protocols, xa_wm_delete_window()))
            send_client_message(pClient, NoEventMask, pClient, xa_wm_protocols(), xa_wm_delete_window(), now, 0, 0,
                                0);
        break;
    }

    /* One _NET_MOVERESIZE_WINDOW message sets the parts that the action changes. With NorthWest gravity, x and y give
     * the top-left of the frame in root coordinates (ICCCM 4.1.2.3). The message sizes the client window, so take off
     * the decoration that the window manager adds.
     */
    case XQuartzAXActionMove:
    case XQuartzAXActionResize:
    case XQuartzAXActionMoveResize: {
        Bool const move = action != XQuartzAXActionResize;
        Bool const resize = action != XQuartzAXActionMove;
        uint32_t const needed = (move ? XQuartzAXWindowCanMove : 0) | (resize ? XQuartzAXWindowCanResize : 0);
        ScreenPtr pScreen = pTop->drawable.pScreen;
        int bw = wBorderWidth(pTop);
        CARD32 message_flags = NorthWestGravity | EWMH_MOVERESIZE_SOURCE_PAGER;
        int32_t x = 0, y = 0, width = 0, height = 0;

        if (wm_state != WM_STATE_NORMAL || (flags & needed) != needed)
            break;

        if (action == XQuartzAXActionMoveResize) {
            x = XQuartzAXPairFirst(a);
            y = XQuartzAXPairSecond(a);
            width = XQuartzAXPairFirst(b);
            height = XQuartzAXPairSecond(b);
        }
        else if (move) {
            x = a;
            y = b;
        }
        else {
            width = a;
            height = b;
        }

        if (move) {
            x = clamp_int32(x, -MAX_FRAME_VALUE, MAX_FRAME_VALUE) - (pScreen->x + darwinMainScreenX);
            y = clamp_int32(y, -MAX_FRAME_VALUE, MAX_FRAME_VALUE) - (pScreen->y + darwinMainScreenY);
            message_flags |= EWMH_MOVERESIZE_X | EWMH_MOVERESIZE_Y;
        }
        if (resize) {
            width = clamp_int32(width, 1, MAX_FRAME_VALUE) -
                    (pTop->drawable.width + 2 * bw - pClient->drawable.width);
            height = clamp_int32(height, 1, MAX_FRAME_VALUE) -
                     (pTop->drawable.height + 2 * bw - pClient->drawable.height);
            width = width > 1 ? width : 1;
            height = height > 1 ? height : 1;
            message_flags |= EWMH_MOVERESIZE_WIDTH | EWMH_MOVERESIZE_HEIGHT;
        }
        send_client_message(pRoot, wm_mask, pClient, xa_net_moveresize_window(), message_flags, x, y, width, height);
        break;
    }
    }
}
