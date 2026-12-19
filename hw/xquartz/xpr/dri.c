/**************************************************************************

   Copyright 1998-1999 Precision Insight, Inc., Cedar Park, Texas.
   Copyright 2000 VA Linux Systems, Inc.
   Copyright (c) 2002-2012 Apple Computer, Inc.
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
 *   Jens Owen <jens@valinux.com>
 *   Rickard E. (Rik) Faith <faith@valinux.com>
 *   Jeremy Huddleston <jeremyhu@apple.com>
 */

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <stdlib.h>
#include <sys/time.h>
#include <unistd.h>

#include <X11/X.h>
#include <X11/Xproto.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/stat.h>
#include "misc.h"
#include "dixstruct.h"
#include "extnsionst.h"
#include "extinit.h"
#include "colormapst.h"
#include "cursorstr.h"
#include "scrnintstr.h"
#include "windowstr.h"
#include "servermd.h"
#define _APPLEDRI_SERVER_
#include "appledristr.h"
#include "swaprep.h"
#include "dri.h"
#include "dristruct.h"
#include "mi.h"
#include "mipointer.h"
#include "rootless.h"
#include "rootlessCommon.h"
#include "x-hash.h"
#include "x-hook.h"
#include "driWrap.h"
#include "appledridisplay.h"
#include "darwin.h"

static DevPrivateKeyRec DRIScreenPrivKeyRec;
#define DRIScreenPrivKey       (&DRIScreenPrivKeyRec)
static DevPrivateKeyRec DRIWindowPrivKeyRec;
#define DRIWindowPrivKey       (&DRIWindowPrivKeyRec)
static DevPrivateKeyRec DRIPixmapPrivKeyRec;
#define DRIPixmapPrivKey       (&DRIPixmapPrivKeyRec)
static DevPrivateKeyRec DRIPixmapBufferPrivKeyRec;
#define DRIPixmapBufferPrivKey (&DRIPixmapBufferPrivKeyRec)

static RESTYPE DRIDrawablePrivResType;

static x_hash_table *surface_hash;      /* maps surface ids -> drawablePrivs */
static int DRIShapeListeners;           /* clients that asked for shape events */

static Bool
DRIFreePixmapImp(DrawablePtr pDrawable);

typedef struct {
    DrawablePtr pDrawable;
    int refCount;
    int bytesPerPixel;
    int width;
    int height;
    char shmPath[PATH_MAX];
    int fd; /* From shm_open (for now) */
    size_t length; /* length of buffer */
    void *buffer;
} DRIPixmapBuffer, *DRIPixmapBufferPtr;

Bool
DRIScreenInit(ScreenPtr pScreen)
{
    DRIScreenPrivPtr pDRIPriv;
    int i;

    if (!dixRegisterPrivateKey(&DRIScreenPrivKeyRec, PRIVATE_SCREEN, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&DRIWindowPrivKeyRec, PRIVATE_WINDOW, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&DRIPixmapPrivKeyRec, PRIVATE_PIXMAP, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&DRIPixmapBufferPrivKeyRec, PRIVATE_PIXMAP, 0))
        return FALSE;

    pDRIPriv = (DRIScreenPrivPtr)calloc(1, sizeof(DRIScreenPrivRec));
    if (!pDRIPriv) {
        dixSetPrivate(&pScreen->devPrivates, DRIScreenPrivKey, NULL);
        return FALSE;
    }

    dixSetPrivate(&pScreen->devPrivates, DRIScreenPrivKey, pDRIPriv);
    pDRIPriv->directRenderingSupport = TRUE;
    pDRIPriv->nrWindows = 0;

    /* Initialize drawable tables */
    for (i = 0; i < DRI_MAX_DRAWABLES; i++) {
        pDRIPriv->DRIDrawables[i] = NULL;
    }

    return TRUE;
}

Bool
DRIFinishScreenInit(ScreenPtr pScreen)
{
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);

    /* Wrap DRI support */
    pDRIPriv->wrap.CopyWindow = pScreen->CopyWindow;
    pScreen->CopyWindow = DRICopyWindow;

    pDRIPriv->wrap.ClipNotify = pScreen->ClipNotify;
    pScreen->ClipNotify = DRIClipNotify;

    pDRIPriv->wrap.CloseScreen = pScreen->CloseScreen;
    pScreen->CloseScreen = DRICloseScreen;

    //    ErrorF("[DRI] screen %d installation complete\n", pScreen->myNum);

    return DRIWrapInit(pScreen);
}

Bool
DRICloseScreen(ScreenPtr pScreen)
{
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);
    Bool ret;

    pScreen->CloseScreen = pDRIPriv->wrap.CloseScreen;
    ret = pScreen->CloseScreen(pScreen);

    dixSetPrivate(&pScreen->devPrivates, DRIScreenPrivKey, NULL);
    free(pDRIPriv);
    return ret;
}

Bool
DRIExtensionInit(void)
{
    DRIDrawablePrivResType = CreateNewResourceType(DRIDrawablePrivDelete,
                                                   "DRIDrawable");

    return DRIDrawablePrivResType != 0;
}

void
DRIReset(void)
{
    /*
     * This stub routine is called when the X Server recycles, resources
     * allocated by DRIExtensionInit need to be managed here.
     *
     * Currently this routine is a stub because all the interesting resources
     * are managed via the screen init process.
     */
    DRIShapeListeners = 0;
}

Bool
DRIQueryDirectRenderingCapable(ScreenPtr pScreen, Bool* isCapable)
{
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);

    if (pDRIPriv)
        *isCapable = pDRIPriv->directRenderingSupport;
    else
        *isCapable = FALSE;

    return TRUE;
}

Bool
DRIAuthConnection(ScreenPtr pScreen, unsigned int magic)
{
#if 0
    /* FIXME: something? */

    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);

    if (drmAuthMagic(pDRIPriv->drmFD, magic)) return FALSE;
#endif
    return TRUE;
}

/*
 * The number of X pixels for each point of the window server.  The server maps one X pixel to one point, so this is 1.
 * A server that runs in a native pixel mode on a Retina display has the scale of that display here.  The test hook
 * XQUARTZ_APPLEDRI_PIXEL_SCALE sets the value without the mode, so that a client can show a native resolution layer.
 */
unsigned int
DRIPixelScale(void)
{
    static unsigned int scale;

    if (scale == 0) {
        const char *env = getenv("XQUARTZ_APPLEDRI_PIXEL_SCALE");
        int value = env != NULL ? atoi(env) : 1;

        scale = (value >= 1 && value <= 4) ? (unsigned int)value : 1;
    }

    return scale;
}

