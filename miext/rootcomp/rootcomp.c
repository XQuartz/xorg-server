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

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdlib.h>

#include <X11/X.h>

#include "compositeext.h"
#include "compint.h"
#include "gcstruct.h"
#include "inputstr.h"

#include "rootcomp.h"
#include "rootcomp_priv.h"

/**
 * @file rootcomp.c
 * Per-window redirection, pixmap/damage tracking, and ScreenRec hook
 * forwarding for `miext/rootcomp`.
 *
 * Sitting between DIX/`Composite`/`miext/damage` below and a host-composited DDX
 * above, this module manages `RootcompWindowRec` lifetimes, `DamagePtr`
 * attachment (including promoted child `pDamageWin` tracking and
 * `SourceValidate` copyback), `SetWindowPixmap` classification (resize vs.
 * Present flip vs. internal DDX pool swap), and X11 WM wrapper detection.
 */

static DevPrivateKeyRec rootcomp_window_private_key;
static DevPrivateKeyRec rootcomp_wm_window_private_key;

RootcompWindowPtr
RootcompGetWindow(WindowPtr pWin)
{
    return dixLookupPrivate(&pWin->devPrivates, &rootcomp_window_private_key);
}

RootcompWindowPtr
RootcompFromWindow(WindowPtr pWin)
{
    RootcompWindowPtr pRcWin;

    while (pWin) {
        pRcWin = RootcompGetWindow(pWin);
        if (pRcWin)
            return pRcWin;

        pWin = pWin->parent;
    }

    return NULL;
}

DamagePtr
RootcompGetDamage(RootcompWindowPtr pRcWin)
{
    return pRcWin ? pRcWin->pDamage : NULL;
}

RegionPtr
RootcompGetDamageRegion(RootcompWindowPtr pRcWin)
{
    return (pRcWin && pRcWin->pDamage) ? DamageRegion(pRcWin->pDamage) : NULL;
}

Bool
RootcompIsDirty(RootcompWindowPtr pRcWin)
{
    return pRcWin && !xorg_list_is_empty(&pRcWin->link_dirty);
}

void
RootcompMarkDirty(RootcompWindowPtr pRcWin)
{
    RootcompScreenPtr pRcScreen;

    if (!pRcWin || !pRcWin->pWin)
        return;

    pRcScreen = RootcompGetScreen(pRcWin->pWin->drawable.pScreen);
    if (!pRcScreen)
        return;

    if (xorg_list_is_empty(&pRcWin->link_dirty))
        xorg_list_add(&pRcWin->link_dirty, &pRcScreen->dirty_windows);
}

void
RootcompClearDirty(RootcompWindowPtr pRcWin)
{
    RegionPtr pRegion;

    if (!pRcWin)
        return;

    pRegion = RootcompGetDamageRegion(pRcWin);
    if (pRegion)
        RegionEmpty(pRegion);

    pRcWin->flipped_pending = FALSE;
    xorg_list_del(&pRcWin->link_dirty);
}

static void
rootcomp_need_source_validate_dec(RootcompScreenPtr pRcScreen)
{
    pRcScreen->need_source_validate--;

    if (!pRcScreen->need_source_validate)
        pRcScreen->pScreen->SourceValidate = pRcScreen->SourceValidate;
}

/*
 * Copy damaged pixels accumulated on a promoted child surface_window
 * (pDamageWin) back into an ancestor window's backing pixmap before an
 * IncludeInferiors read (e.g., Composite unredirect/resize or client CopyArea).
 */
