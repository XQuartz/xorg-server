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
 *   Kevin E. Martin <martin@valinux.com>
 *   Jens Owen <jens@valinux.com>
 *   Rickard E. (Rik) Fiath <faith@valinux.com>
 *   Jeremy Huddleston <jeremyhu@apple.com>
 *
 */

#ifndef _APPLEDRISTR_H_
#define _APPLEDRISTR_H_

#include "appledri.h"

#define APPLEDRINAME            "Apple-DRI"

#define APPLE_DRI_MAJOR_VERSION 1       /* current version numbers */
#define APPLE_DRI_MINOR_VERSION 3
#define APPLE_DRI_PATCH_VERSION 0

typedef struct _AppleDRIQueryVersion {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_DRIQueryVersion */
    CARD16 length;
} xAppleDRIQueryVersionReq;
#define sz_xAppleDRIQueryVersionReq 4

typedef struct {
    BYTE type;                   /* X_Reply */
    BOOL pad1;
    CARD16 sequenceNumber;
    CARD32 length;
    CARD16 majorVersion;         /* major version of DRI protocol */
    CARD16 minorVersion;         /* minor version of DRI protocol */
    CARD32 patchVersion;         /* patch version of DRI protocol */
    CARD32 capabilities;         /* APPLE_DRI_CAP_*, valid from protocol 1.2 */
    CARD32 pad4;
    CARD32 pad5;
    CARD32 pad6;
} xAppleDRIQueryVersionReply;
#define sz_xAppleDRIQueryVersionReply 32

typedef struct _AppleDRIQueryDirectRenderingCapable {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* X_DRIQueryDirectRenderingCapable */
    CARD16 length;
    CARD32 screen;
} xAppleDRIQueryDirectRenderingCapableReq;
#define sz_xAppleDRIQueryDirectRenderingCapableReq 8

typedef struct {
    BYTE type;                   /* X_Reply */
    BOOL pad1;
    CARD16 sequenceNumber;
    CARD32 length;
    BOOL isCapable;
    BOOL pad2;
    BOOL pad3;
    BOOL pad4;
    CARD32 pad5;
    CARD32 pad6;
    CARD32 pad7;
    CARD32 pad8;
    CARD32 pad9;
} xAppleDRIQueryDirectRenderingCapableReply;
#define sz_xAppleDRIQueryDirectRenderingCapableReply 32

typedef struct _AppleDRIAuthConnection {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_DRICloseConnection */
    CARD16 length;
    CARD32 screen;
    CARD32 magic;
} xAppleDRIAuthConnectionReq;
#define sz_xAppleDRIAuthConnectionReq 12

typedef struct {
    BYTE type;
    BOOL pad1;
    CARD16 sequenceNumber;
    CARD32 length;
    CARD32 authenticated;
    CARD32 pad2;
    CARD32 pad3;
    CARD32 pad4;
    CARD32 pad5;
    CARD32 pad6;
} xAppleDRIAuthConnectionReply;
#define zx_xAppleDRIAuthConnectionReply 32

typedef struct _AppleDRICreateSurface {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_DRICreateSurface */
    CARD16 length;
    CARD32 screen;
    CARD32 drawable;
    CARD32 client_id;
} xAppleDRICreateSurfaceReq;
#define sz_xAppleDRICreateSurfaceReq 16

typedef struct {
    BYTE type;                   /* X_Reply */
    BOOL pad1;
    CARD16 sequenceNumber;
    CARD32 length;
    CARD32 key_0;
    CARD32 key_1;
    CARD32 uid;
    CARD32 pad4;
    CARD32 pad5;
    CARD32 pad6;
} xAppleDRICreateSurfaceReply;
#define sz_xAppleDRICreateSurfaceReply 32

typedef struct _AppleDRIDestroySurface {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_DRIDestroySurface */
    CARD16 length;
    CARD32 screen;
    CARD32 drawable;
} xAppleDRIDestroySurfaceReq;
#define sz_xAppleDRIDestroySurfaceReq 12

typedef struct _AppleDRINotify {
    BYTE type;                   /* always eventBase + event type */
    BYTE kind;
    CARD16 sequenceNumber;
    CARD32 time;                 /* time of change */
    CARD32 pad1;
    CARD32 arg;
    CARD16 width;                /* Changed events: the window size, so the client needs no GetGeometry; 0 if unknown */
    CARD16 height;
    CARD32 display;              /* Changed events, protocol 1.3: see below */
    CARD16 scale;                /* Changed events, protocol 1.3: see below */
    CARD16 pad5;
    CARD32 pad6;
} xAppleDRINotifyEvent;
#define sz_xAppleDRINotifyEvent 32

/* Protocol 1.3: a Changed event also says where the window is shown.  display is the CGDirectDisplayID of the display
 * that holds the largest part of the top level window, or 0 if the server does not know it.  scale is the number of X
 * pixels for each point of the window server: 1 in the default mode, and 2 when the server runs in a native pixel mode
 * on a Retina display.  A server before 1.3 leaves both at 0, and a client then takes scale as 1.
 */

