/*
 * Common rootless definitions and code
 */
/*
 * Copyright (c) 2001 Greg Parker. All Rights Reserved.
 * Copyright (c) 2002-2003 Torrey T. Lyons. All Rights Reserved.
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

#include "xqFrame.h"
#include "colormapst.h"

unsigned int xqCopyWindowThreshold = 0;
int xqGlobalOffsetX = 0;
int xqGlobalOffsetY = 0;

RegionRec xqHugeRoot = { {-32767, -32767, 32767, 32767}, NULL };

/* Following macro from miregion.c */

/*  true iff two Boxes overlap */
#define XQ_EXTENTCHECK(r1,r2) \
      (!( ((r1)->x2 <= (r2)->x1)  || \
          ((r1)->x1 >= (r2)->x2)  || \
          ((r1)->y2 <= (r2)->y1)  || \
          ((r1)->y1 >= (r2)->y2) ) )

/*
 * xqTopLevelParent
 *  Returns the top-level parent of pWindow.
 *  The root is the top-level parent of itself, even though the root is
 *  not otherwise considered to be a top-level window.
 */
WindowPtr
xqTopLevelParent(WindowPtr pWindow)
{
    WindowPtr top;

    if (XQ_IS_ROOT(pWindow))
        return pWindow;

    top = pWindow;
    while (top && !XQ_IS_TOP_LEVEL(top))
        top = top->parent;

    return top;
}

/*
 * xqIsFramedWindow
 *  Returns TRUE if this window is visible inside a frame
 *  (e.g. it is visible and has a top-level or root parent)
 */
Bool
xqIsFramedWindow(WindowPtr pWin)
{
    WindowPtr top;

    if (!dixPrivateKeyRegistered(&xqWindowPrivateKeyRec))
        return FALSE;

    if (!pWin->realized)
        return FALSE;
    top = xqTopLevelParent(pWin);

    return (top && XQ_WIN_REC(top));
}

/*
 * xqWindowIsScreenBacked
 *  Returns TRUE if pWin draws into the screen pixmap. Framed and redirected windows have buffers of their own. A pixmap
 *  compare does not answer this, because a framed window holds the screen pixmap while it is not drawing.
 */
Bool
xqWindowIsScreenBacked(WindowPtr pWin)
{
    WindowPtr top;

#ifdef COMPOSITE
    if (pWin->redirectDraw != RedirectDrawNone)
        return FALSE;
#endif

    if (!dixPrivateKeyRegistered(&xqWindowPrivateKeyRec))
        return FALSE;

    /* Not xqIsFramedWindow(): an unrealized window still has its frame. */
    top = xqTopLevelParent(pWin);

    return (top == NULL || XQ_WIN_REC(top) == NULL);
}

/*
 * xqGetScreenPixmapBox
 *  Store the screen pixmap's extent in pBox, in the coordinates that fb uses. Returns FALSE if there is no screen
 *  pixmap, or it is empty.
 */
Bool
xqGetScreenPixmapBox(ScreenPtr pScreen, BoxPtr pBox)
{
    PixmapPtr pPix = (*pScreen->GetScreenPixmap) (pScreen);

    if (pPix == NULL)
        return FALSE;

    pBox->x1 = pPix->screen_x;
    pBox->y1 = pPix->screen_y;
    pBox->x2 = pPix->screen_x + pPix->drawable.width;
    pBox->y2 = pPix->screen_y + pPix->drawable.height;

    return (pBox->x2 > pBox->x1 && pBox->y2 > pBox->y1);
}

/*
 * xqBoundRegionToScreenPixmap
 *  Restrict pRegion to the screen pixmap if pWin draws into it. That pixmap is one scanline, and fb bounds its
 *  addresses by the clip alone.
 */
