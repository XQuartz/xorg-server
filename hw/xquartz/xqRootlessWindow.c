/*
 * Rootless window management
 */
/*
 * Copyright (c) 2001 Greg Parker. All Rights Reserved.
 * Copyright (c) 2002-2004 Torrey T. Lyons. All Rights Reserved.
 * Copyright (c) 2002 Apple Computer, Inc. All rights reserved.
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

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <stddef.h>             /* For NULL */
#include <limits.h>             /* For CHAR_BIT */
#include <assert.h>
#include <X11/Xatom.h>
#ifdef __APPLE__
#include <Xplugin.h>
#include "mi.h"
#include "pixmapstr.h"
#include "windowstr.h"
//#include <X11/extensions/applewm.h>
extern int xqMainScreenX, xqMainScreenY;
#endif
#include "fb.h"

#include "xqFrame.h"

#define XQ_SCREEN_TO_GLOBAL_X \
    (pScreen->x + xqGlobalOffsetX)
#define XQ_SCREEN_TO_GLOBAL_Y \
    (pScreen->y + xqGlobalOffsetY)

#define XQ_DEFINE_ATOM_HELPER(func,atom_name)                      \
  static Atom func (void) {                                       \
    static unsigned int generation = 0;                             \
    static Atom atom;                                           \
    if (generation != serverGeneration) {                       \
      generation = serverGeneration;                          \
      atom = MakeAtom (atom_name, strlen (atom_name), TRUE);  \
    }                                                           \
    return atom;                                                \
  }

XQ_DEFINE_ATOM_HELPER(xa_native_window_id, "_NATIVE_WINDOW_ID")

static Bool windows_hidden;

// TODO - abstract xp functions

#ifdef __APPLE__

void
xqNativeWindowStateChanged(WindowPtr pWin, unsigned int state)
{
    XQWindowRec *winRec;

    if (pWin == NULL)
        return;

    winRec = XQ_WIN_REC(pWin);
    if (winRec == NULL)
        return;

    winRec->is_offscreen = ((state & XP_WINDOW_STATE_OFFSCREEN) != 0);
    winRec->is_obscured = ((state & XP_WINDOW_STATE_OBSCURED) != 0);
    pWin->unhittable = winRec->is_offscreen;
}

void
xqNativeWindowMoved(WindowPtr pWin)
{
    xp_box bounds;
    int sx, sy, err;
    XID vlist[2];
    Mask mask;
    ClientPtr pClient;
    XQWindowRec *winRec;

    if (pWin == NULL)
        return;

    winRec = XQ_WIN_REC(pWin);
    if (winRec == NULL)
        return;

    // The bounds below are the frame position, which a pending resize has not applied.
    xqFlushPendingResize(winRec);

    if (xp_get_window_bounds(winRec->wid, &bounds) != Success)
        return;

    sx = pWin->drawable.pScreen->x + xqMainScreenX;
    sy = pWin->drawable.pScreen->y + xqMainScreenY;

    /* Fake up a ConfigureWindow packet to resize the window to the current bounds. */
    vlist[0] = (INT16) bounds.x1 - sx;
    vlist[1] = (INT16) bounds.y1 - sy;
    mask = CWX | CWY;

    /* pretend we're the owner of the window! */
    err =
        dixLookupClient(&pClient, pWin->drawable.id, serverClient,
                        DixUnknownAccess);
    if (err != Success) {
        ErrorF("xqNativeWindowMoved(): Failed to lookup window: 0x%x\n",
               (unsigned int) pWin->drawable.id);
        return;
    }

    /* Don't want to do anything to the physical window (avoids
       notification-response feedback loops) */

    xqNoConfigureWindow = TRUE;
    ConfigureWindow(pWin, mask, vlist, pClient);
    xqNoConfigureWindow = FALSE;
}

#endif                          /* __APPLE__ */

/*
 * xqCreateWindow
 *  For now, don't create a physical window until either the window is
 *  realized, or we really need it (e.g. to attach VRAM surfaces to).
 *  Do reset the window size so it's not clipped by the root window.
 */
Bool
xqCreateWindow(WindowPtr pWin)
{
    Bool result;
    RegionRec saveRoot;

    XQ_SET_WIN_REC(pWin, NULL);
    dixSetPrivate(&pWin->devPrivates, xqWindowOldPixmapPrivateKey, NULL);

    XQ_SCREEN_UNWRAP(pWin->drawable.pScreen, CreateWindow);

    if (!XQ_IS_ROOT(pWin)) {
        /* win/border size set by DIX, not by wrapped CreateWindow, so
           correct it here. Don't XQ_HUGE_ROOT when pWin is the root! */

        XQ_HUGE_ROOT(pWin);
        SetWinSize(pWin);
        SetBorderSize(pWin);
    }

    result = pWin->drawable.pScreen->CreateWindow(pWin);

    if (pWin->parent) {
        XQ_NORMAL_ROOT(pWin);
    }

    XQ_SCREEN_WRAP(pWin->drawable.pScreen, CreateWindow);

    return result;
}

/*
 * xqDestroyWindowFrame
 *  Destroy the physical window associated with the given window.
 */
static void
xqDestroyWindowFrame(WindowPtr pWin, XQWindowPtr winRec)
{
    /* Xplugin cannot destroy a frame that is locked for drawing. The block handler releases the lock only
     * after damage arms a redisplay, and a frame locked after its window was unrealized (see xqSourceValidate())
     * queues no damage.
     */
    xqStopDrawingFrame(winRec, FALSE);

    xqFrameDestroy(winRec->wid);
    free(winRec);
    XQ_SET_WIN_REC(pWin, NULL);
}

/*
 * xqDestroyWindow
 *  Destroy the physical window associated with the given window.
 */
