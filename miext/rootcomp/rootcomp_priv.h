/*
 * Copyright © 2011-2014 Intel Corporation
 *
 * Permission to use, copy, modify, distribute, and sell this software
 * and its documentation for any purpose is hereby granted without
 * fee, provided that the above copyright notice appear in all copies
 * and that both that copyright notice and this permission notice
 * appear in supporting documentation, and that the name of the
 * copyright holders not be used in advertising or publicity
 * pertaining to distribution of the software without specific,
 * written prior permission.  The copyright holders make no
 * representations about the suitability of this software for any
 * purpose.  It is provided "as is" without express or implied
 * warranty.
 *
 * THE COPYRIGHT HOLDERS DISCLAIM ALL WARRANTIES WITH REGARD TO THIS
 * SOFTWARE, INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND
 * FITNESS, IN NO EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * SPECIAL, INDIRECT OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN
 * AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS
 * SOFTWARE.
 */

#ifndef ROOTCOMP_PRIV_H
#define ROOTCOMP_PRIV_H

#include "rootcomp.h"

/**
 * @file rootcomp_priv.h
 * Internal `miext/rootcomp` screen state and wrapped `ScreenRec` procedures.
 *
 * Shared exclusively between `rootcomp.c` and `rootcomp_screen.c` inside
 * `libxserver_miext_rootcomp`; DDX backends should include only `rootcomp.h`.
 */

/**
 * Per-screen state stored in `pScreen->devPrivates`.
 */
typedef struct _RootcompScreen {
    ScreenPtr pScreen;                  /**< Back-pointer to owning ScreenRec */
    RootcompConfigRec config;           /**< Copy of DDX screen policy */
    RootcompProcsRec procs;             /**< Copy of DDX callback table */

    struct xorg_list dirty_windows;     /**< Pending RootcompWindows to flush */
    struct xorg_list windows;           /**< All active RootcompWindows on screen */

    int wm_client_id;                   /**< X11 WM client index when tracking WM */
    int need_source_validate;           /**< Refcount for SourceValidate wrapping */
    Bool ignore_damage;                 /**< TRUE while suppressing damage queueing */
    Bool internal_pixmap_swap;          /**< TRUE inside RootcompSetPixmapInternal */

    /* Wrapped ScreenRec procedures */
    CloseScreenProcPtr CloseScreen;
    ScreenBlockHandlerProcPtr BlockHandler;
    RealizeWindowProcPtr RealizeWindow;
    UnrealizeWindowProcPtr UnrealizeWindow;
    DestroyWindowProcPtr DestroyWindow;
    SetWindowPixmapProcPtr SetWindowPixmap;
    ChangeWindowAttributesProcPtr ChangeWindowAttributes;
    ClipNotifyProcPtr ClipNotify;
    ConfigNotifyProcPtr ConfigNotify;
    RestackWindowProcPtr RestackWindow;
    ReparentWindowProcPtr ReparentWindow;
    ResizeWindowProcPtr ResizeWindow;
    MoveWindowProcPtr MoveWindow;
    SourceValidateProcPtr SourceValidate;
    SetShapeProcPtr SetShape;
} RootcompScreenRec, *RootcompScreenPtr;

/** Retrieve internal `RootcompScreenPtr` from `pScreen->devPrivates`. */
RootcompScreenPtr RootcompGetScreen(ScreenPtr pScreen);

/** Register `DevPrivateKeyRec` keys used by `rootcomp.c` per generation. */
Bool RootcompInitKeys(void);

/* Wrapped ScreenRec window hooks implemented in rootcomp.c / rootcomp_screen.c */
Bool rootcomp_realize_window(WindowPtr pWin);
Bool rootcomp_unrealize_window(WindowPtr pWin);
Bool rootcomp_destroy_window(WindowPtr pWin);
void rootcomp_set_window_pixmap(WindowPtr pWin, PixmapPtr pPixmap);
Bool rootcomp_change_window_attributes(WindowPtr pWin, unsigned long mask);
void rootcomp_clip_notify(WindowPtr pWin, int dx, int dy);
int rootcomp_config_notify(WindowPtr pWin,
                           int x, int y,
                           int width, int height, int bw,
                           WindowPtr pSib);
void rootcomp_restack_window(WindowPtr pWin, WindowPtr pOldNextSib);
void rootcomp_reparent_window(WindowPtr pWin, WindowPtr pPriorParent);
void rootcomp_resize_window(WindowPtr pWin,
                            int x, int y,
                            unsigned int width, unsigned int height,
                            WindowPtr pSib);
void rootcomp_move_window(WindowPtr pWin,
                          int x, int y,
                          WindowPtr pNextSib,
                          VTKind kind);
void rootcomp_source_validate(DrawablePtr pDrawable, int x, int y,
                              int width, int height,
                              unsigned int sub_window_mode);
void rootcomp_set_shape(WindowPtr pWin, int kind);

#endif /* ROOTCOMP_PRIV_H */