void
xqBoundRegionToScreenPixmap(WindowPtr pWin, RegionPtr pRegion)
{
    RegionRec bound;
    BoxRec box;

    if (!xqWindowIsScreenBacked(pWin))
        return;

    /* Nothing to bound against, so draw nothing. */
    if (!xqGetScreenPixmapBox(pWin->drawable.pScreen, &box)) {
        RegionEmpty(pRegion);
        return;
    }

    RegionInit(&bound, &box, 1);
    RegionIntersect(pRegion, pRegion, &bound);
    RegionUninit(&bound);
}

/*
 * xqBoundRootClips
 *  Bound the root's clips to the screen pixmap. They come from the root's resize, not from xqMiValidateTree(),
 *  so call this when the pixmap cannot grow to the new size or the root loses its frame.
 */
void
xqBoundRootClips(ScreenPtr pScreen)
{
    WindowPtr pRoot = pScreen->root;

    if (pRoot == NULL || !xqWindowIsScreenBacked(pRoot))
        return;

    xqBoundRegionToScreenPixmap(pRoot, &pRoot->clipList);
    xqBoundRegionToScreenPixmap(pRoot, &pRoot->borderClip);
    pRoot->drawable.serialNumber = NEXT_SERIAL_NUMBER;
    if (pScreen->ClipNotify)
        (*pScreen->ClipNotify) (pRoot, 0, 0);
}

Bool
xqResolveColormap(ScreenPtr pScreen, int first_color,
                  int n_colors, uint32_t * colors)
{
    int last, i;
    ColormapPtr map;

    map = xqGetColormap(pScreen);
    if (map == NULL || map->class != PseudoColor)
        return FALSE;

    last = min(map->pVisual->ColormapEntries, first_color + n_colors);
    for (i = max(0, first_color); i < last; i++) {
        Entry *ent = map->red + i;
        uint16_t red, green, blue;

        if (!ent->refcnt)
            continue;
        if (ent->fShared) {
            red = ent->co.shco.red->color;
            green = ent->co.shco.green->color;
            blue = ent->co.shco.blue->color;
        }
        else {
            red = ent->co.local.red;
            green = ent->co.local.green;
            blue = ent->co.local.blue;
        }

        colors[i - first_color] = (0xFF000000UL
                                   | ((uint32_t) red & 0xff00) << 8
                                   | (green & 0xff00)
                                   | (blue >> 8));
    }

    return TRUE;
}

unsigned long xqWindowID(WindowPtr pWindow) {
    WindowPtr top = xqTopLevelParent(pWindow);
    XQWindowRec *winRec;

    if (top == NULL) {
        return 0;
    }
    winRec = XQ_WIN_REC(top);
    if (winRec == NULL) {
        return 0;
    }

    return (unsigned long)(uintptr_t)winRec->wid;
}

/*
 * xqStartDrawing
 *  Prepare a window for direct access to its backing buffer.
 *  Each top-level parent has a Pixmap representing its backing buffer,
 *  which all of its children inherit.
 */