Bool
xqDestroyWindow(WindowPtr pWin)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    Bool result;

    if (winRec != NULL) {
        xqDestroyWindowFrame(pWin, winRec);
    }

    XQ_SCREEN_UNWRAP(pWin->drawable.pScreen, DestroyWindow);
    result = pWin->drawable.pScreen->DestroyWindow(pWin);
    XQ_SCREEN_WRAP(pWin->drawable.pScreen, DestroyWindow);

    return result;
}

static Bool
xqGetShape(WindowPtr pWin, RegionPtr pShape)
{
    if (wBoundingShape(pWin) == NULL)
        return FALSE;

    /* wBoundingShape is relative to *inner* origin of window.
       Translate by borderWidth to get the outside-relative position. */

    RegionNull(pShape);
    RegionCopy(pShape, wBoundingShape(pWin));
    RegionTranslate(pShape, pWin->borderWidth, pWin->borderWidth);

    return TRUE;
}

/*
 * xqReshapeWindowFrame
 *  Set the frame shape.
 */
static void
xqReshapeWindowFrame(WindowPtr pWin)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    RegionRec newShape;
    RegionPtr pShape;

    // If the window is not yet framed, do nothing
    if (winRec == NULL)
        return;

    if (XQ_IS_ROOT(pWin))
        return;

    xqStopDrawing(pWin, FALSE);
    xqFlushPendingResize(winRec);

    pShape = xqGetShape(pWin, &newShape) ? &newShape : NULL;

#ifdef XQ_DEBUG
    XQ_DEBUG_MSG("reshaping...");
    if (pShape != NULL) {
        XQ_DEBUG_MSG("numrects %d, extents %d %d %d %d ",
                     RegionNumRects(&newShape),
                     newShape.extents.x1, newShape.extents.y1,
                     newShape.extents.x2, newShape.extents.y2);
    }
    else {
        XQ_DEBUG_MSG("no shape ");
    }
#endif

    xqFrameReshape(winRec->wid, pShape);

    if (pShape != NULL)
        RegionUninit(&newShape);
}

/*
 * xqSetShape
 *  Shape is usually set before a window is mapped and the window will
 *  not have a frame associated with it. In this case, the frame will be
 *  shaped when the window is framed.
 */
void
xqSetShape(WindowPtr pWin, int kind)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;

    XQ_SCREEN_UNWRAP(pScreen, SetShape);
    pScreen->SetShape(pWin, kind);
    XQ_SCREEN_WRAP(pScreen, SetShape);

    xqReshapeWindowFrame(pWin);
}

/* Disallow ParentRelative background on top-level windows
   because the root window doesn't really have the right background.
 */
Bool
xqChangeWindowAttributes(WindowPtr pWin, unsigned long vmask)
{
    Bool result;
    ScreenPtr pScreen = pWin->drawable.pScreen;

    XQ_DEBUG_MSG("change window attributes start ");

    XQ_SCREEN_UNWRAP(pScreen, ChangeWindowAttributes);
    result = pScreen->ChangeWindowAttributes(pWin, vmask);
    XQ_SCREEN_WRAP(pScreen, ChangeWindowAttributes);

    if (XQ_WIN_REC(pWin)) {
        // disallow ParentRelative background state
        if (pWin->backgroundState == ParentRelative) {
            XID pixel = 0;

            ChangeWindowAttributes(pWin, CWBackPixel, &pixel, serverClient);
        }
    }

    XQ_DEBUG_MSG("change window attributes end\n");
    return result;
}

/*
 * xqPositionWindow
 *  This is a hook for when DIX moves or resizes a window.
 *  Update the frame position now although the physical window is moved
 *  in xqMoveWindow. (x, y) are *inside* position. After this,
 *  mi and fb are expecting the pixmap to be at the new location.
 */
Bool
xqPositionWindow(WindowPtr pWin, int x, int y)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    Bool result;

    XQ_DEBUG_MSG("positionwindow start (win %p (%lu) @ %i, %i)\n", pWin, xqWindowID(pWin), x, y);

    if (winRec) {
        if (winRec->is_drawing) {
            // Reset frame's pixmap and move it to the new position.
            int bw = wBorderWidth(pWin);

            winRec->pixmap->devPrivate.ptr = winRec->pixelData;
            XQ_SET_PIXMAP_BASE_TO_SCREEN(winRec->pixmap, x - bw, y - bw);
        }
    }

    XQ_SCREEN_UNWRAP(pScreen, PositionWindow);
    result = pScreen->PositionWindow(pWin, x, y);
    XQ_SCREEN_WRAP(pScreen, PositionWindow);

    XQ_DEBUG_MSG("positionwindow end\n");
    return result;
}

/*
 * xqInitWindowFrame
 *  Initialize some basic attributes of the frame. Note that winRec
 *  may already have valid data in it, so don't overwrite anything
 *  valuable.
 */
static void
xqInitWindowFrame(WindowPtr pWin, XQWindowRec * winRec)
{
    DrawablePtr d = &pWin->drawable;
    int bw = wBorderWidth(pWin);

    winRec->win = pWin;

    winRec->x = d->x - bw;
    winRec->y = d->y - bw;
    winRec->width = d->width + 2 * bw;
    winRec->height = d->height + 2 * bw;
    winRec->borderWidth = bw;
}

/*
 * xqEnsureWindowFrame
 *  Make sure the given window is framed. If the window doesn't have a
 *  physical window associated with it, attempt to create one. If that
 *  is unsuccessful, return NULL.
 */
