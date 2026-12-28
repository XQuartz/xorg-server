/*
 * Graphics Context support for rootless mode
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
#include "mi.h"
#include "scrnintstr.h"
#include "gcstruct.h"
#include "pixmapstr.h"
#include "windowstr.h"
#include "dixfontstr.h"
#include "mivalidate.h"
#include "fb.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>

#include "xqRootless.h"

// GC functions
static void xqValidateGC(GCPtr pGC, unsigned long changes,
                         DrawablePtr pDrawable);
static void xqChangeGC(GCPtr pGC, unsigned long mask);
static void xqCopyGC(GCPtr pGCSrc, unsigned long mask, GCPtr pGCDst);
static void xqDestroyGC(GCPtr pGC);
static void xqChangeClip(GCPtr pGC, int type, void *pvalue, int nrects);
static void xqDestroyClip(GCPtr pGC);
static void xqCopyClip(GCPtr pgcDst, GCPtr pgcSrc);

Bool xqCreateGC(GCPtr pGC);

GCFuncs xqGCFuncs = {
    xqValidateGC,
    xqChangeGC,
    xqCopyGC,
    xqDestroyGC,
    xqChangeClip,
    xqDestroyClip,
    xqCopyClip,
};

// GC operations
static void xqFillSpans(DrawablePtr dst, GCPtr pGC, int nInit,
                        DDXPointPtr pptInit, int *pwidthInit, int sorted);
static void xqSetSpans(DrawablePtr dst, GCPtr pGC, char *pSrc,
                       DDXPointPtr pptInit, int *pwidthInit,
                       int nspans, int sorted);
static void xqPutImage(DrawablePtr dst, GCPtr pGC,
                       int depth, int x, int y, int w, int h,
                       int leftPad, int format, char *pBits);
static RegionPtr xqCopyArea(DrawablePtr pSrc, DrawablePtr dst, GCPtr pGC,
                            int srcx, int srcy, int w, int h,
                            int dstx, int dsty);
static RegionPtr xqCopyPlane(DrawablePtr pSrc, DrawablePtr dst,
                             GCPtr pGC, int srcx, int srcy,
                             int w, int h, int dstx, int dsty,
                             unsigned long plane);
static void xqPolyPoint(DrawablePtr dst, GCPtr pGC,
                        int mode, int npt, DDXPointPtr pptInit);
static void xqPolylines(DrawablePtr dst, GCPtr pGC,
                        int mode, int npt, DDXPointPtr pptInit);
static void xqPolySegment(DrawablePtr dst, GCPtr pGC,
                          int nseg, xSegment * pSeg);
static void xqPolyRectangle(DrawablePtr dst, GCPtr pGC,
                            int nRects, xRectangle *pRects);
static void xqPolyArc(DrawablePtr dst, GCPtr pGC, int narcs,
                      xArc * parcs);
static void xqFillPolygon(DrawablePtr dst, GCPtr pGC, int shape, int mode,
                          int count, DDXPointPtr pptInit);
static void xqPolyFillRect(DrawablePtr dst, GCPtr pGC, int nRectsInit,
                           xRectangle *pRectsInit);
static void xqPolyFillArc(DrawablePtr dst, GCPtr pGC, int narcsInit,
                          xArc * parcsInit);
static int xqPolyText8(DrawablePtr dst, GCPtr pGC, int x, int y,
                       int count, char *chars);
static int xqPolyText16(DrawablePtr dst, GCPtr pGC, int x, int y,
                        int count, unsigned short *chars);
static void xqImageText8(DrawablePtr dst, GCPtr pGC, int x, int y,
                         int count, char *chars);
static void xqImageText16(DrawablePtr dst, GCPtr pGC, int x, int y,
                          int count, unsigned short *chars);
static void xqImageGlyphBlt(DrawablePtr dst, GCPtr pGC, int x, int y,
                            unsigned int nglyphInit,
                            CharInfoPtr * ppciInit, void *unused);
static void xqPolyGlyphBlt(DrawablePtr dst, GCPtr pGC, int x, int y,
                           unsigned int nglyph, CharInfoPtr * ppci,
                           void *pglyphBase);
static void xqPushPixels(GCPtr pGC, PixmapPtr pBitMap, DrawablePtr dst,
                         int dx, int dy, int xOrg, int yOrg);

static GCOps xqGCOps = {
    xqFillSpans,
    xqSetSpans,
    xqPutImage,
    xqCopyArea,
    xqCopyPlane,
    xqPolyPoint,
    xqPolylines,
    xqPolySegment,
    xqPolyRectangle,
    xqPolyArc,
    xqFillPolygon,
    xqPolyFillRect,
    xqPolyFillArc,
    xqPolyText8,
    xqPolyText16,
    xqImageText8,
    xqImageText16,
    xqImageGlyphBlt,
    xqPolyGlyphBlt,
    xqPushPixels
};

/*
   If XQ_PROTECT_ALPHA is set, we have to make sure that the alpha
   channel of the on screen windows is always opaque. fb makes this harder
   than it would otherwise be by noticing that a planemask of 0x00ffffff
   includes all bits when depth==24, and so it "optimizes" the planemask to
   0xffffffff. We work around this by temporarily setting depth=bpp while
   changing the GC.

   So the normal situation (in 32 bit mode) is that the planemask is
   0x00ffffff and thus fb leaves the alpha channel alone. The Xplugin
   frame code is responsible for setting the alpha channel opaque
   initially.

   Unfortunately drawing with a planemask that doesn't have all bits set
   normally causes fb to fall off its fastest paths when blitting and
   filling.  So we try to recognize when we can relax the planemask back to
   0xffffffff, and do that for the duration of the drawing operation,
   setting the alpha channel in fg/bg pixels to opaque at the same time. We
   can do this when drawing op is GXcopy. We can also do this when copying
   from another window since its alpha channel must also be opaque.

   The three macros below are used to implement this. Drawing ops that can
   potentially have their planemask relaxed look like:

   OP {
       XQ_GC_SAVE(gc);
       XQ_GCOP_UNWRAP(gc);

       ...

       if (canAccelxxx(..) && otherwise-suitable)
            XQ_GC_UNSET_PM(gc, dst);

       gc->funcs->OP(gc, ...);

       XQ_GC_RESTORE(gc, dst);
       XQ_GCOP_WRAP(gc);
   }

 */

