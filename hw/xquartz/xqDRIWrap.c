/*
 * Copyright (c) 2009-2012 Apple Inc. All rights reserved.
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

#include <stddef.h>
#include "mi.h"
#include "scrnintstr.h"
#include "gcstruct.h"
#include "pixmapstr.h"
#include "windowstr.h"
#include "dixfontstr.h"
#include "mivalidate.h"
#include "xqDRIWrap.h"
#include "xqDRI.h"

#include <OpenGL/OpenGL.h>

typedef struct {
    GCOps const *originalOps;
} XQDRIGCRec;

typedef struct {
    GCOps *originalOps;
    CreateGCProcPtr CreateGC;
} XQDRIWrapScreenRec;

typedef struct {
    Bool didSave;
    int devKind;
    DevUnion devPrivate;
} XQDRISavedDrawableState;

static DevPrivateKeyRec xqDRIGCKeyRec;
#define xqDRIGCKey (&xqDRIGCKeyRec)

static DevPrivateKeyRec xqDRIWrapScreenKeyRec;
#define xqDRIWrapScreenKey (&xqDRIWrapScreenKeyRec)

static GCOps xqDRIGCOps;

#define XQ_DRI_WRAP(priv, real, member, func) { \
        priv->member = real->member; \
        real->member = func; \
}

#define XQ_DRI_UNWRAP(priv, real, member)     { \
        real->member = priv->member; \
}

static XQDRIGCRec *
xqDRIGetGCPriv(GCPtr pGC)
{
    return dixLookupPrivate(&pGC->devPrivates, xqDRIGCKey);
}

static void
xqDRIUnwrapGC(GCPtr pGC)
{
    XQDRIGCRec *pGCPriv = xqDRIGetGCPriv(pGC);

    pGC->ops = pGCPriv->originalOps;
}

static void
xqDRIWrapGC(GCPtr pGC)
{
    pGC->ops = &xqDRIGCOps;
}

static void
xqDRISurfaceSetDrawable(DrawablePtr pDraw,
                        XQDRISavedDrawableState *saved)
{
    saved->didSave = FALSE;

    if (pDraw->type == DRAWABLE_PIXMAP) {
        int pitch, width, height, bpp;
        void *buffer;

        if (xqDRIGetPixmapData(pDraw, &width, &height, &pitch, &bpp,
                               &buffer)) {
            PixmapPtr pPix = (PixmapPtr)pDraw;

            saved->devKind = pPix->devKind;
            saved->devPrivate.ptr = pPix->devPrivate.ptr;
            saved->didSave = TRUE;

            pPix->devKind = pitch;
            pPix->devPrivate.ptr = buffer;
        }
    }
}

static void
xqDRISurfaceRestoreDrawable(DrawablePtr pDraw,
                            XQDRISavedDrawableState *saved)
{
    PixmapPtr pPix = (PixmapPtr)pDraw;

    if (!saved->didSave)
        return;

    pPix->devKind = saved->devKind;
    pPix->devPrivate.ptr = saved->devPrivate.ptr;
}

static void
xqDRIFillSpans(DrawablePtr dst, GCPtr pGC, int nInit,
               DDXPointPtr pptInit, int *pwidthInit,
               int sorted)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->FillSpans(dst, pGC, nInit, pptInit, pwidthInit, sorted);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRISetSpans(DrawablePtr dst, GCPtr pGC, char *pSrc,
              DDXPointPtr pptInit, int *pwidthInit,
              int nspans, int sorted)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->SetSpans(dst, pGC, pSrc, pptInit, pwidthInit, nspans, sorted);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPutImage(DrawablePtr dst, GCPtr pGC,
              int depth, int x, int y, int w, int h,
              int leftPad, int format, char *pBits)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PutImage(dst, pGC, depth, x, y, w, h, leftPad, format, pBits);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static RegionPtr
xqDRICopyArea(DrawablePtr pSrc, DrawablePtr dst, GCPtr pGC,
              int srcx, int srcy, int w, int h,
              int dstx, int dsty)
{
    RegionPtr pReg;
    XQDRISavedDrawableState pSrcSaved, dstSaved;

    xqDRISurfaceSetDrawable(pSrc, &pSrcSaved);
    xqDRISurfaceSetDrawable(dst, &dstSaved);

    xqDRIUnwrapGC(pGC);

    pReg = pGC->ops->CopyArea(pSrc, dst, pGC, srcx, srcy, w, h, dstx, dsty);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(pSrc, &pSrcSaved);
    xqDRISurfaceRestoreDrawable(dst, &dstSaved);

    return pReg;
}

static RegionPtr
xqDRICopyPlane(DrawablePtr pSrc, DrawablePtr dst,
               GCPtr pGC, int srcx, int srcy,
               int w, int h, int dstx, int dsty,
               unsigned long plane)
{
    RegionPtr pReg;
    XQDRISavedDrawableState pSrcSaved, dstSaved;

    xqDRISurfaceSetDrawable(pSrc, &pSrcSaved);
    xqDRISurfaceSetDrawable(dst, &dstSaved);

    xqDRIUnwrapGC(pGC);

    pReg = pGC->ops->CopyPlane(pSrc, dst, pGC, srcx, srcy, w, h, dstx, dsty,
                               plane);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(pSrc, &pSrcSaved);
    xqDRISurfaceRestoreDrawable(dst, &dstSaved);

    return pReg;
}

static void
xqDRIPolyPoint(DrawablePtr dst, GCPtr pGC,
               int mode, int npt, DDXPointPtr pptInit)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PolyPoint(dst, pGC, mode, npt, pptInit);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPolylines(DrawablePtr dst, GCPtr pGC,
               int mode, int npt, DDXPointPtr pptInit)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->Polylines(dst, pGC, mode, npt, pptInit);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPolySegment(DrawablePtr dst, GCPtr pGC,
                 int nseg, xSegment *pSeg)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PolySegment(dst, pGC, nseg, pSeg);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPolyRectangle(DrawablePtr dst, GCPtr pGC,
                   int nRects, xRectangle *pRects)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PolyRectangle(dst, pGC, nRects, pRects);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}
static void
xqDRIPolyArc(DrawablePtr dst, GCPtr pGC, int narcs, xArc *parcs)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PolyArc(dst, pGC, narcs, parcs);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIFillPolygon(DrawablePtr dst, GCPtr pGC,
                 int shape, int mode, int count,
                 DDXPointPtr pptInit)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->FillPolygon(dst, pGC, shape, mode, count, pptInit);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPolyFillRect(DrawablePtr dst, GCPtr pGC,
                  int nRectsInit, xRectangle *pRectsInit)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PolyFillRect(dst, pGC, nRectsInit, pRectsInit);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPolyFillArc(DrawablePtr dst, GCPtr pGC,
                 int narcsInit, xArc *parcsInit)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PolyFillArc(dst, pGC, narcsInit, parcsInit);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static int
xqDRIPolyText8(DrawablePtr dst, GCPtr pGC,
               int x, int y, int count, char *chars)
{
    int ret;
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    ret = pGC->ops->PolyText8(dst, pGC, x, y, count, chars);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);

    return ret;
}

static int
xqDRIPolyText16(DrawablePtr dst, GCPtr pGC,
                int x, int y, int count, unsigned short *chars)
{
    int ret;
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    ret = pGC->ops->PolyText16(dst, pGC, x, y, count, chars);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);

    return ret;
}

static void
xqDRIImageText8(DrawablePtr dst, GCPtr pGC,
                int x, int y, int count, char *chars)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->ImageText8(dst, pGC, x, y, count, chars);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIImageText16(DrawablePtr dst, GCPtr pGC,
                 int x, int y, int count, unsigned short *chars)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->ImageText16(dst, pGC, x, y, count, chars);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIImageGlyphBlt(DrawablePtr dst, GCPtr pGC,
                   int x, int y, unsigned int nglyphInit,
                   CharInfoPtr *ppciInit, void *unused)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->ImageGlyphBlt(dst, pGC, x, y, nglyphInit, ppciInit, unused);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPolyGlyphBlt(DrawablePtr dst, GCPtr pGC,
                  int x, int y, unsigned int nglyph,
                  CharInfoPtr *ppci, void *pglyphBase)
{
    XQDRISavedDrawableState saved;

    xqDRISurfaceSetDrawable(dst, &saved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PolyGlyphBlt(dst, pGC, x, y, nglyph, ppci, pglyphBase);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(dst, &saved);
}

static void
xqDRIPushPixels(GCPtr pGC, PixmapPtr pBitMap, DrawablePtr dst,
                int dx, int dy, int xOrg, int yOrg)
{
    XQDRISavedDrawableState bitMapSaved, dstSaved;

    xqDRISurfaceSetDrawable(&pBitMap->drawable, &bitMapSaved);
    xqDRISurfaceSetDrawable(dst, &dstSaved);

    xqDRIUnwrapGC(pGC);

    pGC->ops->PushPixels(pGC, pBitMap, dst, dx, dy, xOrg, yOrg);

    xqDRIWrapGC(pGC);

    xqDRISurfaceRestoreDrawable(&pBitMap->drawable, &bitMapSaved);
    xqDRISurfaceRestoreDrawable(dst, &dstSaved);
}

static GCOps xqDRIGCOps = {
    xqDRIFillSpans,
    xqDRISetSpans,
    xqDRIPutImage,
    xqDRICopyArea,
    xqDRICopyPlane,
    xqDRIPolyPoint,
    xqDRIPolylines,
    xqDRIPolySegment,
    xqDRIPolyRectangle,
    xqDRIPolyArc,
    xqDRIFillPolygon,
    xqDRIPolyFillRect,
    xqDRIPolyFillArc,
    xqDRIPolyText8,
    xqDRIPolyText16,
    xqDRIImageText8,
    xqDRIImageText16,
    xqDRIImageGlyphBlt,
    xqDRIPolyGlyphBlt,
    xqDRIPushPixels
};

static Bool
xqDRICreateGC(GCPtr pGC)
{
    ScreenPtr pScreen = pGC->pScreen;
    XQDRIWrapScreenRec *pScreenPriv;
    XQDRIGCRec *pGCPriv;
    Bool ret;

    pScreenPriv = dixLookupPrivate(&pScreen->devPrivates, xqDRIWrapScreenKey);

    pGCPriv = xqDRIGetGCPriv(pGC);

    XQ_DRI_UNWRAP(pScreenPriv, pScreen, CreateGC);
    ret = pScreen->CreateGC(pGC);

    if (ret) {
        pGCPriv->originalOps = pGC->ops;
        pGC->ops = &xqDRIGCOps;
    }

    XQ_DRI_WRAP(pScreenPriv, pScreen, CreateGC, xqDRICreateGC);

    return ret;
}

/* Return false if an error occurred. */
Bool
xqDRIWrapInit(ScreenPtr pScreen)
{
    XQDRIWrapScreenRec *pScreenPriv;

    if (!dixRegisterPrivateKey(&xqDRIGCKeyRec, PRIVATE_GC, sizeof(XQDRIGCRec)))
        return FALSE;

    if (!dixRegisterPrivateKey(&xqDRIWrapScreenKeyRec, PRIVATE_SCREEN,
                               sizeof(XQDRIWrapScreenRec)))
        return FALSE;

    pScreenPriv = dixGetPrivateAddr(&pScreen->devPrivates,
                                    &xqDRIWrapScreenKeyRec);
    pScreenPriv->CreateGC = pScreen->CreateGC;
    pScreen->CreateGC = xqDRICreateGC;

    return TRUE;
}
