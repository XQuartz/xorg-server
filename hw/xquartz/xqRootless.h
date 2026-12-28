/*
 * Rootless window management
 */
/*
 * Copyright (c) 2001 Greg Parker. All Rights Reserved.
 * Copyright (c) 2002-2004 Torrey T. Lyons. All Rights Reserved.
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

#ifndef _XQ_ROOTLESS_H
#define _XQ_ROOTLESS_H

#include <stdint.h>

#include <Xplugin.h>

#include "fb.h"
#include "gcstruct.h"
#include "mi.h"
#include "misc.h"
#include "picturestr.h"
#include "scrnintstr.h"

/*# define XQ_DEBUG*/

#define XQ_PROTECT_ALPHA TRUE
#define XQ_REDISPLAY_DELAY 10

/* Bit mask for alpha channel with a particular number of bits per
   pixel. Note that we only care for 32bpp data. Mac OS X uses planar
   alpha for 16bpp. */
#define XQ_ALPHA_MASK(bpp) ((bpp) == 32 ? 0xFF000000 : 0)

/*
   Each top-level rootless window has a one-to-one correspondence to a physical
   on-screen window. The physical window is referred to as a "frame".
 */

/*
 * XQWindowRec
 *  This structure stores the per-frame data used by the rootless code.
 *  Each top-level X window has one XQWindowRec associated with it.
 */
typedef struct XQWindowRec {
    // Position and size includes the window border
    // Position is in per-screen coordinates
    int x, y;
    unsigned int width, height;
    unsigned int borderWidth;
    int level;

    xp_window_id wid;           // Xplugin window id of the frame
    WindowPtr win;              // underlying X window

    // Valid only when drawing (ie. is_drawing is set)
    char *pixelData;
    int bytesPerRow;

    PixmapPtr pixmap;

    unsigned int is_drawing:1;  // Currently drawing?
    unsigned int is_reorder_pending:1;
    /* The frame size is not yet width and height. Rootless sets this only for a window that is neither realized nor
       drawing. Call xqFlushPendingResize before any use of wid that depends on the frame size. */
    unsigned int is_resize_pending:1;
    unsigned int is_offscreen:1;
    unsigned int is_obscured:1;
} XQWindowRec, *XQWindowPtr;

/* Offset for screen-local to global coordinate transforms */
extern int xqGlobalOffsetX;
extern int xqGlobalOffsetY;

/* The minimum number of pixels for which to use the accelerated CopyWindow. */
extern unsigned int xqCopyWindowThreshold;

/* Gravity for window contents during resizing */
enum XQGravity {
    XQ_GRAVITY_NONE = 0,        /* no gravity, fill everything */
    XQ_GRAVITY_NORTH_WEST = 1,  /* anchor to top-left corner */
    XQ_GRAVITY_NORTH_EAST = 2,  /* anchor to top-right corner */
    XQ_GRAVITY_SOUTH_EAST = 3,  /* anchor to bottom-right corner */
    XQ_GRAVITY_SOUTH_WEST = 4,  /* anchor to bottom-left corner */
};

/*
 * Initialize rootless mode on the given screen.
 */
Bool xqRootlessInit(ScreenPtr pScreen);

/*
 * Return the frame ID for the physical window displaying the given window.
 *
 *  create      If true and the window has no frame, attempt to create one
 */
xp_window_id xqFrameForWindow(WindowPtr pWin, Bool create);

/*
 * Return the top-level parent of a window.
 *  The root is the top-level parent of itself, even though the root is
 *  not otherwise considered to be a top-level window.
 */
WindowPtr xqTopLevelParent(WindowPtr pWindow);

/*
 * Prepare a window for direct access to its backing buffer.
 */
void xqStartDrawing(WindowPtr pWindow);

/*
 * Finish drawing to a window's backing buffer.
 *
 *  flush       If true, damaged areas are flushed to the screen.
 */
void xqStopDrawing(WindowPtr pWindow, Bool flush);

/*
 * Allocate a new screen pixmap.
 *  miCreateScreenResources does not do this properly with a null
 *  framebuffer pointer.
 */