#define XQ_GC_SAVE(pGC) 				\
    unsigned long _save_fg = (pGC)->fgPixel;	\
    unsigned long _save_bg = (pGC)->bgPixel;	\
    unsigned long _save_pm = (pGC)->planemask;	\
    Bool _changed = FALSE

#define XQ_GC_RESTORE(pGC, pDraw)					\
    do {							\
        if (_changed) {						\
            unsigned int depth = (pDraw)->depth;		\
            (pGC)->fgPixel = _save_fg;				\
            (pGC)->bgPixel = _save_bg;				\
            (pGC)->planemask = _save_pm;			\
            (pDraw)->depth = (pDraw)->bitsPerPixel;		\
            XQ_VALIDATE_GC(pGC, GCForeground | GCBackground |	\
                           GCPlaneMask, pDraw);			\
            (pDraw)->depth = depth;				\
        }							\
    } while (0)

#define XQ_GC_UNSET_PM(pGC, pDraw)						\
    do {								\
        unsigned int mask = XQ_ALPHA_MASK ((pDraw)->bitsPerPixel);	\
        if (((pGC)->planemask & mask) != mask) {			\
            unsigned int depth = (pDraw)->depth;			\
            (pGC)->fgPixel |= mask;					\
            (pGC)->bgPixel |= mask;					\
            (pGC)->planemask |= mask;					\
            (pDraw)->depth = (pDraw)->bitsPerPixel;			\
            XQ_VALIDATE_GC(pGC, GCForeground |				\
                           GCBackground | GCPlaneMask, pDraw);		\
            (pDraw)->depth = depth;					\
            _changed = TRUE;						\
        }								\
    } while (0)

#define XQ_VALIDATE_GC(pGC, changes, pDrawable)				\
    do {								\
        pGC->funcs->ValidateGC(pGC, changes, pDrawable);		\
        if (((WindowPtr) pDrawable)->viewable) {			\
            gcrec->originalOps = pGC->ops;				\
        }								\
    } while(0)

static XQWindowRec *
canAccelBlit(DrawablePtr pDraw, GCPtr pGC)
{
    WindowPtr pTop;
    XQWindowRec *winRec;
    unsigned int pm;

    if (pGC->alu != GXcopy)
        return NULL;

    if (pDraw->type != DRAWABLE_WINDOW)
        return NULL;

    pm = ~XQ_ALPHA_MASK(pDraw->bitsPerPixel);
    if ((pGC->planemask & pm) != pm)
        return NULL;

    pTop = xqTopLevelParent((WindowPtr) pDraw);
    if (pTop == NULL)
        return NULL;

    winRec = XQ_WIN_REC(pTop);
    if (winRec == NULL)
        return NULL;

    return winRec;
}

static inline XQWindowRec *
canAccelFill(DrawablePtr pDraw, GCPtr pGC)
{
    if (pGC->fillStyle != FillSolid)
        return NULL;

    return canAccelBlit(pDraw, pGC);
}

/*
 * Screen function to create a graphics context
 */
Bool
xqCreateGC(GCPtr pGC)
{
    XQGCRec *gcrec;
    XQScreenRec *s;
    Bool result;

    XQ_SCREEN_UNWRAP(pGC->pScreen, CreateGC);
    s = XQ_SCREEN_REC(pGC->pScreen);
    result = s->CreateGC(pGC);

    gcrec = (XQGCRec *)
        dixLookupPrivate(&pGC->devPrivates, xqGCPrivateKey);
    gcrec->originalOps = NULL;  // don't wrap ops yet
    gcrec->originalFuncs = pGC->funcs;
    pGC->funcs = &xqGCFuncs;

    XQ_SCREEN_WRAP(pGC->pScreen, CreateGC);
    return result;
}

/*
 * GC funcs
 *
 * These wrap lower level GC funcs.
 * ValidateGC wraps the GC ops iff dest is viewable.
 * All the others just unwrap and call.
 */

// GCFUNC_UNRAP assumes funcs have been wrapped and
// does not assume ops have been wrapped
#define XQ_GCFUNC_UNWRAP(pGC) \
    XQGCRec *gcrec = (XQGCRec *) \
	dixLookupPrivate(&(pGC)->devPrivates, xqGCPrivateKey); \
    (pGC)->funcs = gcrec->originalFuncs; \
    if (gcrec->originalOps) { \
        (pGC)->ops = gcrec->originalOps; \
}

#define XQ_GCFUNC_WRAP(pGC) \
    gcrec->originalFuncs = (pGC)->funcs; \
    (pGC)->funcs = &xqGCFuncs; \
    if (gcrec->originalOps) { \
        gcrec->originalOps = (pGC)->ops; \
        (pGC)->ops = &xqGCOps; \
}

/*
 * Empty clip for the paths that must draw nothing and cannot allocate. With freeCompClip FALSE, mi replaces it and does
 * not write through it or free it.
 */
static RegionRec xqEmptyClip = { {0, 0, 0, 0}, &RegionEmptyData };

/*
 * xqInstallCompositeClip
 *  Give pGC a composite clip that it owns. Do not modify the old one in place: with no client clip, it is the window's
 *  own clipList.
 */
