/*
 * Screen routines for rootless mode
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

#include "mi.h"
#include "scrnintstr.h"
#include "gcstruct.h"
#include "pixmapstr.h"
#include "windowstr.h"
#include "propertyst.h"
#include "mivalidate.h"
#include "picturestr.h"
#include "mipict.h"
#include "colormapst.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <string.h>

#include "xqRootless.h"

/*
 * Render operations use PictFormat to describe pixel layout.  Depth-24
 * windows use PICT_x8r8g8b8, where 'x' tells pixman the high byte is
 * padding it may freely zero.  The compositor needs this byte to be 0xFF
 * (opaque).  Temporarily upgrading the destination format from 'x' to 'a'
 * prevents pixman from optimizing away the alpha channel, paralleling how
 * XQ_PROTECT_ALPHA prevents fb from doing the same for GC ops.
 */

#if XQ_PROTECT_ALPHA
#define XQ_RENDER_SAVE_FORMAT(pict)                              \
    CARD32 _saved_format = (pict)->format;                       \
    if ((pict)->pDrawable->type == DRAWABLE_WINDOW &&            \
        (pict)->format == PICT_x8r8g8b8)                         \
        (pict)->format = PICT_a8r8g8b8

#define XQ_RENDER_RESTORE_FORMAT(pict) \
    (pict)->format = _saved_format

#else
#define XQ_RENDER_SAVE_FORMAT(pict)
#define XQ_RENDER_RESTORE_FORMAT(pict)
#endif

extern int xqMiValidateTree(WindowPtr pRoot, WindowPtr pChild,
                            VTKind kind);
extern Bool xqCreateGC(GCPtr pGC);

// Initialize globals
DevPrivateKeyRec xqGCPrivateKeyRec;
DevPrivateKeyRec xqScreenPrivateKeyRec;
DevPrivateKeyRec xqWindowPrivateKeyRec;
DevPrivateKeyRec xqWindowOldPixmapPrivateKeyRec;

/*
 * xqUpdateScreenPixmap
 *  miCreateScreenResources does not like a null framebuffer pointer,
 *  it leaves the screen pixmap with an uninitialized data pointer.
 *  Thus, XQuartz sets the framebuffer width
 *  to zero so that miCreateScreenResources does not allocate a screen
 *  pixmap for us. We allocate our own screen pixmap here since we need
 *  the screen pixmap to be valid (e.g. CopyArea from the root window).
 */
void
xqUpdateScreenPixmap(ScreenPtr pScreen)
{
    XQScreenRec *s = XQ_SCREEN_REC(pScreen);
    PixmapPtr pPix;
    unsigned int rowbytes;

    pPix = (*pScreen->GetScreenPixmap) (pScreen);
    if (pPix == NULL) {
        pPix = (*pScreen->CreatePixmap) (pScreen, 0, 0, pScreen->rootDepth, 0);
        if (pPix == NULL)
            return;
        (*pScreen->SetScreenPixmap) (pPix);
    }

    rowbytes = PixmapBytePad(pScreen->width, pScreen->rootDepth);

    if (s->pixmap_data_size < rowbytes) {
        /*
         * Allocate before releasing the old buffer.  On failure the pixmap
         * must keep pointing at storage that is still valid and still covers
         * the geometry we last published.
         */
        void *data = malloc(rowbytes);

        if (data == NULL) {
            xqBoundRootClips(pScreen);
            return;
        }

        memset(data, 0xFF, rowbytes);

        free(s->pixmap_data);
        s->pixmap_data = data;
        s->pixmap_data_size = rowbytes;
    }

    if (s->pixmap_data == NULL) {
        xqBoundRootClips(pScreen);
        return;
    }

    /*
     * Republish the geometry on every call.  The branch above only runs when
     * the buffer grows, so a screen that shrinks would otherwise keep
     * advertising its previous, larger size.
     */
    pScreen->ModifyPixmapHeader(pPix, pScreen->width, pScreen->height,
                                pScreen->rootDepth,
                                BitsPerPixel(pScreen->rootDepth),
                                0, s->pixmap_data);

    /*
     * A zero devKind is what makes every row alias row 0, and that is what
     * keeps a one-scanline allocation in bounds vertically.  Passing devKind
     * as zero above leaves the field untouched rather than setting it, so
     * install it here -- this line is load-bearing, not a fixup of rowbytes.
     */
    pPix->devKind = 0;
}