void
rootcomp_source_validate(DrawablePtr pDrawable, int x, int y, int width, int height,
                         unsigned int sub_window_mode)
{
    RootcompWindowPtr pRcWin;
    WindowPtr pWin, iterator;
    RegionRec region;
    BoxRec box;

    if (sub_window_mode != IncludeInferiors ||
        pDrawable->type != DRAWABLE_WINDOW)
        return;

    pWin = (WindowPtr) pDrawable;
    pRcWin = RootcompFromWindow(pWin);
    if (!pRcWin || !pRcWin->pChildDamage ||
        !RegionNotEmpty(pRcWin->pChildDamage))
        return;

    /* Ensure pWin is strictly an ancestor of pDamageWin, not pDamageWin or below. */
    for (iterator = pRcWin->pWin;
         ;
         iterator = iterator->firstChild) {
        if (iterator == pRcWin->pDamageWin)
            return;

        if (iterator == pWin)
            break;
    }

    box.x1 = x;
    box.y1 = y;
    box.x2 = x + width;
    box.y2 = y + height;
    RegionInit(&region, &box, 1);
    RegionIntersect(&region, &region, pRcWin->pChildDamage);

    if (RegionNotEmpty(&region)) {
        ScreenPtr pScreen = pDrawable->pScreen;
        PixmapPtr dst_pix, src_pix;
        BoxPtr pbox;
        GCPtr pGC;
        int nbox;

        dst_pix = (*pScreen->GetWindowPixmap)(pWin);
        pGC = GetScratchGC(dst_pix->drawable.depth, pScreen);
        if (!pGC)
            FatalError("GetScratchGC failed for depth %d", dst_pix->drawable.depth);
        ValidateGC(&dst_pix->drawable, pGC);

        src_pix = (*pScreen->GetWindowPixmap)(pRcWin->pDamageWin);

        RegionSubtract(pRcWin->pChildDamage, pRcWin->pChildDamage, &region);

        if (!RegionNotEmpty(pRcWin->pChildDamage))
            rootcomp_need_source_validate_dec(RootcompGetScreen(pScreen));

        if (dst_pix->screen_x || dst_pix->screen_y)
            RegionTranslate(&region, -dst_pix->screen_x, -dst_pix->screen_y);

        pbox = RegionRects(&region);
        nbox = RegionNumRects(&region);
        while (nbox--) {
            (void) (*pGC->ops->CopyArea)(&src_pix->drawable,
                                         &dst_pix->drawable,
                                         pGC,
                                         pbox->x1, pbox->y1,
                                         pbox->x2 - pbox->x1, pbox->y2 - pbox->y1,
                                         pbox->x1, pbox->y1);
            pbox++;
        }
        FreeScratchGC(pGC);
    }

    RegionUninit(&region);
}

static void
rootcomp_need_source_validate_inc(RootcompScreenPtr pRcScreen)
{
    if (!pRcScreen->need_source_validate) {
        ScreenPtr pScreen = pRcScreen->pScreen;

        pRcScreen->SourceValidate = pScreen->SourceValidate;
        pScreen->SourceValidate = rootcomp_source_validate;
    }

    pRcScreen->need_source_validate++;
}

void
RootcompEnableChildDamage(RootcompWindowPtr pRcWin)
{
    if (pRcWin && !pRcWin->pChildDamage)
        pRcWin->pChildDamage = RegionCreate(NullBox, 1);
}

Bool
RootcompHasChildDamage(RootcompWindowPtr pRcWin)
{
    return pRcWin && pRcWin->pChildDamage != NULL;
}

void
RootcompValidateChildDamage(RootcompWindowPtr pRcWin)
{
    ScreenPtr pScreen;
    WindowPtr pWin;

    if (!pRcWin || !pRcWin->pWin)
        return;

    pWin = pRcWin->pWin;
    pScreen = pWin->drawable.pScreen;

    if (pScreen->SourceValidate == rootcomp_source_validate) {
        rootcomp_source_validate(&pWin->drawable,
                                 pWin->drawable.x, pWin->drawable.y,
                                 pWin->drawable.width, pWin->drawable.height,
                                 IncludeInferiors);
    }
}