static XQWindowRec *
xqEnsureWindowFrame(WindowPtr pWin)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    XQWindowRec *winRec;
    RegionRec shape;
    RegionPtr pShape = NULL;

    if (XQ_WIN_REC(pWin) != NULL)
        return XQ_WIN_REC(pWin);

    if (!XQ_IS_TOP_LEVEL(pWin) && !XQ_IS_ROOT(pWin))
        return NULL;

    if (pWin->drawable.class != InputOutput)
        return NULL;

    winRec = malloc(sizeof(XQWindowRec));

    if (!winRec)
        return NULL;

    xqInitWindowFrame(pWin, winRec);

    winRec->is_drawing = FALSE;
    winRec->is_reorder_pending = FALSE;
    winRec->is_resize_pending = FALSE;
    winRec->pixmap = NULL;
    winRec->wid = 0;
    winRec->level = 0;

    XQ_SET_WIN_REC(pWin, winRec);

    // Set the frame's shape if the window is shaped
    if (xqGetShape(pWin, &shape))
        pShape = &shape;

    XQ_DEBUG_MSG("creating frame ");

    if (!xqFrameCreate(winRec, pScreen,
                       winRec->x + XQ_SCREEN_TO_GLOBAL_X,
                       winRec->y + XQ_SCREEN_TO_GLOBAL_Y,
                       pShape)) {
        XQ_DEBUG_MSG("xqFrameCreate failed!\n");
        free(winRec);
        XQ_SET_WIN_REC(pWin, NULL);
        if (pShape != NULL)
            RegionUninit(&shape);
        return NULL;
    }

    if (pWin->drawable.depth == 8)
        xqFlushWindowColormap(pWin);

    if (pShape != NULL)
        RegionUninit(&shape);

    return winRec;
}

/*
 * xqRealizeWindow
 *  The frame is usually created here and not in CreateWindow so that
 *  windows do not eat memory until they are realized.
 */
Bool
xqRealizeWindow(WindowPtr pWin)
{
    Bool result;
    RegionRec saveRoot;
    ScreenPtr pScreen = pWin->drawable.pScreen;

    XQ_DEBUG_MSG("realizewindow start (win %p (%lu)) ", pWin, xqWindowID(pWin));

    if ((XQ_IS_TOP_LEVEL(pWin) && pWin->drawable.class == InputOutput)) {
        XQWindowRec *winRec;

        winRec = xqEnsureWindowFrame(pWin);
        if (winRec == NULL) {
            /*
             * RealizeTree marks the window viewable and ignores this return value. The window then draws into the
             * screen pixmap, whose clips are bounded, and nothing shows it on screen.
             */
            ErrorF("rootless: no frame for window %p; it will not be shown\n",
                   pWin);
            return FALSE;
        }

        winRec->is_reorder_pending = TRUE;
        xqFlushPendingResize(winRec);

        XQ_DEBUG_MSG("Top level window ");

        // Disallow ParentRelative background state on top-level windows.
        // This might have been set before the window was mapped.
        if (pWin->backgroundState == ParentRelative) {
            XID pixel = 0;

            ChangeWindowAttributes(pWin, CWBackPixel, &pixel, serverClient);
        }
    }

    if (!XQ_IS_ROOT(pWin))
        XQ_HUGE_ROOT(pWin);
    XQ_SCREEN_UNWRAP(pScreen, RealizeWindow);
    result = pScreen->RealizeWindow(pWin);
    XQ_SCREEN_WRAP(pScreen, RealizeWindow);
    if (!XQ_IS_ROOT(pWin))
        XQ_NORMAL_ROOT(pWin);

    XQ_DEBUG_MSG("realizewindow end\n");
    return result;
}

/*
 * xqFrameForWindow
 *  Returns the frame ID for the physical window displaying the given window.
 *  If CREATE is true and the window has no frame, attempt to create one.
 */
xp_window_id
xqFrameForWindow(WindowPtr pWin, Bool create)
{
    WindowPtr pTopWin;
    XQWindowRec *winRec;

    pTopWin = xqTopLevelParent(pWin);
    if (pTopWin == NULL)
        return 0;

    winRec = XQ_WIN_REC(pTopWin);

    if (winRec == NULL && create && pWin->drawable.class == InputOutput) {
        winRec = xqEnsureWindowFrame(pTopWin);
    }

    if (winRec == NULL)
        return 0;

    // Callers pass the frame to Xplugin, so it needs its real size.
    xqFlushPendingResize(winRec);

    return winRec->wid;
}

/*
 * xqUnrealizeWindow
 *  Unmap the physical window.
 */
Bool
xqUnrealizeWindow(WindowPtr pWin)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    Bool result;

    XQ_DEBUG_MSG("unrealizewindow start ");

    if (winRec) {
        xqStopDrawing(pWin, FALSE);

        xqFrameUnmap(winRec->wid);

        winRec->is_reorder_pending = FALSE;
    }

    XQ_SCREEN_UNWRAP(pScreen, UnrealizeWindow);
    result = pScreen->UnrealizeWindow(pWin);
    XQ_SCREEN_WRAP(pScreen, UnrealizeWindow);

    XQ_DEBUG_MSG("unrealizewindow end\n");
    return result;
}

/*
 * xqReorderWindow
 *  Reorder the frame associated with the given window so that it's
 *  physically above the window below it in the X stacking order.
 */
void
xqReorderWindow(WindowPtr pWin)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);

    if (pWin->realized && winRec != NULL && !winRec->is_reorder_pending &&
        !windows_hidden) {
        WindowPtr newPrevW;
        XQWindowRec *newPrev;
        xp_window_id newPrevID;

        /* Check if the frame code wants the frame to not be reordered
           even though the X11 window is restacked. This can be useful if
           frames are ordered-in with animation so that the reordering is not
           done until the animation is complete. */
        if (!xqFrameDoReorderWindow(winRec))
            return;

        xqStopDrawing(pWin, FALSE);

        /* Find the next window above this one that has a mapped frame.
         * Only include cases where the windows are in the same category of
         * hittability to ensure offscreen windows don't get restacked
         * relative to onscreen ones (but that the offscreen ones maintain
         * their stacking order if they are explicitly asked to Reorder).
         */

        newPrevW = pWin->prevSib;
        while (newPrevW &&
               (XQ_WIN_REC(newPrevW) == NULL || !newPrevW->realized ||
                newPrevW->unhittable != pWin->unhittable))
            newPrevW = newPrevW->prevSib;

        newPrev = newPrevW != NULL ? XQ_WIN_REC(newPrevW) : NULL;
        newPrevID = newPrev != NULL ? newPrev->wid : 0;

        /* If it exists, reorder the frame above us first. */

        if (newPrev && newPrev->is_reorder_pending) {
            newPrev->is_reorder_pending = FALSE;
            xqReorderWindow(newPrevW);
        }

        xqFrameRestack(winRec->wid, newPrevID);
    }
}

