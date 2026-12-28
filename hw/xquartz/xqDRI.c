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
#include "xqDRI.h"
#include "xqDRIStruct.h"
#include "mi.h"
#include "mipointer.h"
#include "xqRootless.h"
#include "xqFrame.h"
#include "x-hash.h"
#include "x-hook.h"
#include "xqDRIWrap.h"

static DevPrivateKeyRec xqDRIScreenPrivKeyRec;
#define xqDRIScreenPrivKey       (&xqDRIScreenPrivKeyRec)
static DevPrivateKeyRec xqDRIWindowPrivKeyRec;
#define xqDRIWindowPrivKey       (&xqDRIWindowPrivKeyRec)
static DevPrivateKeyRec xqDRIPixmapPrivKeyRec;
#define xqDRIPixmapPrivKey       (&xqDRIPixmapPrivKeyRec)
static DevPrivateKeyRec xqDRIPixmapBufferPrivKeyRec;
#define xqDRIPixmapBufferPrivKey (&xqDRIPixmapBufferPrivKeyRec)

static RESTYPE xqDRIDrawablePrivResType;

static x_hash_table *surface_hash;      /* maps surface ids -> drawablePrivs */

static Bool
xqDRIFreePixmapImp(DrawablePtr pDrawable);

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
} XQDRIPixmapBuffer, *XQDRIPixmapBufferPtr;

Bool
xqDRIScreenInit(ScreenPtr pScreen)
{
    XQDRIScreenPrivPtr pDRIPriv;
    int i;

    if (!dixRegisterPrivateKey(&xqDRIScreenPrivKeyRec, PRIVATE_SCREEN, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&xqDRIWindowPrivKeyRec, PRIVATE_WINDOW, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&xqDRIPixmapPrivKeyRec, PRIVATE_PIXMAP, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&xqDRIPixmapBufferPrivKeyRec, PRIVATE_PIXMAP, 0))
        return FALSE;

    pDRIPriv = (XQDRIScreenPrivPtr)calloc(1, sizeof(XQDRIScreenPrivRec));
    if (!pDRIPriv) {
        dixSetPrivate(&pScreen->devPrivates, xqDRIScreenPrivKey, NULL);
        return FALSE;
    }

    dixSetPrivate(&pScreen->devPrivates, xqDRIScreenPrivKey, pDRIPriv);
    pDRIPriv->directRenderingSupport = TRUE;
    pDRIPriv->nrWindows = 0;

    /* Initialize drawable tables */
    for (i = 0; i < XQ_DRI_MAX_DRAWABLES; i++) {
        pDRIPriv->xqDRIDrawables[i] = NULL;
    }

    return TRUE;
}

Bool
xqDRIFinishScreenInit(ScreenPtr pScreen)
{
    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pScreen);

    /* Wrap DRI support */
    pDRIPriv->wrap.CopyWindow = pScreen->CopyWindow;
    pScreen->CopyWindow = xqDRICopyWindow;

    pDRIPriv->wrap.ClipNotify = pScreen->ClipNotify;
    pScreen->ClipNotify = xqDRIClipNotify;

    //    ErrorF("[DRI] screen %d installation complete\n", pScreen->myNum);

    return xqDRIWrapInit(pScreen);
}

void
xqDRICloseScreen(ScreenPtr pScreen)
{
    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pScreen);

    if (pDRIPriv && pDRIPriv->directRenderingSupport) {
        free(pDRIPriv);
        dixSetPrivate(&pScreen->devPrivates, xqDRIScreenPrivKey, NULL);
    }
}

Bool
xqDRIExtensionInit(void)
{
    xqDRIDrawablePrivResType = CreateNewResourceType(xqDRIDrawablePrivDelete,
                                                     "XQDRIDrawable");

    return xqDRIDrawablePrivResType != 0;
}

void
xqDRIReset(void)
{
    /*
     * This stub routine is called when the X Server recycles, resources
     * allocated by xqDRIExtensionInit need to be managed here.
     *
     * Currently this routine is a stub because all the interesting resources
     * are managed via the screen init process.
     */
}

Bool
xqDRIQueryDirectRenderingCapable(ScreenPtr pScreen, Bool* isCapable)
{
    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pScreen);

    if (pDRIPriv)
        *isCapable = pDRIPriv->directRenderingSupport;
    else
        *isCapable = FALSE;

    return TRUE;
}

Bool
xqDRIAuthConnection(ScreenPtr pScreen, unsigned int magic)
{
#if 0
    /* FIXME: something? */

    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pScreen);

    if (drmAuthMagic(pDRIPriv->drmFD, magic)) return FALSE;
