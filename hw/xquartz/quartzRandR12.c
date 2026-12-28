/*
 * Read-only RandR 1.2/1.5 support backed by CoreGraphics display enumeration.
 *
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

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include "quartzRandR.h"
#include "darwin.h"
#include "quartz.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/extensions/randr.h>
#include <randrstr.h>

#define QUARTZ_RR12_DEFAULT_REFRESH 60.0

typedef struct {
    CGDirectDisplayID displayID;
    RROutputPtr output;
    RRCrtcPtr crtc;
    Bool seen;
} QuartzRandR12Entry;

static QuartzRandR12Entry *gEntries = NULL;
static int gNumEntries = 0;
static unsigned long gEntriesGeneration = 0;

static void
quartzRandR12ResetEntriesIfNeeded(void)
{
    if (gEntriesGeneration == serverGeneration)
        return;

    free(gEntries);
    gEntries = NULL;
    gNumEntries = 0;
    gEntriesGeneration = serverGeneration;
}

static QuartzRandR12Entry *
quartzRandR12FindOrCreateEntry(ScreenPtr pScreen, CGDirectDisplayID displayID)
{
    for (int i = 0; i < gNumEntries; i++) {
        if (gEntries[i].displayID == displayID)
            return &gEntries[i];
    }

    char name[32];
    if (displayID == kCGNullDirectDisplay)
        snprintf(name, sizeof(name), "default");
    else
        snprintf(name, sizeof(name), "Display-%u", (unsigned int)displayID);

    RROutputPtr output = RROutputCreate(pScreen, name, (int)strlen(name), NULL);
    RRCrtcPtr crtc = RRCrtcCreate(pScreen, NULL);
    if (!output || !crtc) {
        if (output)
            RROutputDestroy(output);
        if (crtc)
            RRCrtcDestroy(crtc);
        return NULL;
    }

    QuartzRandR12Entry *grown = reallocarray(gEntries, (size_t)gNumEntries + 1,
                                             sizeof(*gEntries));
    if (!grown) {
        RROutputDestroy(output);
        RRCrtcDestroy(crtc);
        return NULL;
    }

    gEntries = grown;
    QuartzRandR12Entry *entry = &gEntries[gNumEntries++];
    entry->displayID = displayID;
    entry->output = output;
    entry->crtc = crtc;
    entry->seen = TRUE;
    return entry;
}

static double
quartzRandR12DisplayRefresh(CGDirectDisplayID displayID)
{
    if (displayID == kCGNullDirectDisplay)
        return QUARTZ_RR12_DEFAULT_REFRESH;

    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(displayID);
    if (!mode)
        return QUARTZ_RR12_DEFAULT_REFRESH;

    double refresh = CGDisplayModeGetRefreshRate(mode);
    CFRelease(mode);
    return refresh > 0.0 ? refresh : QUARTZ_RR12_DEFAULT_REFRESH;
}

static Bool
quartzRandR12GetInfo(ScreenPtr pScreen, Rotation *rotations)
{
    (void)pScreen;
    *rotations = RR_Rotate_0;
    return TRUE;
}

Bool
QuartzRandR12Update(ScreenPtr pScreen)
{
    if (!pScreen)
        return FALSE;

    quartzRandR12ResetEntriesIfNeeded();

    int count = 0;
    int ux = 0, uy = 0, uw = 0, uh = 0;
    QuartzDisplayInfo *displays = QuartzEnumerateDisplays(pScreen, &count,
                                                          &ux, &uy, &uw, &uh);
    if (!displays)
        return FALSE;

    for (int i = 0; i < gNumEntries; i++)
        gEntries[i].seen = FALSE;

    CGDirectDisplayID mainID = CGMainDisplayID();
    RROutputPtr primaryOutput = NULL;
    double primaryMmW = 0.0, primaryMmH = 0.0;
    double primaryW = 0.0, primaryH = 0.0;

    for (int i = 0; i < count; i++) {
        QuartzDisplayInfo *info = &displays[i];
        QuartzRandR12Entry *entry = quartzRandR12FindOrCreateEntry(pScreen, info->displayID);
        if (!entry)
            continue;
        entry->seen = TRUE;

        RROutputSetCrtcs(entry->output, &entry->crtc, 1);
        RROutputSetConnection(entry->output, RR_Connected);

        if (info->displayID != kCGNullDirectDisplay) {
            CGSize mm = CGDisplayScreenSize(info->displayID);
            RROutputSetPhysicalSize(entry->output,
                                    (int)llround(mm.width),
                                    (int)llround(mm.height));
            if (primaryMmW <= 0.0 || info->displayID == mainID) {
                primaryMmW = mm.width;
                primaryMmH = mm.height;
                primaryW = info->bounds.size.width;
                primaryH = info->bounds.size.height;
            }
        }

        int width = (int)llround(info->bounds.size.width);
        int height = (int)llround(info->bounds.size.height);
        if (width < 1)
            width = 1;
        if (height < 1)
            height = 1;

        double refresh = quartzRandR12DisplayRefresh(info->displayID);
        char modeName[32];
        snprintf(modeName, sizeof(modeName), "%dx%d", width, height);

        xRRModeInfo modeInfo = { 0 };
        modeInfo.width = (CARD16)(width > UINT16_MAX ? UINT16_MAX : width);
        modeInfo.height = (CARD16)(height > UINT16_MAX ? UINT16_MAX : height);
        modeInfo.hTotal = modeInfo.width;
        modeInfo.vTotal = modeInfo.height;
        modeInfo.dotClock = (CARD32)((double)modeInfo.width * (double)modeInfo.height * refresh);
        modeInfo.nameLength = (CARD16)strlen(modeName);

        RRModePtr mode = RRModeGet(&modeInfo, modeName);
        if (mode)
            RROutputSetModes(entry->output, &mode, 1, 1);

        RRCrtcNotify(entry->crtc, mode,
                     (int)llround(info->bounds.origin.x),
                     (int)llround(info->bounds.origin.y),
                     RR_Rotate_0, NULL, 1, &entry->output);

        if (!primaryOutput || info->displayID == mainID)
            primaryOutput = entry->output;
    }

    for (int i = 0; i < gNumEntries; i++) {
        if (!gEntries[i].seen) {
            RRCrtcNotify(gEntries[i].crtc, NULL, 0, 0, RR_Rotate_0, NULL, 0, NULL);
            RROutputSetConnection(gEntries[i].output, RR_Disconnected);
            RROutputSetModes(gEntries[i].output, NULL, 0, 0);
        }
    }

    free(displays);

    if (primaryMmW > 0.0 && primaryMmH > 0.0 && primaryW > 0.0 && primaryH > 0.0) {
        double screenMmW = primaryMmW * ((double)uw / primaryW);
        double screenMmH = primaryMmH * ((double)uh / primaryH);
        pScreen->mmWidth = (int)(screenMmW >= 1.0 ? llround(screenMmW) : 1);
        pScreen->mmHeight = (int)(screenMmH >= 1.0 ? llround(screenMmH) : 1);
    }

    rrScrPrivPtr pScrPriv = rrGetScrPriv(pScreen);
    if (pScrPriv)
        pScrPriv->primaryOutput = primaryOutput;

    RRScreenSetSizeRange(pScreen, 1, 1, 32767, 32767);
    /* Always emit change events even when the bounding box is unchanged. */
    RRTellChanged(pScreen);
    return TRUE;
}

Bool
QuartzRandR12Init(ScreenPtr pScreen)
{
    if (!RRScreenInit(pScreen))
        return FALSE;

    rrScrPrivPtr pScrPriv = rrGetScrPriv(pScreen);
    if (!pScrPriv)
        return FALSE;

    /* Read-only RandR 1.2/1.5: Quartz owns display topology and modes. */
    pScrPriv->rrGetInfo = quartzRandR12GetInfo;
    pScrPriv->rrSetConfig = NULL;
    pScrPriv->rrCrtcSet = NULL;
    pScrPriv->rrScreenSetSize = NULL;

    /* WindowServer constrains pointer across displays; avoid trapping at menu-bar gaps. */
    pScreen->ConstrainCursorHarder = NULL;

    return QuartzRandR12Update(pScreen);
}