/* Set while DIX moves or resizes a window. DIX then reports a restack even when the X order did not change. */
static Bool xqMovingWindow;

/*
 * xqRestackWindow
 *  This is a hook for when DIX changes the window stacking order.
 *  The window has already been inserted into its new position in the
 *  DIX window stack. We need to change the order of the physical
 *  window to match.
 */
void
xqRestackWindow(WindowPtr pWin, WindowPtr pOldNextSib)
{
    RegionRec saveRoot;
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    ScreenPtr pScreen = pWin->drawable.pScreen;

    XQ_DEBUG_MSG("restackwindow start ");
    if (winRec)
        XQ_DEBUG_MSG("restack top level \n");

    XQ_HUGE_ROOT(pWin);
    XQ_SCREEN_UNWRAP(pScreen, RestackWindow);

    if (pScreen->RestackWindow)
        pScreen->RestackWindow(pWin, pOldNextSib);

    XQ_SCREEN_WRAP(pScreen, RestackWindow);
    XQ_NORMAL_ROOT(pWin);

    /* A move does not change the order of the frames, and a reorder would raise the frame above other applications. */
    if (winRec && pWin->viewable && !(xqMovingWindow && pWin->nextSib == pOldNextSib)) {
        xqReorderWindow(pWin);
    }

    XQ_DEBUG_MSG("restackwindow end\n");
}

/*
 * Specialized window copy procedures
 */

// Globals needed during window resize and move.
static CopyWindowProcPtr gResizeOldCopyWindowProc = NULL;

/*
 * xqNoCopyWindow
 *  CopyWindow() that doesn't do anything. For MoveWindow() of
 *  top-level windows.
 */
static void
xqNoCopyWindow(WindowPtr pWin, DDXPointRec ptOldOrg, RegionPtr prgnSrc)
{
    // some code expects the region to be translated
    int dx = ptOldOrg.x - pWin->drawable.x;
    int dy = ptOldOrg.y - pWin->drawable.y;

    XQ_DEBUG_MSG("xqNoCopyWindow ");

    RegionTranslate(prgnSrc, -dx, -dy);
}

/*
 * xqCopyWindow
 *  Update *new* location of window. Old location is redrawn with
 *  PaintWindow. Cloned from fbCopyWindow.
 *  The original always draws on the root pixmap, which we don't have.
 *  Instead, draw on the parent window's pixmap.
 */
void
xqCopyWindow(WindowPtr pWin, DDXPointRec ptOldOrg, RegionPtr prgnSrc)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RegionRec rgnDst;
    int dx, dy;
    BoxPtr extents;
    int area;

    XQ_DEBUG_MSG("copywindowFB start (win %p (%lu)) ", pWin, xqWindowID(pWin));

    XQ_SCREEN_UNWRAP(pScreen, CopyWindow);

    dx = ptOldOrg.x - pWin->drawable.x;
    dy = ptOldOrg.y - pWin->drawable.y;
    RegionTranslate(prgnSrc, -dx, -dy);

    RegionNull(&rgnDst);
    RegionIntersect(&rgnDst, &pWin->borderClip, prgnSrc);

    extents = RegionExtents(&rgnDst);
    area = (extents->x2 - extents->x1) * (extents->y2 - extents->y1);

    /* If the area exceeds threshold, use the accelerated version. */
    if (area > xqCopyWindowThreshold) {
        XQWindowRec *winRec;
        WindowPtr top;

        top = xqTopLevelParent(pWin);
        if (top == NULL) {
            XQ_DEBUG_MSG("no parent\n");
            goto out;
        }

        winRec = XQ_WIN_REC(top);
        if (winRec == NULL) {
            XQ_DEBUG_MSG("not framed\n");
            goto out;
        }

        /* Move region to window local coords */
        RegionTranslate(&rgnDst, -winRec->x, -winRec->y);

        xqStopDrawing(pWin, FALSE);

        xqFrameCopyWindow(winRec->wid,
                          RegionNumRects(&rgnDst),
                          RegionRects(&rgnDst), dx, dy);
    }
    else {
        xqStartDrawing(pWin);

        PixmapPtr pPixmap = pScreen->GetWindowPixmap(pWin);
        DrawablePtr pDrawable = &pPixmap->drawable;

        if (pPixmap->screen_x || pPixmap->screen_y) {
            RegionTranslate(&rgnDst, -pPixmap->screen_x, -pPixmap->screen_y);
        }

        miCopyRegion(pDrawable, pDrawable,
                     0, &rgnDst, dx, dy, fbCopyWindowProc, 0, 0);

        /* xqDamageRegion() wants global coordinates */
        if (pPixmap->screen_x || pPixmap->screen_y) {
            RegionTranslate(&rgnDst, pPixmap->screen_x, pPixmap->screen_y);
        }

        xqDamageRegion(pWin, &rgnDst);
    }

 out:
    RegionUninit(&rgnDst);
    fbValidateDrawable(&pWin->drawable);

    XQ_SCREEN_WRAP(pScreen, CopyWindow);

    XQ_DEBUG_MSG("copywindowFB end\n");
}