typedef struct _AppleDRISelectSurfaceShape {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_AppleDRISelectSurfaceShape */
    CARD16 length;               /* 2 */
    BOOL enable;                 /* xTrue: send shape events for the surfaces of this client */
    CARD8 pad1;
    CARD16 pad2;
} xAppleDRISelectSurfaceShapeReq;
#define sz_xAppleDRISelectSurfaceShapeReq 8

typedef struct _AppleDRISurfaceShape {
    BYTE type;                   /* always eventBase + AppleDRISurfaceNotify */
    BYTE kind;                   /* always AppleDRISurfaceNotifyShape */
    CARD16 sequenceNumber;
    CARD16 first;                /* index of box 0 of this event in the region */
    CARD16 count;                /* boxes in the region, or AppleDRISurfaceShapeUnknown */
    CARD16 width;                /* surface width, as the server sets the surface bounds */
    CARD16 height;               /* surface height */
    CARD32 arg;                  /* surface uid, at the same offset as in xAppleDRINotifyEvent */
    INT16 x1_0, y1_0, x2_0, y2_0;  /* box first */
    INT16 x1_1, y1_1, x2_1, y2_1;  /* box first + 1, zero when first + 1 >= count */
} xAppleDRISurfaceShapeEvent;
#define sz_xAppleDRISurfaceShapeEvent 32
_Static_assert(sizeof(xAppleDRISurfaceShapeEvent) == sz_xAppleDRISurfaceShapeEvent,
               "xAppleDRISurfaceShapeEvent must be as large as an X event");

/* Protocol 1.2: shared surfaces.  Each request is a multiple of 4 bytes with every field at its natural alignment.
 * The cookie is 16 raw bytes (an NSUUID).  Nobody swaps it, so it has the same bytes on both ends.
 */
typedef struct _AppleDRICreateSharedSurface {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_AppleDRICreateSharedSurface */
    CARD16 length B16;           /* 10 */
    CARD32 screen B32;
    CARD32 drawable B32;
    CARD32 client_id B32;        /* as in xAppleDRICreateSurfaceReq */
    CARD8 cookie[16];            /* raw bytes, never swapped */
    CARD16 width B16;            /* pixels, not 0 */
    CARD16 height B16;           /* pixels, not 0 */
    CARD8 nbuffers;              /* 2 to 4 */
    CARD8 format;                /* QuartzDRISharedSurfaceFormatBGRA8 */
    CARD16 pad1 B16;
} xAppleDRICreateSharedSurfaceReq;
#define sz_xAppleDRICreateSharedSurfaceReq 40
_Static_assert(sizeof(xAppleDRICreateSharedSurfaceReq) == sz_xAppleDRICreateSharedSurfaceReq,
               "xAppleDRICreateSharedSurfaceReq must match the wire size");

/* uid is at the same offset as in xAppleDRICreateSurfaceReply.  The two words before it are zero.  uid is 0 on failure,
 * and the server never allocates uid 0.
 */
typedef struct {
    BYTE type;                   /* X_Reply */
    BOOL pad1;
    CARD16 sequenceNumber B16;
    CARD32 length B32;           /* 0 */
    CARD32 pad2 B32;
    CARD32 pad3 B32;
    CARD32 uid B32;
    CARD32 pad4 B32;
    CARD32 pad5 B32;
    CARD32 pad6 B32;
} xAppleDRICreateSharedSurfaceReply;
#define sz_xAppleDRICreateSharedSurfaceReply 32
_Static_assert(sizeof(xAppleDRICreateSharedSurfaceReply) == sz_xAppleDRICreateSharedSurfaceReply,
               "xAppleDRICreateSharedSurfaceReply must match the wire size");

/* Protocol 1.3: a hosted surface.  The request has the layout of CreateSharedSurface.  The cookie names a hosting token
 * (an xpc dictionary from -[CAHostingToken createXPCRepresentation]) in the registry.  width and height are the size of
 * the layer of the client in X pixels.  nbuffers and format must be 0.  The window server composites the layer inside
 * the window, so there is no present request and no BufferIdle event.
 */
typedef struct _AppleDRICreateHostedSurface {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_AppleDRICreateHostedSurface */
    CARD16 length B16;           /* 10 */
    CARD32 screen B32;
    CARD32 drawable B32;
    CARD32 client_id B32;        /* not used */
    CARD8 cookie[16];            /* raw bytes, never swapped */
    CARD16 width B16;            /* pixels, not 0 */
    CARD16 height B16;           /* pixels, not 0 */
    CARD8 nbuffers;              /* must be 0 */
    CARD8 format;                /* must be 0 */
    CARD16 pad1 B16;
} xAppleDRICreateHostedSurfaceReq;
#define sz_xAppleDRICreateHostedSurfaceReq 40
_Static_assert(sizeof(xAppleDRICreateHostedSurfaceReq) == sz_xAppleDRICreateHostedSurfaceReq,
               "xAppleDRICreateHostedSurfaceReq must match the wire size");