static void
xqInstallCompositeClip(GCPtr pGC, RegionPtr pNewClip)
{
    if (pGC->freeCompClip)
        RegionDestroy(pGC->pCompositeClip);

    pGC->pCompositeClip = pNewClip;
    pGC->freeCompClip = TRUE;
}

/*
 * xqCloseCompositeClip
 *  Reduce pGC's composite clip to nothing, without allocating.
 */
static void
xqCloseCompositeClip(GCPtr pGC)
{
    if (pGC->freeCompClip)
        RegionDestroy(pGC->pCompositeClip);

    pGC->pCompositeClip = &xqEmptyClip;
    pGC->freeCompClip = FALSE;
}

/*
 * xqClampCompositeClip
 *  Bound the composite clip of a window that draws into the screen pixmap. xqMiValidateTree() and
 *  xqBoundRootClips() bound the window clips. This clamp is a second guard on each ValidateGC through rootless.
 */
static void
xqClampCompositeClip(GCPtr pGC, WindowPtr pWin)
{
    RegionPtr pClip = pGC->pCompositeClip;
    RegionPtr pNewClip;
    BoxPtr pExtents;
    BoxRec box;

    if (pClip == NULL || !xqWindowIsScreenBacked(pWin))
        return;

    /* A nil region's extents say nothing about what it covers. */
    if (RegionNil(pClip))
        return;

    if (!xqGetScreenPixmapBox(pWin->drawable.pScreen, &box)) {
        /* Nothing to bound against, so draw nothing. */
        xqCloseCompositeClip(pGC);
        return;
    }

    pExtents = RegionExtents(pClip);
    if (pExtents->x1 >= box.x1 && pExtents->y1 >= box.y1 &&
        pExtents->x2 <= box.x2 && pExtents->y2 <= box.y2)
        return;

    XQ_DEBUG_MSG("clip of window %p (%d,%d %d,%d) escapes the screen pixmap "
                 "(%d,%d %d,%d); clamping\n", pWin,
                 pExtents->x1, pExtents->y1, pExtents->x2, pExtents->y2,
                 box.x1, box.y1, box.x2, box.y2);

    /* RegionCreate returns a shared static on failure, not NULL. */
    pNewClip = RegionCreate(&box, 1);
    if (RegionNar(pNewClip)) {
        RegionDestroy(pNewClip);
        xqCloseCompositeClip(pGC);
        return;
    }

    RegionIntersect(pNewClip, pNewClip, pClip);
    xqInstallCompositeClip(pGC, pNewClip);
}

static void
xqValidateGC(GCPtr pGC, unsigned long changes, DrawablePtr pDrawable)
{
    XQ_GCFUNC_UNWRAP(pGC);

    gcrec->originalOps = NULL;

    if (pDrawable->type == DRAWABLE_WINDOW) {
#ifdef XQ_PROTECT_ALPHA
        unsigned int depth = pDrawable->depth;

        // We force a planemask so fb doesn't overwrite the alpha channel.
        // Left to its own devices, fb will optimize away the planemask.
        pDrawable->depth = pDrawable->bitsPerPixel;
        pGC->planemask &= ~XQ_ALPHA_MASK(pDrawable->bitsPerPixel);
        XQ_VALIDATE_GC(pGC, changes | GCPlaneMask, pDrawable);
        pDrawable->depth = depth;
#else
        XQ_VALIDATE_GC(pGC, changes, pDrawable);
#endif
        xqClampCompositeClip(pGC, (WindowPtr) pDrawable);
    }
    else {
        pGC->funcs->ValidateGC(pGC, changes, pDrawable);
    }

    XQ_GCFUNC_WRAP(pGC);
}

static void
xqChangeGC(GCPtr pGC, unsigned long mask)
{
    XQ_GCFUNC_UNWRAP(pGC);
    pGC->funcs->ChangeGC(pGC, mask);
    XQ_GCFUNC_WRAP(pGC);
}

static void
xqCopyGC(GCPtr pGCSrc, unsigned long mask, GCPtr pGCDst)
{
    XQ_GCFUNC_UNWRAP(pGCDst);
    pGCDst->funcs->CopyGC(pGCSrc, mask, pGCDst);
    XQ_GCFUNC_WRAP(pGCDst);
}

static void
xqDestroyGC(GCPtr pGC)
{
    XQ_GCFUNC_UNWRAP(pGC);
    pGC->funcs->DestroyGC(pGC);
    XQ_GCFUNC_WRAP(pGC);
}

static void
xqChangeClip(GCPtr pGC, int type, void *pvalue, int nrects)
{
    XQ_GCFUNC_UNWRAP(pGC);
    pGC->funcs->ChangeClip(pGC, type, pvalue, nrects);
    XQ_GCFUNC_WRAP(pGC);
}

static void
xqDestroyClip(GCPtr pGC)
{
    XQ_GCFUNC_UNWRAP(pGC);
    pGC->funcs->DestroyClip(pGC);
    XQ_GCFUNC_WRAP(pGC);
}

static void
xqCopyClip(GCPtr pgcDst, GCPtr pgcSrc)
{
    XQ_GCFUNC_UNWRAP(pgcDst);
    pgcDst->funcs->CopyClip(pgcDst, pgcSrc);
    XQ_GCFUNC_WRAP(pgcDst);
}

/*
 * GC ops
 *
 * We can't use shadowfb because shadowfb assumes one pixmap
 * and our root window is a special case.
 * However, much of this code is copied from shadowfb.
 */

// assumes both funcs and ops are wrapped
#define XQ_GCOP_UNWRAP(pGC) \
    XQGCRec *gcrec = (XQGCRec *) \
        dixLookupPrivate(&(pGC)->devPrivates, xqGCPrivateKey); \
    const GCFuncs *saveFuncs = pGC->funcs; \
    (pGC)->funcs = gcrec->originalFuncs; \
    (pGC)->ops = gcrec->originalOps;