void
xqPaintWindow(WindowPtr pWin, RegionPtr prgn, int what)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;

    if (xqIsFramedWindow(pWin)) {
        xqStartDrawing(pWin);
        xqDamageRegion(pWin, prgn);

        if (pWin->backgroundState == ParentRelative) {
            if ((what == PW_BACKGROUND) ||
                (what == PW_BORDER && !pWin->borderIsPixel))
                xqSetPixmapOfAncestors(pWin);
        }
    }

    XQ_SCREEN_UNWRAP(pScreen, PaintWindow);
    pScreen->PaintWindow(pWin, prgn, what);
    XQ_SCREEN_WRAP(pScreen, PaintWindow);
}

/*
 * Window resize procedures
 */

enum {
    XQ_WIDTH_SMALLER = 1,
    XQ_HEIGHT_SMALLER = 2,
};

/*
 * ResizeWeighting
 *  Choose gravity to avoid local copies. Do that by looking for
 *  a corner that doesn't move _relative to the screen_.
 */
static inline unsigned int
ResizeWeighting(int oldX1, int oldY1, int oldX2, int oldY2, int oldBW,
                int newX1, int newY1, int newX2, int newY2, int newBW)
{
    if (newBW != oldBW)
        return XQ_GRAVITY_NONE;

    if (newX1 == oldX1 && newY1 == oldY1)
        return XQ_GRAVITY_NORTH_WEST;
    else if (newX1 == oldX1 && newY2 == oldY2)
        return XQ_GRAVITY_SOUTH_WEST;
    else if (newX2 == oldX2 && newY2 == oldY2)
        return XQ_GRAVITY_SOUTH_EAST;
    else if (newX2 == oldX2 && newY1 == oldY1)
        return XQ_GRAVITY_NORTH_EAST;
    else
        return XQ_GRAVITY_NORTH_WEST;
}

/*
 * xqFlushPendingResize
 *  Apply a frame size recorded with is_resize_pending. Call it before any use of winRec->wid that depends on the
 *  frame size. Move, restack, unmap, and destroy do not depend on it. The frame is unrealized and has no contents
 *  to keep, so no gravity is needed.
 */
void
xqFlushPendingResize(XQWindowRec *winRec)
{
    ScreenPtr pScreen;

    if (!winRec->is_resize_pending)
        return;

    pScreen = winRec->win->drawable.pScreen;
    winRec->is_resize_pending = FALSE;
    xqFrameResize(winRec->wid, pScreen,
                  winRec->x + XQ_SCREEN_TO_GLOBAL_X,
                  winRec->y + XQ_SCREEN_TO_GLOBAL_Y,
                  winRec->width, winRec->height,
                  XQ_GRAVITY_NONE);
}

/*
 * StartFrameResize
 *  Prepare to resize a top-level window. The old window's pixels are
 *  saved and Xplugin is told to change the window size.
 *  An unrealized window only records the size, and Xplugin is told later.
 *  (x,y,w,h) is outer frame of window (outside border)
 */
static void
StartFrameResize(WindowPtr pWin, Bool gravity,
                 int oldX, int oldY, int oldW, int oldH, int oldBW,
                 int newX, int newY, int newW, int newH, int newBW)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    XQWindowRec *winRec = XQ_WIN_REC(pWin);

    unsigned int weight;

    /* An unrealized window shows nothing. Defer xqFrameResize and the lock, which block on the main thread.
       A drawing frame is locked, so it resizes now. */
    Bool defer = !pWin->realized && !winRec->is_drawing;

    /* Decide which resize weighting to use */
    weight = ResizeWeighting(oldX, oldY, oldW, oldH, oldBW,
                             newX, newY, newW, newH, newBW);

    XQ_DEBUG_MSG("RESIZE TOPLEVEL WINDOW with gravity %i ", gravity);
    XQ_DEBUG_MSG("%d %d %d %d %d   %d %d %d %d %d\n",
                 oldX, oldY, oldW, oldH, oldBW, newX, newY, newW, newH, newBW);

    if (!defer)
        xqRedisplay(pWin);

    winRec->x = newX;
    winRec->y = newY;
    winRec->width = newW;
    winRec->height = newH;
    winRec->borderWidth = newBW;

    if (defer) {
        winRec->is_resize_pending = TRUE;
    } else {
        winRec->is_resize_pending = FALSE;

        xqFrameResize(winRec->wid, pScreen,
                      newX + XQ_SCREEN_TO_GLOBAL_X,
                      newY + XQ_SCREEN_TO_GLOBAL_Y,
                      newW, newH, weight);

        xqStartDrawing(pWin);
    }

    /* Use custom CopyWindow when moving gravity bits around
       ResizeWindow assumes the old window contents are in the same
       pixmap, but here they're in deathPix instead. */

    if (gravity) {
        gResizeOldCopyWindowProc = pScreen->CopyWindow;
        pScreen->CopyWindow = xqNoCopyWindow;
    }
}

static void
FinishFrameResize(WindowPtr pWin, Bool gravity, int oldX, int oldY,
                  unsigned int oldW, unsigned int oldH, unsigned int oldBW,
                  int newX, int newY, unsigned int newW, unsigned int newH,
                  unsigned int newBW)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;

    /* Redraw everything. FIXME: there must be times when we don't need
       to do this. Perhaps when top-left weighting and no gravity? */

    xqDamageRect(pWin, -newBW, -newBW, newW, newH);

    if (gravity) {
        pScreen->CopyWindow = gResizeOldCopyWindowProc;
    }
}

/*
 * xqMoveWindow
 *  If kind==VTOther, window border is resizing (and borderWidth is
 *  already changed!!@#$)  This case works like window resize, not move.
 */