static void
rootcomp_damage_report(DamagePtr pDamage, RegionPtr pRegion, void *data)
{
    WindowPtr pWin = data;
    RootcompWindowPtr pRcWin = RootcompFromWindow(pWin);
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);

    if (!pRcWin)
        return;

    /* Always mirror child damage even while ignore_damage is TRUE so Present
     * flips still populate pChildDamage for future SourceValidate copybacks.
     */
    if (pRcWin->pChildDamage && RegionNotEmpty(pRegion)) {
        if (!RegionNotEmpty(pRcWin->pChildDamage))
            rootcomp_need_source_validate_inc(pRcScreen);

        RegionUnion(pRcWin->pChildDamage,
                    pRcWin->pChildDamage,
                    DamageRegion(pDamage));
    }

    if (pRcScreen->ignore_damage)
        return;

    if (xorg_list_is_empty(&pRcWin->link_dirty))
        xorg_list_add(&pRcWin->link_dirty, &pRcScreen->dirty_windows);

    if (pRcScreen->procs.DamageReport)
        pRcScreen->procs.DamageReport(pRcWin, pRegion);
}

/*
 * DamageSetup wraps DestroyWindow after RootcompScreenInit (via Composite),
 * so damageDestroyWindow() destroys pDamage before rootcomp_destroy_window()
 * runs. Clear pRcWin->pDamage here to avoid a dangling pointer in dispose.
 */
static void
rootcomp_damage_destroy(DamagePtr pDamage, void *data)
{
    WindowPtr pDamageWin = data;
    RootcompWindowPtr pRcWin = RootcompFromWindow(pDamageWin);

    if (pRcWin && pRcWin->pDamage == pDamage)
        pRcWin->pDamage = NULL;
}

static Bool
rootcomp_register_damage(RootcompWindowPtr pRcWin)
{
    WindowPtr pDamageWin = pRcWin->pDamageWin;
    DamagePtr pDamage;

    pDamage = DamageCreate(rootcomp_damage_report, rootcomp_damage_destroy,
                           DamageReportNonEmpty, FALSE,
                           pDamageWin->drawable.pScreen, pDamageWin);
    if (!pDamage) {
        ErrorF("rootcomp: Failed creating damage\n");
        return FALSE;
    }

    DamageRegister(&pDamageWin->drawable, pDamage);
    pRcWin->pDamage = pDamage;

    return TRUE;
}

static void
rootcomp_unregister_damage(RootcompWindowPtr pRcWin)
{
    if (!pRcWin->pDamage)
        return;

    DamageUnregister(pRcWin->pDamage);
    DamageDestroy(pRcWin->pDamage);
    pRcWin->pDamage = NULL;
}

void
RootcompSetDamageWindow(RootcompWindowPtr pRcWin, WindowPtr pDamageWin)
{
    ScreenPtr pScreen;
    RootcompScreenPtr pRcScreen;
    RegionRec damage_region;
    Bool had_damage = FALSE;

    if (!pRcWin || !pDamageWin)
        return;

    if (pRcWin->pDamageWin == pDamageWin)
        return;

    pScreen = pDamageWin->drawable.pScreen;
    pRcScreen = RootcompGetScreen(pScreen);

    if (pRcWin->pChildDamage) {
        if (RegionNotEmpty(pRcWin->pChildDamage))
            rootcomp_need_source_validate_dec(pRcScreen);

        RegionDestroy(pRcWin->pChildDamage);
        pRcWin->pChildDamage = NULL;
    }

    if (pRcWin->pDamage) {
        RegionInit(&damage_region, NullBox, 1);
        RegionCopy(&damage_region, DamageRegion(pRcWin->pDamage));
        rootcomp_unregister_damage(pRcWin);
        had_damage = TRUE;
    }

    pRcWin->pDamageWin = pDamageWin;
    pRcWin->pPixmap = (*pScreen->GetWindowPixmap)(pDamageWin);

    if (rootcomp_register_damage(pRcWin) && had_damage) {
        RegionPtr new_region = DamageRegion(pRcWin->pDamage);

        RegionUnion(new_region, new_region, &damage_region);
    }

    if (had_damage)
        RegionUninit(&damage_region);
}

