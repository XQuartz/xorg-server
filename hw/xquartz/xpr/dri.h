/**************************************************************************

   Copyright 1998-1999 Precision Insight, Inc., Cedar Park, Texas.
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
 *   Jens Owen <jens@precisioninsight.com>
 *   Jeremy Huddleston <jeremyhu@apple.com>
 */

/* Prototypes for AppleDRI functions */

#ifndef _DRI_H_
#define _DRI_H_

#include <X11/Xdefs.h>
#include "scrnintstr.h"
#define _APPLEDRI_SERVER_
#include "appledri.h"
#include <Xplugin.h>
#include "appledriiosurface.h"
#include "appledrihost.h"

typedef void (*ClipNotifyPtr)(WindowPtr, int, int);

/*
 * These functions can be wrapped by the DRI.  Each of these have
 * generic default funcs (initialized in DRICreateInfoRec) and can be
 * overridden by the driver in its [driver]DRIScreenInit function.
 */
typedef struct {
    CopyWindowProcPtr CopyWindow;
    ClipNotifyProcPtr ClipNotify;
    CloseScreenProcPtr CloseScreen;
} DRIWrappedFuncsRec, *DRIWrappedFuncsPtr;

typedef struct {
    xp_surface_id id;
    int kind;
    RegionPtr shape;           /* visible region in screen coordinates, or NULL */
    int origin_x, origin_y;    /* screen coordinates of the surface origin */
    int width, height;         /* surface size */
    int win_width, win_height; /* size of the window, 0 when there is no window */
    Bool shape_changed;        /* the region or the size differs from the last notification */
    unsigned int display;      /* CGDirectDisplayID that shows the window, 0 when unknown */
    unsigned int scale;        /* X pixels for each point of the window server, 1 or more */
} DRISurfaceNotifyArg;

extern Bool
DRIScreenInit(ScreenPtr pScreen);

extern Bool
DRIFinishScreenInit(ScreenPtr pScreen);

extern Bool
DRICloseScreen(ScreenPtr pScreen);

extern Bool
DRIExtensionInit(void);

extern void
DRIReset(void);

extern Bool
DRIQueryDirectRenderingCapable(ScreenPtr pScreen, Bool *isCapable);

extern Bool
DRIAuthConnection(ScreenPtr pScreen, unsigned int magic);

extern Bool DRICreateSurface(ScreenPtr pScreen,
                             Drawable id,
                             DrawablePtr pDrawable,
                             xp_client_id client_id,
                             xp_surface_id * surface_id,
                             unsigned int key[2],
                             void (*notify)(void *arg, void *data),
                             void *notify_data);

extern Bool
DRIDestroySurface(ScreenPtr pScreen, Drawable id, DrawablePtr pDrawable,
                  void (*notify)(void *arg,
                                 void *data), void *notify_data);

extern void
DRIReleaseSurface(xp_surface_id id, unsigned int count);

extern xp_surface_id
DRIGetSurfaceID(DrawablePtr pDrawable);

/* Return TRUE if pWin can take a shared surface: a 32 bpp window that has no surface of libXplugin. */
extern Bool
DRIWindowCanHaveSharedSurface(WindowPtr pWin);

/*
 * Make set the shared surface of pWin, with the same notifier as DRICreateSurface. On success the surface takes the
 * set, *surface_id is the new id, and *old_id is the id of the surface that this replaced, or 0. The window must not
 * have a surface of libXplugin.
 */
extern Bool
DRICreateSharedSurface(ScreenPtr pScreen, Drawable id, WindowPtr pWin, AppleDRIIOSurfaceSet *set,
                       unsigned int width, unsigned int height, unsigned int nbuffers,
                       void (*notify)(void *arg, void *data), void *notify_data,
                       xp_surface_id *surface_id, xp_surface_id *old_id);

/* Return TRUE if pWin can take a hosted layer: it has no surface of libXplugin. */
extern Bool
DRIWindowCanHaveHostedSurface(WindowPtr pWin);

/*
 * Host the layer that token names in the frame of pWin, over the window, and make it the shared surface of pWin with
 * the same notifier as DRICreateSurface. On success the surface takes the token, *surface_id is the new id, and *old_id
 * is the id of the surface that this replaced, or 0. The window must not have a surface of libXplugin.
 */
extern Bool
DRICreateHostedSurface(ScreenPtr pScreen, Drawable id, WindowPtr pWin, void *token,
                       unsigned int width, unsigned int height,
                       void (*notify)(void *arg, void *data), void *notify_data,
                       xp_surface_id *surface_id, xp_surface_id *old_id);

typedef enum {
    DRIPresentDone,
    DRIPresentIgnored,      /* the surface is a hosted layer, which needs no present */
    DRIPresentNoSurface,    /* the window has no shared surface */
    DRIPresentBadIndex      /* the shared surface has fewer buffers */
} DRIPresentResult;

/*
 * Copy the damage of buffer index of the shared surface of pWin into the window. With damage_all, (x, y, width,
 * height) is ignored and the damage is the whole buffer. On DRIPresentDone, *uid is the id of the surface and the
 * server has read the buffer.
 */
extern DRIPresentResult
DRIPresentSharedSurface(WindowPtr pWin, unsigned int index, Bool damage_all, unsigned int x, unsigned int y,
                        unsigned int width, unsigned int height, xp_surface_id *uid);

extern void
DRIRemoveSurfaceNotifiers(void (*notify)(void *arg, void *data), void *notify_data);

extern void
DRIForEachSurfaceNotifier(void (*notify)(void *arg, void *data), void *notify_data,
                          void (*fn)(DRISurfaceNotifyArg *arg, void *closure), void *closure);

extern Bool
DRIDrawablePrivDelete(void *pResource, XID id);

extern DRIWrappedFuncsRec *
DRIGetWrappedFuncs(ScreenPtr pScreen);

extern void
DRICopyWindow(WindowPtr pWin, DDXPointRec ptOldOrg, RegionPtr prgnSrc);

extern void
DRIClipNotify(WindowPtr pWin, int dx, int dy);

extern void
DRISurfaceNotify(xp_surface_id id, int kind);

extern void
DRISurfaceShape(DrawablePtr pDraw, DRISurfaceNotifyArg *arg);

/* The number of X pixels for each point of the window server: 1 in the default mode. */
extern unsigned int
DRIPixelScale(void);

extern void
DRIInvalidateSurfaceShape(xp_surface_id id);

/* Count the clients that want the region of a surface. The server stores the region only while the count is not 0. */
extern void
DRIAdjustShapeListeners(int delta);

/* Send the BufferIdle event of a shared surface (in appledri.c). */
void
AppleDRISendBufferIdle(ClientPtr client, xp_surface_id uid, unsigned int index);

extern void
DRIQueryVersion(int *majorVersion, int *minorVersion, int *patchVersion);

extern Bool
DRICreatePixmap(ScreenPtr pScreen, Drawable id, DrawablePtr pDrawable,
                char *path,
                size_t pathmax);

extern Bool
DRIGetPixmapData(DrawablePtr pDrawable, int *width, int *height, int *pitch,
                 int *bpp,
                 void **ptr);

extern void
DRIDestroyPixmap(DrawablePtr pDrawable);

#endif