void
xqMoveWindow(WindowPtr pWin, int x, int y, WindowPtr pSib, VTKind kind)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    ScreenPtr pScreen = pWin->drawable.pScreen;
    CopyWindowProcPtr oldCopyWindowProc = NULL;
    int oldX = 0, oldY = 0, newX = 0, newY = 0;
    unsigned int oldW = 0, oldH = 0, oldBW = 0;
    unsigned int newW = 0, newH = 0, newBW = 0;
    RegionRec saveRoot;

    XQ_DEBUG_MSG("movewindow start \n");

    if (winRec) {
        if (kind == VTMove) {
            oldX = winRec->x;
            oldY = winRec->y;
            xqRedisplay(pWin);
            xqStartDrawing(pWin);
        }
        else {
            XQ_DEBUG_MSG("movewindow border resizing ");

            oldBW = winRec->borderWidth;
            oldX = winRec->x;
            oldY = winRec->y;
            oldW = winRec->width;
            oldH = winRec->height;

            newBW = wBorderWidth(pWin);
            newX = x;
            newY = y;
            newW = pWin->drawable.width + 2 * newBW;
            newH = pWin->drawable.height + 2 * newBW;

            StartFrameResize(pWin, FALSE,
                             oldX, oldY, oldW, oldH, oldBW,
                             newX, newY, newW, newH, newBW);
        }
    }

    XQ_HUGE_ROOT(pWin);
    XQ_SCREEN_UNWRAP(pScreen, MoveWindow);

    if (winRec) {
        oldCopyWindowProc = pScreen->CopyWindow;
        pScreen->CopyWindow = xqNoCopyWindow;
    }
    xqMovingWindow = TRUE;
    pScreen->MoveWindow(pWin, x, y, pSib, kind);
    xqMovingWindow = FALSE;
    if (winRec) {
        pScreen->CopyWindow = oldCopyWindowProc;
    }

    XQ_NORMAL_ROOT(pWin);
    XQ_SCREEN_WRAP(pScreen, MoveWindow);

    if (winRec) {
        if (kind == VTMove) {
            winRec->x = x;
            winRec->y = y;
            xqStopDrawing(pWin, FALSE);
            xqFrameMove(winRec->wid, pScreen,
                        x + XQ_SCREEN_TO_GLOBAL_X,
                        y + XQ_SCREEN_TO_GLOBAL_Y);
        }
        else {
            FinishFrameResize(pWin, FALSE,
                              oldX, oldY, oldW, oldH, oldBW,
                              newX, newY, newW, newH, newBW);
        }
    }

    XQ_DEBUG_MSG("movewindow end\n");
}

/*
 * xqResizeWindow
 *  Note: (x, y, w, h) as passed to this procedure don't match the frame
 *  definition. (x,y) is corner of very outer edge, *outside* border.
 *  w,h is width and height *inside* border, *ignoring* border width.
 *  The rect (x, y, w, h) doesn't mean anything. (x, y, w+2*bw, h+2*bw)
 *  is total rect and (x+bw, y+bw, w, h) is inner rect.
 */
void
xqResizeWindow(WindowPtr pWin, int x, int y,
               unsigned int w, unsigned int h, WindowPtr pSib)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    ScreenPtr pScreen = pWin->drawable.pScreen;
    int oldX = 0, oldY = 0, newX = 0, newY = 0;
    unsigned int oldW = 0, oldH = 0, oldBW = 0, newW = 0, newH = 0, newBW = 0;
    RegionRec saveRoot;

    XQ_DEBUG_MSG("resizewindow start (win %p (%lu)) ", pWin, xqWindowID(pWin));

    if (pWin->parent) {
        if (winRec) {
            oldBW = winRec->borderWidth;
            oldX = winRec->x;
            oldY = winRec->y;
            oldW = winRec->width;
            oldH = winRec->height;

            newBW = oldBW;
            newX = x;
            newY = y;
            newW = w + 2 * newBW;
            newH = h + 2 * newBW;

            StartFrameResize(pWin, TRUE,
                             oldX, oldY, oldW, oldH, oldBW,
                             newX, newY, newW, newH, newBW);
        }

        XQ_HUGE_ROOT(pWin);
        XQ_SCREEN_UNWRAP(pScreen, ResizeWindow);
        xqMovingWindow = TRUE;
        pScreen->ResizeWindow(pWin, x, y, w, h, pSib);
        xqMovingWindow = FALSE;
        XQ_SCREEN_WRAP(pScreen, ResizeWindow);
        XQ_NORMAL_ROOT(pWin);

        if (winRec) {
            FinishFrameResize(pWin, TRUE,
                              oldX, oldY, oldW, oldH, oldBW,
                              newX, newY, newW, newH, newBW);
        }
    }
    else {
        /* Special case for resizing the root window */
        BoxRec box;

        /* Xplugin rejects a resize of a locked frame. Flush first, because the pending damage uses the old
         * geometry.
         */
        if (winRec)
            xqStopDrawingFrame(winRec, TRUE);

        pWin->drawable.x = x;
        pWin->drawable.y = y;
        pWin->drawable.width = w;
        pWin->drawable.height = h;

        /* xqRepositionWindow() and xqDamageRegion() use the frame record, and nothing else updates it
         * here.
         */
        if (winRec)
            xqInitWindowFrame(pWin, winRec);

        box.x1 = x;
        box.y1 = y;
        box.x2 = x + w;
        box.y2 = y + h;
        RegionUninit(&pWin->winSize);
        RegionInit(&pWin->winSize, &box, 1);
        RegionCopy(&pWin->borderSize, &pWin->winSize);
        RegionCopy(&pWin->clipList, &pWin->winSize);
        RegionCopy(&pWin->borderClip, &pWin->winSize);

        if (winRec) {
            xqFrameResize(winRec->wid, pScreen,
                          x + XQ_SCREEN_TO_GLOBAL_X,
                          y + XQ_SCREEN_TO_GLOBAL_Y,
                          w, h, XQ_GRAVITY_NONE);
        }

        miSendExposures(pWin, &pWin->borderClip,
                        pWin->drawable.x, pWin->drawable.y);
    }

    XQ_DEBUG_MSG("resizewindow end\n");
}