static Bool
rootcomp_window_is_wm_window(WindowPtr pWin)
{
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pWin->drawable.pScreen);
    Bool *is_wm_window;

    if (!pRcScreen || !pRcScreen->config.track_wm_windows)
        return FALSE;

    if (pRcScreen->wm_client_id != 0 &&
        CLIENT_ID(pWin->drawable.id) == pRcScreen->wm_client_id)
        return TRUE;

    is_wm_window = dixLookupPrivate(&pWin->devPrivates, &rootcomp_wm_window_private_key);
    return *is_wm_window;
}

static WindowPtr
rootcomp_get_single_input_output_child(WindowPtr pWin)
{
    WindowPtr iter, input_output_child = NULL;

    for (iter = pWin->firstChild; iter; iter = iter->nextSib) {
        if (iter->drawable.class != InputOutput)
            continue;

        /* We're looking for a single InputOutput child, bail if there are multiple */
        if (input_output_child)
            return NULL;

        input_output_child = iter;
    }

    return input_output_child;
}

WindowPtr
RootcompGetClientToplevel(WindowPtr pWin)
{
    assert(pWin);

    /* If the toplevel window is owned by the window-manager, then the
     * actual client toplevel window has been reparented to some window-manager
     * decoration/wrapper windows. In that case recurse by checking the client
     * of the only InputOutput child of the decoration/wrapper window.
     */
    while (pWin && rootcomp_window_is_wm_window(pWin))
        pWin = rootcomp_get_single_input_output_child(pWin);

    return pWin;
}

/* This checks if the passed in Window is a toplevel client window, note this
 * returns false for window-manager decoration windows and returns true for
 * the actual client top-level window even if it has been reparented to
 * a window-manager decoration window.
 */
Bool
RootcompIsToplevel(WindowPtr pWin)
{
    if (!pWin->parent || rootcomp_window_is_wm_window(pWin))
        return FALSE;

    /* CSD and override-redirect toplevel windows */
    if (!pWin->parent->parent)
        return TRUE;

    /* Normal toplevel client windows, reparented to a window-manager window */
    return rootcomp_window_is_wm_window(pWin->parent);
}

static void
rootcomp_dispose_window_internal(RootcompWindowPtr pRcWin, Bool notify_ddx)
{
    WindowPtr pWin = pRcWin->pWin;
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);

    xorg_list_del(&pRcWin->link_dirty);
    xorg_list_del(&pRcWin->link_window);
    dixSetPrivate(&pWin->devPrivates, &rootcomp_window_private_key, NULL);

    if (pRcWin->pChildDamage) {
        if (RegionNotEmpty(pRcWin->pChildDamage))
            rootcomp_need_source_validate_dec(pRcScreen);
        RegionDestroy(pRcWin->pChildDamage);
        pRcWin->pChildDamage = NULL;
    }

    rootcomp_unregister_damage(pRcWin);

    compUnredirectWindow(serverClient, pWin, CompositeRedirectManual);

    if (notify_ddx && pRcScreen->procs.DestroyWindow)
        pRcScreen->procs.DestroyWindow(pRcWin);

    free(pRcWin);
}

static void
rootcomp_dispose_window(RootcompWindowPtr pRcWin)
{
    rootcomp_dispose_window_internal(pRcWin, TRUE);
}

