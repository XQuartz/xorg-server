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

#include <stdlib.h>

#include "rootcomp.h"
#include "rootcomp_priv.h"

/**
 * @file rootcomp_screen.c
 * Per-screen setup, `BlockHandler` damage batching, and teardown for `miext/rootcomp`.
 *
 * Sitting directly beneath host-composited DDX backends (`hw/xwayland`, and
 * planned `hw/xquartz/cdp` / `hw/xwin`) and above DIX/`Composite`/`miext/damage`,
 * this file installs `ScreenRec` wrappers in `RootcompScreenInit()` and drains
 * `dirty_windows` once per main-loop iteration via `RootcompFlush()`.
 */

static DevPrivateKeyRec rootcomp_screen_private_key;

RootcompScreenPtr
RootcompGetScreen(ScreenPtr pScreen)
{
    return dixLookupPrivate(&pScreen->devPrivates, &rootcomp_screen_private_key);
}

int
RootcompGetWMClientID(ScreenPtr pScreen)
{
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);

    return pRcScreen ? pRcScreen->wm_client_id : 0;
}

void
RootcompSetIgnoreDamage(ScreenPtr pScreen, Bool ignore)
{
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);

    if (pRcScreen)
        pRcScreen->ignore_damage = ignore;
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

void
RootcompFlush(ScreenPtr pScreen)
{
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    RootcompWindowPtr pRcWin, next;
    struct xorg_list flushed_windows;

    if (!pRcScreen || xorg_list_is_empty(&pRcScreen->dirty_windows))
        return;

    xorg_list_init(&flushed_windows);

    xorg_list_for_each_entry_safe(pRcWin, next,
                                  &pRcScreen->dirty_windows, link_dirty) {
        if (pRcScreen->procs.CanFlushWindow &&
            !pRcScreen->procs.CanFlushWindow(pRcWin))
            continue;

        if (pRcScreen->procs.FlushDamage) {
            PixmapPtr pPixmap = (*pScreen->GetWindowPixmap)(pRcWin->pDamageWin);
            RegionPtr pRegion = NULL;

            /* Pass pRegion == NULL on a Present flip without reported damage. */
            if (!pRcWin->flipped_pending && pRcWin->pDamage)
                pRegion = DamageRegion(pRcWin->pDamage);

            pRcScreen->procs.FlushDamage(pRcWin, pPixmap, pRegion);
        }

        if (pRcWin->pDamage)
            DamageEmpty(pRcWin->pDamage);
        pRcWin->flipped_pending = FALSE;

        /* Move to a temporary batch list so PostFlush can commit/sync all
         * windows flushed in this cycle before dequeuing link_dirty.
         */
        xorg_list_del(&pRcWin->link_dirty);
        xorg_list_append(&pRcWin->link_dirty, &flushed_windows);
    }

    if (xorg_list_is_empty(&flushed_windows))
        return;

    if (pRcScreen->procs.PostFlush)
        pRcScreen->procs.PostFlush(pScreen, &flushed_windows);

    xorg_list_for_each_entry_safe(pRcWin, next, &flushed_windows, link_dirty)
        xorg_list_del(&pRcWin->link_dirty);
}

static void
rootcomp_block_handler(ScreenPtr pScreen, void *timeout)
{
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);

    /* Flush batched damage before chaining down (e.g. compositor/glamor I/O). */
    RootcompFlush(pScreen);

    pScreen->BlockHandler = pRcScreen->BlockHandler;
    if (pScreen->BlockHandler)
        (*pScreen->BlockHandler)(pScreen, timeout);
    pRcScreen->BlockHandler = pScreen->BlockHandler;
    pScreen->BlockHandler = rootcomp_block_handler;
}