/*
 * xqRepositionWindow
 *  Called when a window needs to be repositioned to
 *  its correct location on the screen. This routine is typically needed
 *  due to changes in the underlying window system, such as a screen layout
 *  change.
 */
void
xqRepositionWindow(WindowPtr pWin)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    ScreenPtr pScreen = pWin->drawable.pScreen;

    if (winRec == NULL)
        return;

    xqStopDrawing(pWin, FALSE);
    xqFrameMove(winRec->wid, pScreen,
                winRec->x + XQ_SCREEN_TO_GLOBAL_X,
                winRec->y + XQ_SCREEN_TO_GLOBAL_Y);

    xqReorderWindow(pWin);
}

/*
 * xqMoveWindowFrame
 *  Move the frame of a window to its correct location on the screen, and leave its place in the stacking order alone.
 *  A change of the displays moves frames, and restacking them would raise them above the windows of other applications.
 */
void
xqMoveWindowFrame(WindowPtr pWin)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    ScreenPtr pScreen = pWin->drawable.pScreen;

    if (winRec == NULL)
        return;

    xqStopDrawing(pWin, FALSE);
    xqFrameMove(winRec->wid, pScreen,
                winRec->x + XQ_SCREEN_TO_GLOBAL_X,
                winRec->y + XQ_SCREEN_TO_GLOBAL_Y);
}

/*
 * xqReparentWindow
 *  Called after a window has been reparented. Generally windows are not
 *  framed until they are mapped. However, a window may be framed early by the
 *  Xplugin code calling xqFrameForWindow. (e.g. this could be needed
 *  to attach a VRAM surface to it.) If the window is subsequently reparented
 *  by the window manager before being mapped, we need to give the frame to
 *  the new top-level window.
 */
void
xqReparentWindow(WindowPtr pWin, WindowPtr pPriorParent)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    WindowPtr pTopWin;

    /* A window that left a drawing frame still holds that frame's pixmap, and the frame's own restore walk no longer
     * reaches it.
     */
    if (!XQ_IS_ROOT(pPriorParent)) {
        WindowPtr pOldTop = xqTopLevelParent(pPriorParent);
        XQWindowRec *oldRec = pOldTop ? XQ_WIN_REC(pOldTop) : NULL;

        if (oldRec != NULL && oldRec->is_drawing && xqTopLevelParent(pWin) != pOldTop)
            xqRestoreSubtreePixmaps(pWin, oldRec);
    }

    /* Check that window is not top-level now, but used to be. */
    if (XQ_IS_ROOT(pWin) || XQ_IS_ROOT(pWin->parent)
        || XQ_IS_TOP_LEVEL(pWin) || winRec == NULL) {
        goto out;
    }

    /* If the formerly top-level window has a frame, we want to give the
       frame to its new top-level parent. If we can't do that, we'll just
       have to jettison it... */

    pTopWin = xqTopLevelParent(pWin);
    assert(pTopWin != pWin);

    pWin->unhittable = FALSE;

    DeleteProperty(serverClient, pWin, xa_native_window_id());

    if (XQ_WIN_REC(pTopWin) != NULL) {
        /* We're screwed. */
        xqDestroyWindowFrame(pWin, winRec);
    }
    else {
        /* Flush while the damage still matches winRec's geometry, which xqInitWindowFrame() changes below. The
         * Xplugin rejects a resize on a locked frame.
         */
        xqStopDrawingFrame(winRec, TRUE);

        if (!pTopWin->realized && pWin->realized) {
            xqFrameUnmap(winRec->wid);
        }

        /* Switch the frame record from one to the other. Code here must not resolve a frame through xqTopLevelParent():
         * until xqInitWindowFrame(), winRec->win still names pWin, so a lookup walks the wrong subtree.
         */

        XQ_SET_WIN_REC(pWin, NULL);
        XQ_SET_WIN_REC(pTopWin, winRec);

        xqInitWindowFrame(pTopWin, winRec);
        winRec->is_resize_pending = FALSE;
        xqReshapeWindowFrame(pTopWin);

        xqFrameResize(winRec->wid, pScreen,
                      winRec->x + XQ_SCREEN_TO_GLOBAL_X,
                      winRec->y + XQ_SCREEN_TO_GLOBAL_Y,
                      winRec->width, winRec->height,
                      XQ_GRAVITY_NONE);

        xqFrameSwitchWindow(winRec, pWin);

        if (pTopWin->realized && !pWin->realized)
            winRec->is_reorder_pending = TRUE;
    }

 out:
    if (XQ_SCREEN_REC(pScreen)->ReparentWindow) {
        XQ_SCREEN_UNWRAP(pScreen, ReparentWindow);
        pScreen->ReparentWindow(pWin, pPriorParent);
        XQ_SCREEN_WRAP(pScreen, ReparentWindow);
    }
}

void
xqFlushWindowColormap(WindowPtr pWin)
{
    XQWindowRec *winRec = XQ_WIN_REC(pWin);
    ScreenPtr pScreen = pWin->drawable.pScreen;

    if (winRec == NULL)
        return;

    xqStopDrawing(pWin, FALSE);

    xqFrameUpdateColormap(winRec->wid, pScreen);
}

/*
 * xqChangeBorderWidth
 *  FIXME: untested!
 *  pWin inside corner stays the same; pWin->drawable.[xy] stays the same
 *  Frame moves and resizes.
 */
