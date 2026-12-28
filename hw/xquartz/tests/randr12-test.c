/* SPDX-License-Identifier: MIT
 *
 * Standalone unit tests for read-only RandR 1.2/1.5 reconciliation logic.
 */

#undef NDEBUG

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "darwin.h"
#include "globals.h"
#include "quartz.h"
#include "quartzRandR.h"
#include <randrstr.h>

/* Minimal fakes so quartzRandR12.c compiles & runs without real monitors. */
static rrScrPrivRec gFakeScrPriv;
static int gTellChangedCalls = 0;
static int gSizeRangeCalls = 0;
static int gNextOutputId = 1;
static int gNextCrtcId = 1;

static RROutputRec gOutputs[8];
static RRCrtcRec gCrtcs[8];
static RRModeRec gModes[8];
static int gNextModeId = 0;

static QuartzDisplayInfo gTestDisplays[4];
static int gTestDisplayCount = 0;

unsigned long serverGeneration = 1;

static void
fake_constrain_cursor_harder(DeviceIntPtr pDev, ScreenPtr pScreen, int mode, int *x, int *y)
{
    (void)pDev; (void)pScreen; (void)mode; (void)x; (void)y;
}

Bool
RRScreenInit(ScreenPtr pScreen)
{
    (void)pScreen;
    memset(&gFakeScrPriv, 0, sizeof(gFakeScrPriv));
    pScreen->ConstrainCursorHarder = fake_constrain_cursor_harder;
    return TRUE;
}

DevPrivateKeyRec rrPrivKeyRec;

static rrScrPrivPtr
fake_rr_get_scr_priv(ScreenPtr pScreen)
{
    (void)pScreen;
    return &gFakeScrPriv;
}

#undef rrGetScrPriv
#define rrGetScrPriv fake_rr_get_scr_priv

RROutputPtr
RROutputCreate(ScreenPtr pScreen, const char *name, int nameLength, void *devPrivate)
{
    (void)pScreen; (void)name; (void)nameLength; (void)devPrivate;
    assert(gNextOutputId <= 8);
    RROutputPtr o = &gOutputs[gNextOutputId - 1];
    memset(o, 0, sizeof(*o));
    o->id = (XID)(100 + gNextOutputId);
    gNextOutputId++;
    return o;
}

void RROutputDestroy(RROutputPtr output) { (void)output; }

RRCrtcPtr
RRCrtcCreate(ScreenPtr pScreen, void *devPrivate)
{
    (void)pScreen; (void)devPrivate;
    assert(gNextCrtcId <= 8);
    RRCrtcPtr c = &gCrtcs[gNextCrtcId - 1];
    memset(c, 0, sizeof(*c));
    c->id = (XID)(200 + gNextCrtcId);
    gNextCrtcId++;
    return c;
}

void RRCrtcDestroy(RRCrtcPtr crtc) { (void)crtc; }

Bool RROutputSetCrtcs(RROutputPtr output, RRCrtcPtr *crtcs, int numCrtcs)
    { (void)output; (void)crtcs; (void)numCrtcs; return TRUE; }
Bool RROutputSetConnection(RROutputPtr output, CARD8 connection)
    { output->connection = connection; return TRUE; }
Bool RROutputSetPhysicalSize(RROutputPtr output, int mmWidth, int mmHeight)
    { output->mmWidth = (CARD32)mmWidth; output->mmHeight = (CARD32)mmHeight; return TRUE; }
Bool RROutputSetModes(RROutputPtr output, RRModePtr *modes, int numModes, int numPreferred)
    { (void)modes; (void)numPreferred; output->numModes = numModes; return TRUE; }

RRModePtr
RRModeGet(xRRModeInfo *modeInfo, const char *name)
{
    (void)name;
    RRModePtr m = &gModes[gNextModeId++ % 8];
    m->mode = *modeInfo;
    return m;
}

Bool
RRCrtcNotify(RRCrtcPtr crtc, RRModePtr mode, int x, int y, Rotation rotation,
             RRTransformPtr transform, int numOutputs, RROutputPtr *outputs)
{
    (void)rotation; (void)transform; (void)outputs;
    crtc->mode = mode;
    crtc->x = x;
    crtc->y = y;
    crtc->numOutputs = numOutputs;
    return TRUE;
}