static RootcompWindowPtr
rootcomp_create_window(WindowPtr pWin, Bool check_should_manage)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin;

    /* When check_should_manage is TRUE, RootcompFromWindow avoids creating
     * duplicate entries for descendants of an already-managed window; explicit
     * promotion via RootcompEnableWindow uses RootcompGetWindow on pWin only.
     */
    pRcWin = check_should_manage ? RootcompFromWindow(pWin) : RootcompGetWindow(pWin);
    if (pRcWin)
        return pRcWin;

    if (check_should_manage &&
        pRcScreen->procs.ShouldManageWindow &&
        !pRcScreen->procs.ShouldManageWindow(pWin))
        return NULL;

    pRcWin = calloc(1, sizeof *pRcWin);
    if (!pRcWin)
        return NULL;

    pRcWin->pWin = pWin;
    pRcWin->pDamageWin = pWin;
    pRcWin->realized = pWin->realized;
    xorg_list_init(&pRcWin->link_dirty);
    xorg_list_init(&pRcWin->link_window);

    if (!rootcomp_register_damage(pRcWin)) {
        free(pRcWin);
        return NULL;
    }

    dixSetPrivate(&pWin->devPrivates, &rootcomp_window_private_key, pRcWin);
    xorg_list_add(&pRcWin->link_window, &pRcScreen->windows);

    /* Redirect before procs.CreateWindow so the DDX receives the dedicated
     * Composite backing pixmap and active DamagePtr during initialization;
     * rootcomp_set_window_pixmap suppresses re-entrant DDX callbacks while
     * ddx_priv is still NULL.
     */
    compRedirectWindow(serverClient, pWin, CompositeRedirectManual);
    pRcWin->pPixmap = (*pScreen->GetWindowPixmap)(pWin);

    if (pRcScreen->procs.CreateWindow) {
        pRcWin->ddx_priv = pRcScreen->procs.CreateWindow(pRcWin);
        if (!pRcWin->ddx_priv) {
            rootcomp_dispose_window_internal(pRcWin, FALSE);
            return NULL;
        }
    }

    return pRcWin;
}

RootcompWindowPtr
RootcompEnableWindow(WindowPtr pWin)
{
    if (!pWin)
        return NULL;

    return rootcomp_create_window(pWin, FALSE);
}

void
RootcompDisableWindow(RootcompWindowPtr pRcWin)
{
    if (!pRcWin)
        return;

    rootcomp_dispose_window(pRcWin);
}

struct rootcomp_pixmap_visit {
    PixmapPtr old;
    PixmapPtr new;
};

static int
rootcomp_set_pixmap_visit_window(WindowPtr pWin, void *data)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    struct rootcomp_pixmap_visit *visit = data;

    if ((*pScreen->GetWindowPixmap)(pWin) == visit->old) {
        (*pScreen->SetWindowPixmap)(pWin, visit->new);
        return WT_WALKCHILDREN;
    }

    return WT_DONTWALKCHILDREN;
}

void
RootcompSetPixmapInternal(WindowPtr pWin, PixmapPtr pPixmap)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    struct rootcomp_pixmap_visit visit;

    visit.old = (*pScreen->GetWindowPixmap)(pWin);
    visit.new = pPixmap;

    pPixmap->screen_x = visit.old->screen_x;
    pPixmap->screen_y = visit.old->screen_y;

    pRcScreen->internal_pixmap_swap = TRUE;
    TraverseTree(pWin, rootcomp_set_pixmap_visit_window, &visit);

    if (pWin == pScreen->root &&
        (*pScreen->GetScreenPixmap)(pScreen) == visit.old)
        (*pScreen->SetScreenPixmap)(pPixmap);
    pRcScreen->internal_pixmap_swap = FALSE;
}

Bool
rootcomp_realize_window(WindowPtr pWin)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    Bool ret;

    pScreen->RealizeWindow = pRcScreen->RealizeWindow;
    ret = (*pScreen->RealizeWindow)(pWin);
    pRcScreen->RealizeWindow = pScreen->RealizeWindow;
    pScreen->RealizeWindow = rootcomp_realize_window;

    if (!ret)
        return FALSE;

    /* In rootless mode, keep the Composite Overlay Window unmapped. */
    if (pRcScreen->config.suppress_cow) {
        CompScreenPtr comp_screen = GetCompScreen(pScreen);

        if (comp_screen && pWin == comp_screen->pOverlayWin) {
            pWin->mapped = FALSE;
            return TRUE;
        }
    }

    /* In rootless mode, reset root clip lists to empty so root painting never
     * touches a screen framebuffer while winSize covers the virtual screen.
     */
    if (pRcScreen->config.root_clip_input_only && !pWin->parent) {
        BoxRec box = {
            0,
            0,
            pScreen->width,
            pScreen->height
        };

        RegionReset(&pWin->winSize, &box);
        RegionNull(&pWin->clipList);
        RegionNull(&pWin->borderClip);
    }

    if (pRcScreen->config.redirect_subwindows && !pWin->parent)
        compRedirectSubwindows(serverClient, pWin, CompositeRedirectManual);

    rootcomp_create_window(pWin, TRUE);

    return TRUE;
}