#define XQ_GCOP_WRAP(pGC) \
    gcrec->originalOps = (pGC)->ops; \
    (pGC)->funcs = saveFuncs; \
    (pGC)->ops = &xqGCOps;

static void
xqFillSpans(DrawablePtr dst, GCPtr pGC, int nInit,
            DDXPointPtr pptInit, int *pwidthInit, int sorted)
{
    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("fill spans start ");

    if (nInit <= 0) {
        pGC->ops->FillSpans(dst, pGC, nInit, pptInit, pwidthInit, sorted);
    }
    else {
        DDXPointPtr ppt = pptInit;
        int *pwidth = pwidthInit;
        int i = nInit;
        BoxRec box;

        box.x1 = ppt->x;
        box.x2 = box.x1 + *pwidth;
        box.y2 = box.y1 = ppt->y;

        while (--i) {
            ppt++;
            pwidth++;
            if (box.x1 > ppt->x)
                box.x1 = ppt->x;
            if (box.x2 < (ppt->x + *pwidth))
                box.x2 = ppt->x + *pwidth;
            if (box.y1 > ppt->y)
                box.y1 = ppt->y;
            else if (box.y2 < ppt->y)
                box.y2 = ppt->y;
        }

        box.y2++;

        xqStartDrawing((WindowPtr) dst);

        if (canAccelFill(dst, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        pGC->ops->FillSpans(dst, pGC, nInit, pptInit, pwidthInit, sorted);

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("fill spans end\n");
}

static void
xqSetSpans(DrawablePtr dst, GCPtr pGC, char *pSrc,
           DDXPointPtr pptInit, int *pwidthInit, int nspans, int sorted)
{
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("set spans start ");

    if (nspans <= 0) {
        pGC->ops->SetSpans(dst, pGC, pSrc, pptInit, pwidthInit, nspans, sorted);
    }
    else {
        DDXPointPtr ppt = pptInit;
        int *pwidth = pwidthInit;
        int i = nspans;
        BoxRec box;

        box.x1 = ppt->x;
        box.x2 = box.x1 + *pwidth;
        box.y2 = box.y1 = ppt->y;

        while (--i) {
            ppt++;
            pwidth++;
            if (box.x1 > ppt->x)
                box.x1 = ppt->x;
            if (box.x2 < (ppt->x + *pwidth))
                box.x2 = ppt->x + *pwidth;
            if (box.y1 > ppt->y)
                box.y1 = ppt->y;
            else if (box.y2 < ppt->y)
                box.y2 = ppt->y;
        }

        box.y2++;

        xqStartDrawing((WindowPtr) dst);
        pGC->ops->SetSpans(dst, pGC, pSrc, pptInit, pwidthInit, nspans, sorted);

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("set spans end\n");
}

static void
xqPutImage(DrawablePtr dst, GCPtr pGC,
           int depth, int x, int y, int w, int h,
           int leftPad, int format, char *pBits)
{
    BoxRec box;

    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("put image start ");

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->PutImage(dst, pGC, depth, x, y, w, h, leftPad, format, pBits);

    box.x1 = x + dst->x;
    box.x2 = box.x1 + w;
    box.y1 = y + dst->y;
    box.y2 = box.y1 + h;

    XQ_TRIM_BOX(box, pGC);
    if (XQ_BOX_NOT_EMPTY(box))
        xqDamageBox((WindowPtr) dst, &box);

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("put image end\n");
}

/* changed area is *dest* rect */
static RegionPtr
xqCopyArea(DrawablePtr pSrc, DrawablePtr dst, GCPtr pGC,
           int srcx, int srcy, int w, int h, int dstx, int dsty)
{
    RegionPtr result;
    BoxRec box;

    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);

    XQ_DEBUG_MSG("copy area start (src %p, dst %p)", pSrc, dst);

    if (pSrc->type == DRAWABLE_WINDOW && xqIsFramedWindow((WindowPtr) pSrc)) {
        /* If both source and dest are windows, and we're doing
           a simple copy operation, we can remove the alpha-protecting
           planemask (since source has opaque alpha as well) */

        if (canAccelBlit(pSrc, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        xqStartDrawing((WindowPtr) pSrc);
    }
    xqStartDrawing((WindowPtr) dst);
    result = pGC->ops->CopyArea(pSrc, dst, pGC, srcx, srcy, w, h, dstx, dsty);

    box.x1 = dstx + dst->x;
    box.x2 = box.x1 + w;
    box.y1 = dsty + dst->y;
    box.y2 = box.y1 + h;

    XQ_TRIM_BOX(box, pGC);
    if (XQ_BOX_NOT_EMPTY(box))
        xqDamageBox((WindowPtr) dst, &box);

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("copy area end\n");
    return result;
}

/* changed area is *dest* rect */
static RegionPtr
xqCopyPlane(DrawablePtr pSrc, DrawablePtr dst,
            GCPtr pGC, int srcx, int srcy,
            int w, int h, int dstx, int dsty, unsigned long plane)
{
    RegionPtr result;
    BoxRec box;

    XQ_GCOP_UNWRAP(pGC);

    XQ_DEBUG_MSG("copy plane start ");

    if (pSrc->type == DRAWABLE_WINDOW && xqIsFramedWindow((WindowPtr) pSrc)) {
        xqStartDrawing((WindowPtr) pSrc);
    }
    xqStartDrawing((WindowPtr) dst);
    result = pGC->ops->CopyPlane(pSrc, dst, pGC, srcx, srcy, w, h,
                                 dstx, dsty, plane);

    box.x1 = dstx + dst->x;
    box.x2 = box.x1 + w;
    box.y1 = dsty + dst->y;
    box.y2 = box.y1 + h;

    XQ_TRIM_BOX(box, pGC);
    if (XQ_BOX_NOT_EMPTY(box))
        xqDamageBox((WindowPtr) dst, &box);

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("copy plane end\n");
    return result;
}

// Options for size of changed area:
//  0 = box per point
//  1 = big box around all points
//  2 = accumulate point in 20 pixel radius
#define XQ_CHANGED_AREA 1
#define XQ_ABS(a) ((a) > 0 ? (a) : -(a))

/* changed area is box around all points */
static void
xqPolyPoint(DrawablePtr dst, GCPtr pGC,
            int mode, int npt, DDXPointPtr pptInit)
{
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("polypoint start ");

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->PolyPoint(dst, pGC, mode, npt, pptInit);

    if (npt > 0) {
#if XQ_CHANGED_AREA==0
        // box per point
        BoxRec box;

        while (npt) {
            box.x1 = pptInit->x;
            box.y1 = pptInit->y;
            box.x2 = box.x1 + 1;
            box.y2 = box.y1 + 1;

            XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
            if (XQ_BOX_NOT_EMPTY(box))
                xqDamageBox((WindowPtr) dst, &box);

            npt--;
            pptInit++;
        }

#elif XQ_CHANGED_AREA==1
        // one big box
        BoxRec box;

        box.x2 = box.x1 = pptInit->x;
        box.y2 = box.y1 = pptInit->y;
        while (--npt) {
            pptInit++;
            if (box.x1 > pptInit->x)
                box.x1 = pptInit->x;
            else if (box.x2 < pptInit->x)
                box.x2 = pptInit->x;
            if (box.y1 > pptInit->y)
                box.y1 = pptInit->y;
            else if (box.y2 < pptInit->y)
                box.y2 = pptInit->y;
        }

        box.x2++;
        box.y2++;

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);

#elif XQ_CHANGED_AREA==2
        // clever(?) method: accumulate point in 20-pixel radius
        BoxRec box;
        int firstx, firsty;

        box.x2 = box.x1 = firstx = pptInit->x;
        box.y2 = box.y1 = firsty = pptInit->y;
        while (--npt) {
            pptInit++;
            if (XQ_ABS(pptInit->x - firstx) > 20 || XQ_ABS(pptInit->y - firsty) > 20) {
                box.x2++;
                box.y2++;
                XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
                if (XQ_BOX_NOT_EMPTY(box))
                    xqDamageBox((WindowPtr) dst, &box);
                box.x2 = box.x1 = firstx = pptInit->x;
                box.y2 = box.y1 = firsty = pptInit->y;
            }
            else {
                if (box.x1 > pptInit->x)
                    box.x1 = pptInit->x;
                else if (box.x2 < pptInit->x)
                    box.x2 = pptInit->x;
                if (box.y1 > pptInit->y)
                    box.y1 = pptInit->y;
                else if (box.y2 < pptInit->y)
                    box.y2 = pptInit->y;
            }
        }
        box.x2++;
        box.y2++;
        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
#endif                          /* XQ_CHANGED_AREA */
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("polypoint end\n");
}

#undef XQ_CHANGED_AREA

/* changed area is box around each line */
static void
xqPolylines(DrawablePtr dst, GCPtr pGC,
            int mode, int npt, DDXPointPtr pptInit)
{
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("poly lines start ");

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->Polylines(dst, pGC, mode, npt, pptInit);

    if (npt > 0) {
        BoxRec box;
        int extra = pGC->lineWidth >> 1;

        box.x2 = box.x1 = pptInit->x;
        box.y2 = box.y1 = pptInit->y;

        if (npt > 1) {
            if (pGC->joinStyle == JoinMiter)
                extra = 6 * pGC->lineWidth;
            else if (pGC->capStyle == CapProjecting)
                extra = pGC->lineWidth;
        }

        if (mode == CoordModePrevious) {
            int x = box.x1;
            int y = box.y1;

            while (--npt) {
                pptInit++;
                x += pptInit->x;
                y += pptInit->y;
                if (box.x1 > x)
                    box.x1 = x;
                else if (box.x2 < x)
                    box.x2 = x;
                if (box.y1 > y)
                    box.y1 = y;
                else if (box.y2 < y)
                    box.y2 = y;
            }
        }
        else {
            while (--npt) {
                pptInit++;
                if (box.x1 > pptInit->x)
                    box.x1 = pptInit->x;
                else if (box.x2 < pptInit->x)
                    box.x2 = pptInit->x;
                if (box.y1 > pptInit->y)
                    box.y1 = pptInit->y;
                else if (box.y2 < pptInit->y)
                    box.y2 = pptInit->y;
            }
        }

        box.x2++;
        box.y2++;

        if (extra) {
            box.x1 -= extra;
            box.x2 += extra;
            box.y1 -= extra;
            box.y2 += extra;
        }

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("poly lines end\n");
}

/* changed area is box around each line segment */
static void
xqPolySegment(DrawablePtr dst, GCPtr pGC, int nseg, xSegment * pSeg)
{
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("poly segment start (dst %p)", dst);

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->PolySegment(dst, pGC, nseg, pSeg);

    if (nseg > 0) {
        BoxRec box;
        int extra = pGC->lineWidth;

        if (pGC->capStyle != CapProjecting)
            extra >>= 1;

        if (pSeg->x2 > pSeg->x1) {
            box.x1 = pSeg->x1;
            box.x2 = pSeg->x2;
        }
        else {
            box.x2 = pSeg->x1;
            box.x1 = pSeg->x2;
        }

        if (pSeg->y2 > pSeg->y1) {
            box.y1 = pSeg->y1;
            box.y2 = pSeg->y2;
        }
        else {
            box.y2 = pSeg->y1;
            box.y1 = pSeg->y2;
        }

        while (--nseg) {
            pSeg++;
            if (pSeg->x2 > pSeg->x1) {
                if (pSeg->x1 < box.x1)
                    box.x1 = pSeg->x1;
                if (pSeg->x2 > box.x2)
                    box.x2 = pSeg->x2;
            }
            else {
                if (pSeg->x2 < box.x1)
                    box.x1 = pSeg->x2;
                if (pSeg->x1 > box.x2)
                    box.x2 = pSeg->x1;
            }
            if (pSeg->y2 > pSeg->y1) {
                if (pSeg->y1 < box.y1)
                    box.y1 = pSeg->y1;
                if (pSeg->y2 > box.y2)
                    box.y2 = pSeg->y2;
            }
            else {
                if (pSeg->y2 < box.y1)
                    box.y1 = pSeg->y2;
                if (pSeg->y1 > box.y2)
                    box.y2 = pSeg->y1;
            }
        }

        box.x2++;
        box.y2++;

        if (extra) {
            box.x1 -= extra;
            box.x2 += extra;
            box.y1 -= extra;
            box.y2 += extra;
        }

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("poly segment end\n");
}

/* changed area is box around each line (not entire rects) */
static void
xqPolyRectangle(DrawablePtr dst, GCPtr pGC,
                int nRects, xRectangle *pRects)
{
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("poly rectangle start ");

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->PolyRectangle(dst, pGC, nRects, pRects);

    if (nRects > 0) {
        BoxRec box;
        int offset1, offset2, offset3;

        offset2 = pGC->lineWidth;
        if (!offset2)
            offset2 = 1;
        offset1 = offset2 >> 1;
        offset3 = offset2 - offset1;

        while (nRects--) {
            box.x1 = pRects->x - offset1;
            box.y1 = pRects->y - offset1;
            box.x2 = box.x1 + pRects->width + offset2;
            box.y2 = box.y1 + offset2;
            XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
            if (XQ_BOX_NOT_EMPTY(box))
                xqDamageBox((WindowPtr) dst, &box);

            box.x1 = pRects->x - offset1;
            box.y1 = pRects->y + offset3;
            box.x2 = box.x1 + offset2;
            box.y2 = box.y1 + pRects->height - offset2;
            XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
            if (XQ_BOX_NOT_EMPTY(box))
                xqDamageBox((WindowPtr) dst, &box);

            box.x1 = pRects->x + pRects->width - offset1;
            box.y1 = pRects->y + offset3;
            box.x2 = box.x1 + offset2;
            box.y2 = box.y1 + pRects->height - offset2;
            XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
            if (XQ_BOX_NOT_EMPTY(box))
                xqDamageBox((WindowPtr) dst, &box);

            box.x1 = pRects->x - offset1;
            box.y1 = pRects->y + pRects->height - offset1;
            box.x2 = box.x1 + pRects->width + offset2;
            box.y2 = box.y1 + offset2;
            XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
            if (XQ_BOX_NOT_EMPTY(box))
                xqDamageBox((WindowPtr) dst, &box);

            pRects++;
        }
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("poly rectangle end\n");
}

/* changed area is box around each arc (assumes all arcs are 360 degrees) */
static void
xqPolyArc(DrawablePtr dst, GCPtr pGC, int narcs, xArc * parcs)
{
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("poly arc start ");

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->PolyArc(dst, pGC, narcs, parcs);

    if (narcs > 0) {
        int extra = pGC->lineWidth >> 1;
        BoxRec box;

        box.x1 = parcs->x;
        box.x2 = box.x1 + parcs->width;
        box.y1 = parcs->y;
        box.y2 = box.y1 + parcs->height;

        /* should I break these up instead ? */

        while (--narcs) {
            parcs++;
            if (box.x1 > parcs->x)
                box.x1 = parcs->x;
            if (box.x2 < (parcs->x + parcs->width))
                box.x2 = parcs->x + parcs->width;
            if (box.y1 > parcs->y)
                box.y1 = parcs->y;
            if (box.y2 < (parcs->y + parcs->height))
                box.y2 = parcs->y + parcs->height;
        }

        if (extra) {
            box.x1 -= extra;
            box.x2 += extra;
            box.y1 -= extra;
            box.y2 += extra;
        }

        box.x2++;
        box.y2++;

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("poly arc end\n");
}

/* changed area is box around each poly */
static void
xqFillPolygon(DrawablePtr dst, GCPtr pGC,
              int shape, int mode, int count, DDXPointPtr pptInit)
{
    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("fill poly start (dst %p, fillStyle 0x%x)", dst,
                 pGC->fillStyle);

    if (count <= 2) {
        pGC->ops->FillPolygon(dst, pGC, shape, mode, count, pptInit);
    }
    else {
        DDXPointPtr ppt = pptInit;
        int i = count;
        BoxRec box;

        box.x2 = box.x1 = ppt->x;
        box.y2 = box.y1 = ppt->y;

        if (mode != CoordModeOrigin) {
            int x = box.x1;
            int y = box.y1;

            while (--i) {
                ppt++;
                x += ppt->x;
                y += ppt->y;
                if (box.x1 > x)
                    box.x1 = x;
                else if (box.x2 < x)
                    box.x2 = x;
                if (box.y1 > y)
                    box.y1 = y;
                else if (box.y2 < y)
                    box.y2 = y;
            }
        }
        else {
            while (--i) {
                ppt++;
                if (box.x1 > ppt->x)
                    box.x1 = ppt->x;
                else if (box.x2 < ppt->x)
                    box.x2 = ppt->x;
                if (box.y1 > ppt->y)
                    box.y1 = ppt->y;
                else if (box.y2 < ppt->y)
                    box.y2 = ppt->y;
            }
        }

        box.x2++;
        box.y2++;

        xqStartDrawing((WindowPtr) dst);

        if (canAccelFill(dst, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        pGC->ops->FillPolygon(dst, pGC, shape, mode, count, pptInit);

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("fill poly end\n");
}

/* changed area is the rects */
static void
xqPolyFillRect(DrawablePtr dst, GCPtr pGC,
               int nRectsInit, xRectangle *pRectsInit)
{
    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("fill rect start (dst %p, fillStyle 0x%x)", dst,
                 pGC->fillStyle);

    if (nRectsInit <= 0) {
        pGC->ops->PolyFillRect(dst, pGC, nRectsInit, pRectsInit);
    }
    else {
        BoxRec box;
        xRectangle *pRects = pRectsInit;
        int nRects = nRectsInit;

        box.x1 = pRects->x;
        box.x2 = box.x1 + pRects->width;
        box.y1 = pRects->y;
        box.y2 = box.y1 + pRects->height;

        while (--nRects) {
            pRects++;
            if (box.x1 > pRects->x)
                box.x1 = pRects->x;
            if (box.x2 < (pRects->x + pRects->width))
                box.x2 = pRects->x + pRects->width;
            if (box.y1 > pRects->y)
                box.y1 = pRects->y;
            if (box.y2 < (pRects->y + pRects->height))
                box.y2 = pRects->y + pRects->height;
        }

        xqStartDrawing((WindowPtr) dst);

        if (canAccelFill(dst, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        pGC->ops->PolyFillRect(dst, pGC, nRectsInit, pRectsInit);

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("fill rect end\n");
}

/* changed area is box around each arc (assuming arcs are all 360 degrees) */
static void
xqPolyFillArc(DrawablePtr dst, GCPtr pGC, int narcsInit, xArc * parcsInit)
{
    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("fill arc start ");

    if (narcsInit > 0) {
        BoxRec box;
        int narcs = narcsInit;
        xArc *parcs = parcsInit;

        box.x1 = parcs->x;
        box.x2 = box.x1 + parcs->width;
        box.y1 = parcs->y;
        box.y2 = box.y1 + parcs->height;

        /* should I break these up instead ? */

        while (--narcs) {
            parcs++;
            if (box.x1 > parcs->x)
                box.x1 = parcs->x;
            if (box.x2 < (parcs->x + parcs->width))
                box.x2 = parcs->x + parcs->width;
            if (box.y1 > parcs->y)
                box.y1 = parcs->y;
            if (box.y2 < (parcs->y + parcs->height))
                box.y2 = parcs->y + parcs->height;
        }

        xqStartDrawing((WindowPtr) dst);

        if (canAccelFill(dst, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        pGC->ops->PolyFillArc(dst, pGC, narcsInit, parcsInit);

        XQ_TRIM_AND_TRANSLATE_BOX(box, dst, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }
    else {
        pGC->ops->PolyFillArc(dst, pGC, narcsInit, parcsInit);
    }

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("fill arc end\n");
}

static void
xqImageText8(DrawablePtr dst, GCPtr pGC,
             int x, int y, int count, char *chars)
{
    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("imagetext8 start ");

    if (count > 0) {
        int top, bot, Min, Max;
        BoxRec box;

        top = max(FONTMAXBOUNDS(pGC->font, ascent), FONTASCENT(pGC->font));
        bot = max(FONTMAXBOUNDS(pGC->font, descent), FONTDESCENT(pGC->font));

        Min = count * FONTMINBOUNDS(pGC->font, characterWidth);
        if (Min > 0)
            Min = 0;
        Max = count * FONTMAXBOUNDS(pGC->font, characterWidth);
        if (Max < 0)
            Max = 0;

        /* ugh */
        box.x1 = dst->x + x + Min + FONTMINBOUNDS(pGC->font, leftSideBearing);
        box.x2 = dst->x + x + Max + FONTMAXBOUNDS(pGC->font, rightSideBearing);

        box.y1 = dst->y + y - top;
        box.y2 = dst->y + y + bot;

        xqStartDrawing((WindowPtr) dst);

        if (canAccelFill(dst, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        pGC->ops->ImageText8(dst, pGC, x, y, count, chars);

        XQ_TRIM_BOX(box, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }
    else {
        pGC->ops->ImageText8(dst, pGC, x, y, count, chars);
    }

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("imagetext8 end\n");
}

static int
xqPolyText8(DrawablePtr dst, GCPtr pGC,
            int x, int y, int count, char *chars)
{
    int width;                  // the result, sorta

    XQ_GCOP_UNWRAP(pGC);

    XQ_DEBUG_MSG("polytext8 start ");

    xqStartDrawing((WindowPtr) dst);
    width = pGC->ops->PolyText8(dst, pGC, x, y, count, chars);
    width -= x;

    if (width > 0) {
        BoxRec box;

        /* ugh */
        box.x1 = dst->x + x + FONTMINBOUNDS(pGC->font, leftSideBearing);
        box.x2 = dst->x + x + FONTMAXBOUNDS(pGC->font, rightSideBearing);

        if (count > 1) {
            box.x2 += width;
        }

        box.y1 = dst->y + y - FONTMAXBOUNDS(pGC->font, ascent);
        box.y2 = dst->y + y + FONTMAXBOUNDS(pGC->font, descent);

        XQ_TRIM_BOX(box, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("polytext8 end\n");
    return width + x;
}

static void
xqImageText16(DrawablePtr dst, GCPtr pGC,
              int x, int y, int count, unsigned short *chars)
{
    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("imagetext16 start ");

    if (count > 0) {
        int top, bot, Min, Max;
        BoxRec box;

        top = max(FONTMAXBOUNDS(pGC->font, ascent), FONTASCENT(pGC->font));
        bot = max(FONTMAXBOUNDS(pGC->font, descent), FONTDESCENT(pGC->font));

        Min = count * FONTMINBOUNDS(pGC->font, characterWidth);
        if (Min > 0)
            Min = 0;
        Max = count * FONTMAXBOUNDS(pGC->font, characterWidth);
        if (Max < 0)
            Max = 0;

        /* ugh */
        box.x1 = dst->x + x + Min + FONTMINBOUNDS(pGC->font, leftSideBearing);
        box.x2 = dst->x + x + Max + FONTMAXBOUNDS(pGC->font, rightSideBearing);

        box.y1 = dst->y + y - top;
        box.y2 = dst->y + y + bot;

        xqStartDrawing((WindowPtr) dst);

        if (canAccelFill(dst, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        pGC->ops->ImageText16(dst, pGC, x, y, count, chars);

        XQ_TRIM_BOX(box, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }
    else {
        pGC->ops->ImageText16(dst, pGC, x, y, count, chars);
    }

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("imagetext16 end\n");
}

static int
xqPolyText16(DrawablePtr dst, GCPtr pGC,
             int x, int y, int count, unsigned short *chars)
{
    int width;                  // the result, sorta

    XQ_GCOP_UNWRAP(pGC);

    XQ_DEBUG_MSG("polytext16 start ");

    xqStartDrawing((WindowPtr) dst);
    width = pGC->ops->PolyText16(dst, pGC, x, y, count, chars);
    width -= x;

    if (width > 0) {
        BoxRec box;

        /* ugh */
        box.x1 = dst->x + x + FONTMINBOUNDS(pGC->font, leftSideBearing);
        box.x2 = dst->x + x + FONTMAXBOUNDS(pGC->font, rightSideBearing);

        if (count > 1) {
            box.x2 += width;
        }

        box.y1 = dst->y + y - FONTMAXBOUNDS(pGC->font, ascent);
        box.y2 = dst->y + y + FONTMAXBOUNDS(pGC->font, descent);

        XQ_TRIM_BOX(box, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("polytext16 end\n");
    return width + x;
}

static void
xqImageGlyphBlt(DrawablePtr dst, GCPtr pGC,
                int x, int y, unsigned int nglyphInit,
                CharInfoPtr * ppciInit, void *unused)
{
    XQ_GC_SAVE(pGC);
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("imageglyph start ");

    if (nglyphInit > 0) {
        int top, bot, width = 0;
        BoxRec box;
        unsigned int nglyph = nglyphInit;
        CharInfoPtr *ppci = ppciInit;

        top = max(FONTMAXBOUNDS(pGC->font, ascent), FONTASCENT(pGC->font));
        bot = max(FONTMAXBOUNDS(pGC->font, descent), FONTDESCENT(pGC->font));

        box.x1 = ppci[0]->metrics.leftSideBearing;
        if (box.x1 > 0)
            box.x1 = 0;
        box.x2 = ppci[nglyph - 1]->metrics.rightSideBearing -
            ppci[nglyph - 1]->metrics.characterWidth;
        if (box.x2 < 0)
            box.x2 = 0;

        box.x2 += dst->x + x;
        box.x1 += dst->x + x;

        while (nglyph--) {
            width += (*ppci)->metrics.characterWidth;
            ppci++;
        }

        if (width > 0)
            box.x2 += width;
        else
            box.x1 += width;

        box.y1 = dst->y + y - top;
        box.y2 = dst->y + y + bot;

        xqStartDrawing((WindowPtr) dst);

        if (canAccelFill(dst, pGC)) {
            XQ_GC_UNSET_PM(pGC, dst);
        }

        pGC->ops->ImageGlyphBlt(dst, pGC, x, y, nglyphInit, ppciInit, unused);

        XQ_TRIM_BOX(box, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }
    else {
        pGC->ops->ImageGlyphBlt(dst, pGC, x, y, nglyphInit, ppciInit, unused);
    }

    XQ_GC_RESTORE(pGC, dst);
    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("imageglyph end\n");
}

static void
xqPolyGlyphBlt(DrawablePtr dst, GCPtr pGC,
               int x, int y, unsigned int nglyph,
               CharInfoPtr * ppci, void *pglyphBase)
{
    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("polyglyph start ");

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->PolyGlyphBlt(dst, pGC, x, y, nglyph, ppci, pglyphBase);

    if (nglyph > 0) {
        BoxRec box;

        /* ugh */
        box.x1 = dst->x + x + ppci[0]->metrics.leftSideBearing;
        box.x2 = dst->x + x + ppci[nglyph - 1]->metrics.rightSideBearing;

        if (nglyph > 1) {
            int width = 0;

            while (--nglyph) {
                width += (*ppci)->metrics.characterWidth;
                ppci++;
            }

            if (width > 0)
                box.x2 += width;
            else
                box.x1 += width;
        }

        box.y1 = dst->y + y - FONTMAXBOUNDS(pGC->font, ascent);
        box.y2 = dst->y + y + FONTMAXBOUNDS(pGC->font, descent);

        XQ_TRIM_BOX(box, pGC);
        if (XQ_BOX_NOT_EMPTY(box))
            xqDamageBox((WindowPtr) dst, &box);
    }

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("polyglyph end\n");
}

/* changed area is in dest */
static void
xqPushPixels(GCPtr pGC, PixmapPtr pBitMap, DrawablePtr dst,
             int dx, int dy, int xOrg, int yOrg)
{
    BoxRec box;

    XQ_GCOP_UNWRAP(pGC);
    XQ_DEBUG_MSG("push pixels start ");

    xqStartDrawing((WindowPtr) dst);
    pGC->ops->PushPixels(pGC, pBitMap, dst, dx, dy, xOrg, yOrg);

    box.x1 = xOrg + dst->x;
    box.x2 = box.x1 + dx;
    box.y1 = yOrg + dst->y;
    box.y2 = box.y1 + dy;

    XQ_TRIM_BOX(box, pGC);
    if (XQ_BOX_NOT_EMPTY(box))
        xqDamageBox((WindowPtr) dst, &box);

    XQ_GCOP_WRAP(pGC);
    XQ_DEBUG_MSG("push pixels end\n");
}
