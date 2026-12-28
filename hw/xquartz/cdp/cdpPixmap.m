/*
 * Copyright (c) 2026 XQuartz Contributors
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
 */

#import "sanitizedCocoa.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include "cdp.h"
#include "fb.h"
#include "pixmapstr.h"
#include "privates.h"
#include "scrnintstr.h"

#include <stdlib.h>

typedef struct {
    CreatePixmapProcPtr CreatePixmap;
    DestroyPixmapProcPtr DestroyPixmap;
    CreateScreenResourcesProcPtr CreateScreenResources;
    CloseScreenProcPtr CloseScreen;
} cdpPixmapScreenRec, *cdpPixmapScreenPtr;

static DevPrivateKeyRec cdpPixmapScreenKey;
static DevPrivateKeyRec cdpPixmapKey;

static inline cdpPixmapScreenPtr
cdpGetPixmapScreen(ScreenPtr pScreen)
{
    return dixLookupPrivate(&pScreen->devPrivates, &cdpPixmapScreenKey);
}

IOSurfaceRef
cdpPixmapGetIOSurface(PixmapPtr pPixmap)
{
    if (!pPixmap || !dixPrivateKeyRegistered(&cdpPixmapKey))
        return NULL;

    return (IOSurfaceRef)dixLookupPrivate(&pPixmap->devPrivates, &cdpPixmapKey);
}

static IOSurfaceRef
cdpAllocIOSurface(int width, int height, size_t *outBytesPerRow)
{
    size_t bytesPerRow = IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, (size_t)width * 4);
    size_t allocSize = IOSurfaceAlignProperty(kIOSurfaceAllocSize, bytesPerRow * (size_t)height);
    if (!bytesPerRow || !allocSize)
        return NULL;

    NSDictionary *props = @{
        (__bridge NSString *)kIOSurfaceWidth: @(width),
        (__bridge NSString *)kIOSurfaceHeight: @(height),
        (__bridge NSString *)kIOSurfaceBytesPerElement: @(4),
        (__bridge NSString *)kIOSurfaceBytesPerRow: @(bytesPerRow),
        (__bridge NSString *)kIOSurfaceAllocSize: @(allocSize),
        (__bridge NSString *)kIOSurfacePixelFormat: @((uint32_t)'BGRA'),
    };

    IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    if (!surface)
        return NULL;

    *outBytesPerRow = bytesPerRow;
    return surface;
}

static PixmapPtr
cdpCreatePixmap(ScreenPtr pScreen, int width, int height, int depth,
                unsigned usage_hint)
{
    cdpPixmapScreenPtr pCdp = cdpGetPixmapScreen(pScreen);
    CreatePixmapProcPtr origCreate = pCdp->CreatePixmap;

    if (usage_hint == CREATE_PIXMAP_USAGE_BACKING_PIXMAP &&
        width > 0 && height > 0 && width <= 32767 && height <= 32767 &&
        (depth == 24 || depth == 32)) {
        size_t bytesPerRow = 0;
        IOSurfaceRef surface = cdpAllocIOSurface(width, height, &bytesPerRow);
        if (surface) {
            if (IOSurfaceLock(surface, 0, NULL) == kIOReturnSuccess) {
                void *base = IOSurfaceGetBaseAddress(surface);
                if (base && bytesPerRow <= INT_MAX) {
                    /* Allocate zero-pixel header so fb does not double-allocate backing RAM. */
                    PixmapPtr pPixmap = fbCreatePixmap(pScreen, 0, 0, depth, usage_hint);
                    if (pPixmap) {
                        if (pScreen->ModifyPixmapHeader(pPixmap, width, height, depth, 32,
                                                        (int)bytesPerRow, base)) {
                            dixSetPrivate(&pPixmap->devPrivates, &cdpPixmapKey, (void *)surface);
                            return pPixmap;
                        }
                        pCdp->DestroyPixmap(pPixmap);
                    }
                }
                IOSurfaceUnlock(surface, 0, NULL);
            }
            CFRelease(surface);
        }
    }

    pScreen->CreatePixmap = origCreate;
    PixmapPtr pPixmap = origCreate ? origCreate(pScreen, width, height, depth, usage_hint) : NullPixmap;
    pScreen->CreatePixmap = cdpCreatePixmap;
    return pPixmap;
}