/*
 * xqCreateScreenResources
 *  XQuartz sets a null framebuffer pointer, which
 *  causes problems with miCreateScreenResources. We fix things up here.
 */
static Bool
xqCreateScreenResources(ScreenPtr pScreen)
{
    Bool ret = TRUE;

    XQ_SCREEN_UNWRAP(pScreen, CreateScreenResources);

    if (pScreen->CreateScreenResources != NULL)
        ret = (*pScreen->CreateScreenResources) (pScreen);

    XQ_SCREEN_WRAP(pScreen, CreateScreenResources);

    if (!ret)
        return ret;

    /* Make sure we have a valid screen pixmap. */

    xqUpdateScreenPixmap(pScreen);

    return ret;
}

static Bool
xqCloseScreen(ScreenPtr pScreen)
{
    XQScreenRec *s;

    s = XQ_SCREEN_REC(pScreen);

    // fixme unwrap everything that was wrapped?
    pScreen->CloseScreen = s->CloseScreen;

    if (s->pixmap_data != NULL) {
        free(s->pixmap_data);
        s->pixmap_data = NULL;
        s->pixmap_data_size = 0;
    }

    free(s);
    return pScreen->CloseScreen(pScreen);
}

/*
 * xqGetRootImage
 *  The root window has no backing store of its own, so its pixmap holds no
 *  screen contents.  Build the image from the top-level frames, bottom to top.
 *  Call with the screen's GetImage unwrapped.
 */
static void
xqGetRootImage(ScreenPtr pScreen, int sx, int sy, int w, int h,
               unsigned int format, unsigned long planeMask,
               char *pdstLine)
{
    WindowPtr root = pScreen->root;
    WindowPtr win;
    PixmapPtr scratch;
    GCPtr gc;
    ChangeGCVal gcvals[2];

    scratch = (*pScreen->CreatePixmap) (pScreen, w, h, pScreen->rootDepth,
                                        CREATE_PIXMAP_USAGE_SCRATCH);
    if (scratch == NULL)
        return;

    gc = GetScratchGC(pScreen->rootDepth, pScreen);
    if (gc == NULL) {
        (*pScreen->DestroyPixmap) (scratch);
        return;
    }

    /* Read through child windows and do not queue GraphicsExpose events. */
    gcvals[0].val = IncludeInferiors;
    gcvals[1].val = FALSE;
    ChangeGC(NullClient, gc, GCSubwindowMode | GCGraphicsExposures, gcvals);
    ValidateGC(&scratch->drawable, gc);

    /* Areas that no frame covers read as black. */
    {
        xRectangle rect = { 0, 0, w, h };

        (*gc->ops->PolyFillRect) (&scratch->drawable, gc, 1, &rect);
    }

    for (win = root->lastChild; win != NULL; win = win->prevSib) {
        XQWindowRec *winRec = XQ_WIN_REC(win);
        int x0, y0, x1, y1;

        if (winRec == NULL || !win->mapped)
            continue;

        x0 = max(sx, winRec->x);
        y0 = max(sy, winRec->y);
        x1 = min(sx + w, winRec->x + winRec->width);
        y1 = min(sy + h, winRec->y + winRec->height);
        if (x0 >= x1 || y0 >= y1)
            continue;

        xqStartDrawing(win);
        (*gc->ops->CopyArea) (&win->drawable, &scratch->drawable, gc,
                              x0 - win->drawable.x, y0 - win->drawable.y,
                              x1 - x0, y1 - y0, x0 - sx, y0 - sy);
    }

    (*pScreen->GetImage) (&scratch->drawable, 0, 0, w, h, format, planeMask,
                          pdstLine);

    FreeScratchGC(gc);
    (*pScreen->DestroyPixmap) (scratch);
}