/* The display that holds the largest part of the frame of the top level window of pWin, or 0. */
static unsigned int
DRIDisplayOfWindow(WindowPtr pWin)
{
    WindowPtr pTop = TopLevelParent(pWin);
    int bw, scale;

    if (pTop == NULL)
        return 0;

    bw = pTop->borderWidth;
    scale = (int)DRIPixelScale();

    /* The display lookup takes points of the window server, like the box of a hosted layer. */
    return AppleDRIDisplayForRect((pTop->drawable.x - bw + pTop->drawable.pScreen->x + darwinMainScreenX) / scale,
                                  (pTop->drawable.y - bw + pTop->drawable.pScreen->y + darwinMainScreenY) / scale,
                                  (pTop->drawable.width + 2 * bw + scale - 1) / scale,
                                  (pTop->drawable.height + 2 * bw + scale - 1) / scale);
}

static void
DRIHostedFollow(WindowPtr pWin, DRIHostedLayer *hosted);

static void
DRIUpdateSurface(DRIDrawablePrivPtr pDRIDrawablePriv, DrawablePtr pDraw)
{
    xp_window_changes wc;
    unsigned int flags = 0;

    if (pDRIDrawablePriv->sid == 0)
        return;

    /* No surface of libXplugin follows the window, so the server tells the client about a change itself. */
    if (pDRIDrawablePriv->shared != NULL) {
        if (pDRIDrawablePriv->shared->hosted != NULL && pDraw->type == DRAWABLE_WINDOW)
            DRIHostedFollow((WindowPtr)pDraw, pDRIDrawablePriv->shared->hosted);
        DRISurfaceNotify(pDRIDrawablePriv->sid, AppleDRISurfaceNotifyChanged);
        return;
    }

    wc.depth = (pDraw->bitsPerPixel == 32 ? XP_DEPTH_ARGB8888
                : pDraw->bitsPerPixel == 16 ? XP_DEPTH_RGB555 : XP_DEPTH_NIL);
    if (wc.depth != XP_DEPTH_NIL)
        flags |= XP_DEPTH;

    if (pDraw->type == DRAWABLE_WINDOW) {
        WindowPtr pWin = (WindowPtr)pDraw;
        WindowPtr pTopWin = TopLevelParent(pWin);

        wc.x = pWin->drawable.x - (pTopWin->drawable.x - pTopWin->borderWidth);
        wc.y = pWin->drawable.y - (pTopWin->drawable.y - pTopWin->borderWidth);
        wc.width = pWin->drawable.width + 2 * pWin->borderWidth;
        wc.height = pWin->drawable.height + 2 * pWin->borderWidth;
        wc.bit_gravity = XP_GRAVITY_NONE;

        wc.shape_nrects = RegionNumRects(&pWin->clipList);
        wc.shape_rects = RegionRects(&pWin->clipList);
        wc.shape_tx = -(pTopWin->drawable.x - pTopWin->borderWidth);
        wc.shape_ty = -(pTopWin->drawable.y - pTopWin->borderWidth);

        flags |= XP_BOUNDS | XP_SHAPE;

    }
    else if (pDraw->type == DRAWABLE_PIXMAP) {
        wc.x = 0;
        wc.y = 0;
        wc.width = pDraw->width;
        wc.height = pDraw->height;
        wc.bit_gravity = XP_GRAVITY_NONE;
        flags |= XP_BOUNDS;
    }

    xp_configure_surface(pDRIDrawablePriv->sid, flags, &wc);
}

/* Fill the visible region and the geometry that DRIUpdateSurface gives to the surface. */
void
DRISurfaceShape(DrawablePtr pDraw, DRISurfaceNotifyArg *arg)
{
    if (pDraw->type == DRAWABLE_WINDOW) {
        WindowPtr pWin = (WindowPtr)pDraw;

        arg->shape = &pWin->clipList;
        arg->origin_x = pWin->drawable.x;
        arg->origin_y = pWin->drawable.y;
        arg->width = pWin->drawable.width + 2 * pWin->borderWidth;
        arg->height = pWin->drawable.height + 2 * pWin->borderWidth;
        arg->win_width = pWin->drawable.width;
        arg->win_height = pWin->drawable.height;
        arg->display = DRIDisplayOfWindow(pWin);
        arg->scale = DRIPixelScale();
        arg->shape_changed = TRUE;
    }
    else {
        arg->shape = NULL;
        arg->origin_x = arg->origin_y = 0;
        arg->width = arg->height = 0;
        arg->win_width = arg->win_height = 0;
        arg->display = 0;
        arg->scale = 1;
        arg->shape_changed = FALSE;
    }
}

/*
 * Store the surface-relative region of arg and return TRUE if it differs from the stored one. A region with more
 * boxes than a client accepts, or a broken region, is stored only as unknown, because every such region reaches the
 * client the same way.
 */
static Bool
DRIStoreSurfaceShape(DRIDrawablePrivPtr pDRIDrawablePriv, const DRISurfaceNotifyArg *arg)
{
    Bool unknown = RegionNar(arg->shape) || RegionNumRects(arg->shape) > AppleDRISurfaceShapeMaxBoxes;
    Bool same = pDRIDrawablePriv->shape_valid &&
                pDRIDrawablePriv->shape_unknown == unknown &&
                pDRIDrawablePriv->shape_width == arg->width &&
                pDRIDrawablePriv->shape_height == arg->height;
    RegionRec rel;

    RegionNull(&rel);
    if (!unknown) {
        if (!RegionCopy(&rel, arg->shape)) {
            RegionUninit(&rel);
            pDRIDrawablePriv->shape_valid = FALSE;
            return TRUE;
        }
        RegionTranslate(&rel, -arg->origin_x, -arg->origin_y);
        same = same && RegionEqual(&rel, &pDRIDrawablePriv->shape);
    }

    RegionUninit(&pDRIDrawablePriv->shape);
    pDRIDrawablePriv->shape = rel;
    pDRIDrawablePriv->shape_width = arg->width;
    pDRIDrawablePriv->shape_height = arg->height;
    pDRIDrawablePriv->shape_unknown = unknown;
    pDRIDrawablePriv->shape_valid = TRUE;

    return !same;
}

void
DRIAdjustShapeListeners(int delta)
{
    DRIShapeListeners += delta;
    if (DRIShapeListeners < 0)
        DRIShapeListeners = 0;
}

void
DRIInvalidateSurfaceShape(xp_surface_id id)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = NULL;

    if (surface_hash != NULL)
        pDRIDrawablePriv = x_hash_table_lookup(surface_hash, x_cvt_uint_to_vptr(id), NULL);

    if (pDRIDrawablePriv != NULL)
        pDRIDrawablePriv->shape_valid = FALSE;
}