void xqUpdateScreenPixmap(ScreenPtr pScreen);

/*
 * Reposition all windows on a screen to their correct positions.
 */
void xqRepositionAllWindows(ScreenPtr pScreen);

/*
 * Move all windows on a screen to their correct positions, and keep their stacking order.
 */
void xqMoveAllWindows(ScreenPtr pScreen);

/*
 * Bring all windows to the front of the native stack
 */
void xqOrderAllWindows(Bool include_unhitable);

// Debug output, or not.
#ifdef XQ_DEBUG
#define XQ_DEBUG_MSG ErrorF
#else
#define XQ_DEBUG_MSG(a, ...)
#endif

// Global variables
extern DevPrivateKeyRec xqGCPrivateKeyRec;

#define xqGCPrivateKey (&xqGCPrivateKeyRec)

extern DevPrivateKeyRec xqScreenPrivateKeyRec;

#define xqScreenPrivateKey (&xqScreenPrivateKeyRec)

extern DevPrivateKeyRec xqWindowPrivateKeyRec;

#define xqWindowPrivateKey (&xqWindowPrivateKeyRec)

extern DevPrivateKeyRec xqWindowOldPixmapPrivateKeyRec;

#define xqWindowOldPixmapPrivateKey (&xqWindowOldPixmapPrivateKeyRec)

// XQGCRec: private per-gc data
typedef struct {
    const GCFuncs *originalFuncs;
    const GCOps *originalOps;
} XQGCRec;

// XQScreenRec: per-screen private data
typedef struct XQScreenRec {
    // Wrapped screen functions
    CreateScreenResourcesProcPtr CreateScreenResources;
    CloseScreenProcPtr CloseScreen;

    CreateWindowProcPtr CreateWindow;
    DestroyWindowProcPtr DestroyWindow;
    RealizeWindowProcPtr RealizeWindow;
    UnrealizeWindowProcPtr UnrealizeWindow;
    MoveWindowProcPtr MoveWindow;
    ResizeWindowProcPtr ResizeWindow;
    RestackWindowProcPtr RestackWindow;
    ReparentWindowProcPtr ReparentWindow;
    ChangeBorderWidthProcPtr ChangeBorderWidth;
    PositionWindowProcPtr PositionWindow;
    ChangeWindowAttributesProcPtr ChangeWindowAttributes;
    PaintWindowProcPtr PaintWindow;

    CreateGCProcPtr CreateGC;
    CopyWindowProcPtr CopyWindow;
    GetImageProcPtr GetImage;
    SourceValidateProcPtr SourceValidate;

    MarkOverlappedWindowsProcPtr MarkOverlappedWindows;
    ValidateTreeProcPtr ValidateTree;

    SetShapeProcPtr SetShape;

    CompositeProcPtr Composite;
    GlyphsProcPtr Glyphs;
    TrapezoidsProcPtr Trapezoids;
    TrianglesProcPtr Triangles;
    CompositeRectsProcPtr CompositeRects;

    InstallColormapProcPtr InstallColormap;
    UninstallColormapProcPtr UninstallColormap;
    StoreColorsProcPtr StoreColors;

    void *pixmap_data;
    unsigned int pixmap_data_size;

    ColormapPtr colormap;

    void *redisplay_timer;
    unsigned int redisplay_timer_set:1;
    unsigned int redisplay_queued:1;
    unsigned int redisplay_expired:1;
    unsigned int colormap_changed:1;
} XQScreenRec, *XQScreenPtr;

// "Definition of the Porting Layer for the X11 Sample Server" says
// unwrap and rewrap of screen functions is unnecessary, but
// screen->CreateGC changes after a call to cfbCreateGC.

#define XQ_SCREEN_UNWRAP(screen, fn) \
    screen->fn = XQ_SCREEN_REC(screen)->fn;

#define XQ_SCREEN_WRAP(screen, fn) \
    XQ_SCREEN_REC(screen)->fn = screen->fn; \
    screen->fn = xq##fn

