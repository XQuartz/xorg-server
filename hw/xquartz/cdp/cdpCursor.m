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
#include "cursorstr.h"
#include "darwinEvents.h"
#include "mipointrst.h"
#include "privates.h"
#include "scrnintstr.h"
#include "servermd.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    DisplayCursorProcPtr DisplayCursor;
    CloseScreenProcPtr CloseScreen;
} cdpCursorScreenRec, *cdpCursorScreenPtr;

static DevPrivateKeyRec cdpCursorScreenKey;

static inline cdpCursorScreenPtr
cdpGetCursorScreen(ScreenPtr pScreen)
{
    return dixLookupPrivate(&pScreen->devPrivates, &cdpCursorScreenKey);
}

static Bool
cdpCursorOffScreen(ScreenPtr *ppScreen, int *x, int *y)
{
    (void)ppScreen;
    (void)x;
    (void)y;
    return FALSE;
}

static void
cdpCrossScreen(ScreenPtr pScreen, Bool entering)
{
    (void)pScreen;
    (void)entering;
}

static miPointerScreenFuncRec cdpPointerCursorFuncs = {
    cdpCursorOffScreen,
    cdpCrossScreen,
    miPointerWarpCursor,
};

static NSImage *
cdpCursorImageFromCursor(CursorPtr pCursor)
{
    if (!pCursor || !pCursor->bits)
        return nil;

    CursorBitsPtr bits = pCursor->bits;
    int width = (int)bits->width;
    int height = (int)bits->height;
    if (width <= 0 || height <= 0)
        return nil;

    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:width
                      pixelsHigh:height
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSDeviceRGBColorSpace
                    bitmapFormat:NSBitmapFormatAlphaFirst
                     bytesPerRow:width * 4
                    bitsPerPixel:32];
    if (!rep)
        return nil;

    uint8_t *dst = rep.bitmapData;
    if (!dst)
        return nil;

    if (bits->argb) {
        const uint32_t *src = (const uint32_t *)bits->argb;
        for (int i = 0; i < width * height; i++) {
            uint32_t p = src[i];
            /* ARGB byte order for NSBitmapFormatAlphaFirst */
            dst[i * 4 + 0] = (uint8_t)((p >> 24) & 0xFF);
            dst[i * 4 + 1] = (uint8_t)((p >> 16) & 0xFF);
            dst[i * 4 + 2] = (uint8_t)((p >> 8) & 0xFF);
            dst[i * 4 + 3] = (uint8_t)(p & 0xFF);
        }
    } else if (!bits->emptyMask && bits->source && bits->mask) {
        uint8_t fg[4] = { 0xFF, (uint8_t)(pCursor->foreRed >> 8),
                          (uint8_t)(pCursor->foreGreen >> 8),
                          (uint8_t)(pCursor->foreBlue >> 8) };
        uint8_t bg[4] = { 0xFF, (uint8_t)(pCursor->backRed >> 8),
                          (uint8_t)(pCursor->backGreen >> 8),
                          (uint8_t)(pCursor->backBlue >> 8) };
        int stride = BitmapBytePad(width);
        for (int y = 0; y < height; y++) {
            const uint8_t *srow = bits->source + y * stride;
            const uint8_t *mrow = bits->mask + y * stride;
            uint8_t *drow = dst + y * width * 4;
            for (int x = 0; x < width; x++) {
                int byteIdx = x >> 3;
#if BITMAP_BIT_ORDER == MSBFirst
                uint8_t bit = (uint8_t)(0x80u >> (x & 7));
#else
                uint8_t bit = (uint8_t)(1u << (x & 7));
#endif
                if (mrow[byteIdx] & bit) {
                    const uint8_t *c = (srow[byteIdx] & bit) ? fg : bg;
                    memcpy(drow + x * 4, c, 4);
                } else {
                    memset(drow + x * 4, 0, 4);
                }
            }
        }
    } else {
        memset(dst, 0, (size_t)width * (size_t)height * 4);
    }

    CGFloat s = cdpGetBackingScale();
    NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize((CGFloat)width / s,
                                                              (CGFloat)height / s)];
    [image addRepresentation:rep];
    return image;
}

static Bool
cdpDisplayCursor(DeviceIntPtr pDev, ScreenPtr pScreen, CursorPtr pCursor)
{
    (void)pDev;
    (void)pScreen;

    CGFloat s = cdpGetBackingScale();
    NSImage *image = cdpCursorImageFromCursor(pCursor);
    NSPoint hotSpot = NSZeroPoint;
    if (pCursor && pCursor->bits)
        hotSpot = NSMakePoint((CGFloat)pCursor->bits->xhot / s,
                              (CGFloat)pCursor->bits->yhot / s);

    XQuartzPerformOnMainThread(^{
        if (image) {
            NSCursor *cursor = [[NSCursor alloc] initWithImage:image hotSpot:hotSpot];
            [cursor set];
        } else {
            [[NSCursor arrowCursor] set];
        }
    });

    return TRUE;
}

static Bool
cdpCursorCloseScreen(ScreenPtr pScreen)
{
    cdpCursorScreenPtr pCdp = cdpGetCursorScreen(pScreen);
    CloseScreenProcPtr origClose = pCdp->CloseScreen;

    pScreen->DisplayCursor = pCdp->DisplayCursor;
    pScreen->CloseScreen = pCdp->CloseScreen;

    dixSetPrivate(&pScreen->devPrivates, &cdpCursorScreenKey, NULL);
    free(pCdp);

    return origClose ? origClose(pScreen) : TRUE;
}

Bool
cdpCursorInit(ScreenPtr pScreen)
{
    cdpCursorScreenPtr pCdp;

    if (!pScreen)
        return FALSE;

    if (!miDCInitialize(pScreen, &cdpPointerCursorFuncs))
        return FALSE;

    if (!dixRegisterPrivateKey(&cdpCursorScreenKey, PRIVATE_SCREEN, 0))
        return FALSE;

    pCdp = calloc(1, sizeof(*pCdp));
    if (!pCdp)
        return FALSE;

    /* Saved for CloseScreen restore only; do not chain so miDC skips software cursor drawing. */
    pCdp->DisplayCursor = pScreen->DisplayCursor;
    pCdp->CloseScreen = pScreen->CloseScreen;
    dixSetPrivate(&pScreen->devPrivates, &cdpCursorScreenKey, pCdp);

    pScreen->DisplayCursor = cdpDisplayCursor;
    pScreen->CloseScreen = cdpCursorCloseScreen;
    return TRUE;
}