/* Return NULL if an error occurs. */
static DRIDrawablePrivPtr
CreateSurfaceForWindow(ScreenPtr pScreen, WindowPtr pWin,
                       xp_window_id *widPtr)
{
    DRIDrawablePrivPtr pDRIDrawablePriv;
    xp_window_id wid = 0;

    *widPtr = 0;

    pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);

    if (pDRIDrawablePriv == NULL) {
        xp_error err;
        xp_window_changes wc;

        /* allocate a DRI Window Private record */
        if (!(pDRIDrawablePriv = malloc(sizeof(*pDRIDrawablePriv)))) {
            return NULL;
        }

        pDRIDrawablePriv->pDraw = (DrawablePtr)pWin;
        pDRIDrawablePriv->pScreen = pScreen;
        pDRIDrawablePriv->shared = NULL;
        pDRIDrawablePriv->refCount = 0;
        pDRIDrawablePriv->drawableIndex = -1;
        pDRIDrawablePriv->notifiers = NULL;
        RegionNull(&pDRIDrawablePriv->shape);
        pDRIDrawablePriv->shape_width = 0;
        pDRIDrawablePriv->shape_height = 0;
        pDRIDrawablePriv->shape_unknown = FALSE;
        pDRIDrawablePriv->shape_valid = FALSE;

        /* find the physical window */
        wid = x_cvt_vptr_to_uint(RootlessFrameForWindow(pWin, TRUE));

        if (wid == 0) {
            ErrorF("%s: RootlessFrameForWindow returned 0 for window 0x%x "
                   "(realized=%d, mapped=%d, viewable=%d)\n", __func__,
                   (unsigned int)pWin->drawable.id, pWin->realized,
                   pWin->mapped, pWin->viewable);
            free(pDRIDrawablePriv);
            return NULL;
        }

        /* allocate the physical surface */
        err = xp_create_surface(wid, &pDRIDrawablePriv->sid);

        if (err != Success) {
            ErrorF("%s: xp_create_surface(wid 0x%x) failed: %d\n", __func__,
                   (unsigned int)wid, err);
            free(pDRIDrawablePriv);
            return NULL;
        }

        /* Make it visible */
        wc.stack_mode = XP_MAPPED_ABOVE;
        wc.sibling = 0;
        err = xp_configure_surface(pDRIDrawablePriv->sid, XP_STACKING, &wc);

        DebugF("%s: window 0x%x wid 0x%x sid 0x%x "
               "(realized=%d mapped=%d viewable=%d): xp_configure_surface -> %d\n",
               __func__, (unsigned int)pWin->drawable.id, (unsigned int)wid,
               (unsigned int)pDRIDrawablePriv->sid, pWin->realized, pWin->mapped,
               pWin->viewable, err);

        if (err != Success) {
            ErrorF("%s: xp_configure_surface(sid 0x%x) failed: %d\n", __func__,
                   (unsigned int)pDRIDrawablePriv->sid, err);
            xp_destroy_surface(pDRIDrawablePriv->sid);
            free(pDRIDrawablePriv);
            return NULL;
        }

        /* save private off of preallocated index */
        dixSetPrivate(&pWin->devPrivates, DRIWindowPrivKey,
                      pDRIDrawablePriv);
    }

    *widPtr = wid;

    return pDRIDrawablePriv;
}

/* Return NULL if an error occurs. */
static DRIDrawablePrivPtr
CreateSurfaceForPixmap(ScreenPtr pScreen, PixmapPtr pPix)
{
    DRIDrawablePrivPtr pDRIDrawablePriv;

    pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_PIXMAP(pPix);

    if (pDRIDrawablePriv == NULL) {
        xp_error err;

        /* allocate a DRI Window Private record */
        if (!(pDRIDrawablePriv = calloc(1, sizeof(*pDRIDrawablePriv)))) {
            return NULL;
        }

        pDRIDrawablePriv->pDraw = (DrawablePtr)pPix;
        pDRIDrawablePriv->pScreen = pScreen;
        pDRIDrawablePriv->refCount = 0;
        pDRIDrawablePriv->drawableIndex = -1;
        pDRIDrawablePriv->notifiers = NULL;
        RegionNull(&pDRIDrawablePriv->shape);
        pDRIDrawablePriv->shape_width = 0;
        pDRIDrawablePriv->shape_height = 0;
        pDRIDrawablePriv->shape_unknown = FALSE;
        pDRIDrawablePriv->shape_valid = FALSE;

        /* Passing a null window id to Xplugin in 10.3+ asks for
           an accelerated offscreen surface. */

        err = xp_create_surface(0, &pDRIDrawablePriv->sid);
        if (err != Success) {
            free(pDRIDrawablePriv);
            return NULL;
        }

        /*
         * The DRIUpdateSurface will be called to resize the surface
         * after this function, if the export is successful.
         */

        /* save private off of preallocated index */
        dixSetPrivate(&pPix->devPrivates, DRIPixmapPrivKey,
                      pDRIDrawablePriv);
    }

    return pDRIDrawablePriv;
}

Bool
DRICreateSurface(ScreenPtr pScreen, Drawable id,
                 DrawablePtr pDrawable, xp_client_id client_id,
                 xp_surface_id *surface_id, unsigned int ret_key[2],
                 void (*notify)(void *arg, void *data), void *notify_data)
{
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);
    xp_window_id wid = 0;
    DRIDrawablePrivPtr pDRIDrawablePriv;

    if (pDrawable->type == DRAWABLE_WINDOW) {
        /* <rdar://problem/12338921>
         * http://bugs.winehq.org/show_bug.cgi?id=31751
         */
        RootlessStopDrawing((WindowPtr)pDrawable, FALSE);

        pDRIDrawablePriv = CreateSurfaceForWindow(pScreen,
                                                  (WindowPtr)pDrawable, &wid);

        if (NULL == pDRIDrawablePriv)
            return FALSE;  /*error*/
    } else if (pDrawable->type == DRAWABLE_PIXMAP) {
        pDRIDrawablePriv = CreateSurfaceForPixmap(pScreen,
                                                  (PixmapPtr)pDrawable);

        if (NULL == pDRIDrawablePriv)
            return FALSE;  /*error*/
    } else {
        /* We handle GLXPbuffers in a different way (via CGL). */
        return FALSE;
    }

    /* A window has either a surface of libXplugin or a shared surface. */
    if (pDRIDrawablePriv->shared != NULL)
        return FALSE;

    /* Finish initialization of new surfaces */
    if (pDRIDrawablePriv->refCount == 0) {
        unsigned int key[2] = { 0 };
        xp_error err;

        /* try to give the client access to the surface */
        if (client_id != 0) {
            /*
             * Xplugin accepts a 0 wid if the surface id is offscreen, such
             * as for a pixmap.
             */
            err = xp_export_surface(wid, pDRIDrawablePriv->sid,
                                    client_id, key);
            if (err != Success) {
                xp_destroy_surface(pDRIDrawablePriv->sid);
                free(pDRIDrawablePriv);

                /*
                 * Now set the dix privates to NULL that were previously set.
                 * This prevents reusing an invalid pointer.
                 */
                if (pDrawable->type == DRAWABLE_WINDOW) {
                    WindowPtr pWin = (WindowPtr)pDrawable;

                    dixSetPrivate(&pWin->devPrivates, DRIWindowPrivKey, NULL);
                }
                else if (pDrawable->type == DRAWABLE_PIXMAP) {
                    PixmapPtr pPix = (PixmapPtr)pDrawable;

                    dixSetPrivate(&pPix->devPrivates, DRIPixmapPrivKey, NULL);
                }

                return FALSE;
            }
        }

        pDRIDrawablePriv->key[0] = key[0];
        pDRIDrawablePriv->key[1] = key[1];

        ++pDRIPriv->nrWindows;

        /* and stash it by surface id */
        if (surface_hash == NULL)
            surface_hash = x_hash_table_new(NULL, NULL, NULL, NULL);
        x_hash_table_insert(surface_hash,
                            x_cvt_uint_to_vptr(
                                pDRIDrawablePriv->sid), pDRIDrawablePriv);

        /* track this in case this window is destroyed */
        AddResource(id, DRIDrawablePrivResType, (void *)pDrawable);

        /* Initialize shape */
        DRIUpdateSurface(pDRIDrawablePriv, pDrawable);
    }

    pDRIDrawablePriv->refCount++;

    *surface_id = pDRIDrawablePriv->sid;

    if (ret_key != NULL) {
        ret_key[0] = pDRIDrawablePriv->key[0];
        ret_key[1] = pDRIDrawablePriv->key[1];
    }

    if (notify != NULL) {
        /* A client that creates the surface again must not get each event twice. */
        pDRIDrawablePriv->notifiers = x_hook_remove(pDRIDrawablePriv->notifiers,
                                                    notify, notify_data);
        pDRIDrawablePriv->notifiers = x_hook_add(pDRIDrawablePriv->notifiers,
                                                 notify, notify_data);
    }

    return TRUE;
}

