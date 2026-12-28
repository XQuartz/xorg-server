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

#ifndef ROOTCOMP_H
#define ROOTCOMP_H

#include <X11/X.h>
#include <dix.h>
#include <scrnintstr.h>
#include <windowstr.h>
#include <pixmapstr.h>
#include <damage.h>
#include <list.h>

/**
 * @file rootcomp.h
 * Public machine-independent interface for Composite-backed rootless DDXs.
 *
 * `miext/rootcomp` sits in the X server stack between core DIX / `Composite` /
 * `miext/damage` below and host-integrated DDX backends (`hw/xwayland`, and
 * planned `hw/xquartz/cdp` / `hw/xwin`) above. Unlike `miext/rootless`, which
 * intercepts GC and ValidateTree rendering directly, `rootcomp` relies on
 * standard `Composite` manual redirection (`CompositeRedirectManual`) and
 * `DamagePtr` tracking to drive per-window backing pixmaps, Present page-flip
 * detection, and dirty-window batching into `ScreenRec::BlockHandler`,
 * forwarding host-surface lifecycle and pixel uploads through `RootcompProcsRec`.
 */

/**
 * Screen-level policy knobs supplied by the DDX to `RootcompScreenInit()`.
 */
typedef struct _RootcompConfig {
    Bool redirect_subwindows;   /**< FALSE when an external WM redirects root
                                 *   subwindows; TRUE for self-redirecting DDXs */
    Bool suppress_cow;          /**< Keep Composite Overlay Window unmapped */
    Bool root_clip_input_only;  /**< Force root clip empty & reset winSize on realize */
    Bool dispose_on_unrealize;  /**< TRUE to dispose RootcompWindow on UnrealizeWindow */
    Bool track_wm_windows;      /**< TRUE to track X11 WM client ID and reparented
                                 *   WM decoration/wrapper windows */
} RootcompConfigRec, *RootcompConfigPtr;

/**
 * Per-window state managed by `miext/rootcomp`.
 *
 * Attached to `pWin->devPrivates` for each managed window (usually a toplevel
 * window or an explicitly promoted subwindow via `RootcompEnableWindow()`).
 */
typedef struct _RootcompWindow {
    WindowPtr pWin;             /**< Managed X11 window */
    WindowPtr pDamageWin;       /**< Window carrying pDamage (usually pWin, or a
                                 *   promoted opaque child surface_window) */
    PixmapPtr pPixmap;          /**< Current backing pixmap of pDamageWin */
    DamagePtr pDamage;          /**< Damage listener registered on pDamageWin */
    RegionPtr pChildDamage;     /**< Accumulated damage on promoted pDamageWin
                                 *   for SourceValidate copyback to ancestors */
    struct xorg_list link_dirty;  /**< Entry in RootcompScreenRec::dirty_windows */
    struct xorg_list link_window; /**< Entry in RootcompScreenRec::windows */
    void *ddx_priv;             /**< Opaque DDX per-window private pointer */
    Bool realized;              /**< Cached realized state when !dispose_on_unrealize */
    Bool flipped_pending;       /**< TRUE when SetWindowPixmap detected a Present
                                 *   flip without reported Damage */
} RootcompWindowRec, *RootcompWindowPtr;

/**
 * DDX callback table registered via `RootcompScreenInit()`.
 *
 * Unless noted otherwise, callbacks are optional (`NULL` is a no-op).
 */