static void
xqGetImage(DrawablePtr pDrawable, int sx, int sy, int w, int h,
           unsigned int format, unsigned long planeMask, char *pdstLine)
{
    ScreenPtr pScreen = pDrawable->pScreen;

    XQ_SCREEN_UNWRAP(pScreen, GetImage);

    if (pDrawable->type == DRAWABLE_WINDOW &&
        pDrawable == &pScreen->root->drawable) {
        xqRedisplayScreen(pScreen);
        xqGetRootImage(pScreen, sx, sy, w, h, format, planeMask,
                       pdstLine);
        goto out;
    }

    if (pDrawable->type == DRAWABLE_WINDOW) {
        int x0, y0, x1, y1;
        XQWindowRec *winRec;

        // Many apps use GetImage to sync with the visible frame buffer
        // FIXME: entire screen or just window or all screens?
        xqRedisplayScreen(pScreen);

        // RedisplayScreen stops drawing, so we need to start it again
        xqStartDrawing((WindowPtr) pDrawable);

        /* Check that we have some place to read from. */
        winRec = XQ_WIN_REC(xqTopLevelParent((WindowPtr) pDrawable));
        if (winRec == NULL)
            goto out;

        /* Clip to top-level window bounds. */
        /* FIXME: fbGetImage uses the width parameter to calculate the
           stride of the destination pixmap. If w is clipped, the data
           returned will be garbage, although we will not crash. */

        x0 = pDrawable->x + sx;
        y0 = pDrawable->y + sy;
        x1 = x0 + w;
        y1 = y0 + h;

        x0 = max(x0, winRec->x);
        y0 = max(y0, winRec->y);
        x1 = min(x1, winRec->x + winRec->width);
        y1 = min(y1, winRec->y + winRec->height);

        sx = x0 - pDrawable->x;
        sy = y0 - pDrawable->y;
        w = x1 - x0;
        h = y1 - y0;

        if (w <= 0 || h <= 0)
            goto out;
    }

    pScreen->GetImage(pDrawable, sx, sy, w, h, format, planeMask, pdstLine);

 out:
    XQ_SCREEN_WRAP(pScreen, GetImage);
}

/*
 * xqSourceValidate
 *  CopyArea and CopyPlane use a GC tied to the destination drawable.
 *  StartDrawing/StopDrawing wrappers won't be called if source is
 *  a visible window but the destination isn't. So, we call StartDrawing
 *  here and leave StopDrawing for the block handler.
 */
static void
xqSourceValidate(DrawablePtr pDrawable, int x, int y, int w, int h,
                 unsigned int subWindowMode)
{
    XQ_SCREEN_UNWRAP(pDrawable->pScreen, SourceValidate);
    if (pDrawable->type == DRAWABLE_WINDOW) {
        WindowPtr pWin = (WindowPtr) pDrawable;

        xqStartDrawing(pWin);
    }
    pDrawable->pScreen->SourceValidate(pDrawable, x, y, w, h,
                                       subWindowMode);
    XQ_SCREEN_WRAP(pDrawable->pScreen, SourceValidate);
}