/*
 * IOSurface transport (AppleDRI 1.2).
 *
 * Data path: the client renders into one of the IOSurfaces that it shared, and sends PresentSharedSurface. The server
 * locks that surface for reading, copies the damage into the window with a CopyArea from a pixmap header that points at
 * the surface, and unlocks it. The CopyArea is the one CPU copy. It goes through the same GC operations as a PutImage
 * of a client: the clip list of the window (so children and sibling windows stay above the GL image, and shapes apply),
 * the window backing of rootless (xp_lock_window, which libXplugin on macOS 26 and later still supports), and the
 * damage marks that make the frame redisplay (xp_mark_window, xp_flush_window). The GL image has the z order of a
 * 2D drawing of the window.
 */

/* Ids of shared surfaces have the top bit set, so they stay apart from the ids of libXplugin in surface_hash. */
#define DRISharedSurfaceIdBase 0x80000000u

static xp_surface_id DRINextSharedSurfaceId = DRISharedSurfaceIdBase;

/* Return an id that no surface uses, or 0. The id is never 0. */
static xp_surface_id
DRIAllocSharedSurfaceId(void)
{
    int tries;

    for (tries = 0; tries < 16; tries++) {
        xp_surface_id id = DRINextSharedSurfaceId++;

        if (DRINextSharedSurfaceId < DRISharedSurfaceIdBase)
            DRINextSharedSurfaceId = DRISharedSurfaceIdBase;

        if (id >= DRISharedSurfaceIdBase &&
            (surface_hash == NULL || x_hash_table_lookup(surface_hash, x_cvt_uint_to_vptr(id), NULL) == NULL))
            return id;
    }

    return 0;
}

static void
DRIFreeSharedSurface(DRISharedSurface *shared)
{
    if (shared == NULL)
        return;

    AppleDRIIOSurfaceSetFree(shared->set);

    if (shared->hosted != NULL) {
        /* The frame can be gone already, and the layer went with it. */
        if (shared->hosted->layer != 0)
            AppleDRIHostDetach(shared->hosted->wid, shared->hosted->layer);
        AppleDRIIOSurfaceTokenFree(shared->hosted->token);
        free(shared->hosted);
    }

    free(shared);
}

Bool
DRIWindowCanHaveSharedSurface(WindowPtr pWin)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);

    /* The copy is 32 bits per pixel BGRA, and the alpha channel stays with the window. */
    if (pWin->drawable.bitsPerPixel != 32 || (pWin->drawable.depth != 24 && pWin->drawable.depth != 32))
        return FALSE;

    return pDRIDrawablePriv == NULL || pDRIDrawablePriv->shared != NULL;
}

/*
 * Make shared the shared surface of pWin.  On success the window takes shared and *old_id is the id of the surface that
 * it replaced, or 0.  On failure the caller still owns shared.
 */
static Bool
DRIInstallSharedSurface(ScreenPtr pScreen, Drawable id, WindowPtr pWin, DRISharedSurface *shared,
                        void (*notify)(void *arg, void *data), void *notify_data,
                        xp_surface_id *surface_id, xp_surface_id *old_id)
{
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);
    DRIDrawablePrivPtr pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);
    xp_surface_id sid;

    *old_id = 0;

    sid = DRIAllocSharedSurfaceId();
    if (sid == 0)
        return FALSE;

    if (surface_hash == NULL)
        surface_hash = x_hash_table_new(NULL, NULL, NULL, NULL);
    if (surface_hash == NULL)
        return FALSE;

    if (pDRIDrawablePriv == NULL) {
        pDRIDrawablePriv = calloc(1, sizeof(*pDRIDrawablePriv));
        if (pDRIDrawablePriv == NULL)
            return FALSE;

        pDRIDrawablePriv->pDraw = (DrawablePtr)pWin;
        pDRIDrawablePriv->pScreen = pScreen;
        pDRIDrawablePriv->drawableIndex = -1;
        RegionNull(&pDRIDrawablePriv->shape);

        /* The window destroys the surface with it, and a client that goes away destroys its windows. */
        if (!AddResource(id, DRIDrawablePrivResType, (void *)pWin)) {
            RegionUninit(&pDRIDrawablePriv->shape);
            free(pDRIDrawablePriv);
            return FALSE;
        }

        pDRIDrawablePriv->refCount = 1;
        dixSetPrivate(&pWin->devPrivates, DRIWindowPrivKey, pDRIDrawablePriv);
        ++pDRIPriv->nrWindows;
    }
    else {
        /* The client replaces its surface, for example after a resize. The old buffers or layer go. */
        *old_id = pDRIDrawablePriv->sid;
        x_hash_table_remove(surface_hash, x_cvt_uint_to_vptr(pDRIDrawablePriv->sid));
        DRIFreeSharedSurface(pDRIDrawablePriv->shared);

        /* The region of the old surface does not say what the client knows about the new one. */
        pDRIDrawablePriv->shape_valid = FALSE;
    }

    pDRIDrawablePriv->sid = sid;
    pDRIDrawablePriv->shared = shared;
    x_hash_table_insert(surface_hash, x_cvt_uint_to_vptr(sid), pDRIDrawablePriv);

    if (notify != NULL) {
        pDRIDrawablePriv->notifiers = x_hook_remove(pDRIDrawablePriv->notifiers, notify, notify_data);
        pDRIDrawablePriv->notifiers = x_hook_add(pDRIDrawablePriv->notifiers, notify, notify_data);
    }

    *surface_id = sid;
    return TRUE;
}