typedef struct _RootcompProcs {
    /** Return TRUE if `pWin` should be tracked and backed by rootcomp. */
    Bool (*ShouldManageWindow)(WindowPtr pWin);

    /**
     * Allocate DDX state for `pRcWin` and return it for `pRcWin->ddx_priv`.
     * If non-NULL, returning NULL aborts `RootcompWindowRec` creation.
     */
    void *(*CreateWindow)(RootcompWindowPtr pRcWin);
    /** Optional notification on UnrealizeWindow when `!dispose_on_unrealize`. */
    void (*UnrealizeWindow)(RootcompWindowPtr pRcWin);
    /** Tear down DDX per-window state stored in `pRcWin->ddx_priv`. */
    void (*DestroyWindow)(RootcompWindowPtr pRcWin);
    /**
     * Called when a promoted child (`pRcWin->pDamageWin != pRcWin->pWin`) is
     * unrealized. If NULL, rootcomp reverts damage tracking to `pRcWin->pWin`.
     */
    void (*ChildUnrealizeWindow)(RootcompWindowPtr pRcWin, WindowPtr pChild);

    /**
     * Called when Composite replaces `pWin`'s backing pixmap (resize or Present
     * flip; suppressed during initial `CreateWindow` and `RootcompSetPixmapInternal`).
     * `isFlip` is TRUE for same-size swaps not caused by parent-pixmap redirection.
     * Note: Composite unrefs `pOldPixmap` upon return; DDXs retaining buffers
     * asynchronously must increment `pOldPixmap->refcnt` before returning.
     */
    void (*SetWindowPixmap)(RootcompWindowPtr pRcWin,
                            PixmapPtr pNewPixmap,
                            PixmapPtr pOldPixmap,
                            Bool isFlip);

    /** Optional hook invoked immediately when non-ignored damage is reported. */
    void (*DamageReport)(RootcompWindowPtr pRcWin, RegionPtr pRegion);

    /* Geometry, stacking, attributes, and X SHAPE synchronization */
    void (*MoveWindow)(RootcompWindowPtr pRcWin, int x, int y);
    void (*ResizeWindow)(RootcompWindowPtr pRcWin, int x, int y,
                         unsigned int w, unsigned int h);
    void (*RestackWindow)(RootcompWindowPtr pRcWin, WindowPtr pOldNextSib);
    void (*ClipNotify)(RootcompWindowPtr pRcWin, int dx, int dy);
    void (*ChangeWindowAttributes)(RootcompWindowPtr pRcWin, unsigned long mask);
    void (*SetShape)(RootcompWindowPtr pRcWin, int kind);

    /** Optional frame-pacing gate (NULL = always ready to flush). */
    Bool (*CanFlushWindow)(RootcompWindowPtr pRcWin);

    /**
     * Upload or attach dirty pixels for `pRcWin`.
     * `pRegion` is NULL when `flipped_pending` triggered a full-buffer flip.
     */
    void (*FlushDamage)(RootcompWindowPtr pRcWin, PixmapPtr pPixmap,
                        RegionPtr pRegion);

    /**
     * Optional post-batch hook invoked after all `FlushDamage` calls in a
     * `RootcompFlush()` cycle. `flushed_windows` links `link_dirty` of each
     * window flushed in this batch.
     */
    void (*PostFlush)(ScreenPtr pScreen, struct xorg_list *flushed_windows);
} RootcompProcsRec, *RootcompProcsPtr;

/**
 * Initialize `miext/rootcomp` on `pScreen` and wrap `ScreenRec` window/block hooks.
 *
 * Typically called by the DDX during screen initialization (before `Composite`
 * and `Damage` extensions wrap `pScreen`). Copies `*config` and `*procs`.
 *
 * @param pScreen Screen to attach rootcomp state to.
 * @param config  Screen policy flags (copied).
 * @param procs   DDX callback table (copied).
 * @return TRUE on success, FALSE on invalid arguments or allocation failure.
 */
Bool RootcompScreenInit(ScreenPtr pScreen,
                        const RootcompConfigRec *config,
                        const RootcompProcsRec *procs);

/**
 * Flush all ready dirty windows queued on `pScreen`.
 *
 * Also invoked automatically from rootcomp's wrapped `ScreenRec::BlockHandler`.
 *
 * @param pScreen Target screen.
 */
void RootcompFlush(ScreenPtr pScreen);

/**
 * Look up the `RootcompWindowPtr` attached directly to `pWin`.
 *
 * @param pWin X11 window to query.
 * @return Attached `RootcompWindowPtr`, or NULL if `pWin` is not managed directly.
 */
RootcompWindowPtr RootcompGetWindow(WindowPtr pWin);

/**
 * Find the nearest enclosing `RootcompWindowPtr` for `pWin` or an ancestor.
 *
 * @param pWin Starting X11 window.
 * @return Managed `RootcompWindowPtr` for `pWin` or an ancestor, or NULL.
 */
RootcompWindowPtr RootcompFromWindow(WindowPtr pWin);

/**
 * Return the client index of the current X11 WM on `pScreen` when
 * `track_wm_windows` is enabled, or 0 if unknown.
 *
 * @param pScreen Target screen.
 * @return WM client index, or 0.
 */
int RootcompGetWMClientID(ScreenPtr pScreen);

/**
 * Determine whether `pWin` is a client toplevel window (not a WM frame window).
 *
 * Returns FALSE for the root window and WM decoration windows, and TRUE for
 * direct children of root or single-child client windows reparented by the WM.
 *
 * @param pWin X11 window to classify.
 * @return TRUE if `pWin` is a client toplevel window.
 */
Bool RootcompIsToplevel(WindowPtr pWin);

/**
 * Descend through reparented WM decoration windows to find the client toplevel.
 *
 * @param pWin Toplevel or WM wrapper window (must be non-NULL).
 * @return Underlying client toplevel window, or NULL if ambiguous/absent.
 */