void
xqStartDrawing(WindowPtr pWindow)
{
    ScreenPtr pScreen = pWindow->drawable.pScreen;
    WindowPtr top = xqTopLevelParent(pWindow);
    XQWindowRec *winRec;
    PixmapPtr curPixmap;

    if (top == NULL) {
        XQ_DEBUG_MSG("xqStartDrawing is a no-op because top == NULL.\n");
        return;
    }
    winRec = XQ_WIN_REC(top);
    if (winRec == NULL) {
        XQ_DEBUG_MSG("xqStartDrawing is a no-op because winRec == NULL.\n");
        return;
    }

    xqFlushPendingResize(winRec);

    // Make sure the window's top-level parent is prepared for drawing.
    if (!winRec->is_drawing) {
        int bw = wBorderWidth(top);

        xqFrameStartDrawing(winRec->wid, &winRec->pixelData,
                            &winRec->bytesPerRow);

        winRec->pixmap =
            GetScratchPixmapHeader(pScreen, winRec->width, winRec->height,
                                   top->drawable.depth,
                                   top->drawable.bitsPerPixel,
                                   winRec->bytesPerRow, winRec->pixelData);

        XQ_DEBUG_MSG("GetScratchPixmapHeader gave us %p %p (%d,%d %dx%d %d) for wid=%lu\n",
                     winRec->pixmap, winRec->pixmap->devPrivate.ptr, winRec->pixmap->drawable.x,
                     winRec->pixmap->drawable.y, winRec->pixmap->drawable.width, winRec->pixmap->drawable.height,
                     winRec->pixmap->drawable.bitsPerPixel, xqWindowID(pWindow));

        XQ_SET_PIXMAP_BASE_TO_SCREEN(winRec->pixmap,
                                     top->drawable.x - bw, top->drawable.y - bw);

        XQ_DEBUG_MSG("After XQ_SET_PIXMAP_BASE_TO_SCREEN(%d %d %d): %p (%d,%d %dx%d %d) for wid=%lu\n",
                     top->drawable.x, top->drawable.y, bw, winRec->pixmap->devPrivate.ptr, winRec->pixmap->drawable.x,
                     winRec->pixmap->drawable.y, winRec->pixmap->drawable.width, winRec->pixmap->drawable.height,
                     winRec->pixmap->drawable.bitsPerPixel, xqWindowID(pWindow));

        winRec->is_drawing = TRUE;
    } else {
        XQ_DEBUG_MSG("Skipped call to StartDrawing (wid: %lu) because winRec->is_drawing says we already did.\n", xqWindowID(pWindow));
    }

    curPixmap = pScreen->GetWindowPixmap(pWindow);
    if (curPixmap == winRec->pixmap) {
        XQ_DEBUG_MSG("Window %p already has winRec->pixmap %p; not pushing\n",
                     pWindow, winRec->pixmap);
    }
    else {
        PixmapPtr oldPixmap =
            dixLookupPrivate(&pWindow->devPrivates,
                             xqWindowOldPixmapPrivateKey);

        XQ_DEBUG_MSG("curPixmap is %p %p for wid=%lu\n", curPixmap, curPixmap ? curPixmap->devPrivate.ptr : NULL, xqWindowID(pWindow));
        XQ_DEBUG_MSG("oldPixmap is %p %p for wid=%lu\n", oldPixmap, oldPixmap ? oldPixmap->devPrivate.ptr : NULL, xqWindowID(pWindow));

        if (oldPixmap != NULL) {
            if (oldPixmap == curPixmap)
                XQ_DEBUG_MSG
                    ("Window %p's curPixmap %p is the same as its oldPixmap; strange\n",
                     pWindow, curPixmap);
            else
                XQ_DEBUG_MSG("Window %p's existing oldPixmap %p being lost!\n",
                             pWindow, oldPixmap);
        }
        dixSetPrivate(&pWindow->devPrivates, xqWindowOldPixmapPrivateKey,
                      curPixmap);
        pScreen->SetWindowPixmap(pWindow, winRec->pixmap);
    }
}

static int
RestorePreDrawingPixmapVisitor(WindowPtr pWindow, void *data)
{
    XQWindowRec *winRec = (XQWindowRec *) data;
    ScreenPtr pScreen = pWindow->drawable.pScreen;
    PixmapPtr exPixmap = pScreen->GetWindowPixmap(pWindow);
    PixmapPtr oldPixmap =
        dixLookupPrivate(&pWindow->devPrivates,
                         xqWindowOldPixmapPrivateKey);
    if (oldPixmap == NULL) {
        if (exPixmap == winRec->pixmap)
            XQ_DEBUG_MSG
                ("Window %p appears to be in drawing mode (ex-pixmap %p equals winRec->pixmap, which is being freed) but has no oldPixmap!\n",
                 pWindow, exPixmap);
    }
    else {
        if (exPixmap != winRec->pixmap)
            XQ_DEBUG_MSG
                ("Window %p appears to be in drawing mode (oldPixmap %p) but ex-pixmap %p not winRec->pixmap %p!\n",
                 pWindow, oldPixmap, exPixmap, winRec->pixmap);
        if (oldPixmap == winRec->pixmap)
            XQ_DEBUG_MSG
                ("Window %p's oldPixmap %p is winRec->pixmap, which has just been freed!\n",
                 pWindow, oldPixmap);
        pScreen->SetWindowPixmap(pWindow, oldPixmap);
        dixSetPrivate(&pWindow->devPrivates, xqWindowOldPixmapPrivateKey,
                      NULL);
    }
    return WT_WALKCHILDREN;
}