Bool
DRICreateSharedSurface(ScreenPtr pScreen, Drawable id, WindowPtr pWin, AppleDRIIOSurfaceSet *set,
                       unsigned int width, unsigned int height, unsigned int nbuffers,
                       void (*notify)(void *arg, void *data), void *notify_data,
                       xp_surface_id *surface_id, xp_surface_id *old_id)
{
    DRISharedSurface *shared;

    *old_id = 0;

    if (!DRIWindowCanHaveSharedSurface(pWin))
        return FALSE;

    shared = calloc(1, sizeof(*shared));
    if (shared == NULL)
        return FALSE;

    shared->set = set;
    shared->width = width;
    shared->height = height;
    shared->nbuffers = nbuffers;

    if (!DRIInstallSharedSurface(pScreen, id, pWin, shared, notify, notify_data, surface_id, old_id)) {
        free(shared);
        return FALSE;
    }

    return TRUE;
}

/*
 * Hosted layers (AppleDRI 1.3).
 *
 * The client renders into its own CAContext, and the window server composites the context inside the frame of
 * libXplugin that shows the top level window. The server does no per-frame work. It only keeps the box of the layer on
 * the drawable of the window: the position and size inside the frame, in X pixels. libXplugin keeps the layer above
 * every X drawing of the frame, so children and sibling windows do not cover it, and nothing clips it to the visible
 * region.
 */

/* Return the frame of libXplugin that shows pWin, or 0.  This does not create a frame. */
static xp_window_id
DRIFrameOfWindow(WindowPtr pWin)
{
    WindowPtr pTop = TopLevelParent(pWin);
    RootlessWindowRec *winRec = pTop != NULL ? WINREC(pTop) : NULL;

    return winRec != NULL ? (xp_window_id)x_cvt_vptr_to_uint(winRec->wid) : 0;
}

static int16_t
DRIClampBoxCoordinate(int value)
{
    return value < INT16_MIN ? INT16_MIN : value > INT16_MAX ? INT16_MAX : value;
}

/*
 * Return the box of pWin in its frame.  A window that is not viewable has an empty box.  This hides the layer and keeps
 * it attached, so the layer comes back with the next box.
 */
static void
DRIHostedBox(WindowPtr pWin, AppleDRIHostBox *box)
{
    WindowPtr pTop = TopLevelParent(pWin);
    unsigned int scale = DRIPixelScale();
    int x, y;

    memset(box, 0, sizeof(*box));
    if (!pWin->viewable || pTop == NULL)
        return;

    /* The frame includes the border of the top level window. */
    x = pWin->drawable.x - (pTop->drawable.x - pTop->borderWidth);
    y = pWin->drawable.y - (pTop->drawable.y - pTop->borderWidth);

    /* The box is in points of the window server, and the layer of the client draws one pixel for each X pixel. */
    box->x1 = DRIClampBoxCoordinate(x / (int)scale);
    box->y1 = DRIClampBoxCoordinate(y / (int)scale);
    box->x2 = DRIClampBoxCoordinate((x + pWin->drawable.width + (int)scale - 1) / (int)scale);
    box->y2 = DRIClampBoxCoordinate((y + pWin->drawable.height + (int)scale - 1) / (int)scale);
}

/* Move the layer to the box of the window, and host it again when the window got another frame. */
static void
DRIHostedFollow(WindowPtr pWin, DRIHostedLayer *hosted)
{
    xp_window_id wid = DRIFrameOfWindow(pWin);
    AppleDRIHostBox box;
    int err;

    DRIHostedBox(pWin, &box);

    if (wid != hosted->wid) {
        /* A reparent gave the window to another frame.  The layer of the old frame goes with that frame. */
        if (hosted->layer != 0)
            AppleDRIHostDetach(hosted->wid, hosted->layer);
        hosted->layer = 0;
        hosted->wid = wid;
        hosted->box = box;

        if (wid != 0 && (err = AppleDRIHostAttach(wid, hosted->token, &box, &hosted->layer)) != 0) {
            ErrorF("AppleDRI: could not host the layer of window 0x%x in frame %u again: %d\n",
                   (unsigned int)pWin->drawable.id, (unsigned int)wid, err);
            hosted->layer = 0;
        }
        return;
    }

    if (hosted->layer == 0 || memcmp(&box, &hosted->box, sizeof(box)) == 0)
        return;

    hosted->box = box;
    if ((err = AppleDRIHostSetBox(wid, hosted->layer, &box)) != 0)
        ErrorF("AppleDRI: could not move the layer of window 0x%x: %d\n", (unsigned int)pWin->drawable.id, err);
}

Bool
DRIWindowCanHaveHostedSurface(WindowPtr pWin)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);

    return pWin->drawable.class == InputOutput && (pDRIDrawablePriv == NULL || pDRIDrawablePriv->shared != NULL);
}

Bool
DRICreateHostedSurface(ScreenPtr pScreen, Drawable id, WindowPtr pWin, void *token,
                       unsigned int width, unsigned int height,
                       void (*notify)(void *arg, void *data), void *notify_data,
                       xp_surface_id *surface_id, xp_surface_id *old_id)
{
    DRISharedSurface *shared;
    DRIHostedLayer *hosted;
    xp_window_id wid;
    int err;

    *old_id = 0;

    if (!DRIWindowCanHaveHostedSurface(pWin))
        return FALSE;

    /* The frame of the top level window shows the layer. */
    wid = x_cvt_vptr_to_uint(RootlessFrameForWindow(pWin, TRUE));
    if (wid == 0)
        return FALSE;

    shared = calloc(1, sizeof(*shared));
    hosted = calloc(1, sizeof(*hosted));
    if (shared == NULL || hosted == NULL) {
        free(shared);
        free(hosted);
        return FALSE;
    }

    DRIHostedBox(pWin, &hosted->box);

    /* An earlier layer of the window stays until the new one is in place. */
    err = AppleDRIHostAttach(wid, token, &hosted->box, &hosted->layer);
    if (err != 0) {
        ErrorF("AppleDRI: could not host a layer in window 0x%x: %d\n", (unsigned int)pWin->drawable.id, err);
        free(shared);
        free(hosted);
        return FALSE;
    }

    hosted->token = token;
    hosted->wid = wid;
    shared->hosted = hosted;
    shared->width = width;
    shared->height = height;

    if (!DRIInstallSharedSurface(pScreen, id, pWin, shared, notify, notify_data, surface_id, old_id)) {
        /* The caller keeps the token. */
        AppleDRIHostDetach(wid, hosted->layer);
        free(shared);
        free(hosted);
        return FALSE;
    }

    return TRUE;
}