#endif
    return TRUE;
}

static void
xqDRIUpdateSurface(XQDRIDrawablePrivPtr pDRIDrawablePriv, DrawablePtr pDraw)
{
    xp_window_changes wc;
    unsigned int flags = 0;

    if (pDRIDrawablePriv->sid == 0)
        return;

    wc.depth = (pDraw->bitsPerPixel == 32 ? XP_DEPTH_ARGB8888
                : pDraw->bitsPerPixel == 16 ? XP_DEPTH_RGB555 : XP_DEPTH_NIL);
    if (wc.depth != XP_DEPTH_NIL)
        flags |= XP_DEPTH;

    if (pDraw->type == DRAWABLE_WINDOW) {
        WindowPtr pWin = (WindowPtr)pDraw;
        WindowPtr pTopWin = xqTopLevelParent(pWin);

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

/* Return NULL if an error occurs. */
static XQDRIDrawablePrivPtr
CreateSurfaceForWindow(ScreenPtr pScreen, WindowPtr pWin,
                       xp_window_id *widPtr)
{
    XQDRIDrawablePrivPtr pDRIDrawablePriv;
    xp_window_id wid = 0;

    *widPtr = 0;

    pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);

    if (pDRIDrawablePriv == NULL) {
        xp_error err;
        xp_window_changes wc;

        /* allocate a DRI Window Private record */
        if (!(pDRIDrawablePriv = malloc(sizeof(*pDRIDrawablePriv)))) {
            return NULL;
        }

        pDRIDrawablePriv->pDraw = (DrawablePtr)pWin;
        pDRIDrawablePriv->pScreen = pScreen;
        pDRIDrawablePriv->refCount = 0;
        pDRIDrawablePriv->drawableIndex = -1;
        pDRIDrawablePriv->notifiers = NULL;

        /* find the physical window */
        wid = xqFrameForWindow(pWin, TRUE);

        if (wid == 0) {
            ErrorF("%s: xqFrameForWindow returned 0 for window 0x%x "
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
        dixSetPrivate(&pWin->devPrivates, xqDRIWindowPrivKey,
                      pDRIDrawablePriv);
    }

    *widPtr = wid;

    return pDRIDrawablePriv;
}

/* Return NULL if an error occurs. */
static XQDRIDrawablePrivPtr
CreateSurfaceForPixmap(ScreenPtr pScreen, PixmapPtr pPix)
{
    XQDRIDrawablePrivPtr pDRIDrawablePriv;

    pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_PIXMAP(pPix);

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

        /* Passing a null window id to Xplugin in 10.3+ asks for
           an accelerated offscreen surface. */

        err = xp_create_surface(0, &pDRIDrawablePriv->sid);
        if (err != Success) {
            free(pDRIDrawablePriv);
            return NULL;
        }

        /*
         * The xqDRIUpdateSurface will be called to resize the surface
         * after this function, if the export is successful.
         */

        /* save private off of preallocated index */
        dixSetPrivate(&pPix->devPrivates, xqDRIPixmapPrivKey,
                      pDRIDrawablePriv);
    }

    return pDRIDrawablePriv;
}

Bool
xqDRICreateSurface(ScreenPtr pScreen, Drawable id,
                   DrawablePtr pDrawable, xp_client_id client_id,
                   xp_surface_id *surface_id, unsigned int ret_key[2],
                   void (*notify)(void *arg, void *data), void *notify_data)
{
    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pScreen);
    xp_window_id wid = 0;
    XQDRIDrawablePrivPtr pDRIDrawablePriv;

    if (pDrawable->type == DRAWABLE_WINDOW) {
        /* <rdar://problem/12338921>
         * http://bugs.winehq.org/show_bug.cgi?id=31751
         */
        xqStopDrawing((WindowPtr)pDrawable, FALSE);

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

                    dixSetPrivate(&pWin->devPrivates, xqDRIWindowPrivKey, NULL);
                }
                else if (pDrawable->type == DRAWABLE_PIXMAP) {
                    PixmapPtr pPix = (PixmapPtr)pDrawable;

                    dixSetPrivate(&pPix->devPrivates, xqDRIPixmapPrivKey, NULL);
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
        AddResource(id, xqDRIDrawablePrivResType, (void *)pDrawable);

        /* Initialize shape */
        xqDRIUpdateSurface(pDRIDrawablePriv, pDrawable);
    }

    pDRIDrawablePriv->refCount++;

    *surface_id = pDRIDrawablePriv->sid;

    if (ret_key != NULL) {
        ret_key[0] = pDRIDrawablePriv->key[0];
        ret_key[1] = pDRIDrawablePriv->key[1];
    }

    if (notify != NULL) {
        pDRIDrawablePriv->notifiers = x_hook_add(pDRIDrawablePriv->notifiers,
                                                 notify, notify_data);
    }

    return TRUE;
}

Bool
xqDRIDestroySurface(ScreenPtr pScreen, Drawable id, DrawablePtr pDrawable,
                    void (*notify)(void *, void *), void *notify_data)
{
    XQDRIDrawablePrivPtr pDRIDrawablePriv;

    if (pDrawable->type == DRAWABLE_WINDOW) {
        pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_WINDOW((WindowPtr)pDrawable);
    }
    else if (pDrawable->type == DRAWABLE_PIXMAP) {
        pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_PIXMAP((PixmapPtr)pDrawable);
    }
    else {
        return FALSE;
    }

    if (pDRIDrawablePriv != NULL) {
        /*
         * This doesn't seem to be used, because notify is NULL in all callers.
         */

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
             * This calls back to xqDRIDrawablePrivDelete which
             * frees the private area and dispatches events, if needed.
             */
            FreeResourceByType(id, xqDRIDrawablePrivResType, FALSE);
        }
    }

    return TRUE;
}