/*
 * xqRestoreSubtreePixmaps
 *  StopDrawing restores only the windows below the frame's window.  A subtree that was reparented out of the
 *  frame while it drew is not below that window any more, so the caller restores it before the frame frees its pixmap.
 */
void
xqRestoreSubtreePixmaps(WindowPtr pWin, XQWindowPtr winRec)
{
    TraverseTree(pWin, RestorePreDrawingPixmapVisitor, (void *) winRec);
}

/*
 * xqStopDrawingFrame
 *  Stop drawing to the given frame's backing buffer. If flush is true, damaged regions are flushed to the screen.
 *  winRec must not be NULL. Unlike xqStopDrawing(), this does not find the frame through xqTopLevelParent(), and
 *  it does not process is_reorder_pending.
 */
void
xqStopDrawingFrame(XQWindowPtr winRec, Bool flush)
{
    WindowPtr pWin = winRec->win;

    if (winRec->is_drawing) {
        xqFrameStopDrawing(winRec->wid, flush);

        FreeScratchPixmapHeader(winRec->pixmap);
        TraverseTree(pWin, RestorePreDrawingPixmapVisitor, (void *) winRec);
        winRec->pixmap = NULL;

        winRec->is_drawing = FALSE;
    }
    else if (flush) {
        xqFrameUpdateRegion(winRec->wid, NULL);
    }
}

/*
 * xqStopDrawing
 *  Stop drawing to a window's backing buffer. If flush is true,
 *  damaged regions are flushed to the screen.
 */
void
xqStopDrawing(WindowPtr pWindow, Bool flush)
{
    WindowPtr top = xqTopLevelParent(pWindow);
    XQWindowRec *winRec;

    if (top == NULL)
        return;
    winRec = XQ_WIN_REC(top);
    if (winRec == NULL)
        return;

    xqStopDrawingFrame(winRec, flush);

    /* xqReorderWindow() does nothing unless pWindow owns the frame. Every caller that flushes passes a window
     * that owns its frame.
     */
    if (flush && winRec->is_reorder_pending) {
        winRec->is_reorder_pending = FALSE;
        xqReorderWindow(pWindow);
    }
}

/*
 * xqDamageRegion
 *  Mark a damaged region as requiring redisplay to screen.
 *  pRegion is in GLOBAL coordinates.
 */
void
xqDamageRegion(WindowPtr pWindow, RegionPtr pRegion)
{
    XQWindowRec *winRec;
    RegionRec clipped;
    WindowPtr pTop;
    BoxPtr b1, b2;

    XQ_DEBUG_MSG("Damaged win %p\n", pWindow);

    pTop = xqTopLevelParent(pWindow);
    if (pTop == NULL)
        return;

    winRec = XQ_WIN_REC(pTop);
    if (winRec == NULL)
        return;

    /* We need to intersect the drawn region with the clip of the window
       to avoid marking places we didn't actually draw (which can cause
       problems when the window has an extra client-side backing store)

       But this is a costly operation and since we'll normally just be
       drawing inside the clip, go to some lengths to avoid the general
       case intersection. */

    b1 = RegionExtents(&pWindow->borderClip);
    b2 = RegionExtents(pRegion);

    if (XQ_EXTENTCHECK(b1, b2)) {
        /* Regions may overlap. */

        if (RegionNumRects(pRegion) == 1) {
            int in;

            /* Damaged region only has a single rect, so we can
               just compare that against the region */

            in = RegionContainsRect(&pWindow->borderClip, RegionRects(pRegion));
            if (in == rgnIN) {
                /* clip totally contains pRegion */

                xqFrameDamageRects(winRec->
                                   wid,
                                   RegionNumRects
                                   (pRegion),
                                   RegionRects
                                   (pRegion),
                                   -winRec->
                                   x,
                                   -winRec->
                                   y);

                xqQueueRedisplay(pTop->drawable.pScreen);
                goto out;
            }
            else if (in == rgnOUT) {
                /* clip doesn't contain pRegion */

                goto out;
            }
        }

        /* clip overlaps pRegion, need to intersect */

        RegionNull(&clipped);
        RegionIntersect(&clipped, &pWindow->borderClip, pRegion);

        xqFrameDamageRects(winRec->wid,
                           RegionNumRects
                           (&clipped),
                           RegionRects
                           (&clipped),
                           -winRec->x,
                           -winRec->y);

        RegionUninit(&clipped);

        xqQueueRedisplay(pTop->drawable.pScreen);
    }

 out:
#ifdef XQ_DEBUG
    {
        BoxRec *box = RegionRects(pRegion), *end;
        int numBox = RegionNumRects(pRegion);

        for (end = box + numBox; box < end; box++) {
            XQ_DEBUG_MSG("Damage rect: %i, %i, %i, %i\n",
                         box->x1, box->x2, box->y1, box->y2);
        }
    }
#endif
    return;
}