/*
 * Copy box of buffer index of shared into pWin. The box is inside the buffer and inside the window.
 *
 * A buffer with 8 byte aligned rows goes through CopyArea. A tight buffer with another row size, which the registry
 * client accepts only when the rows are exactly width * 4 bytes, goes through PutImage of whole rows, because fb reads
 * the rows of a pixmap in units of 8 bytes and PutImage reads them in units of 4 bytes.
 */
static void
DRICopySharedBuffer(WindowPtr pWin, DRISharedSurface *shared, unsigned int index, const BoxRec *box)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    const void *base;
    size_t bytes_per_row;
    PixmapPtr pSrc;
    GCPtr pGC;

    if (!AppleDRIIOSurfaceSetLock(shared->set, index, &base, &bytes_per_row)) {
        ErrorF("%s: could not lock buffer %u of the shared surface of window 0x%x\n", __func__, index,
               (unsigned int)pWin->drawable.id);
        return;
    }

    pGC = GetScratchGC(pWin->drawable.depth, pScreen);

    if (bytes_per_row % 8 != 0) {
        /* The rows are contiguous, so one request covers the band. fb reads the data and does not write it. */
        if (pGC != NULL) {
            pGC->graphicsExposures = FALSE;
            ValidateGC(&pWin->drawable, pGC);
            (*pGC->ops->PutImage)(&pWin->drawable, pGC, pWin->drawable.depth, 0, box->y1, shared->width,
                                  box->y2 - box->y1, 0, ZPixmap,
                                  (char *)base + (size_t)box->y1 * bytes_per_row);
            FreeScratchGC(pGC);
        }
        AppleDRIIOSurfaceSetUnlock(shared->set, index);
        return;
    }

    /* The pixmap header only describes the memory of the surface. fb reads it and does not write it. */
    pSrc = GetScratchPixmapHeader(pScreen, shared->width, shared->height, pWin->drawable.depth, 32, bytes_per_row,
                                  (void *)base);

    if (pSrc != NULL && pGC != NULL) {
        pGC->graphicsExposures = FALSE;
        ValidateGC(&pWin->drawable, pGC);
        (*pGC->ops->CopyArea)(&pSrc->drawable, &pWin->drawable, pGC, box->x1, box->y1, box->x2 - box->x1,
                              box->y2 - box->y1, box->x1, box->y1);
    }

    if (pGC != NULL)
        FreeScratchGC(pGC);
    if (pSrc != NULL)
        FreeScratchPixmapHeader(pSrc);

    AppleDRIIOSurfaceSetUnlock(shared->set, index);
}

DRIPresentResult
DRIPresentSharedSurface(WindowPtr pWin, unsigned int index, Bool damage_all, unsigned int x, unsigned int y,
                        unsigned int width, unsigned int height, xp_surface_id *uid)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);
    DRISharedSurface *shared;
    BoxRec box;
    int x1, y1, x2, y2, limit_x, limit_y;

    if (pDRIDrawablePriv == NULL || pDRIDrawablePriv->shared == NULL)
        return DRIPresentNoSurface;

    shared = pDRIDrawablePriv->shared;
    *uid = pDRIDrawablePriv->sid;

    /* The window server composites a hosted layer without the server. */
    if (shared->hosted != NULL)
        return DRIPresentIgnored;

    if (index >= shared->nbuffers)
        return DRIPresentBadIndex;

    /* The window can have another size than the buffers, for example while the client resizes them. */
    limit_x = shared->width < (unsigned int)pWin->drawable.width ? shared->width : pWin->drawable.width;
    limit_y = shared->height < (unsigned int)pWin->drawable.height ? shared->height : pWin->drawable.height;

    /* The 16 bit fields of a box hold at most 32767. */
    if (limit_x > 0x7fff)
        limit_x = 0x7fff;
    if (limit_y > 0x7fff)
        limit_y = 0x7fff;

    /* The sums are in int, because the 16 bit fields of a box overflow with 16 bit damage values. */
    if (damage_all) {
        x1 = y1 = 0;
        x2 = limit_x;
        y2 = limit_y;
    }
    else {
        x1 = x;
        y1 = y;
        x2 = x + width;
        y2 = y + height;
    }
    if (x2 > limit_x)
        x2 = limit_x;
    if (y2 > limit_y)
        y2 = limit_y;

    box.x1 = x1;
    box.y1 = y1;
    box.x2 = x2;
    box.y2 = y2;

    /* Rootless draws only into a window that is on screen. A window that is not has nothing to show. */
    if (x1 < x2 && y1 < y2 && pWin->viewable)
        DRICopySharedBuffer(pWin, shared, index, &box);

    return DRIPresentDone;
}

xp_surface_id
DRIGetSurfaceID(DrawablePtr pDrawable)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = NULL;

    if (pDrawable->type == DRAWABLE_WINDOW)
        pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW((WindowPtr)pDrawable);
    else if (pDrawable->type == DRAWABLE_PIXMAP)
        pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_PIXMAP((PixmapPtr)pDrawable);

    return pDRIDrawablePriv ? pDRIDrawablePriv->sid : 0;
}

typedef struct {
    x_hook_function *notify;
    void *notify_data;
} DRINotifierMatch;

static void
DRIRemoveSurfaceNotifier(void *key, void *value, void *data)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = value;
    DRINotifierMatch *match = data;

    pDRIDrawablePriv->notifiers = x_hook_remove(pDRIDrawablePriv->notifiers,
                                                match->notify, match->notify_data);
}

void
DRIRemoveSurfaceNotifiers(void (*notify)(void *arg, void *data), void *notify_data)
{
    DRINotifierMatch match = { notify, notify_data };

    if (surface_hash != NULL)
        x_hash_table_foreach(surface_hash, DRIRemoveSurfaceNotifier, &match);
}

typedef struct {
    DRINotifierMatch match;
    void (*fn)(DRISurfaceNotifyArg *arg, void *closure);
    void *closure;
} DRINotifierVisit;

static void
DRIVisitSurfaceNotifier(void *key, void *value, void *data)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = value;
    DRINotifierVisit *visit = data;
    DRISurfaceNotifyArg arg;

    if (!x_hook_contains(pDRIDrawablePriv->notifiers, visit->match.notify, visit->match.notify_data))
        return;

    arg.id = pDRIDrawablePriv->sid;
    arg.kind = AppleDRISurfaceNotifyChanged;
    DRISurfaceShape(pDRIDrawablePriv->pDraw, &arg);
    visit->fn(&arg, visit->closure);
}