// Accessors for screen and window privates

#define XQ_SCREEN_REC(pScreen) ((XQScreenRec *) \
    dixLookupPrivate(&(pScreen)->devPrivates, xqScreenPrivateKey))

#define XQ_SET_SCREEN_REC(pScreen, v) \
    dixSetPrivate(&(pScreen)->devPrivates, xqScreenPrivateKey, v)

#define XQ_WIN_REC(pWin) ((XQWindowRec *) \
    dixLookupPrivate(&(pWin)->devPrivates, xqWindowPrivateKey))

#define XQ_SET_WIN_REC(pWin, v) \
    dixSetPrivate(&(pWin)->devPrivates, xqWindowPrivateKey, v)

// BoxRec manipulators
// Copied from shadowfb

#define XQ_TRIM_BOX(box, pGC) { \
    BoxPtr extents = &pGC->pCompositeClip->extents;\
    if(box.x1 < extents->x1) box.x1 = extents->x1; \
    if(box.x2 > extents->x2) box.x2 = extents->x2; \
    if(box.y1 < extents->y1) box.y1 = extents->y1; \
    if(box.y2 > extents->y2) box.y2 = extents->y2; \
}

#define XQ_TRANSLATE_BOX(box, pDraw) { \
    box.x1 += pDraw->x; \
    box.x2 += pDraw->x; \
    box.y1 += pDraw->y; \
    box.y2 += pDraw->y; \
}

#define XQ_TRIM_AND_TRANSLATE_BOX(box, pDraw, pGC) { \
    XQ_TRANSLATE_BOX(box, pDraw); \
    XQ_TRIM_BOX(box, pGC); \
}

#define XQ_BOX_NOT_EMPTY(box) \
    (((box.x2 - box.x1) > 0) && ((box.y2 - box.y1) > 0))

// XQ_HUGE_ROOT and XQ_NORMAL_ROOT
// We don't want to clip windows to the edge of the screen.
// XQ_HUGE_ROOT temporarily makes the root window really big.
// This is needed as a wrapper around any function that calls
// SetWinSize or SetBorderSize which clip a window against its
// parents, including the root.

extern RegionRec xqHugeRoot;

#define XQ_HUGE_ROOT(pWin)                         \
    do {                                        \
        WindowPtr _w = pWin;                     \
        while (_w->parent)                       \
            _w = _w->parent;                      \
        saveRoot = _w->winSize;                  \
        _w->winSize = xqHugeRoot;          \
    } while (0)

#define XQ_NORMAL_ROOT(pWin)                       \
    do {                                        \
        WindowPtr _w = pWin;                     \
        while (_w->parent)                       \
            _w = _w->parent;                      \
        _w->winSize = saveRoot;                  \
    } while (0)

// Returns TRUE if this window is a top-level window (i.e. child of the root)
// The root is not a top-level window.
#define XQ_IS_TOP_LEVEL(pWin) \
    ((pWin)  &&  (pWin)->parent  &&  !(pWin)->parent->parent)

// Returns TRUE if this window is a root window
#define XQ_IS_ROOT(pWin) \
    ((pWin) == (pWin)->drawable.pScreen->root)

/*
 * XQ_SET_PIXMAP_BASE_TO_SCREEN
 *  Move the given pixmap's base address to where pixel (0, 0)
 *  would be if the pixmap's actual data started at (x, y).
 *  Can't access the bits before the first word of the drawable's data in
 *  rootless mode, so make sure our base address is always 32-bit aligned.
 */
#define XQ_SET_PIXMAP_BASE_TO_SCREEN(pix, _x, _y) do { \
    pix->screen_x = _x; \
    pix->screen_y = _y; \
} while(0)

// Returns TRUE if this window is visible inside a frame
// (e.g. it is visible and has a top-level or root parent)
Bool xqIsFramedWindow(WindowPtr pWin);

// TRUE if this window draws into the screen pixmap rather than into a frame.
Bool xqWindowIsScreenBacked(WindowPtr pWin);