static void
xqComposite(CARD8 op, PicturePtr pSrc, PicturePtr pMask, PicturePtr pDst,
            INT16 xSrc, INT16 ySrc, INT16 xMask, INT16 yMask,
            INT16 xDst, INT16 yDst, CARD16 width, CARD16 height)
{
    ScreenPtr pScreen = pDst->pDrawable->pScreen;
    PictureScreenPtr ps = GetPictureScreen(pScreen);
    WindowPtr srcWin, dstWin, maskWin = NULL;

    if (pMask) {                // pMask can be NULL
        maskWin = (pMask->pDrawable &&
                   pMask->pDrawable->type ==
                   DRAWABLE_WINDOW) ? (WindowPtr) pMask->pDrawable : NULL;
    }
    srcWin = (pSrc->pDrawable && pSrc->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pSrc->pDrawable : NULL;
    dstWin = (pDst->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pDst->pDrawable : NULL;

    // XQ_SCREEN_UNWRAP(ps, Composite);
    ps->Composite = XQ_SCREEN_REC(pScreen)->Composite;

    if (srcWin && xqIsFramedWindow(srcWin))
        xqStartDrawing(srcWin);
    if (maskWin && xqIsFramedWindow(maskWin))
        xqStartDrawing(maskWin);
    if (dstWin && xqIsFramedWindow(dstWin))
        xqStartDrawing(dstWin);

    XQ_RENDER_SAVE_FORMAT(pDst);
    ps->Composite(op, pSrc, pMask, pDst,
                  xSrc, ySrc, xMask, yMask, xDst, yDst, width, height);
    XQ_RENDER_RESTORE_FORMAT(pDst);

    if (dstWin && xqIsFramedWindow(dstWin)) {
        xqDamageRect(dstWin, xDst, yDst, width, height);
    }

    ps->Composite = xqComposite;
    // XQ_SCREEN_WRAP(ps, Composite);
}

static void
xqGlyphs(CARD8 op, PicturePtr pSrc, PicturePtr pDst,
         PictFormatPtr maskFormat, INT16 xSrc, INT16 ySrc,
         int nlist, GlyphListPtr list, GlyphPtr * glyphs)
{
    ScreenPtr pScreen = pDst->pDrawable->pScreen;
    PictureScreenPtr ps = GetPictureScreen(pScreen);
    int x, y;
    int n;
    GlyphPtr glyph;
    WindowPtr srcWin, dstWin;

    srcWin = (pSrc->pDrawable && pSrc->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pSrc->pDrawable : NULL;
    dstWin = (pDst->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pDst->pDrawable : NULL;

    if (srcWin && xqIsFramedWindow(srcWin))
        xqStartDrawing(srcWin);
    if (dstWin && xqIsFramedWindow(dstWin))
        xqStartDrawing(dstWin);

    //XQ_SCREEN_UNWRAP(ps, Glyphs);
    ps->Glyphs = XQ_SCREEN_REC(pScreen)->Glyphs;
    XQ_RENDER_SAVE_FORMAT(pDst);
    ps->Glyphs(op, pSrc, pDst, maskFormat, xSrc, ySrc, nlist, list, glyphs);
    XQ_RENDER_RESTORE_FORMAT(pDst);
    ps->Glyphs = xqGlyphs;
    //XQ_SCREEN_WRAP(ps, Glyphs);

    if (dstWin && xqIsFramedWindow(dstWin)) {
        x = 0;
        y = 0;

        while (nlist--) {
            x += list->xOff;
            y += list->yOff;
            n = list->len;

            /* Calling DamageRect for the bounding box of each glyph is
               inefficient. So compute the union of all glyphs in a list
               and damage that. */

            if (n > 0) {
                BoxRec box;

                glyph = *glyphs++;

                box.x1 = x - glyph->info.x;
                box.y1 = y - glyph->info.y;
                box.x2 = box.x1 + glyph->info.width;
                box.y2 = box.y1 + glyph->info.height;

                x += glyph->info.xOff;
                y += glyph->info.yOff;

                while (--n > 0) {
                    short x1, y1, x2, y2;

                    glyph = *glyphs++;

                    x1 = x - glyph->info.x;
                    y1 = y - glyph->info.y;
                    x2 = x1 + glyph->info.width;
                    y2 = y1 + glyph->info.height;

                    box.x1 = min(box.x1, x1);
                    box.y1 = min(box.y1, y1);
                    box.x2 = max(box.x2, x2);
                    box.y2 = max(box.y2, y2);

                    x += glyph->info.xOff;
                    y += glyph->info.yOff;
                }

                /* xqDamageBox expects global (screen) coordinates */
                box.x1 += dstWin->drawable.x;
                box.y1 += dstWin->drawable.y;
                box.x2 += dstWin->drawable.x;
                box.y2 += dstWin->drawable.y;
                xqDamageBox(dstWin, &box);
            }
            list++;
        }
    }
}

static void
xqTrapezoids(CARD8 op, PicturePtr pSrc, PicturePtr pDst,
             PictFormatPtr maskFormat, INT16 xSrc, INT16 ySrc,
             int ntrap, xTrapezoid *traps)
{
    ScreenPtr pScreen = pDst->pDrawable->pScreen;
    PictureScreenPtr ps = GetPictureScreen(pScreen);
    WindowPtr srcWin, dstWin;

    srcWin = (pSrc->pDrawable && pSrc->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pSrc->pDrawable : NULL;
    dstWin = (pDst->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pDst->pDrawable : NULL;

    ps->Trapezoids = XQ_SCREEN_REC(pScreen)->Trapezoids;

    if (srcWin && xqIsFramedWindow(srcWin))
        xqStartDrawing(srcWin);
    if (dstWin && xqIsFramedWindow(dstWin))
        xqStartDrawing(dstWin);

    XQ_RENDER_SAVE_FORMAT(pDst);
    ps->Trapezoids(op, pSrc, pDst, maskFormat, xSrc, ySrc, ntrap, traps);
    XQ_RENDER_RESTORE_FORMAT(pDst);

    if (dstWin && xqIsFramedWindow(dstWin) && ntrap > 0) {
        BoxRec box;

        miTrapezoidBounds(ntrap, traps, &box);

        if (box.x1 < box.x2 && box.y1 < box.y2) {
            box.x1 += dstWin->drawable.x;
            box.y1 += dstWin->drawable.y;
            box.x2 += dstWin->drawable.x;
            box.y2 += dstWin->drawable.y;
            xqDamageBox(dstWin, &box);
        }
    }

    ps->Trapezoids = xqTrapezoids;
}

static void
xqTriangles(CARD8 op, PicturePtr pSrc, PicturePtr pDst,
            PictFormatPtr maskFormat, INT16 xSrc, INT16 ySrc,
            int ntri, xTriangle *tris)
{
    ScreenPtr pScreen = pDst->pDrawable->pScreen;
    PictureScreenPtr ps = GetPictureScreen(pScreen);
    WindowPtr srcWin, dstWin;

    srcWin = (pSrc->pDrawable && pSrc->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pSrc->pDrawable : NULL;
    dstWin = (pDst->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pDst->pDrawable : NULL;

    ps->Triangles = XQ_SCREEN_REC(pScreen)->Triangles;

    if (srcWin && xqIsFramedWindow(srcWin))
        xqStartDrawing(srcWin);
    if (dstWin && xqIsFramedWindow(dstWin))
        xqStartDrawing(dstWin);

    XQ_RENDER_SAVE_FORMAT(pDst);
    ps->Triangles(op, pSrc, pDst, maskFormat, xSrc, ySrc, ntri, tris);
    XQ_RENDER_RESTORE_FORMAT(pDst);

    if (dstWin && xqIsFramedWindow(dstWin) && ntri > 0) {
        BoxRec box;

        miTriangleBounds(ntri, tris, &box);

        if (box.x1 < box.x2 && box.y1 < box.y2) {
            box.x1 += dstWin->drawable.x;
            box.y1 += dstWin->drawable.y;
            box.x2 += dstWin->drawable.x;
            box.y2 += dstWin->drawable.y;
            xqDamageBox(dstWin, &box);
        }
    }

    ps->Triangles = xqTriangles;
}

static void
xqCompositeRects(CARD8 op, PicturePtr pDst, xRenderColor *color,
                 int nRect, xRectangle *rects)
{
    ScreenPtr pScreen = pDst->pDrawable->pScreen;
    PictureScreenPtr ps = GetPictureScreen(pScreen);
    WindowPtr dstWin;

    dstWin = (pDst->pDrawable->type == DRAWABLE_WINDOW) ?
        (WindowPtr) pDst->pDrawable : NULL;

    ps->CompositeRects = XQ_SCREEN_REC(pScreen)->CompositeRects;

    if (dstWin && xqIsFramedWindow(dstWin))
        xqStartDrawing(dstWin);

    XQ_RENDER_SAVE_FORMAT(pDst);
    ps->CompositeRects(op, pDst, color, nRect, rects);
    XQ_RENDER_RESTORE_FORMAT(pDst);

    if (dstWin && xqIsFramedWindow(dstWin) && nRect > 0) {
        int i;
        BoxRec box;

        box.x1 = rects[0].x;
        box.y1 = rects[0].y;
        box.x2 = rects[0].x + rects[0].width;
        box.y2 = rects[0].y + rects[0].height;

        for (i = 1; i < nRect; i++) {
            short x1 = rects[i].x;
            short y1 = rects[i].y;
            short x2 = x1 + rects[i].width;
            short y2 = y1 + rects[i].height;

            if (x1 < box.x1) box.x1 = x1;
            if (y1 < box.y1) box.y1 = y1;
            if (x2 > box.x2) box.x2 = x2;
            if (y2 > box.y2) box.y2 = y2;
        }

        if (box.x1 < box.x2 && box.y1 < box.y2) {
            xqDamageRect(dstWin,
                         box.x1, box.y1,
                         box.x2 - box.x1, box.y2 - box.y1);
        }
    }

    ps->CompositeRects = xqCompositeRects;
}

/*
 * xqValidateTree
 *  ValidateTree is modified in two ways:
 *   - top-level windows don't clip each other
 *   - windows aren't clipped against root.
 *  These only matter when validating from the root.
 */
static int
xqValidateTree(WindowPtr pParent, WindowPtr pChild, VTKind kind)
{
    int result;
    RegionRec saveRoot;
    ScreenPtr pScreen = pParent->drawable.pScreen;

    XQ_SCREEN_UNWRAP(pScreen, ValidateTree);
    XQ_DEBUG_MSG("VALIDATETREE start ");

    // Use our custom version to validate from root
    if (XQ_IS_ROOT(pParent)) {
        XQ_DEBUG_MSG("custom ");
        result = xqMiValidateTree(pParent, pChild, kind);
    }
    else {
        XQ_HUGE_ROOT(pParent);
        result = pScreen->ValidateTree(pParent, pChild, kind);
        XQ_NORMAL_ROOT(pParent);
    }

    XQ_SCREEN_WRAP(pScreen, ValidateTree);
    XQ_DEBUG_MSG("VALIDATETREE end\n");

    return result;
}

/*
 * xqMarkOverlappedWindows
 *  MarkOverlappedWindows is modified to ignore overlapping
 *  top-level windows.
 */
static Bool
xqMarkOverlappedWindows(WindowPtr pWin, WindowPtr pFirst,
                        WindowPtr *ppLayerWin)
{
    RegionRec saveRoot;
    Bool result;
    ScreenPtr pScreen = pWin->drawable.pScreen;

    XQ_SCREEN_UNWRAP(pScreen, MarkOverlappedWindows);
    XQ_DEBUG_MSG("MARKOVERLAPPEDWINDOWS start ");

    XQ_HUGE_ROOT(pWin);
    if (XQ_IS_ROOT(pWin)) {
        // root - mark nothing
        XQ_DEBUG_MSG("is root not marking ");
        result = FALSE;
    }
    else if (!XQ_IS_TOP_LEVEL(pWin)) {
        // not top-level window - mark normally
        result = pScreen->MarkOverlappedWindows(pWin, pFirst, ppLayerWin);
    }
    else {
        //top-level window - mark children ONLY - NO overlaps with sibs (?)
        // This code copied from miMarkOverlappedWindows()

        register WindowPtr pChild;
        Bool anyMarked = FALSE;
        MarkWindowProcPtr MarkWindow = pScreen->MarkWindow;

        XQ_DEBUG_MSG("is top level! ");
        /* single layered systems are easy */
        if (ppLayerWin)
            *ppLayerWin = pWin;

        if (pWin == pFirst) {
            /* Blindly mark pWin and all of its inferiors.   This is a slight
             * overkill if there are mapped windows that outside pWin's border,
             * but it's better than wasting time on RectIn checks.
             */
            pChild = pWin;
            while (1) {
                if (pChild->viewable) {
                    if (RegionBroken(&pChild->winSize))
                        SetWinSize(pChild);
                    if (RegionBroken(&pChild->borderSize))
                        SetBorderSize(pChild);
                    (*MarkWindow) (pChild);
                    if (pChild->firstChild) {
                        pChild = pChild->firstChild;
                        continue;
                    }
                }
                while (!pChild->nextSib && (pChild != pWin))
                    pChild = pChild->parent;
                if (pChild == pWin)
                    break;
                pChild = pChild->nextSib;
            }
            anyMarked = TRUE;
        }
        if (anyMarked)
            (*MarkWindow) (pWin->parent);
        result = anyMarked;
    }
    XQ_NORMAL_ROOT(pWin);
    XQ_SCREEN_WRAP(pScreen, MarkOverlappedWindows);
    XQ_DEBUG_MSG("MARKOVERLAPPEDWINDOWS end\n");

    return result;
}

static void
expose_1(WindowPtr pWin)
{
    WindowPtr pChild;

    if (!pWin->realized)
        return;

    pWin->drawable.pScreen->PaintWindow(pWin, &pWin->borderClip, PW_BACKGROUND);

    /* FIXME: comments in windowstr.h indicate that borderClip doesn't
       include subwindow visibility. But I'm not so sure.. so we may
       be exposing too much.. */

    miSendExposures(pWin, &pWin->borderClip,
                    pWin->drawable.x, pWin->drawable.y);

    for (pChild = pWin->firstChild; pChild != NULL; pChild = pChild->nextSib)
        expose_1(pChild);
}

void
xqScreenExpose(ScreenPtr pScreen)
{
    expose_1(pScreen->root);
}

ColormapPtr
xqGetColormap(ScreenPtr pScreen)
{
    XQScreenRec *s = XQ_SCREEN_REC(pScreen);

    return s->colormap;
}

static void
xqInstallColormap(ColormapPtr pMap)
{
    ScreenPtr pScreen = pMap->pScreen;
    XQScreenRec *s = XQ_SCREEN_REC(pScreen);

    XQ_SCREEN_UNWRAP(pScreen, InstallColormap);

    if (s->colormap != pMap) {
        s->colormap = pMap;
        s->colormap_changed = TRUE;
        xqQueueRedisplay(pScreen);
    }

    pScreen->InstallColormap(pMap);

    XQ_SCREEN_WRAP(pScreen, InstallColormap);
}

static void
xqUninstallColormap(ColormapPtr pMap)
{
    ScreenPtr pScreen = pMap->pScreen;
    XQScreenRec *s = XQ_SCREEN_REC(pScreen);

    XQ_SCREEN_UNWRAP(pScreen, UninstallColormap);

    if (s->colormap == pMap)
        s->colormap = NULL;

    pScreen->UninstallColormap(pMap);

    XQ_SCREEN_WRAP(pScreen, UninstallColormap);
}

static void
xqStoreColors(ColormapPtr pMap, int ndef, xColorItem * pdef)
{
    ScreenPtr pScreen = pMap->pScreen;
    XQScreenRec *s = XQ_SCREEN_REC(pScreen);

    XQ_SCREEN_UNWRAP(pScreen, StoreColors);

    if (s->colormap == pMap && ndef > 0) {
        s->colormap_changed = TRUE;
        xqQueueRedisplay(pScreen);
    }

    pScreen->StoreColors(pMap, ndef, pdef);

    XQ_SCREEN_WRAP(pScreen, StoreColors);
}

static CARD32
xqRedisplayCallback(OsTimerPtr timer, CARD32 time, void *arg)
{
    XQScreenRec *screenRec = arg;

    if (!screenRec->redisplay_queued) {
        /* No update needed. Stop the timer. */

        screenRec->redisplay_timer_set = FALSE;
        return 0;
    }

    screenRec->redisplay_queued = FALSE;

    /* Mark that we should redisplay before waiting for I/O next time */
    screenRec->redisplay_expired = TRUE;

    /* Reinstall the timer immediately, so we get as close to our
       redisplay interval as possible. */

    return XQ_REDISPLAY_DELAY;
}

/*
 * xqQueueRedisplay
 *  Queue a redisplay after a timer delay to ensure we do not redisplay
 *  too frequently.
 */
void
xqQueueRedisplay(ScreenPtr pScreen)
{
    XQScreenRec *screenRec = XQ_SCREEN_REC(pScreen);

    screenRec->redisplay_queued = TRUE;

    if (screenRec->redisplay_timer_set)
        return;

    screenRec->redisplay_timer = TimerSet(screenRec->redisplay_timer,
                                          0, XQ_REDISPLAY_DELAY,
                                          xqRedisplayCallback, screenRec);
    screenRec->redisplay_timer_set = TRUE;
}

/*
 * xqBlockHandler
 *  If the redisplay timer has expired, flush drawing before blocking
 *  on select().
 */
static void
xqBlockHandler(void *pbdata, void *ptimeout)
{
    ScreenPtr pScreen = pbdata;
    XQScreenRec *screenRec = XQ_SCREEN_REC(pScreen);

    if (screenRec->redisplay_expired) {
        screenRec->redisplay_expired = FALSE;

        xqRedisplayScreen(pScreen);
    }
}

static void
xqWakeupHandler(void *data, int result)
{
    // nothing here
}

static Bool
xqAllocatePrivates(ScreenPtr pScreen)
{
    XQScreenRec *s;

    if (!dixRegisterPrivateKey
        (&xqGCPrivateKeyRec, PRIVATE_GC, sizeof(XQGCRec)))
        return FALSE;
    if (!dixRegisterPrivateKey(&xqScreenPrivateKeyRec, PRIVATE_SCREEN, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&xqWindowPrivateKeyRec, PRIVATE_WINDOW, 0))
        return FALSE;
    if (!dixRegisterPrivateKey
        (&xqWindowOldPixmapPrivateKeyRec, PRIVATE_WINDOW, 0))
        return FALSE;

    s = malloc(sizeof(XQScreenRec));
    if (!s)
        return FALSE;
    XQ_SET_SCREEN_REC(pScreen, s);

    s->pixmap_data = NULL;
    s->pixmap_data_size = 0;

    s->redisplay_timer = NULL;
    s->redisplay_timer_set = FALSE;

    return TRUE;
}

static void
xqWrapScreen(ScreenPtr pScreen)
{
    XQScreenRec *s = XQ_SCREEN_REC(pScreen);

#define XQ_WRAP(a) \
    if (pScreen->a) { \
        s->a = pScreen->a; \
    } else { \
        XQ_DEBUG_MSG("null screen fn " #a "\n"); \
        s->a = NULL; \
    } \
    pScreen->a = xq##a

    XQ_WRAP(CreateScreenResources);
    XQ_WRAP(CloseScreen);
    XQ_WRAP(CreateGC);
    XQ_WRAP(CopyWindow);
    XQ_WRAP(PaintWindow);
    XQ_WRAP(GetImage);
    XQ_WRAP(SourceValidate);
    XQ_WRAP(CreateWindow);
    XQ_WRAP(DestroyWindow);
    XQ_WRAP(RealizeWindow);
    XQ_WRAP(UnrealizeWindow);
    XQ_WRAP(MoveWindow);
    XQ_WRAP(PositionWindow);
    XQ_WRAP(ResizeWindow);
    XQ_WRAP(RestackWindow);
    XQ_WRAP(ReparentWindow);
    XQ_WRAP(ChangeBorderWidth);
    XQ_WRAP(MarkOverlappedWindows);
    XQ_WRAP(ValidateTree);
    XQ_WRAP(ChangeWindowAttributes);
    XQ_WRAP(InstallColormap);
    XQ_WRAP(UninstallColormap);
    XQ_WRAP(StoreColors);

    XQ_WRAP(SetShape);

    {
        // PictureScreen procs don't use normal screen wrapping
        PictureScreenPtr ps = GetPictureScreen(pScreen);

        s->Composite = ps->Composite;
        ps->Composite = xqComposite;
        s->Glyphs = ps->Glyphs;
        ps->Glyphs = xqGlyphs;
        s->Trapezoids = ps->Trapezoids;
        ps->Trapezoids = xqTrapezoids;
        s->Triangles = ps->Triangles;
        ps->Triangles = xqTriangles;
        s->CompositeRects = ps->CompositeRects;
        ps->CompositeRects = xqCompositeRects;
    }

    // XQ_WRAP(ClearToBackground); fixme put this back? useful for shaped wins?

#undef XQ_WRAP
}

/*
 * xqRootlessInit
 *  Called by xqSetupScreen to initialize the rootless code.
 *  Rootless wraps lots of stuff and needs a bunch of devPrivates.
 */
Bool
xqRootlessInit(ScreenPtr pScreen)
{
    XQScreenRec *s;

    if (!xqAllocatePrivates(pScreen))
        return FALSE;

    s = XQ_SCREEN_REC(pScreen);

    s->colormap = NULL;
    s->redisplay_expired = FALSE;

    xqWrapScreen(pScreen);

    if (!RegisterBlockAndWakeupHandlers(xqBlockHandler,
                                        xqWakeupHandler,
                                        (void *) pScreen)) {
        return FALSE;
    }

    return TRUE;
}

void
xqUpdateRooted(Bool state)
{
    int i;

    if (!state) {
        for (i = 0; i < screenInfo.numScreens; i++)
            xqDisableRoot(screenInfo.screens[i]);
    }
    else {
        for (i = 0; i < screenInfo.numScreens; i++)
            xqEnableRoot(screenInfo.screens[i]);
    }
}