void
DRIForEachSurfaceNotifier(void (*notify)(void *arg, void *data), void *notify_data,
                          void (*fn)(DRISurfaceNotifyArg *arg, void *closure), void *closure)
{
    DRINotifierVisit visit = { { notify, notify_data }, fn, closure };

    if (surface_hash != NULL)
        x_hash_table_foreach(surface_hash, DRIVisitSurfaceNotifier, &visit);
}

/* Drop references that a client held on a surface. A surface that is already gone is ignored. */
void
DRIReleaseSurface(xp_surface_id id, unsigned int count)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = NULL;

    if (surface_hash != NULL)
        pDRIDrawablePriv = x_hash_table_lookup(surface_hash, x_cvt_uint_to_vptr(id), NULL);

    if (pDRIDrawablePriv == NULL)
        return;

    if (pDRIDrawablePriv->refCount > 0 && count < (unsigned int)pDRIDrawablePriv->refCount)
        pDRIDrawablePriv->refCount -= count;
    else
        pDRIDrawablePriv->refCount = 0;

    if (pDRIDrawablePriv->refCount <= 0)
        FreeResourceByType(pDRIDrawablePriv->pDraw->id, DRIDrawablePrivResType, FALSE);
}

Bool
DRIDestroySurface(ScreenPtr pScreen, Drawable id, DrawablePtr pDrawable,
                  void (*notify)(void *, void *), void *notify_data)
{
    DRIDrawablePrivPtr pDRIDrawablePriv;

    if (pDrawable->type == DRAWABLE_WINDOW) {
        pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW((WindowPtr)pDrawable);
    }
    else if (pDrawable->type == DRAWABLE_PIXMAP) {
        pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_PIXMAP((PixmapPtr)pDrawable);
    }
    else {
        return FALSE;
    }

    if (pDRIDrawablePriv != NULL) {
        /* A caller passes its notifier when it releases its last reference. */
        if (notify != NULL) {
            pDRIDrawablePriv->notifiers = x_hook_remove(
                pDRIDrawablePriv->notifiers,
                notify, notify_data);
        }

        --pDRIDrawablePriv->refCount;

        /*
         * Check if the drawable privates still have a reference to the
         * surface.
         */

        if (pDRIDrawablePriv->refCount <= 0) {
            /*
             * This calls back to DRIDrawablePrivDelete which
             * frees the private area and dispatches events, if needed.
             */
            FreeResourceByType(id, DRIDrawablePrivResType, FALSE);
        }
    }

    return TRUE;
}

/*
 * The assumption is that this is called when the refCount of a surface
 * drops to <= 0, or the window/pixmap is destroyed.
 */
Bool
DRIDrawablePrivDelete(void *pResource, XID id)
{
    DrawablePtr pDrawable = (DrawablePtr)pResource;
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pDrawable->pScreen);
    DRIDrawablePrivPtr pDRIDrawablePriv = NULL;
    WindowPtr pWin = NULL;
    PixmapPtr pPix = NULL;

    if (pDrawable->type == DRAWABLE_WINDOW) {
        pWin = (WindowPtr)pDrawable;
        pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);
    }
    else if (pDrawable->type == DRAWABLE_PIXMAP) {
        pPix = (PixmapPtr)pDrawable;
        pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_PIXMAP(pPix);
    }

    if (pDRIDrawablePriv == NULL) {
        /*
         * We reuse __func__ and the resource type for the GLXPixmap code.
         * Attempt to free a pixmap buffer associated with the resource
         * if possible.
         */
        return DRIFreePixmapImp(pDrawable);
    }

    if (pDRIDrawablePriv->drawableIndex != -1) {
        /* release drawable table entry */
        pDRIPriv->DRIDrawables[pDRIDrawablePriv->drawableIndex] = NULL;
    }

    if (pDRIDrawablePriv->sid != 0) {
        DRISurfaceNotify(pDRIDrawablePriv->sid,
                         AppleDRISurfaceNotifyDestroyed);
    }

    if (pDRIDrawablePriv->notifiers != NULL)
        x_hook_free(pDRIDrawablePriv->notifiers);

    DRIFreeSharedSurface(pDRIDrawablePriv->shared);

    RegionUninit(&pDRIDrawablePriv->shape);
    free(pDRIDrawablePriv);

    if (pDrawable->type == DRAWABLE_WINDOW) {
        dixSetPrivate(&pWin->devPrivates, DRIWindowPrivKey, NULL);
    }
    else if (pDrawable->type == DRAWABLE_PIXMAP) {
        dixSetPrivate(&pPix->devPrivates, DRIPixmapPrivKey, NULL);
    }

    --pDRIPriv->nrWindows;

    return TRUE;
}

void
DRICopyWindow(WindowPtr pWin, DDXPointRec ptOldOrg, RegionPtr prgnSrc)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);
    DRIDrawablePrivPtr pDRIDrawablePriv;

    if (pDRIPriv->nrWindows > 0) {
        pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);
        if (pDRIDrawablePriv != NULL) {
            DRIUpdateSurface(pDRIDrawablePriv, &pWin->drawable);
        }
    }

    /* unwrap */
    pScreen->CopyWindow = pDRIPriv->wrap.CopyWindow;

    /* call lower layers */
    (*pScreen->CopyWindow)(pWin, ptOldOrg, prgnSrc);

    /* rewrap */
    pScreen->CopyWindow = DRICopyWindow;
}

void
DRIClipNotify(WindowPtr pWin, int dx, int dy)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    DRIScreenPrivPtr pDRIPriv = DRI_SCREEN_PRIV(pScreen);
    DRIDrawablePrivPtr pDRIDrawablePriv;

    if ((pDRIDrawablePriv = DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin))) {
        DRIUpdateSurface(pDRIDrawablePriv, &pWin->drawable);
    }

    if (pDRIPriv->wrap.ClipNotify) {
        pScreen->ClipNotify = pDRIPriv->wrap.ClipNotify;

        (*pScreen->ClipNotify)(pWin, dx, dy);

        pScreen->ClipNotify = DRIClipNotify;
    }
}

/* This lets us get at the unwrapped functions so that they can correctly
 * call the lower level functions, and choose whether they will be
 * called at every level of recursion (eg in validatetree).
 */
DRIWrappedFuncsRec *
DRIGetWrappedFuncs(ScreenPtr pScreen)
{
    return &(DRI_SCREEN_PRIV(pScreen)->wrap);
}