/*
 * xqDamageBox
 *  Mark a damaged box as requiring redisplay to screen.
 *  pRegion is in GLOBAL coordinates.
 */
void
xqDamageBox(WindowPtr pWindow, BoxPtr pBox)
{
    RegionRec region;

    RegionInit(&region, pBox, 1);

    xqDamageRegion(pWindow, &region);

    RegionUninit(&region);      /* no-op */
}

/*
 * xqDamageRect
 *  Mark a damaged rectangle as requiring redisplay to screen.
 *  (x, y, w, h) is in window-local coordinates.
 */
void
xqDamageRect(WindowPtr pWindow, int x, int y, int w, int h)
{
    BoxRec box;
    RegionRec region;

    x += pWindow->drawable.x;
    y += pWindow->drawable.y;

    box.x1 = x;
    box.x2 = x + w;
    box.y1 = y;
    box.y2 = y + h;

    RegionInit(&region, &box, 1);

    xqDamageRegion(pWindow, &region);

    RegionUninit(&region);      /* no-op */
}

/*
 * xqRedisplay
 *  Stop drawing and redisplay the damaged region of a window.
 */
void
xqRedisplay(WindowPtr pWindow)
{
    xqStopDrawing(pWindow, TRUE);
}

/*
 * xqRepositionAllWindows
 *  Reposition all windows on a screen to their correct positions.
 */
void
xqRepositionAllWindows(ScreenPtr pScreen)
{
    WindowPtr root = pScreen->root;
    WindowPtr win;

    if (root != NULL) {
        xqRepositionWindow(root);

        for (win = root->firstChild; win; win = win->nextSib) {
            if (XQ_WIN_REC(win) != NULL)
                xqRepositionWindow(win);
        }
    }
}

/*
 * xqMoveAllWindows
 *  Move all windows on a screen to their correct positions, and keep their stacking order.
 */
void
xqMoveAllWindows(ScreenPtr pScreen)
{
    WindowPtr root = pScreen->root;
    WindowPtr win;

    if (root != NULL) {
        xqMoveWindowFrame(root);

        for (win = root->firstChild; win; win = win->nextSib) {
            if (XQ_WIN_REC(win) != NULL)
                xqMoveWindowFrame(win);
        }
    }
}

/*
 * xqRedisplayScreen
 *  Walk every window on a screen and redisplay the damaged regions.
 */
void
xqRedisplayScreen(ScreenPtr pScreen)
{
    WindowPtr root = pScreen->root;

    if (root != NULL) {
        WindowPtr win;

        xqRedisplay(root);
        for (win = root->firstChild; win; win = win->nextSib) {
            if (XQ_WIN_REC(win) != NULL) {
                xqRedisplay(win);
            }
        }
    }
}