/*
 * The assumption is that this is called when the refCount of a surface
 * drops to <= 0, or the window/pixmap is destroyed.
 */
Bool
xqDRIDrawablePrivDelete(void *pResource, XID id)
{
    DrawablePtr pDrawable = (DrawablePtr)pResource;
    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pDrawable->pScreen);
    XQDRIDrawablePrivPtr pDRIDrawablePriv = NULL;
    WindowPtr pWin = NULL;
    PixmapPtr pPix = NULL;

    if (pDrawable->type == DRAWABLE_WINDOW) {
        pWin = (WindowPtr)pDrawable;
        pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);
    }
    else if (pDrawable->type == DRAWABLE_PIXMAP) {
        pPix = (PixmapPtr)pDrawable;
        pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_PIXMAP(pPix);
    }

    if (pDRIDrawablePriv == NULL) {
        /*
         * We reuse __func__ and the resource type for the GLXPixmap code.
         * Attempt to free a pixmap buffer associated with the resource
         * if possible.
         */
        return xqDRIFreePixmapImp(pDrawable);
    }

    if (pDRIDrawablePriv->drawableIndex != -1) {
        /* release drawable table entry */
        pDRIPriv->xqDRIDrawables[pDRIDrawablePriv->drawableIndex] = NULL;
    }

    if (pDRIDrawablePriv->sid != 0) {
        xqDRISurfaceNotify(pDRIDrawablePriv->sid,
                           AppleDRISurfaceNotifyDestroyed);
    }

    if (pDRIDrawablePriv->notifiers != NULL)
        x_hook_free(pDRIDrawablePriv->notifiers);

    free(pDRIDrawablePriv);

    if (pDrawable->type == DRAWABLE_WINDOW) {
        dixSetPrivate(&pWin->devPrivates, xqDRIWindowPrivKey, NULL);
    }
    else if (pDrawable->type == DRAWABLE_PIXMAP) {
        dixSetPrivate(&pPix->devPrivates, xqDRIPixmapPrivKey, NULL);
    }

    --pDRIPriv->nrWindows;

    return TRUE;
}

void
xqDRICopyWindow(WindowPtr pWin, DDXPointRec ptOldOrg, RegionPtr prgnSrc)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pScreen);
    XQDRIDrawablePrivPtr pDRIDrawablePriv;

    if (pDRIPriv->nrWindows > 0) {
        pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin);
        if (pDRIDrawablePriv != NULL) {
            xqDRIUpdateSurface(pDRIDrawablePriv, &pWin->drawable);
        }
    }

    /* unwrap */
    pScreen->CopyWindow = pDRIPriv->wrap.CopyWindow;

    /* call lower layers */
    (*pScreen->CopyWindow)(pWin, ptOldOrg, prgnSrc);

    /* rewrap */
    pScreen->CopyWindow = xqDRICopyWindow;
}