WindowPtr RootcompGetClientToplevel(WindowPtr pWin);

/**
 * Return the `DamagePtr` currently attached to `pRcWin`, or NULL.
 *
 * @param pRcWin Managed rootcomp window.
 * @return Active `DamagePtr`, or NULL.
 */
DamagePtr RootcompGetDamage(RootcompWindowPtr pRcWin);

/**
 * Return the accumulated damage region for `pRcWin`, or NULL if no damage object.
 *
 * @param pRcWin Managed rootcomp window.
 * @return `RegionPtr` owned by `pRcWin->pDamage`, or NULL.
 */
RegionPtr RootcompGetDamageRegion(RootcompWindowPtr pRcWin);

/**
 * Query whether `pRcWin` is currently queued on `dirty_windows`.
 *
 * @param pRcWin Managed rootcomp window.
 * @return TRUE if queued for flush.
 */
Bool RootcompIsDirty(RootcompWindowPtr pRcWin);

/**
 * Enqueue `pRcWin` on `dirty_windows` if not already queued.
 *
 * Useful when DDX frame pacing (`CanFlushWindow`) deferred an earlier flush and
 * external readiness (e.g., frame callback or vsync) later becomes true.
 *
 * @param pRcWin Managed rootcomp window.
 */
void RootcompMarkDirty(RootcompWindowPtr pRcWin);

/**
 * Empty `pRcWin`'s damage region, clear `flipped_pending`, and dequeue it.
 *
 * @param pRcWin Managed rootcomp window.
 */
void RootcompClearDirty(RootcompWindowPtr pRcWin);

/**
 * Suppress or re-enable `dirty_windows` / `DamageReport` updates on `pScreen`.
 *
 * Child-damage recording for `SourceValidate` remains active while ignored,
 * allowing DDX Present flips to call `DamageDamageRegion()` without re-dirtying
 * the surface.
 *
 * @param pScreen Target screen.
 * @param ignore  TRUE to ignore damage reports, FALSE to resume normal queueing.
 */
void RootcompSetIgnoreDamage(ScreenPtr pScreen, Bool ignore);

/**
 * Swap `pWin`'s backing pixmap internally (e.g., DDX buffer-pool rotation)
 * without triggering `procs.SetWindowPixmap` or Present `isFlip` detection.
 *
 * Updates the window subtree matching the previous pixmap and updates the
 * screen pixmap if `pWin` is the root window sharing it.
 *
 * @param pWin    Window whose subtree pixmap is being swapped.
 * @param pPixmap Replacement backing pixmap.
 */
void RootcompSetPixmapInternal(WindowPtr pWin, PixmapPtr pPixmap);

/**
 * Re-target `pRcWin`'s damage tracking onto `pDamageWin` (typically a child
 * promoted as the active buffer window), migrating any pending damage region.
 *
 * @param pRcWin     Managed rootcomp window.
 * @param pDamageWin New window to monitor for damage (`pRcWin->pWin` to reset).
 */
void RootcompSetDamageWindow(RootcompWindowPtr pRcWin, WindowPtr pDamageWin);

/**
 * Allocate `pRcWin->pChildDamage` so damage on a promoted child window is
 * mirrored for `SourceValidate` copyback to ancestor window pixmaps.
 *
 * @param pRcWin Managed rootcomp window.
 */
void RootcompEnableChildDamage(RootcompWindowPtr pRcWin);

/**
 * Check whether child-damage tracking (`pChildDamage`) is enabled on `pRcWin`.
 *
 * @param pRcWin Managed rootcomp window.
 * @return TRUE if `pChildDamage` is active.
 */
Bool RootcompHasChildDamage(RootcompWindowPtr pRcWin);

/**
 * Synchronously copy any pending child damage from `pRcWin->pDamageWin` back
 * to `pRcWin->pWin`'s pixmap if `SourceValidate` is currently armed.
 *
 * @param pRcWin Managed rootcomp window.
 */
void RootcompValidateChildDamage(RootcompWindowPtr pRcWin);

/**
 * Explicitly promote `pWin` to its own `RootcompWindowRec` (bypassing
 * `procs.ShouldManageWindow`), e.g. for dynamic native subsurfaces.
 *
 * @param pWin Subwindow to promote.
 * @return Newly created or existing `RootcompWindowPtr`, or NULL on failure.
 */
RootcompWindowPtr RootcompEnableWindow(WindowPtr pWin);

/**
 * Demote and dispose an explicitly promoted `RootcompWindowRec`.
 *
 * @param pRcWin Managed rootcomp window to tear down.
 */
void RootcompDisableWindow(RootcompWindowPtr pRcWin);

#endif /* ROOTCOMP_H */