// Store the screen pixmap's extent.  FALSE if there is none, or it is empty.
Bool xqGetScreenPixmapBox(ScreenPtr pScreen, BoxPtr pBox);

// Restrict a region to the screen pixmap if the window draws into it.
void xqBoundRegionToScreenPixmap(WindowPtr pWin, RegionPtr pRegion);

// Bound the root's clips to the screen pixmap if the root has no frame.
void xqBoundRootClips(ScreenPtr pScreen);

// Routines that cause regions to get redrawn.
// DamageRegion and DamageRect are in global coordinates.
// DamageBox is in window-local coordinates.
void xqDamageRegion(WindowPtr pWindow, RegionPtr pRegion);
void xqDamageRect(WindowPtr pWindow, int x, int y, int w, int h);
void xqDamageBox(WindowPtr pWindow, BoxPtr pBox);
void xqRedisplay(WindowPtr pWindow);
void xqRedisplayScreen(ScreenPtr pScreen);
void xqFlushPendingResize(XQWindowRec *winRec);

// As xqStopDrawing, but for a frame named directly. Does not process is_reorder_pending. winRec must not be NULL.
void xqStopDrawingFrame(XQWindowPtr winRec, Bool flush);

// Give pWin and its descendants back the pixmaps they had before winRec's frame started drawing.
// For a subtree that left the frame's window tree while the frame was drawing.
void xqRestoreSubtreePixmaps(WindowPtr pWin, XQWindowPtr winRec);

void xqQueueRedisplay(ScreenPtr pScreen);

/* Return the colormap currently installed on the given screen. */
ColormapPtr xqGetColormap(ScreenPtr pScreen);

/* Convert colormap to ARGB. */
Bool xqResolveColormap(ScreenPtr pScreen, int first_color,
                       int n_colors, uint32_t * colors);

void xqFlushWindowColormap(WindowPtr pWin);

// Move a window to its proper location on the screen.
void xqRepositionWindow(WindowPtr pWin);

// Move the frame of a window to its proper location on the screen, without restacking it.
void xqMoveWindowFrame(WindowPtr pWin);

// Move the window to its correct place in the physical stacking order.
void xqReorderWindow(WindowPtr pWin);

void xqScreenExpose(ScreenPtr pScreen);
void xqHideAllWindows(void);
void xqShowAllWindows(void);
void xqUpdateRooted(Bool state);

void xqEnableRoot(ScreenPtr pScreen);
void xqDisableRoot(ScreenPtr pScreen);

void xqSetPixmapOfAncestors(WindowPtr pWin);

unsigned long xqWindowID(WindowPtr pWindow);

Bool xqCreateWindow(WindowPtr pWin);
Bool xqDestroyWindow(WindowPtr pWin);

void xqSetShape(WindowPtr pWin, int kind);

Bool xqChangeWindowAttributes(WindowPtr pWin, unsigned long vmask);
Bool xqPositionWindow(WindowPtr pWin, int x, int y);
Bool xqRealizeWindow(WindowPtr pWin);
Bool xqUnrealizeWindow(WindowPtr pWin);
void xqRestackWindow(WindowPtr pWin, WindowPtr pOldNextSib);
void xqCopyWindow(WindowPtr pWin, DDXPointRec ptOldOrg,
                  RegionPtr prgnSrc);
void xqPaintWindow(WindowPtr pWin, RegionPtr prgn, int what);
void xqMoveWindow(WindowPtr pWin, int x, int y, WindowPtr pSib,
                  VTKind kind);
void xqResizeWindow(WindowPtr pWin, int x, int y, unsigned int w,
                    unsigned int h, WindowPtr pSib);
void xqReparentWindow(WindowPtr pWin, WindowPtr pPriorParent);
void xqChangeBorderWidth(WindowPtr pWin, unsigned int width);

#ifdef __APPLE__
void xqNativeWindowMoved(WindowPtr pWin);
void xqNativeWindowStateChanged(WindowPtr pWin, unsigned int state);
#endif

#endif                          /* _XQ_ROOTLESS_H */