Bool
rootcomp_unrealize_window(WindowPtr pWin)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompFromWindow(pWin);
    Bool ret;

    pScreen->UnrealizeWindow = pRcScreen->UnrealizeWindow;
    ret = (*pScreen->UnrealizeWindow)(pWin);
    pRcScreen->UnrealizeWindow = pScreen->UnrealizeWindow;
    pScreen->UnrealizeWindow = rootcomp_unrealize_window;

    if (pRcWin) {
        if (pWin == pRcWin->pWin) {
            if (pRcScreen->config.dispose_on_unrealize) {
                rootcomp_dispose_window(pRcWin);
            } else {
                pRcWin->realized = FALSE;
                if (pRcScreen->procs.UnrealizeWindow)
                    pRcScreen->procs.UnrealizeWindow(pRcWin);
            }
        } else if (pWin == pRcWin->pDamageWin) {
            if (pRcScreen->procs.ChildUnrealizeWindow)
                pRcScreen->procs.ChildUnrealizeWindow(pRcWin, pWin);
            else
                RootcompSetDamageWindow(pRcWin, pRcWin->pWin);
        }
    }

    return ret;
}

Bool
rootcomp_destroy_window(WindowPtr pWin)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompGetWindow(pWin);
    Bool ret;

    if (pRcWin) {
        rootcomp_dispose_window(pRcWin);
    } else {
        pRcWin = RootcompFromWindow(pWin);
        if (pRcWin && pWin == pRcWin->pDamageWin)
            RootcompSetDamageWindow(pRcWin, pRcWin->pWin);
    }

    pScreen->DestroyWindow = pRcScreen->DestroyWindow;

    if (pScreen->DestroyWindow)
        ret = (*pScreen->DestroyWindow)(pWin);
    else
        ret = TRUE;

    pRcScreen->DestroyWindow = pScreen->DestroyWindow;
    pScreen->DestroyWindow = rootcomp_destroy_window;

    return ret;
}

void
rootcomp_set_window_pixmap(WindowPtr pWin, PixmapPtr pPixmap)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin;
    PixmapPtr pOldPixmap;
    Bool had_rc_win;
    Bool same_size;
    Bool is_parent_pixmap;
    Bool isFlip;

    pOldPixmap = (*pScreen->GetWindowPixmap)(pWin);
    had_rc_win = (RootcompFromWindow(pWin) != NULL);

    pScreen->SetWindowPixmap = pRcScreen->SetWindowPixmap;
    (*pScreen->SetWindowPixmap)(pWin, pPixmap);
    pRcScreen->SetWindowPixmap = pScreen->SetWindowPixmap;
    pScreen->SetWindowPixmap = rootcomp_set_window_pixmap;

    if (pRcScreen->internal_pixmap_swap) {
        pRcWin = RootcompFromWindow(pWin);
        if (pRcWin && pWin == pRcWin->pDamageWin)
            pRcWin->pPixmap = pPixmap;
        return;
    }

    /* Lazily attach a RootcompWindowRec when a redirected window acquires a
     * non-empty winSize before rootcomp_realize_window() completes.
     */
    if (RegionNotEmpty(&pWin->winSize))
        pRcWin = rootcomp_create_window(pWin, TRUE);
    else
        pRcWin = RootcompFromWindow(pWin);

    if (!pRcWin || !had_rc_win)
        return;

    if (pWin == pRcWin->pDamageWin)
        pRcWin->pPixmap = pPixmap;

    /* Do not invoke DDX SetWindowPixmap while CreateWindow is still running */
    if (pRcScreen->procs.CreateWindow && !pRcWin->ddx_priv)
        return;

    same_size = (pOldPixmap && pPixmap &&
                 pOldPixmap->drawable.width == pPixmap->drawable.width &&
                 pOldPixmap->drawable.height == pPixmap->drawable.height);
    /* Redirecting or unredirecting a child window that matches its parent's
     * size swaps between the child's own pixmap and its parent's pixmap;
     * exclude those swaps so they are not misclassified as Present flips.
     */
    is_parent_pixmap = (pWin->parent &&
                        (pPixmap == (*pScreen->GetWindowPixmap)(pWin->parent) ||
                         pOldPixmap == (*pScreen->GetWindowPixmap)(pWin->parent)));
    isFlip = (had_rc_win && same_size && !is_parent_pixmap);

    if (isFlip && !pRcScreen->ignore_damage) {
        pRcWin->flipped_pending = TRUE;
        if (xorg_list_is_empty(&pRcWin->link_dirty))
            xorg_list_add(&pRcWin->link_dirty, &pRcScreen->dirty_windows);
    }

    if (pRcScreen->procs.SetWindowPixmap)
        pRcScreen->procs.SetWindowPixmap(pRcWin, pPixmap, pOldPixmap, isFlip);
}