static Bool
rootcomp_close_screen(ScreenPtr pScreen)
{
    RootcompScreenPtr pRcScreen = RootcompGetScreen(pScreen);
    CloseScreenProcPtr close_screen = pRcScreen->CloseScreen;

    /* Note: DDXs normally call RootcompScreenInit() before InitExtensions()
     * initializes Composite/Damage, making those extensions outer wrappers
     * whose CloseScreen hooks unwrap before rootcomp_close_screen() runs.
     * Only restore SourceValidate if our wrapper is still installed so we do
     * not reinstate a freed Composite SourceValidate hook.
     */
    if (pRcScreen->need_source_validate > 0 &&
        pScreen->SourceValidate == rootcomp_source_validate)
        pScreen->SourceValidate = pRcScreen->SourceValidate;

    pScreen->CloseScreen = pRcScreen->CloseScreen;
    pScreen->BlockHandler = pRcScreen->BlockHandler;
    pScreen->RealizeWindow = pRcScreen->RealizeWindow;
    pScreen->UnrealizeWindow = pRcScreen->UnrealizeWindow;
    pScreen->DestroyWindow = pRcScreen->DestroyWindow;
    pScreen->SetWindowPixmap = pRcScreen->SetWindowPixmap;
    pScreen->ChangeWindowAttributes = pRcScreen->ChangeWindowAttributes;
    pScreen->ClipNotify = pRcScreen->ClipNotify;
    pScreen->ConfigNotify = pRcScreen->ConfigNotify;
    pScreen->RestackWindow = pRcScreen->RestackWindow;
    pScreen->ReparentWindow = pRcScreen->ReparentWindow;
    pScreen->ResizeWindow = pRcScreen->ResizeWindow;
    pScreen->MoveWindow = pRcScreen->MoveWindow;
    pScreen->SetShape = pRcScreen->SetShape;

    dixSetPrivate(&pScreen->devPrivates, &rootcomp_screen_private_key, NULL);
    free(pRcScreen);

    return close_screen ? (*close_screen)(pScreen) : TRUE;
}

Bool
RootcompScreenInit(ScreenPtr pScreen,
                   const RootcompConfigRec *config,
                   const RootcompProcsRec *procs)
{
    RootcompScreenPtr pRcScreen;

    if (!pScreen || !config || !procs)
        return FALSE;

    if (!dixRegisterPrivateKey(&rootcomp_screen_private_key, PRIVATE_SCREEN, 0))
        return FALSE;

    if (!RootcompInitKeys())
        return FALSE;

    pRcScreen = calloc(1, sizeof *pRcScreen);
    if (!pRcScreen)
        return FALSE;

    pRcScreen->pScreen = pScreen;
    pRcScreen->config = *config;
    pRcScreen->procs = *procs;
    xorg_list_init(&pRcScreen->dirty_windows);
    xorg_list_init(&pRcScreen->windows);

    dixSetPrivate(&pScreen->devPrivates, &rootcomp_screen_private_key, pRcScreen);

    pRcScreen->CloseScreen = pScreen->CloseScreen;
    pScreen->CloseScreen = rootcomp_close_screen;

    pRcScreen->BlockHandler = pScreen->BlockHandler;
    pScreen->BlockHandler = rootcomp_block_handler;

    pRcScreen->RealizeWindow = pScreen->RealizeWindow;
    pScreen->RealizeWindow = rootcomp_realize_window;

    pRcScreen->UnrealizeWindow = pScreen->UnrealizeWindow;
    pScreen->UnrealizeWindow = rootcomp_unrealize_window;

    pRcScreen->DestroyWindow = pScreen->DestroyWindow;
    pScreen->DestroyWindow = rootcomp_destroy_window;

    pRcScreen->SetWindowPixmap = pScreen->SetWindowPixmap;
    pScreen->SetWindowPixmap = rootcomp_set_window_pixmap;

    pRcScreen->ChangeWindowAttributes = pScreen->ChangeWindowAttributes;
    pScreen->ChangeWindowAttributes = rootcomp_change_window_attributes;

    pRcScreen->ClipNotify = pScreen->ClipNotify;
    pScreen->ClipNotify = rootcomp_clip_notify;

    pRcScreen->ConfigNotify = pScreen->ConfigNotify;
    pScreen->ConfigNotify = rootcomp_config_notify;

    pRcScreen->RestackWindow = pScreen->RestackWindow;
    pScreen->RestackWindow = rootcomp_restack_window;

    pRcScreen->ReparentWindow = pScreen->ReparentWindow;
    pScreen->ReparentWindow = rootcomp_reparent_window;

    pRcScreen->ResizeWindow = pScreen->ResizeWindow;
    pScreen->ResizeWindow = rootcomp_resize_window;

    pRcScreen->MoveWindow = pScreen->MoveWindow;
    pScreen->MoveWindow = rootcomp_move_window;

    pRcScreen->SetShape = pScreen->SetShape;
    pScreen->SetShape = rootcomp_set_shape;

    return TRUE;
}
