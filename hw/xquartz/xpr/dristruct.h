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

#ifndef DRI_STRUCT_H
#define DRI_STRUCT_H

#include "dri.h"
#include "x-list.h"

#define DRI_MAX_DRAWABLES 256

#define DRI_DRAWABLE_PRIV_FROM_WINDOW(pWin) ((DRIDrawablePrivPtr) \
                                             dixLookupPrivate(&(pWin)-> \
                                                              devPrivates, \
                                                              DRIWindowPrivKey))

#define DRI_DRAWABLE_PRIV_FROM_PIXMAP(pPix) ((DRIDrawablePrivPtr) \
                                             dixLookupPrivate(&(pPix)-> \
                                                              devPrivates, \
                                                              DRIPixmapPrivKey))

/* The layer that a client hosts in the window (AppleDRI 1.3). */
typedef struct _DRIHostedLayer {
    void *token;                   /* the hosting token (xpc), kept so that a new frame can host the layer again */
    xp_window_id wid;              /* the frame of libXplugin that hosts the layer, or 0 when the window has none */
    uint32_t layer;                /* the layer in that frame, or 0 when it is not attached */
    AppleDRIHostBox box;           /* the box that libXplugin has */
} DRIHostedLayer;

/*
 * The surface that a client shares for a window.  It replaces the surface of libXplugin.  A surface has either the
 * IOSurfaces of AppleDRI 1.2 (set) or a hosted layer of AppleDRI 1.3 (hosted).
 */
typedef struct _DRISharedSurface {
    AppleDRIIOSurfaceSet *set;     /* NULL for a hosted layer */
    DRIHostedLayer *hosted;        /* NULL for IOSurfaces */
    unsigned int width, height;    /* size of each buffer, or of the layer of the client, in pixels */
    unsigned int nbuffers;         /* 0 for a hosted layer */
} DRISharedSurface;

typedef struct _DRIDrawablePrivRec {
    xp_surface_id sid;             /* an id of libXplugin, or an id of the server when shared is not NULL */
    DRISharedSurface *shared;      /* NULL for a surface of libXplugin */
    int drawableIndex;
    DrawablePtr pDraw;
    ScreenPtr pScreen;
    int refCount;
    unsigned int key[2];
    x_list          *notifiers;     /* list of (FUN . DATA) */
    RegionRec shape;                /* last visible region, relative to the surface origin */
    int shape_width, shape_height;  /* surface size of the last notification */
    Bool shape_unknown;             /* the region had too many boxes to store */
    Bool shape_valid;               /* shape, size and unknown flag hold the last notification */
} DRIDrawablePrivRec, *DRIDrawablePrivPtr;

#define DRI_SCREEN_PRIV(pScreen)                ((DRIScreenPrivPtr) \
                                                 dixLookupPrivate(&(pScreen) \
                                                                  -> \
                                                                  devPrivates, \
                                                                  DRIScreenPrivKey))

#define DRI_SCREEN_PRIV_FROM_INDEX(screenIndex) ((DRIScreenPrivPtr) \
                                                 dixLookupPrivate(&screenInfo \
                                                                  .screens[ \
                                                                      screenIndex \
                                                                  ]-> \
                                                                  devPrivates, \
                                                                  DRIScreenPrivKey))

typedef struct _DRIScreenPrivRec {
    Bool directRenderingSupport;
    int nrWindows;
    DRIWrappedFuncsRec wrap;
    DrawablePtr DRIDrawables[DRI_MAX_DRAWABLES];
} DRIScreenPrivRec, *DRIScreenPrivPtr;

#endif /* DRI_STRUCT_H */