Bool
rootcomp_change_window_attributes(WindowPtr pWin, unsigned long mask)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin;
    OtherClients *others;
    Bool ret;

    pScreen->ChangeWindowAttributes = pRcScreen->ChangeWindowAttributes;
    ret = (*pScreen->ChangeWindowAttributes)(pWin, mask);
    pRcScreen->ChangeWindowAttributes = pScreen->ChangeWindowAttributes;
    pScreen->ChangeWindowAttributes = rootcomp_change_window_attributes;

    if (pRcScreen->config.track_wm_windows &&
        pWin == pScreen->root && (mask & CWEventMask)) {
        int wm_client_id = 0;

        for (others = wOtherClients(pWin); others; others = others->next) {
            if (others->mask & (SubstructureRedirectMask | ResizeRedirectMask))
                wm_client_id = CLIENT_ID(others->resource);
        }
        pRcScreen->wm_client_id = wm_client_id;
    }

    if (pRcScreen->procs.ChangeWindowAttributes) {
        pRcWin = RootcompGetWindow(pWin);
        if (pRcWin)
            pRcScreen->procs.ChangeWindowAttributes(pRcWin, mask);
    }

    return ret;
}

void
rootcomp_clip_notify(WindowPtr pWin, int dx, int dy)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompFromWindow(pWin);

    pScreen->ClipNotify = pRcScreen->ClipNotify;
    if (pScreen->ClipNotify)
        (*pScreen->ClipNotify)(pWin, dx, dy);
    pRcScreen->ClipNotify = pScreen->ClipNotify;
    pScreen->ClipNotify = rootcomp_clip_notify;

    if (pRcWin && pRcScreen->procs.ClipNotify)
        pRcScreen->procs.ClipNotify(pRcWin, dx, dy);
}

int
rootcomp_config_notify(WindowPtr pWin,
                       int x, int y,
                       int width, int height, int bw,
                       WindowPtr pSib)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompFromWindow(pWin);
    Bool size_changed;
    int ret;

    /* Flush child damage back to pWin before resizing reallocates pixmaps. */
    size_changed = width != pWin->drawable.width || height != pWin->drawable.height;
    if (size_changed && pRcWin && pRcWin->pWin == pWin)
        RootcompValidateChildDamage(pRcWin);

    pScreen->ConfigNotify = pRcScreen->ConfigNotify;
    if (pScreen->ConfigNotify)
        ret = (*pScreen->ConfigNotify)(pWin, x, y, width, height, bw, pSib);
    else
        ret = Success;
    pRcScreen->ConfigNotify = pScreen->ConfigNotify;
    pScreen->ConfigNotify = rootcomp_config_notify;

    return ret;
}