void
RRScreenSetSizeRange(ScreenPtr pScreen, CARD16 minWidth, CARD16 minHeight,
                     CARD16 maxWidth, CARD16 maxHeight)
{
    (void)pScreen; (void)minWidth; (void)minHeight; (void)maxWidth; (void)maxHeight;
    gSizeRangeCalls++;
}

void
RRTellChanged(ScreenPtr pScreen)
{
    (void)pScreen;
    gTellChangedCalls++;
}

QuartzDisplayInfo *
QuartzEnumerateDisplays(ScreenPtr pScreen, int *outCount,
                        int *outX, int *outY, int *outWidth, int *outHeight)
{
    (void)pScreen;
    QuartzDisplayInfo *copy = calloc((size_t)(gTestDisplayCount > 0 ? gTestDisplayCount : 1),
                                     sizeof(*copy));
    assert(copy != NULL);
    for (int i = 0; i < gTestDisplayCount; i++)
        copy[i] = gTestDisplays[i];
    *outCount = gTestDisplayCount;
    *outX = 0; *outY = 0; *outWidth = 2560; *outHeight = 1440;
    return copy;
}

void *
xreallocarray(void *optr, size_t nmemb, size_t size)
{
    return realloc(optr, nmemb * size);
}

#include "../quartzRandR12.c"

int
main(void)
{
    ScreenRec screen = { 0 };
    serverGeneration = 1;
    gTestDisplayCount = 2;
    gTestDisplays[0] = (QuartzDisplayInfo){ .displayID = 10, .bounds = CGRectMake(0, 0, 1440, 900) };
    gTestDisplays[1] = (QuartzDisplayInfo){ .displayID = 20, .bounds = CGRectMake(1440, 0, 1920, 1080) };

    assert(QuartzRandR12Init(&screen) == TRUE);
    assert(gFakeScrPriv.rrSetConfig == NULL);
    assert(gFakeScrPriv.rrCrtcSet == NULL);
    assert(gFakeScrPriv.rrScreenSetSize == NULL);
    assert(screen.ConstrainCursorHarder == NULL);
    assert(gNumEntries == 2);
    assert(gTellChangedCalls == 1);
    assert(gSizeRangeCalls == 1);

    XID out10 = gEntries[0].output->id;
    XID crtc10 = gEntries[0].crtc->id;
    assert(gEntries[0].crtc->x == 0 && gEntries[1].crtc->x == 1440);
    assert(gEntries[0].output->connection == RR_Connected);

    /* Disconnect display 10: XID preserved, marked disconnected, CRTC cleared. */
    gTestDisplayCount = 1;
    gTestDisplays[0] = (QuartzDisplayInfo){ .displayID = 20, .bounds = CGRectMake(0, 0, 1920, 1080) };
    assert(QuartzRandR12Update(&screen) == TRUE);
    assert(gTellChangedCalls == 2);
    assert(gEntries[0].output->id == out10);
    assert(gEntries[0].output->connection == RR_Disconnected);
    assert(gEntries[0].crtc->mode == NULL);
    assert(gEntries[1].crtc->x == 0);

    /* Reconnect display 10: exact same Output & CRTC XIDs reused. */
    gTestDisplayCount = 2;
    gTestDisplays[0] = (QuartzDisplayInfo){ .displayID = 10, .bounds = CGRectMake(0, 0, 1440, 900) };
    gTestDisplays[1] = (QuartzDisplayInfo){ .displayID = 20, .bounds = CGRectMake(1440, 0, 1920, 1080) };
    assert(QuartzRandR12Update(&screen) == TRUE);
    assert(gTellChangedCalls == 3);
    assert(gNumEntries == 2);
    assert(gEntries[0].output->id == out10);
    assert(gEntries[0].crtc->id == crtc10);
    assert(gEntries[0].output->connection == RR_Connected);
    assert(gEntries[0].crtc->mode != NULL);

    return 0;
}