void
xqDRIClipNotify(WindowPtr pWin, int dx, int dy)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    XQDRIScreenPrivPtr pDRIPriv = XQ_DRI_SCREEN_PRIV(pScreen);
    XQDRIDrawablePrivPtr pDRIDrawablePriv;

    if ((pDRIDrawablePriv = XQ_DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin))) {
        xqDRIUpdateSurface(pDRIDrawablePriv, &pWin->drawable);
    }

    if (pDRIPriv->wrap.ClipNotify) {
        pScreen->ClipNotify = pDRIPriv->wrap.ClipNotify;

        (*pScreen->ClipNotify)(pWin, dx, dy);

        pScreen->ClipNotify = xqDRIClipNotify;
    }
}

/* This lets us get at the unwrapped functions so that they can correctly
 * call the lower level functions, and choose whether they will be
 * called at every level of recursion (eg in validatetree).
 */
XQDRIWrappedFuncsRec *
xqDRIGetWrappedFuncs(ScreenPtr pScreen)
{
    return &(XQ_DRI_SCREEN_PRIV(pScreen)->wrap);
}

void
xqDRIQueryVersion(int *majorVersion,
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
xqDRISurfaceNotify(xp_surface_id id, int kind)
{
    XQDRIDrawablePrivPtr pDRIDrawablePriv = NULL;
    XQDRISurfaceNotifyArg arg;

    arg.id = id;
    arg.kind = kind;

    if (surface_hash != NULL) {
        pDRIDrawablePriv = x_hash_table_lookup(surface_hash,
                                               x_cvt_uint_to_vptr(id), NULL);
    }

    if (pDRIDrawablePriv == NULL)
        return;

    if (kind == AppleDRISurfaceNotifyDestroyed) {
        x_hash_table_remove(surface_hash, x_cvt_uint_to_vptr(id));
    }

    x_hook_run(pDRIDrawablePriv->notifiers, &arg);

    if (kind == AppleDRISurfaceNotifyDestroyed) {
        xp_error error;

        error = xp_destroy_surface(pDRIDrawablePriv->sid);

        if (error)
            ErrorF("%s: xp_destroy_surface failed: %d\n", __func__, error);

        /* Guard against reuse, even though we are freeing after this. */
        pDRIDrawablePriv->sid = 0;

        FreeResourceByType(pDRIDrawablePriv->pDraw->id,
                           xqDRIDrawablePrivResType, FALSE);
    }
}

/*
 * This creates a shared memory buffer for use with GLXPixmaps
 * and AppleSGLX.
 */
Bool
xqDRICreatePixmap(ScreenPtr pScreen, Drawable id,
                  DrawablePtr pDrawable, char *path,
                  size_t pathmax)
{
    XQDRIPixmapBufferPtr shared;
    PixmapPtr pPix;

    if (pDrawable->type != DRAWABLE_PIXMAP)
        return FALSE;

    pPix = (PixmapPtr)pDrawable;

    shared = malloc(sizeof(*shared));
    if (NULL == shared) {
        FatalError("failed to allocate XQDRIPixmapBuffer in %s\n", __func__);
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

    dixSetPrivate(&pPix->devPrivates, xqDRIPixmapBufferPrivKey, shared);

    AddResource(id, xqDRIDrawablePrivResType, (void *)pDrawable);

    return TRUE;
}

Bool
xqDRIGetPixmapData(DrawablePtr pDrawable, int *width, int *height,
                   int *pitch, int *bpp, void **ptr)
{
    PixmapPtr pPix;
    XQDRIPixmapBufferPtr shared;

    if (pDrawable->type != DRAWABLE_PIXMAP)
        return FALSE;

    pPix = (PixmapPtr)pDrawable;

    shared = dixLookupPrivate(&pPix->devPrivates, xqDRIPixmapBufferPrivKey);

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
xqDRIFreePixmapImp(DrawablePtr pDrawable)
{
    XQDRIPixmapBufferPtr shared;
    PixmapPtr pPix;

    if (pDrawable->type != DRAWABLE_PIXMAP)
        return FALSE;

    pPix = (PixmapPtr)pDrawable;

    shared = dixLookupPrivate(&pPix->devPrivates, xqDRIPixmapBufferPrivKey);

    if (NULL == shared)
        return FALSE;

    close(shared->fd);
    munmap(shared->buffer, shared->length);
    shm_unlink(shared->shmPath);
    free(shared);

    dixSetPrivate(&pPix->devPrivates, xqDRIPixmapBufferPrivKey, (void *)NULL);

    return TRUE;
}

void
xqDRIDestroyPixmap(DrawablePtr pDrawable)
{
    if (xqDRIFreePixmapImp(pDrawable))
        FreeResourceByType(pDrawable->id, xqDRIDrawablePrivResType, FALSE);

}