/* The reply has the shape of xAppleDRICreateSharedSurfaceReply: uid is nonzero on success, and the whole reply is zero
 * on failure.
 */
typedef xAppleDRICreateSharedSurfaceReply xAppleDRICreateHostedSurfaceReply;
#define sz_xAppleDRICreateHostedSurfaceReply sz_xAppleDRICreateSharedSurfaceReply

/* No reply.  The damage is in pixels of the surface.  All four damage fields zero mean the whole surface. */
typedef struct _AppleDRIPresentSharedSurface {
    CARD8 reqType;               /* always DRIReqCode */
    CARD8 driReqType;            /* always X_AppleDRIPresentSharedSurface */
    CARD16 length B16;           /* 6 */
    CARD32 screen B32;
    CARD32 drawable B32;
    CARD8 index;                 /* buffer to present, below nbuffers */
    CARD8 flags;                 /* must be 0 */
    CARD16 x B16;                /* damage */
    CARD16 y B16;
    CARD16 width B16;
    CARD16 height B16;
    CARD16 pad1 B16;
} xAppleDRIPresentSharedSurfaceReq;
#define sz_xAppleDRIPresentSharedSurfaceReq 24
_Static_assert(sizeof(xAppleDRIPresentSharedSurfaceReq) == sz_xAppleDRIPresentSharedSurfaceReq,
               "xAppleDRIPresentSharedSurfaceReq must match the wire size");

/* The server is done reading buffer index of surface arg.  The client may render into it again.  arg is at the same
 * offset as in xAppleDRINotifyEvent.
 */
typedef struct _AppleDRISurfaceBufferIdle {
    BYTE type;                   /* always eventBase + AppleDRISurfaceNotify */
    BYTE kind;                   /* always AppleDRISurfaceNotifyBufferIdle */
    CARD16 sequenceNumber B16;
    CARD8 index;                 /* buffer index */
    CARD8 pad1;
    CARD16 pad2 B16;
    CARD32 pad3 B32;
    CARD32 arg B32;              /* surface uid */
    CARD32 pad4 B32;
    CARD32 pad5 B32;
    CARD32 pad6 B32;
    CARD32 pad7 B32;
} xAppleDRISurfaceBufferIdleEvent;
#define sz_xAppleDRISurfaceBufferIdleEvent 32
_Static_assert(sizeof(xAppleDRISurfaceBufferIdleEvent) == sz_xAppleDRISurfaceBufferIdleEvent,
               "xAppleDRISurfaceBufferIdleEvent must be as large as an X event");

typedef struct {
    CARD8 reqType;
    CARD8 driReqType;
    CARD16 length;
    CARD32 screen;
    CARD32 drawable;
    BOOL doubleSwap;
    CARD8 pad1, pad2, pad3;
} xAppleDRICreateSharedBufferReq;

#define sz_xAppleDRICreateSharedBufferReq 16

typedef struct {
    BYTE type;
    BYTE data1;
    CARD16 sequenceNumber;
    CARD32 length;
    CARD32 stringLength;         /* 0 on error */
    CARD32 width;
    CARD32 height;
    CARD32 pad1;
    CARD32 pad2;
    CARD32 pad3;
} xAppleDRICreateSharedBufferReply;

#define sz_xAppleDRICreateSharedBufferReply 32

typedef struct {
    CARD8 reqType;
    CARD8 driReqType;
    CARD16 length;
    CARD32 screen;
    CARD32 drawable;
} xAppleDRISwapBuffersReq;

#define sz_xAppleDRISwapBuffersReq 12

typedef struct {
    CARD8 reqType;               /*1 */
    CARD8 driReqType;            /*2 */
    CARD16 length;               /*4 */
    CARD32 screen;               /*8 */
    CARD32 drawable;             /*12 */
} xAppleDRICreatePixmapReq;

#define sz_xAppleDRICreatePixmapReq 12

typedef struct {
    BYTE type;                   /*1 */
    BOOL pad1;                   /*2 */
    CARD16 sequenceNumber;       /*4 */
    CARD32 length;               /*8 */
    CARD32 width;                /*12 */
    CARD32 height;               /*16 */
    CARD32 pitch;                /*20 */
    CARD32 bpp;                  /*24 */
    CARD32 size;                 /*28 */
    CARD32 stringLength;         /*32 */
} xAppleDRICreatePixmapReply;

#define sz_xAppleDRICreatePixmapReply 32

typedef struct {
    CARD8 reqType;               /*1 */
    CARD8 driReqType;            /*2 */
    CARD16 length;               /*4 */
    CARD32 drawable;             /*8 */
} xAppleDRIDestroyPixmapReq;

#define sz_xAppleDRIDestroyPixmapReq 8

#ifdef _APPLEDRI_SERVER_

void AppleDRISendEvent(
#if NeedFunctionPrototypes
    int /* type */,
    unsigned int /* mask */,
    int /* which */,
    int                       /* arg */
#endif
    );

#endif /* _APPLEDRI_SERVER_ */
#endif /* _APPLEDRISTR_H_ */