static Bool
cdpDestroyPixmap(PixmapPtr pPixmap)
{
    ScreenPtr pScreen = pPixmap->drawable.pScreen;
    cdpPixmapScreenPtr pCdp = cdpGetPixmapScreen(pScreen);
    DestroyPixmapProcPtr origDestroy = pCdp->DestroyPixmap;

    if (pPixmap->refcnt == 1) {
        IOSurfaceRef surface = (IOSurfaceRef)dixLookupPrivate(&pPixmap->devPrivates, &cdpPixmapKey);
        if (surface) {
            dixSetPrivate(&pPixmap->devPrivates, &cdpPixmapKey, NULL);
            IOSurfaceUnlock(surface, 0, NULL);
            CFRelease(surface);
        }
    }

    pScreen->DestroyPixmap = origDestroy;
    Bool ret = origDestroy ? origDestroy(pPixmap) : TRUE;
    pScreen->DestroyPixmap = cdpDestroyPixmap;
    return ret;
}

static Bool
cdpCreateScreenResources(ScreenPtr pScreen)
{
    cdpPixmapScreenPtr pCdp = cdpGetPixmapScreen(pScreen);
    CreateScreenResourcesProcPtr origCreate = pCdp->CreateScreenResources;

    pScreen->CreateScreenResources = origCreate;
    Bool ret = origCreate ? origCreate(pScreen) : TRUE;
    pScreen->CreateScreenResources = cdpCreateScreenResources;
    if (!ret)
        return FALSE;

    /* Rootless Composite requires a non-NULL screen pixmap when compSetParentPixmap runs. */
    if (!pScreen->devPrivate)
        pScreen->devPrivate = fbCreatePixmap(pScreen, 0, 0, pScreen->rootDepth, 0);

    return pScreen->devPrivate != NULL;
}

static Bool
cdpPixmapCloseScreen(ScreenPtr pScreen)
{
    cdpPixmapScreenPtr pCdp = cdpGetPixmapScreen(pScreen);
    CloseScreenProcPtr origClose = pCdp->CloseScreen;

    pScreen->CreatePixmap = pCdp->CreatePixmap;
    pScreen->DestroyPixmap = pCdp->DestroyPixmap;
    pScreen->CreateScreenResources = pCdp->CreateScreenResources;
    pScreen->CloseScreen = pCdp->CloseScreen;

    dixSetPrivate(&pScreen->devPrivates, &cdpPixmapScreenKey, NULL);
    free(pCdp);

    return origClose ? origClose(pScreen) : TRUE;
}

Bool
cdpPixmapScreenInit(ScreenPtr pScreen)
{
    cdpPixmapScreenPtr pCdp;

    if (!pScreen)
        return FALSE;

    if (!dixRegisterPrivateKey(&cdpPixmapScreenKey, PRIVATE_SCREEN, 0))
        return FALSE;
    if (!dixRegisterPrivateKey(&cdpPixmapKey, PRIVATE_PIXMAP, 0))
        return FALSE;

    pCdp = calloc(1, sizeof(*pCdp));
    if (!pCdp)
        return FALSE;

    pCdp->CreatePixmap = pScreen->CreatePixmap;
    pCdp->DestroyPixmap = pScreen->DestroyPixmap;
    pCdp->CreateScreenResources = pScreen->CreateScreenResources;
    pCdp->CloseScreen = pScreen->CloseScreen;

    dixSetPrivate(&pScreen->devPrivates, &cdpPixmapScreenKey, pCdp);

    pScreen->CreatePixmap = cdpCreatePixmap;
    pScreen->DestroyPixmap = cdpDestroyPixmap;
    pScreen->CreateScreenResources = cdpCreateScreenResources;
    pScreen->CloseScreen = cdpPixmapCloseScreen;
    return TRUE;
}