void
rootcomp_restack_window(WindowPtr pWin, WindowPtr pOldNextSib)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompGetWindow(pWin);

    pScreen->RestackWindow = pRcScreen->RestackWindow;
    if (pScreen->RestackWindow)
        (*pScreen->RestackWindow)(pWin, pOldNextSib);
    pRcScreen->RestackWindow = pScreen->RestackWindow;
    pScreen->RestackWindow = rootcomp_restack_window;

    if (pRcWin && pRcScreen->procs.RestackWindow)
        pRcScreen->procs.RestackWindow(pRcWin, pOldNextSib);
}

void
rootcomp_reparent_window(WindowPtr pWin, WindowPtr pPriorParent)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    WindowPtr parent = pWin->parent;
    ClientPtr current_client;
    Bool *is_wm_window;

    if (pRcScreen->ReparentWindow) {
        pScreen->ReparentWindow = pRcScreen->ReparentWindow;
        (*pScreen->ReparentWindow)(pWin, pPriorParent);
        pRcScreen->ReparentWindow = pScreen->ReparentWindow;
        pScreen->ReparentWindow = rootcomp_reparent_window;
    }

    if (!pRcScreen->config.track_wm_windows)
        return;

    current_client = GetCurrentClient();
    if (!parent || !parent->parent ||
        !current_client ||
        pRcScreen->wm_client_id == 0 ||
        current_client->index != pRcScreen->wm_client_id)
        return;

    /* If the WM client reparents a window, mark the new parent as a WM window */
    is_wm_window = dixLookupPrivate(&parent->devPrivates,
                                    &rootcomp_wm_window_private_key);
    *is_wm_window = TRUE;
}

void
rootcomp_resize_window(WindowPtr pWin,
                       int x, int y,
                       unsigned int width, unsigned int height,
                       WindowPtr pSib)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompFromWindow(pWin);

    pScreen->ResizeWindow = pRcScreen->ResizeWindow;
    if (pScreen->ResizeWindow)
        (*pScreen->ResizeWindow)(pWin, x, y, width, height, pSib);
    pRcScreen->ResizeWindow = pScreen->ResizeWindow;
    pScreen->ResizeWindow = rootcomp_resize_window;

    if (pRcWin &&
        (pWin == pRcWin->pWin || RootcompIsToplevel(pWin)) &&
        pRcScreen->procs.ResizeWindow)
        pRcScreen->procs.ResizeWindow(pRcWin, x, y, width, height);
}

void
rootcomp_move_window(WindowPtr pWin,
                     int x, int y,
                     WindowPtr pNextSib,
                     VTKind kind)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompFromWindow(pWin);

    pScreen->MoveWindow = pRcScreen->MoveWindow;
    if (pScreen->MoveWindow)
        (*pScreen->MoveWindow)(pWin, x, y, pNextSib, kind);
    pRcScreen->MoveWindow = pScreen->MoveWindow;
    pScreen->MoveWindow = rootcomp_move_window;

    if (pRcWin &&
        (pWin == pRcWin->pWin || RootcompIsToplevel(pWin)) &&
        pRcScreen->procs.MoveWindow)
        pRcScreen->procs.MoveWindow(pRcWin, x, y);
}

void
rootcomp_set_shape(WindowPtr pWin, int kind)
{
    ScreenPtr pScreen = pWin->drawable.pScreen;
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin = RootcompGetWindow(pWin);

    pScreen->SetShape = pRcScreen->SetShape;
    if (pScreen->SetShape)
        (*pScreen->SetShape)(pWin, kind);
    pRcScreen->SetShape = pScreen->SetShape;
    pScreen->SetShape = rootcomp_set_shape;

    if (pRcWin && pRcScreen->procs.SetShape)
        pRcScreen->procs.SetShape(pRcWin, kind);
}

Bool
RootcompInitKeys(void)
{
    if (!dixRegisterPrivateKey(&rootcomp_window_private_key, PRIVATE_WINDOW, 0))
        return FALSE;

    if (!dixRegisterPrivateKey(&rootcomp_wm_window_private_key, PRIVATE_WINDOW,
                               sizeof(Bool)))
        return FALSE;

    return TRUE;
}