void
xqChangeBorderWidth(WindowPtr pWin, unsigned int width)
{
    RegionRec saveRoot;

    XQ_DEBUG_MSG("change border width ");

    if (width != wBorderWidth(pWin)) {
        XQWindowRec *winRec = XQ_WIN_REC(pWin);
        int oldX = 0, oldY = 0, newX = 0, newY = 0;
        unsigned int oldW = 0, oldH = 0, oldBW = 0;
        unsigned int newW = 0, newH = 0, newBW = 0;

        if (winRec) {
            oldBW = winRec->borderWidth;
            oldX = winRec->x;
            oldY = winRec->y;
            oldW = winRec->width;
            oldH = winRec->height;

            newBW = width;
            newX = pWin->drawable.x - newBW;
            newY = pWin->drawable.y - newBW;
            newW = pWin->drawable.width + 2 * newBW;
            newH = pWin->drawable.height + 2 * newBW;

            StartFrameResize(pWin, FALSE,
                             oldX, oldY, oldW, oldH, oldBW,
                             newX, newY, newW, newH, newBW);
        }

        XQ_HUGE_ROOT(pWin);
        XQ_SCREEN_UNWRAP(pWin->drawable.pScreen, ChangeBorderWidth);
        pWin->drawable.pScreen->ChangeBorderWidth(pWin, width);
        XQ_SCREEN_WRAP(pWin->drawable.pScreen, ChangeBorderWidth);
        XQ_NORMAL_ROOT(pWin);

        if (winRec) {
            FinishFrameResize(pWin, FALSE,
                              oldX, oldY, oldW, oldH, oldBW,
                              newX, newY, newW, newH, newBW);
        }
    }

    XQ_DEBUG_MSG("change border width end\n");
}

/*
 * xqOrderAllWindows
 * Brings all X11 windows to the top of the window stack
 * (i.e in front of Aqua windows) -- called when X11.app is given focus
 */
void
xqOrderAllWindows(Bool include_unhitable)
{
    int i;
    WindowPtr pWin;

    if (windows_hidden)
        return;

    XQ_DEBUG_MSG("xqOrderAllWindows() ");
    for (i = 0; i < screenInfo.numScreens; i++) {
        if (screenInfo.screens[i] == NULL)
            continue;
        pWin = screenInfo.screens[i]->root;
        if (pWin == NULL)
            continue;

        for (pWin = pWin->firstChild; pWin != NULL; pWin = pWin->nextSib) {
            if (!pWin->realized)
                continue;
            if (xqEnsureWindowFrame(pWin) == NULL)
                continue;
            if (!include_unhitable && pWin->unhittable)
                continue;
            xqReorderWindow(pWin);
        }
    }
    XQ_DEBUG_MSG("xqOrderAllWindows() done");
}

void
xqEnableRoot(ScreenPtr pScreen)
{
    WindowPtr pRoot;

    pRoot = pScreen->root;

    xqEnsureWindowFrame(pRoot);
    (*pScreen->ClearToBackground) (pRoot, 0, 0, 0, 0, TRUE);
    xqReorderWindow(pRoot);
}

void
xqDisableRoot(ScreenPtr pScreen)
{
    WindowPtr pRoot;
    XQWindowRec *winRec;

    pRoot = pScreen->root;
    winRec = XQ_WIN_REC(pRoot);

    if (NULL == winRec)
        return;

    xqDestroyWindowFrame(pRoot, winRec);
    xqBoundRootClips(pScreen);
    DeleteProperty(serverClient, pRoot, xa_native_window_id());
}

void
xqHideAllWindows(void)
{
    int i;
    ScreenPtr pScreen;
    WindowPtr pWin;
    XQWindowRec *winRec;

    if (windows_hidden)
        return;

    windows_hidden = TRUE;

    for (i = 0; i < screenInfo.numScreens; i++) {
        pScreen = screenInfo.screens[i];
        if (pScreen == NULL)
            continue;
        pWin = pScreen->root;
        if (pWin == NULL)
            continue;

        for (pWin = pWin->firstChild; pWin != NULL; pWin = pWin->nextSib) {
            if (!pWin->realized)
                continue;

            xqStopDrawing(pWin, FALSE);

            winRec = XQ_WIN_REC(pWin);
            if (winRec != NULL) {
                xqFrameHide(winRec->wid);
            }
        }
    }
}

void
xqShowAllWindows(void)
{
    int i;
    ScreenPtr pScreen;
    WindowPtr pWin;
    XQWindowRec *winRec;

    if (!windows_hidden)
        return;

    windows_hidden = FALSE;

    for (i = 0; i < screenInfo.numScreens; i++) {
        pScreen = screenInfo.screens[i];
        if (pScreen == NULL)
            continue;
        pWin = pScreen->root;
        if (pWin == NULL)
            continue;

        for (pWin = pWin->firstChild; pWin != NULL; pWin = pWin->nextSib) {
            if (!pWin->realized)
                continue;

            winRec = xqEnsureWindowFrame(pWin);
            if (winRec == NULL)
                continue;

            xqReorderWindow(pWin);
        }

        xqScreenExpose(pScreen);
    }
}

/*
 * SetPixmapOfAncestors
 *  Set the Pixmaps on all ParentRelative windows up the ancestor chain.
 */
void
xqSetPixmapOfAncestors(WindowPtr pWin)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    WindowPtr topWin = xqTopLevelParent(pWin);
    XQWindowRec *topWinRec = XQ_WIN_REC(topWin);

    while (pWin->backgroundState == ParentRelative) {
        if (pWin == topWin) {
            // disallow ParentRelative background state on top level
            XID pixel = 0;

            ChangeWindowAttributes(pWin, CWBackPixel, &pixel, serverClient);
            XQ_DEBUG_MSG("Cleared ParentRelative on %p (%lu).\n", pWin, xqWindowID(pWin));
            break;
        }

        pWin = pWin->parent;
        pScreen->SetWindowPixmap(pWin, topWinRec->pixmap);
    }
}