void
DRIQueryVersion(int *majorVersion,
                int *minorVersion,
                int *patchVersion)
{
    *majorVersion = APPLE_DRI_MAJOR_VERSION;
    *minorVersion = APPLE_DRI_MINOR_VERSION;
    *patchVersion = APPLE_DRI_PATCH_VERSION;
}

/*
 * Note: this also cleans up the hash table in addition to notifying clients.
 * The sid/surface-id should not be used after this, because it will be
 * invalid.
 */
void
DRISurfaceNotify(xp_surface_id id, int kind)
{
    DRIDrawablePrivPtr pDRIDrawablePriv = NULL;
    DRISurfaceNotifyArg arg;

    arg.id = id;
    arg.kind = kind;
    arg.shape = NULL;
    arg.origin_x = arg.origin_y = 0;
    arg.width = arg.height = 0;
    arg.win_width = arg.win_height = 0;
    arg.display = 0;
    arg.scale = 1;
    arg.shape_changed = FALSE;

    if (surface_hash != NULL) {
        pDRIDrawablePriv = x_hash_table_lookup(surface_hash,
                                               x_cvt_uint_to_vptr(id), NULL);
    }

    if (pDRIDrawablePriv == NULL)
        return;

    /* pDraw is live: DRIDrawablePrivDelete removes the surface from surface_hash before it frees the private. */
    if (kind == AppleDRISurfaceNotifyChanged) {
        DRISurfaceShape(pDRIDrawablePriv->pDraw, &arg);
        if (arg.shape != NULL) {
            /* The copy and the compare cost time, so skip them while no client reads the result. */
            if (DRIShapeListeners > 0)
                arg.shape_changed = DRIStoreSurfaceShape(pDRIDrawablePriv, &arg);
            else
                pDRIDrawablePriv->shape_valid = FALSE;
        }
    }

    if (kind == AppleDRISurfaceNotifyDestroyed) {
        x_hash_table_remove(surface_hash, x_cvt_uint_to_vptr(id));
    }

    x_hook_run(pDRIDrawablePriv->notifiers, &arg);

    if (kind == AppleDRISurfaceNotifyDestroyed) {
        /* A shared surface has no surface in libXplugin. */
        if (pDRIDrawablePriv->shared == NULL) {
            xp_error error = xp_destroy_surface(pDRIDrawablePriv->sid);

            if (error)
                ErrorF("%s: xp_destroy_surface failed: %d\n", __func__, error);
        }

        /* Guard against reuse, even though we are freeing after this. */
        pDRIDrawablePriv->sid = 0;

        FreeResourceByType(pDRIDrawablePriv->pDraw->id,
                           DRIDrawablePrivResType, FALSE);
    }
}

/*
 * This creates a shared memory buffer for use with GLXPixmaps
 * and AppleSGLX.
 */
Bool
DRICreatePixmap(ScreenPtr pScreen, Drawable id,
                DrawablePtr pDrawable, char *path,
                size_t pathmax)
{
    DRIPixmapBufferPtr shared;
    PixmapPtr pPix;

    if (pDrawable->type != DRAWABLE_PIXMAP)
        return FALSE;

    pPix = (PixmapPtr)pDrawable;

    shared = malloc(sizeof(*shared));
    if (NULL == shared) {
        FatalError("failed to allocate DRIPixmapBuffer in %s\n", __func__);
    }

    shared->pDrawable = pDrawable;
    shared->refCount = 1;

    if (pDrawable->bitsPerPixel >= 24) {
        shared->bytesPerPixel = 4;
    }
    else if (pDrawable->bitsPerPixel <= 16) {
        shared->bytesPerPixel = 2;
    }

    shared->width = pDrawable->width;
    shared->height = pDrawable->height;

    if (-1 == snprintf(shared->shmPath, sizeof(shared->shmPath),
                       "%d_0x%lx", getpid(),
                       (unsigned long)id)) {
        FatalError("buffer overflow in %s\n", __func__);
    }

    shared->fd = shm_open(shared->shmPath,
                          O_RDWR | O_EXCL | O_CREAT,
                          S_IRUSR | S_IWUSR | S_IROTH | S_IWOTH);

    if (-1 == shared->fd) {
        free(shared);
        return FALSE;
    }

    shared->length = shared->width * shared->height * shared->bytesPerPixel;

    if (-1 == ftruncate(shared->fd, shared->length)) {
        ErrorF("failed to ftruncate (extend) file.");
        shm_unlink(shared->shmPath);
        close(shared->fd);
        free(shared);
        return FALSE;
    }

    shared->buffer = mmap(NULL, shared->length,
                          PROT_READ | PROT_WRITE,
                          MAP_FILE | MAP_SHARED, shared->fd, 0);

    if (MAP_FAILED == shared->buffer) {
        ErrorF("failed to mmap shared memory.");
        shm_unlink(shared->shmPath);
        close(shared->fd);
        free(shared);
        return FALSE;
    }

    strlcpy(path, shared->shmPath, pathmax);

    dixSetPrivate(&pPix->devPrivates, DRIPixmapBufferPrivKey, shared);

    AddResource(id, DRIDrawablePrivResType, (void *)pDrawable);

    return TRUE;
}

Bool
DRIGetPixmapData(DrawablePtr pDrawable, int *width, int *height,
                 int *pitch, int *bpp, void **ptr)
{
    PixmapPtr pPix;
    DRIPixmapBufferPtr shared;

    if (pDrawable->type != DRAWABLE_PIXMAP)
        return FALSE;

    pPix = (PixmapPtr)pDrawable;

    shared = dixLookupPrivate(&pPix->devPrivates, DRIPixmapBufferPrivKey);

    if (NULL == shared)
        return FALSE;

    assert(pDrawable->width == shared->width);
    assert(pDrawable->height == shared->height);

    *width = shared->width;
    *height = shared->height;
    *bpp = shared->bytesPerPixel;
    *pitch = shared->width * shared->bytesPerPixel;
    *ptr = shared->buffer;

    return TRUE;
}

static Bool
DRIFreePixmapImp(DrawablePtr pDrawable)
{
    DRIPixmapBufferPtr shared;
    PixmapPtr pPix;

    if (pDrawable->type != DRAWABLE_PIXMAP)
        return FALSE;

    pPix = (PixmapPtr)pDrawable;

    shared = dixLookupPrivate(&pPix->devPrivates, DRIPixmapBufferPrivKey);

    if (NULL == shared)
        return FALSE;

    close(shared->fd);
    munmap(shared->buffer, shared->length);
    shm_unlink(shared->shmPath);
    free(shared);

    dixSetPrivate(&pPix->devPrivates, DRIPixmapBufferPrivKey, (void *)NULL);

    return TRUE;
}

void
DRIDestroyPixmap(DrawablePtr pDrawable)
{
    if (DRIFreePixmapImp(pDrawable))
        FreeResourceByType(pDrawable->id, DRIDrawablePrivResType, FALSE);

}
