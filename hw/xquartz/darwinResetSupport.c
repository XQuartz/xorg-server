/*
 * Command-line argument validation and server-reset staging support for XQuartz
 *
 * Copyright (c) 2007-2012 Apple Inc.
 * Copyright (c) 2001-2004 Torrey T. Lyons. All Rights Reserved.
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

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <X11/X.h>
#include <X11/Xproto.h>
#include "os.h"
#include "globals.h"
#include "dix.h"
#include "dixstruct.h"
#include "inputstr.h"
#include "xkbsrv.h"
#include "opaque.h"

#include "extinit.h"
#include "extension.h"
#include "miinitext.h"
#include "picture.h"
#include "present.h"
#include "dixfont.h"
#include <X11/fonts/libxfont2.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syslimits.h>
#include <unistd.h>

#include "darwin.h"
#include "darwinEvents.h"
#include "quartz.h"
#include "quartzKeyboard.h"
#include "X11Application.h"

static Bool
DarwinParseModifierListStrict(const char *constmodifiers, int separatelr,
                              int *maskOut, char *badToken, size_t badTokenSize)
{
    int result = 0;

    if (badToken && badTokenSize > 0)
        badToken[0] = '\0';

    if (!constmodifiers)
        return FALSE;

    if (!strcasecmp(constmodifiers, "none") || !strcmp(constmodifiers, "")) {
        *maskOut = 0;
        return TRUE;
    }

    char *modifiers = strdup(constmodifiers);
    if (!modifiers)
        return FALSE;

    char *p = modifiers;
    Bool sawAny = FALSE;
    Bool ok = TRUE;
    while (p) {
        char *modifier = strsep(&p, " ,+&|/");
        if (!modifier || *modifier == '\0')
            continue;
        sawAny = TRUE;
        int nxkey = DarwinModifierStringToNXMask(modifier, separatelr);
        if (nxkey) {
            result |= nxkey;
        } else {
            ErrorF("fakebuttons: Unknown modifier \"%s\"\n", modifier);
            if (badToken && badTokenSize > 0)
                strlcpy(badToken, modifier, badTokenSize);
            ok = FALSE;
            break;
        }
    }
    free(modifiers);

    if (!sawAny)
        ok = FALSE;

    if (ok)
        *maskOut = result;
    return ok;
}

static Bool
DarwinVerifyDisplayName(const char *d)
{
    int i;
    Bool period_found = FALSE;
    int after_period = 0;

    if (!d || *d == '\0' || *d == '-' || *d == '.' || strchr(d, '/') != NULL)
        return FALSE;

    for (i = 0; d[i] != '\0'; i++) {
        if (!isdigit((unsigned char)d[i])) {
            if (d[i] != '.' || period_found)
                return FALSE;
            period_found = TRUE;
        }
        else if (period_found) {
            after_period++;
        }

        if (after_period > 2)
            return FALSE;
    }

    if (period_found && after_period == 0)
        return FALSE;

    if (atol(d) > INT_MAX)
        return FALSE;

    return TRUE;
}

static Bool
DarwinParseLong(const char *s, long *out)
{
    char *end = NULL;
    long val;

    if (!s || *s == '\0')
        return FALSE;

    errno = 0;
    val = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0')
        return FALSE;

    *out = val;
    return TRUE;
}

static Bool
DarwinIsValidMaxClients(long val)
{
    return (val == 64 || val == 128 || val == 256 ||
            val == 512 || val == 1024 || val == 2048);
}

static Bool
DarwinIsDisallowedExtensionEnable(const char *name)
{
    return (!strcasecmp(name, "XINERAMA") || !strcasecmp(name, "COMPOSITE"));
}

static Bool
DarwinIsKnownDIXOption(const char *arg)
{
    if (!strcmp(arg, "-a") || !strcmp(arg, "-ac") ||
        !strcmp(arg, "-audit") || !strcmp(arg, "-auth") ||
        !strcmp(arg, "-byteswappedclients") || !strcmp(arg, "+byteswappedclients") ||
        !strcmp(arg, "-br") || !strcmp(arg, "+bs") || !strcmp(arg, "-bs") ||
        !strcmp(arg, "c") || !strcmp(arg, "-c") || !strcmp(arg, "-cc") ||
        !strcmp(arg, "-core") || !strcmp(arg, "-nocursor") ||
        !strcmp(arg, "-dpi") ||
#ifdef DPMSExtension
        !strcmp(arg, "dpms") || !strcmp(arg, "-dpms") ||
#endif
        !strcmp(arg, "-deferglyphs") || !strcmp(arg, "-f") ||
        !strcmp(arg, "-fp") || !strcmp(arg, "-help") ||
        !strcmp(arg, "+fontserverconnections") || !strcmp(arg, "-fontserverconnections") ||
        !strcmp(arg, "+iglx") || !strcmp(arg, "-iglx") ||
        !strncmp(arg, "-xkbdir", 7) ||
        !strncmp(arg, "-accessx", 8) || !strncmp(arg, "+accessx", 8) ||
        !strcmp(arg, "-ardelay") || !strcmp(arg, "-ar1") ||
        !strcmp(arg, "-arinterval") || !strcmp(arg, "-ar2") ||
#ifdef RLIMIT_DATA
        !strcmp(arg, "-ld") ||
#endif
#ifdef RLIMIT_NOFILE
        !strcmp(arg, "-lf") ||
#endif
#ifdef RLIMIT_STACK
        !strcmp(arg, "-ls") ||
#endif
#ifdef LOCK_SERVER
        !strcmp(arg, "-nolock") ||
#endif
        !strcmp(arg, "-nolisten") || !strcmp(arg, "-listen") ||
        !strcmp(arg, "-noreset") || !strcmp(arg, "-reset") ||
        !strcmp(arg, "-p") || !strcmp(arg, "-pogo") ||
        !strcmp(arg, "-pn") || !strcmp(arg, "-nopn") ||
        !strcmp(arg, "r") || !strcmp(arg, "-r") ||
        !strcmp(arg, "-retro") || !strcmp(arg, "-s") ||
        !strcmp(arg, "-seat") || !strcmp(arg, "-t") ||
        !strcmp(arg, "-terminate") || !strcmp(arg, "-tst") ||
        !strcmp(arg, "v") || !strcmp(arg, "-v") ||
        !strcmp(arg, "-verbose") || !strcmp(arg, "-wr") ||
        !strcmp(arg, "-background") || !strcmp(arg, "-maxbigreqsize") ||
        !strcmp(arg, "-I") || !strncmp(arg, "tty", 3) ||
#ifdef XDMCP
        !strcmp(arg, "-query") || !strcmp(arg, "-broadcast") ||
        !strcmp(arg, "-multicast") || !strcmp(arg, "-indirect") ||
        !strcmp(arg, "-port") || !strcmp(arg, "-from") ||
        !strcmp(arg, "-once") || !strcmp(arg, "-class") ||
        !strcmp(arg, "-cookie") || !strcmp(arg, "-displayID") ||
#endif
        !strcmp(arg, "-dumbSched") || !strcmp(arg, "-schedInterval") ||
        !strcmp(arg, "-schedMax") || !strcmp(arg, "-render") ||
        !strcmp(arg, "+extension") || !strcmp(arg, "-extension")) {
        return TRUE;
    }

    return FALSE;
}

/*
 * ddxProcessArgument
 *  Process device-dependent command line args. Returns 0 if argument is
 *  not device dependent, otherwise Count of number of elements of argv
 *  that are part of a device dependent commandline option.
 */
int
ddxProcessArgument(int argc, char *argv[], int i)
{
    char msg[512];

    // This command line arg is passed when launched from the Aqua GUI.
    if (!strncmp(argv[i], "-psn_", 5)) {
        return 1;
    }

    if (!strcmp(argv[i], "-fakebuttons")) {
        DarwinSetFakeButtons(TRUE);
        ErrorF("Faking a three button mouse\n");
        return 1;
    }

    if (!strcmp(argv[i], "-nofakebuttons")) {
        DarwinSetFakeButtons(FALSE);
        ErrorF("Not faking a three button mouse\n");
        return 1;
    }

    if (!strcmp(argv[i], "-fakemouse2")) {
        int mask = 0;
        char badToken[128];

        if (i + 1 >= argc) {
            ErrorF("-fakemouse2 must be followed by a modifier list\n");
            X11ApplicationShowWarningAlert("Invalid Command Line Option",
                                           "-fakemouse2 requires a modifier list (keeping current setting).");
            return 1;
        }
        if (DarwinParseModifierListStrict(argv[i + 1], 1, &mask, badToken, sizeof(badToken))) {
            DarwinSetFakeMouse2Mask(mask);
            ErrorF("Modifier mask to fake mouse button 2 = 0x%x\n", darwinFakeMouse2Mask);
        } else {
            snprintf(msg, sizeof(msg),
                     "Unknown modifier \"%s\" for -fakemouse2 (keeping current setting).",
                     badToken[0] ? badToken : argv[i + 1]);
            ErrorF("%s\n", msg);
            X11ApplicationShowWarningAlert("Invalid Command Line Option", msg);
        }
        return 2;
    }

    if (!strcmp(argv[i], "-fakemouse3")) {
        int mask = 0;
        char badToken[128];

        if (i + 1 >= argc) {
            ErrorF("-fakemouse3 must be followed by a modifier list\n");
            X11ApplicationShowWarningAlert("Invalid Command Line Option",
                                           "-fakemouse3 requires a modifier list (keeping current setting).");
            return 1;
        }
        if (DarwinParseModifierListStrict(argv[i + 1], 1, &mask, badToken, sizeof(badToken))) {
            DarwinSetFakeMouse3Mask(mask);
            ErrorF("Modifier mask to fake mouse button 3 = 0x%x\n", darwinFakeMouse3Mask);
        } else {
            snprintf(msg, sizeof(msg),
                     "Unknown modifier \"%s\" for -fakemouse3 (keeping current setting).",
                     badToken[0] ? badToken : argv[i + 1]);
            ErrorF("%s\n", msg);
            X11ApplicationShowWarningAlert("Invalid Command Line Option", msg);
        }
        return 2;
    }

    if (!strcmp(argv[i], "+synckeymap")) {
        DarwinSetSyncKeymap(TRUE);
        return 1;
    }

    if (!strcmp(argv[i], "-synckeymap")) {
        DarwinSetSyncKeymap(FALSE);
        return 1;
    }

    if (!strcmp(argv[i], "-depth")) {
        long depth = -1;

        if (i + 1 >= argc) {
            ErrorF("-depth must be followed by a number (-1, 8, or 24); falling back to -1.\n");
            DarwinSetDesiredDepth(-1);
            X11ApplicationShowWarningAlert("Invalid Pixel Depth",
                                           "-depth requires a value (-1, 8, or 24). Using automatic depth from display.");
            return 1;
        }
        if (!DarwinParseLong(argv[i + 1], &depth) ||
            (depth != -1 && depth != 8 && depth != 24)) {
            snprintf(msg, sizeof(msg),
                     "Unsupported pixel depth \"%s\" (use -1, 8, or 24). Using automatic depth from display.",
                     argv[i + 1]);
            ErrorF("%s\n", msg);
            DarwinSetDesiredDepth(-1);
            X11ApplicationShowWarningAlert("Invalid Pixel Depth", msg);
            return 2;
        }

        DarwinSetDesiredDepth((int)depth);
        ErrorF("Attempting to use pixel depth of %i\n", darwinDesiredDepth);
        return 2;
    }

    if (!strcmp(argv[i], "-displayfd")) {
        ErrorF("Ignoring -displayfd; XQuartz manages display allocation internally.\n");
        X11ApplicationShowWarningAlert("Unsupported Command Line Option",
                                       "-displayfd is managed internally by XQuartz and was ignored.");
        return (i + 1 < argc) ? 2 : 1;
    }

#ifdef PANORAMIX
    if (!strcmp(argv[i], "+xinerama")) {
        ErrorF("Ignoring +xinerama; XQuartz uses PseudoramiX instead of Xinerama.\n");
        X11ApplicationShowWarningAlert("Unsupported Extension Option",
                                       "+xinerama is not supported in XQuartz (PseudoramiX is used instead) and was ignored.");
        return 1;
    }

    if (!strcmp(argv[i], "-xinerama") || !strcmp(argv[i], "-disablexineramaextension")) {
        return 1;
    }
#endif

    if (!strcmp(argv[i], "+extension") && i + 1 < argc &&
        DarwinIsDisallowedExtensionEnable(argv[i + 1])) {
        snprintf(msg, sizeof(msg),
                 "Enabling %s is not supported in XQuartz and was ignored.",
                 argv[i + 1]);
        ErrorF("%s\n", msg);
        X11ApplicationShowWarningAlert("Unsupported Extension Option", msg);
        return 2;
    }

    if (argv[i][0] == ':') {
        if (!DarwinVerifyDisplayName(argv[i] + 1)) {
            snprintf(msg, sizeof(msg),
                     "Invalid display name \"%s\"; ignoring.",
                     argv[i]);
            ErrorF("%s\n", msg);
            X11ApplicationShowWarningAlert("Invalid Display Argument", msg);
            return 1;
        }
        return 0;
    }

    if (!strcmp(argv[i], "-maxclients")) {
        long val = 0;

        if (i + 1 >= argc) {
            ErrorF("-maxclients requires a value; ignoring.\n");
            X11ApplicationShowWarningAlert("Invalid Command Line Option",
                                           "-maxclients requires a power of two (64..2048); ignoring.");
            return 1;
        }
        if (!DarwinParseLong(argv[i + 1], &val) || !DarwinIsValidMaxClients(val)) {
            snprintf(msg, sizeof(msg),
                     "Invalid -maxclients value \"%s\" (must be 64, 128, 256, 512, 1024, or 2048); ignoring.",
                     argv[i + 1]);
            ErrorF("%s\n", msg);
            X11ApplicationShowWarningAlert("Invalid Command Line Option", msg);
            return 2;
        }
        LimitClients = (int)val;
        return 2;
    }

    if (!strcmp(argv[i], "-fakescreenfps")) {
        long val = 0;

        if (i + 1 >= argc) {
            ErrorF("-fakescreenfps requires a value in [1, 600]; ignoring.\n");
            X11ApplicationShowWarningAlert("Invalid Command Line Option",
                                           "-fakescreenfps requires an integer in [1, 600]; ignoring.");
            return 1;
        }
        if (!DarwinParseLong(argv[i + 1], &val) || val < 1 || val > 600) {
            snprintf(msg, sizeof(msg),
                     "Invalid -fakescreenfps value \"%s\" (must be 1..600); ignoring.",
                     argv[i + 1]);
            ErrorF("%s\n", msg);
            X11ApplicationShowWarningAlert("Invalid Command Line Option", msg);
            return 2;
        }
        FakeScreenFps = (uint32_t)val;
        return 2;
    }

#ifdef XDMCP
    if ((!strcmp(argv[i], "-query") || !strcmp(argv[i], "-indirect") ||
         !strcmp(argv[i], "-from") || !strcmp(argv[i], "-port") ||
         !strcmp(argv[i], "-class") || !strcmp(argv[i], "-cookie") ||
         !strcmp(argv[i], "-displayID")) && i + 1 >= argc) {
        snprintf(msg, sizeof(msg), "%s requires an argument; ignoring.", argv[i]);
        ErrorF("%s\n", msg);
        X11ApplicationShowWarningAlert("Invalid Command Line Option", msg);
        return 1;
    }
#endif

    if (!strcmp(argv[i], "-showconfig") || !strcmp(argv[i], "-version")) {
        DarwinPrintBanner();
        exit(0);
    }

    if (DarwinIsKnownDIXOption(argv[i]))
        return 0;

    snprintf(msg, sizeof(msg), "Unrecognized command line option \"%s\"; ignoring.", argv[i]);
    ErrorF("%s\n", msg);
    X11ApplicationShowWarningAlert("Unrecognized Command Line Option", msg);
    return 1;
}

static void
append_option_item(char *buf, size_t size, const char *fmt, ...)
    _X_ATTRIBUTE_PRINTF(3, 4);

static void
append_option_item(char *buf, size_t size, const char *fmt, ...)
{
    size_t len = strlen(buf);
    va_list args;

    if (len + 4 >= size)
        return;

    if (len > 0) {
        strlcat(buf, "\n", size);
        len = strlen(buf);
    }
    strlcat(buf, "• ", size);
    len = strlen(buf);

    va_start(args, fmt);
    vsnprintf(buf + len, size - len, fmt, args);
    va_end(args);
}

typedef struct DarwinPendingExtension {
    char *name;
    Bool enable;
    struct DarwinPendingExtension *next;
} DarwinPendingExtension;

typedef struct DarwinPendingXkbArg {
    int argc;
    char **argv;
    struct DarwinPendingXkbArg *next;
} DarwinPendingXkbArg;

typedef struct DarwinPendingOptions {
    /* Runtime options */
    Bool hasFakeButtons;
    Bool fakeButtonsVal;
    Bool hasFakeMouse2Mask;
    int fakeMouse2MaskVal;
    Bool hasFakeMouse3Mask;
    int fakeMouse3MaskVal;
    Bool hasSyncKeymap;
    Bool syncKeymapVal;
    Bool hasDefeatAccessControl;
    Bool hasDispatchExceptionAtReset;
    int dispatchExceptionAtResetVal;
    Bool hasTerminateDelay;
    int terminateDelayVal;
    Bool hasVerbosity;
    int verbosityVal;

    /* Reset-required options */
    Bool hasDesiredDepth;
    int desiredDepthVal;
    Bool hasNoTestExtensions;
    Bool hasEnableBackingStore;
    Bool hasDisableBackingStore;
    Bool hasRetro;
    Bool hasWhiteRoot;
    Bool whiteRootVal;
    Bool hasBgNoneRoot;
    Bool hasMonitorResolution;
    int monitorResolutionVal;
    Bool hasMaxBigRequestSize;
    long maxBigRequestSizeVal;
    Bool hasPictureCmapPolicy;
    int pictureCmapPolicyVal;
    Bool hasDisableCursor;
    Bool hasDefaultColorVisualClass;
    int defaultColorVisualClassVal;
    Bool hasEnableIndirectGLX;
    Bool enableIndirectGLXVal;
    Bool hasAllowByteSwappedClients;
    Bool allowByteSwappedClientsVal;
    Bool hasEnableFontServerConnections;
    Bool enableFontServerConnectionsVal;
    char *fontPath;
    char *authFile;
    Bool hasPointerNum;
    int pointerNumVal;
    Bool hasPointerThreshold;
    int pointerThresholdVal;
    Bool hasKeyClick;
    int keyClickVal;
    Bool hasBell;
    int bellVal;
    Bool hasAutoRepeat;
    Bool autoRepeatVal;
    Bool hasScreenSaverInterval;
    CARD32 screenSaverIntervalVal;
    Bool hasScreenSaverTime;
    CARD32 screenSaverTimeVal;
    Bool hasScreenSaverBlanking;
    int screenSaverBlankingVal;
    char *deferGlyphsMode;
    Bool hasFakeScreenFps;
    uint32_t fakeScreenFpsVal;

    DarwinPendingExtension *extHead;
    DarwinPendingExtension *extTail;
    DarwinPendingXkbArg *xkbHead;
    DarwinPendingXkbArg *xkbTail;
} DarwinPendingOptions;

/* Owned strictly by the X11 server thread; staged via XQuartzPerformOnX11Thread and applied at CloseInput() before reset. */
static DarwinPendingOptions gPendingReset;

static void
DarwinFreePendingOptionFields(DarwinPendingOptions *opts)
{
    DarwinPendingExtension *ext = opts->extHead;
    while (ext) {
        DarwinPendingExtension *next = ext->next;
        free(ext->name);
        free(ext);
        ext = next;
    }

    DarwinPendingXkbArg *xkb = opts->xkbHead;
    while (xkb) {
        DarwinPendingXkbArg *next = xkb->next;
        for (int k = 0; k < xkb->argc; k++)
            free(xkb->argv[k]);
        free(xkb->argv);
        free(xkb);
        xkb = next;
    }

    free(opts->fontPath);
    free(opts->authFile);
    free(opts->deferGlyphsMode);
    memset(opts, 0, sizeof(*opts));
}

void
DarwinFreePendingResetOptions(void)
{
    DarwinFreePendingOptionFields(&gPendingReset);
}

static void
DarwinAppendPendingExtension(DarwinPendingOptions *opts, const char *name, Bool enable)
{
    DarwinPendingExtension *node = calloc(1, sizeof(*node));
    if (!node)
        return;
    node->name = strdup(name);
    if (!node->name) {
        free(node);
        return;
    }
    node->enable = enable;
    if (opts->extTail)
        opts->extTail->next = node;
    else
        opts->extHead = node;
    opts->extTail = node;
}

static void
DarwinAppendPendingXkbArg(DarwinPendingOptions *opts, int argc, char *const argv[])
{
    DarwinPendingXkbArg *node = calloc(1, sizeof(*node));
    if (!node)
        return;
    node->argv = calloc((size_t)argc, sizeof(char *));
    if (!node->argv) {
        free(node);
        return;
    }
    node->argc = argc;
    for (int k = 0; k < argc; k++) {
        node->argv[k] = strdup(argv[k]);
        if (!node->argv[k]) {
            for (int j = 0; j < k; j++)
                free(node->argv[j]);
            free(node->argv);
            free(node);
            return;
        }
    }
    if (opts->xkbTail)
        opts->xkbTail->next = node;
    else
        opts->xkbHead = node;
    opts->xkbTail = node;
}

static void
DarwinMergePendingResetOptions(DarwinPendingOptions *src)
{
    if (src->hasDesiredDepth) {
        gPendingReset.hasDesiredDepth = TRUE;
        gPendingReset.desiredDepthVal = src->desiredDepthVal;
    }
    if (src->hasNoTestExtensions)
        gPendingReset.hasNoTestExtensions = TRUE;
    if (src->hasEnableBackingStore)
        gPendingReset.hasEnableBackingStore = TRUE;
    if (src->hasDisableBackingStore)
        gPendingReset.hasDisableBackingStore = TRUE;
    if (src->hasRetro)
        gPendingReset.hasRetro = TRUE;
    if (src->hasWhiteRoot) {
        gPendingReset.hasWhiteRoot = TRUE;
        gPendingReset.whiteRootVal = src->whiteRootVal;
    }
    if (src->hasBgNoneRoot)
        gPendingReset.hasBgNoneRoot = TRUE;
    if (src->hasMonitorResolution) {
        gPendingReset.hasMonitorResolution = TRUE;
        gPendingReset.monitorResolutionVal = src->monitorResolutionVal;
    }
    if (src->hasMaxBigRequestSize) {
        gPendingReset.hasMaxBigRequestSize = TRUE;
        gPendingReset.maxBigRequestSizeVal = src->maxBigRequestSizeVal;
    }
    if (src->hasPictureCmapPolicy) {
        gPendingReset.hasPictureCmapPolicy = TRUE;
        gPendingReset.pictureCmapPolicyVal = src->pictureCmapPolicyVal;
    }
    if (src->hasDisableCursor)
        gPendingReset.hasDisableCursor = TRUE;
    if (src->hasDefaultColorVisualClass) {
        gPendingReset.hasDefaultColorVisualClass = TRUE;
        gPendingReset.defaultColorVisualClassVal = src->defaultColorVisualClassVal;
    }
    if (src->hasEnableIndirectGLX) {
        gPendingReset.hasEnableIndirectGLX = TRUE;
        gPendingReset.enableIndirectGLXVal = src->enableIndirectGLXVal;
    }
    if (src->hasAllowByteSwappedClients) {
        gPendingReset.hasAllowByteSwappedClients = TRUE;
        gPendingReset.allowByteSwappedClientsVal = src->allowByteSwappedClientsVal;
    }
    if (src->hasEnableFontServerConnections) {
        gPendingReset.hasEnableFontServerConnections = TRUE;
        gPendingReset.enableFontServerConnectionsVal = src->enableFontServerConnectionsVal;
    }
    if (src->fontPath) {
        free(gPendingReset.fontPath);
        gPendingReset.fontPath = src->fontPath;
        src->fontPath = NULL;
    }
    if (src->authFile) {
        free(gPendingReset.authFile);
        gPendingReset.authFile = src->authFile;
        src->authFile = NULL;
    }
    if (src->hasPointerNum) {
        gPendingReset.hasPointerNum = TRUE;
        gPendingReset.pointerNumVal = src->pointerNumVal;
    }
    if (src->hasPointerThreshold) {
        gPendingReset.hasPointerThreshold = TRUE;
        gPendingReset.pointerThresholdVal = src->pointerThresholdVal;
    }
    if (src->hasKeyClick) {
        gPendingReset.hasKeyClick = TRUE;
        gPendingReset.keyClickVal = src->keyClickVal;
    }
    if (src->hasBell) {
        gPendingReset.hasBell = TRUE;
        gPendingReset.bellVal = src->bellVal;
    }
    if (src->hasAutoRepeat) {
        gPendingReset.hasAutoRepeat = TRUE;
        gPendingReset.autoRepeatVal = src->autoRepeatVal;
    }
    if (src->hasScreenSaverInterval) {
        gPendingReset.hasScreenSaverInterval = TRUE;
        gPendingReset.screenSaverIntervalVal = src->screenSaverIntervalVal;
    }
    if (src->hasScreenSaverTime) {
        gPendingReset.hasScreenSaverTime = TRUE;
        gPendingReset.screenSaverTimeVal = src->screenSaverTimeVal;
    }
    if (src->hasScreenSaverBlanking) {
        gPendingReset.hasScreenSaverBlanking = TRUE;
        gPendingReset.screenSaverBlankingVal = src->screenSaverBlankingVal;
    }
    if (src->deferGlyphsMode) {
        free(gPendingReset.deferGlyphsMode);
        gPendingReset.deferGlyphsMode = src->deferGlyphsMode;
        src->deferGlyphsMode = NULL;
    }
    if (src->hasFakeScreenFps) {
        gPendingReset.hasFakeScreenFps = TRUE;
        gPendingReset.fakeScreenFpsVal = src->fakeScreenFpsVal;
    }

    if (src->extHead) {
        if (gPendingReset.extTail)
            gPendingReset.extTail->next = src->extHead;
        else
            gPendingReset.extHead = src->extHead;
        gPendingReset.extTail = src->extTail;
        src->extHead = src->extTail = NULL;
    }

    if (src->xkbHead) {
        if (gPendingReset.xkbTail)
            gPendingReset.xkbTail->next = src->xkbHead;
        else
            gPendingReset.xkbHead = src->xkbHead;
        gPendingReset.xkbTail = src->xkbTail;
        src->xkbHead = src->xkbTail = NULL;
    }
}

void
DarwinApplyPendingResetOptions(void)
{
    static char *ownedFontPath = NULL;
    static char *ownedAuthFile = NULL;
    static char *ownedXkbDir = NULL;

    if (gPendingReset.hasDesiredDepth)
        DarwinSetDesiredDepth(gPendingReset.desiredDepthVal);

    for (DarwinPendingExtension *ext = gPendingReset.extHead; ext; ext = ext->next) {
        if (!EnableDisableExtension(ext->name, ext->enable))
            EnableDisableExtensionError(ext->name, ext->enable);
    }

    if (gPendingReset.hasNoTestExtensions)
        noTestExtensions = TRUE;
    if (gPendingReset.hasEnableBackingStore)
        enableBackingStore = TRUE;
    if (gPendingReset.hasDisableBackingStore)
        disableBackingStore = TRUE;
    if (gPendingReset.hasRetro)
        party_like_its_1989 = TRUE;
    if (gPendingReset.hasWhiteRoot)
        whiteRoot = gPendingReset.whiteRootVal;
    if (gPendingReset.hasBgNoneRoot)
        bgNoneRoot = TRUE;
    if (gPendingReset.hasMonitorResolution)
        monitorResolution = gPendingReset.monitorResolutionVal;
    if (gPendingReset.hasMaxBigRequestSize)
        maxBigRequestSize = gPendingReset.maxBigRequestSizeVal;
    if (gPendingReset.hasPictureCmapPolicy)
        PictureCmapPolicy = gPendingReset.pictureCmapPolicyVal;
    if (gPendingReset.hasDisableCursor)
        EnableCursor = FALSE;
    if (gPendingReset.hasDefaultColorVisualClass)
        defaultColorVisualClass = gPendingReset.defaultColorVisualClassVal;
    if (gPendingReset.hasEnableIndirectGLX)
        enableIndirectGLX = gPendingReset.enableIndirectGLXVal;
    if (gPendingReset.hasAllowByteSwappedClients)
        AllowByteSwappedClients = gPendingReset.allowByteSwappedClientsVal;
    if (gPendingReset.hasEnableFontServerConnections)
        enableFontServerConnections = gPendingReset.enableFontServerConnectionsVal;

    if (gPendingReset.fontPath) {
        defaultFontPath = gPendingReset.fontPath;
        free(ownedFontPath);
        ownedFontPath = gPendingReset.fontPath;
        gPendingReset.fontPath = NULL;
    }

    if (gPendingReset.authFile) {
        InitAuthorization(gPendingReset.authFile);
        free(ownedAuthFile);
        ownedAuthFile = gPendingReset.authFile;
        gPendingReset.authFile = NULL;
    }

    if (gPendingReset.hasPointerNum)
        defaultPointerControl.num = gPendingReset.pointerNumVal;
    if (gPendingReset.hasPointerThreshold)
        defaultPointerControl.threshold = gPendingReset.pointerThresholdVal;
    if (gPendingReset.hasKeyClick)
        defaultKeyboardControl.click = gPendingReset.keyClickVal;
    if (gPendingReset.hasBell)
        defaultKeyboardControl.bell = gPendingReset.bellVal;
    if (gPendingReset.hasAutoRepeat)
        defaultKeyboardControl.autoRepeat = gPendingReset.autoRepeatVal;
    if (gPendingReset.hasScreenSaverInterval)
        defaultScreenSaverInterval = gPendingReset.screenSaverIntervalVal;
    if (gPendingReset.hasScreenSaverTime)
        defaultScreenSaverTime = gPendingReset.screenSaverTimeVal;
    if (gPendingReset.hasScreenSaverBlanking)
        defaultScreenSaverBlanking = gPendingReset.screenSaverBlankingVal;

    if (gPendingReset.deferGlyphsMode)
        xfont2_parse_glyph_caching_mode(gPendingReset.deferGlyphsMode);

    for (DarwinPendingXkbArg *xkb = gPendingReset.xkbHead; xkb; xkb = xkb->next) {
        XkbProcessArguments(xkb->argc, xkb->argv, 0);
        if (xkb->argc >= 2 && xkb->argv[0] && !strncmp(xkb->argv[0], "-xkbdir", 7)) {
            free(ownedXkbDir);
            ownedXkbDir = xkb->argv[1];
            xkb->argv[1] = NULL;
        }
    }

    if (gPendingReset.hasFakeScreenFps)
        FakeScreenFps = gPendingReset.fakeScreenFpsVal;

    DarwinFreePendingOptionFields(&gPendingReset);
}

void
DarwinProcessSubsequentArguments(int argc, char *argv[])
{
    char resetBuf[2048] = { 0 };
    char startupBuf[2048] = { 0 };
    char invalidBuf[2048] = { 0 };
    int verbosity = 0;
    Bool anyQueued = FALSE;
    DarwinPendingOptions *opts = calloc(1, sizeof(*opts));

    if (!opts)
        return;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];

        if (!arg)
            continue;

        if (!strncmp(arg, "-psn_", 5) || !strncmp(arg, "tty", 3) ||
            !strcmp(arg, "-xinerama") || !strcmp(arg, "-disablexineramaextension")) {
            continue;
        }
        else if (!strcmp(arg, "-I")) {
            break;
        }
        else if (arg[0] == ':') {
            if (!DarwinVerifyDisplayName(arg + 1)) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "%s (invalid display name)", arg);
            } else if (!display || strcmp(arg + 1, display) != 0) {
                append_option_item(startupBuf, sizeof(startupBuf), "%s (already running on :%s)",
                                   arg, display ? display : "0");
            }
        }
        else if (!strcmp(arg, "-fakebuttons")) {
            opts->hasFakeButtons = TRUE;
            opts->fakeButtonsVal = TRUE;
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-nofakebuttons")) {
            opts->hasFakeButtons = TRUE;
            opts->fakeButtonsVal = FALSE;
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-fakemouse2") || !strcmp(arg, "-fakemouse3")) {
            Bool isButton2 = (strcmp(arg, "-fakemouse2") == 0);
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "%s (missing modifier list)", arg);
            } else {
                const char *mods = argv[++i];
                int mask = 0;
                char badToken[128];
                if (DarwinParseModifierListStrict(mods, 1, &mask, badToken, sizeof(badToken))) {
                    if (isButton2) {
                        opts->hasFakeMouse2Mask = TRUE;
                        opts->fakeMouse2MaskVal = mask;
                    } else {
                        opts->hasFakeMouse3Mask = TRUE;
                        opts->fakeMouse3MaskVal = mask;
                    }
                    anyQueued = TRUE;
                } else {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "%s %s (unknown modifier \"%s\")",
                                       arg, mods, badToken[0] ? badToken : mods);
                }
            }
        }
        else if (!strcmp(arg, "+synckeymap")) {
            opts->hasSyncKeymap = TRUE;
            opts->syncKeymapVal = TRUE;
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-synckeymap")) {
            opts->hasSyncKeymap = TRUE;
            opts->syncKeymapVal = FALSE;
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-ac")) {
            opts->hasDefeatAccessControl = TRUE;
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-reset")) {
            opts->hasDispatchExceptionAtReset = TRUE;
            opts->dispatchExceptionAtResetVal = DE_RESET;
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-noreset")) {
            opts->hasDispatchExceptionAtReset = TRUE;
            opts->dispatchExceptionAtResetVal = 0;
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-terminate")) {
            int delay = -1;
            if ((i + 1 < argc) && isdigit((unsigned char)*argv[i + 1]))
                delay = atoi(argv[++i]);
            opts->hasDispatchExceptionAtReset = TRUE;
            opts->dispatchExceptionAtResetVal = DE_TERMINATE;
            opts->hasTerminateDelay = TRUE;
            opts->terminateDelayVal = max(0, delay);
            anyQueued = TRUE;
        }
        else if (!strcmp(arg, "-verbose")) {
            verbosity++;
            if ((i + 1 < argc) && argv[i + 1] && argv[i + 1][0] != '-') {
                char *end = NULL;
                long val = strtol(argv[i + 1], &end, 0);
                if (*end == '\0') {
                    verbosity = (int)val;
                    i++;
                }
            }
            opts->hasVerbosity = TRUE;
            opts->verbosityVal = verbosity;
            anyQueued = TRUE;
        }
        /* Reset-required options */
        else if (!strcmp(arg, "-depth")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-depth (missing value)");
            } else {
                const char *valStr = argv[++i];
                long depth = -1;
                if (!DarwinParseLong(valStr, &depth) || (depth != -1 && depth != 8 && depth != 24)) {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "-depth %s (must be -1, 8, or 24)", valStr);
                } else {
                    int d = (int)depth;
                    opts->hasDesiredDepth = TRUE;
                    opts->desiredDepthVal = d;
                    anyQueued = TRUE;
                    append_option_item(resetBuf, sizeof(resetBuf), "-depth %d", d);
                }
            }
        }
        else if (!strcmp(arg, "+extension") || !strcmp(arg, "-extension")) {
            Bool enable = (arg[0] == '+');
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "%s (missing extension name)", arg);
            } else {
                const char *extName = argv[++i];
                if (enable && DarwinIsDisallowedExtensionEnable(extName)) {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "+extension %s (not supported in XQuartz)", extName);
                } else {
                    DarwinAppendPendingExtension(opts, extName, enable);
                    anyQueued = TRUE;
                    append_option_item(resetBuf, sizeof(resetBuf), "%s %s", arg, extName);
                }
            }
        }
        else if (!strcmp(arg, "-tst")) {
            opts->hasNoTestExtensions = TRUE;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "-tst");
        }
        else if (!strcmp(arg, "+bs")) {
            opts->hasEnableBackingStore = TRUE;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "+bs");
        }
        else if (!strcmp(arg, "-bs")) {
            opts->hasDisableBackingStore = TRUE;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "-bs");
        }
        else if (!strcmp(arg, "-retro")) {
            opts->hasRetro = TRUE;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "-retro");
        }
        else if (!strcmp(arg, "-wr")) {
            opts->hasWhiteRoot = TRUE;
            opts->whiteRootVal = TRUE;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "-wr");
        }
        else if (!strcmp(arg, "-br")) {
            opts->hasWhiteRoot = TRUE;
            opts->whiteRootVal = FALSE;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "-br");
        }
        else if (!strcmp(arg, "-background")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-background (missing value)");
            } else {
                const char *val = argv[++i];
                if (!strcmp(val, "none")) {
                    opts->hasBgNoneRoot = TRUE;
                    anyQueued = TRUE;
                    append_option_item(resetBuf, sizeof(resetBuf), "-background none");
                } else {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "-background %s", val);
                }
            }
        }
        else if (!strcmp(arg, "-dpi")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-dpi (missing value)");
            } else {
                int dpi = atoi(argv[++i]);
                opts->hasMonitorResolution = TRUE;
                opts->monitorResolutionVal = dpi;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "-dpi %d", dpi);
            }
        }
        else if (!strcmp(arg, "-maxbigreqsize")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-maxbigreqsize (missing value)");
            } else {
                long reqSizeArg = atol(argv[++i]);
                if (reqSizeArg > 0L && reqSizeArg < 128L) {
                    opts->hasMaxBigRequestSize = TRUE;
                    opts->maxBigRequestSizeVal = (reqSizeArg * 1048576L) - 1L;
                    anyQueued = TRUE;
                    append_option_item(resetBuf, sizeof(resetBuf), "-maxbigreqsize %ld", reqSizeArg);
                } else {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "-maxbigreqsize %s", argv[i]);
                }
            }
        }
        else if (!strcmp(arg, "-render")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-render (missing policy)");
            } else {
                const char *policyName = argv[++i];
                int policy = PictureParseCmapPolicy(policyName);
                if (policy != PictureCmapPolicyInvalid) {
                    opts->hasPictureCmapPolicy = TRUE;
                    opts->pictureCmapPolicyVal = policy;
                    anyQueued = TRUE;
                    append_option_item(resetBuf, sizeof(resetBuf), "-render %s", policyName);
                } else {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "-render %s", policyName);
                }
            }
        }
        else if (!strcmp(arg, "-nocursor")) {
            opts->hasDisableCursor = TRUE;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "-nocursor");
        }
        else if (!strcmp(arg, "-cc")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-cc (missing value)");
            } else {
                int cc = atoi(argv[++i]);
                opts->hasDefaultColorVisualClass = TRUE;
                opts->defaultColorVisualClassVal = cc;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "-cc %d", cc);
            }
        }
        else if (!strcmp(arg, "+iglx") || !strcmp(arg, "-iglx")) {
            opts->hasEnableIndirectGLX = TRUE;
            opts->enableIndirectGLXVal = (arg[0] == '+');
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "%s", arg);
        }
        else if (!strcmp(arg, "+byteswappedclients") || !strcmp(arg, "-byteswappedclients")) {
            opts->hasAllowByteSwappedClients = TRUE;
            opts->allowByteSwappedClientsVal = (arg[0] == '+');
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "%s", arg);
        }
        else if (!strcmp(arg, "+fontserverconnections") || !strcmp(arg, "-fontserverconnections")) {
            opts->hasEnableFontServerConnections = TRUE;
            opts->enableFontServerConnectionsVal = (arg[0] == '+');
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "%s", arg);
        }
        else if (!strcmp(arg, "-fp")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-fp (missing font path)");
            } else {
                char *copy = strdup(argv[++i]);
                if (copy) {
                    free(opts->fontPath);
                    opts->fontPath = copy;
                    anyQueued = TRUE;
                }
                append_option_item(resetBuf, sizeof(resetBuf), "-fp %s", argv[i]);
            }
        }
        else if (!strcmp(arg, "-auth")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-auth (missing file)");
            } else {
                char *copy = strdup(argv[++i]);
                if (copy) {
                    free(opts->authFile);
                    opts->authFile = copy;
                    anyQueued = TRUE;
                }
                append_option_item(resetBuf, sizeof(resetBuf), "-auth %s", argv[i]);
            }
        }
        else if (!strcmp(arg, "-a")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-a (missing value)");
            } else {
                int val = atoi(argv[++i]);
                opts->hasPointerNum = TRUE;
                opts->pointerNumVal = val;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "-a %d", val);
            }
        }
        else if (!strcmp(arg, "-t")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-t (missing value)");
            } else {
                int val = atoi(argv[++i]);
                opts->hasPointerThreshold = TRUE;
                opts->pointerThresholdVal = val;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "-t %d", val);
            }
        }
        else if (!strcmp(arg, "c")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "c (missing value)");
            } else {
                int val = atoi(argv[++i]);
                opts->hasKeyClick = TRUE;
                opts->keyClickVal = val;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "c %d", val);
            }
        }
        else if (!strcmp(arg, "-c")) {
            opts->hasKeyClick = TRUE;
            opts->keyClickVal = 0;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "-c");
        }
        else if (!strcmp(arg, "-f")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-f (missing value)");
            } else {
                int val = atoi(argv[++i]);
                opts->hasBell = TRUE;
                opts->bellVal = val;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "-f %d", val);
            }
        }
        else if (!strcmp(arg, "r") || !strcmp(arg, "-r")) {
            opts->hasAutoRepeat = TRUE;
            opts->autoRepeatVal = (arg[0] == 'r');
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "%s", arg);
        }
        else if (!strcmp(arg, "-p")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-p (missing value)");
            } else {
                opts->hasScreenSaverInterval = TRUE;
                opts->screenSaverIntervalVal = (CARD32)atoi(argv[++i]) * 60U * 1000U;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "-p %s", argv[i]);
            }
        }
        else if (!strcmp(arg, "-s")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-s (missing value)");
            } else {
                opts->hasScreenSaverTime = TRUE;
                opts->screenSaverTimeVal = (CARD32)atoi(argv[++i]) * 60U * 1000U;
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "-s %s", argv[i]);
            }
        }
        else if (!strcmp(arg, "v") || !strcmp(arg, "-v")) {
            opts->hasScreenSaverBlanking = TRUE;
            opts->screenSaverBlankingVal = (arg[0] == 'v') ? PreferBlanking : DontPreferBlanking;
            anyQueued = TRUE;
            append_option_item(resetBuf, sizeof(resetBuf), "%s", arg);
        }
        else if (!strcmp(arg, "-deferglyphs")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-deferglyphs (missing mode)");
            } else {
                const char *mode = argv[++i];
                if (!strcmp(mode, "none") || !strcmp(mode, "all") || !strcmp(mode, "16")) {
                    char *copy = strdup(mode);
                    if (copy) {
                        free(opts->deferGlyphsMode);
                        opts->deferGlyphsMode = copy;
                        anyQueued = TRUE;
                    }
                    append_option_item(resetBuf, sizeof(resetBuf), "-deferglyphs %s", mode);
                } else {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "-deferglyphs %s", mode);
                }
            }
        }
        else if (!strncmp(arg, "-xkbdir", 7)) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "%s (missing directory)", arg);
            } else {
                const char *dir = argv[++i];
                if (getuid() != geteuid() || strlen(dir) >= PATH_MAX) {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "%s %s", arg, dir);
                } else {
                    char *xkbArgv[2] = { (char *)arg, (char *)dir };
                    DarwinAppendPendingXkbArg(opts, 2, xkbArgv);
                    anyQueued = TRUE;
                    append_option_item(resetBuf, sizeof(resetBuf), "%s %s", arg, dir);
                }
            }
        }
        else if (!strncmp(arg, "-accessx", 8) || !strncmp(arg, "+accessx", 8)) {
            int extra = 0;
            if (arg[0] == '+') {
                while (extra < 4 && (i + 1 + extra < argc) &&
                       isdigit((unsigned char)argv[i + 1 + extra][0])) {
                    extra++;
                }
            }
            DarwinAppendPendingXkbArg(opts, 1 + extra, &argv[i]);
            anyQueued = TRUE;
            i += extra;
            append_option_item(resetBuf, sizeof(resetBuf), "%s", arg);
        }
        else if (!strcmp(arg, "-ardelay") || !strcmp(arg, "-ar1") ||
                 !strcmp(arg, "-arinterval") || !strcmp(arg, "-ar2")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "%s (missing value)", arg);
            } else {
                const char *val = argv[++i];
                char *xkbArgv[2] = { (char *)arg, (char *)val };
                DarwinAppendPendingXkbArg(opts, 2, xkbArgv);
                anyQueued = TRUE;
                append_option_item(resetBuf, sizeof(resetBuf), "%s %s", arg, val);
            }
        }
        else if (!strcmp(arg, "-fakescreenfps")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-fakescreenfps (missing value)");
            } else {
                const char *valStr = argv[++i];
                long val = 0;
                if (DarwinParseLong(valStr, &val) && val >= 1 && val <= 600) {
                    opts->hasFakeScreenFps = TRUE;
                    opts->fakeScreenFpsVal = (uint32_t)val;
                    anyQueued = TRUE;
                    append_option_item(resetBuf, sizeof(resetBuf), "-fakescreenfps %ld", val);
                } else {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "-fakescreenfps %s (must be 1..600)", valStr);
                }
            }
        }
        /* Startup-only options */
        else if (!strcmp(arg, "-maxclients")) {
            if (i + 1 >= argc) {
                append_option_item(invalidBuf, sizeof(invalidBuf), "-maxclients (missing value)");
            } else {
                const char *valStr = argv[++i];
                long val = 0;
                if (DarwinParseLong(valStr, &val) && DarwinIsValidMaxClients(val)) {
                    append_option_item(startupBuf, sizeof(startupBuf), "-maxclients %ld", val);
                } else {
                    append_option_item(invalidBuf, sizeof(invalidBuf), "-maxclients %s", valStr);
                }
            }
        }
        else if (!strcmp(arg, "-listen") || !strcmp(arg, "-nolisten") ||
                 !strcmp(arg, "-audit") || !strcmp(arg, "-seat") ||
                 !strcmp(arg, "-schedInterval") || !strcmp(arg, "-schedMax") ||
                 !strcmp(arg, "-displayfd")
#ifdef RLIMIT_DATA
                 || !strcmp(arg, "-ld")
#endif
#ifdef RLIMIT_NOFILE
                 || !strcmp(arg, "-lf")
#endif
#ifdef RLIMIT_STACK
                 || !strcmp(arg, "-ls")
#endif
#ifdef XDMCP
                 || !strcmp(arg, "-query") || !strcmp(arg, "-indirect") ||
                 !strcmp(arg, "-from") || !strcmp(arg, "-port") ||
                 !strcmp(arg, "-class") || !strcmp(arg, "-cookie") ||
                 !strcmp(arg, "-displayID")
#endif
                 ) {
            if (i + 1 < argc)
                append_option_item(startupBuf, sizeof(startupBuf), "%s %s", arg, argv[++i]);
            else
                append_option_item(startupBuf, sizeof(startupBuf), "%s", arg);
        }
#ifdef XDMCP
        else if (!strcmp(arg, "-multicast")) {
            i++;
            while (i < argc && argv[i] && argv[i][0] != '-' && argv[i][0] != '+')
                i++;
            i--;
            append_option_item(startupBuf, sizeof(startupBuf), "-multicast");
        }
        else if (!strcmp(arg, "-broadcast") || !strcmp(arg, "-once")) {
            append_option_item(startupBuf, sizeof(startupBuf), "%s", arg);
        }
#endif
        else if (!strcmp(arg, "-pn") || !strcmp(arg, "-nopn") ||
                 !strcmp(arg, "-core") || !strcmp(arg, "-dumbSched") ||
                 !strcmp(arg, "+xinerama") ||
                 !strcmp(arg, "-showconfig") || !strcmp(arg, "-version") ||
                 !strcmp(arg, "-help") || !strcmp(arg, "-pogo")
#ifdef LOCK_SERVER
                 || !strcmp(arg, "-nolock")
#endif
                 ) {
            append_option_item(startupBuf, sizeof(startupBuf), "%s", arg);
        }
        else {
            append_option_item(invalidBuf, sizeof(invalidBuf), "%s", arg);
        }
    }

    if (anyQueued) {
        XQuartzPerformOnX11Thread(^{
            if (opts->hasFakeButtons)
                DarwinSetFakeButtons(opts->fakeButtonsVal);
            if (opts->hasFakeMouse2Mask)
                DarwinSetFakeMouse2Mask(opts->fakeMouse2MaskVal);
            if (opts->hasFakeMouse3Mask)
                DarwinSetFakeMouse3Mask(opts->fakeMouse3MaskVal);
            if (opts->hasSyncKeymap)
                DarwinSetSyncKeymap(opts->syncKeymapVal);
            if (opts->hasDefeatAccessControl) {
                defeatAccessControl = TRUE;
                if (serverClient)
                    ChangeAccessControl(serverClient, FALSE);
            }
            if (opts->hasDispatchExceptionAtReset)
                dispatchExceptionAtReset = opts->dispatchExceptionAtResetVal;
            if (opts->hasTerminateDelay)
                terminateDelay = opts->terminateDelayVal;
            if (opts->hasVerbosity)
                LogSetParameter(XLOG_VERBOSITY, opts->verbosityVal);

            DarwinMergePendingResetOptions(opts);
            DarwinFreePendingOptionFields(opts);
            free(opts);
        });
    } else {
        free(opts);
    }

    if (resetBuf[0] != '\0') {
        char alertMsg[2560];
        snprintf(alertMsg, sizeof(alertMsg),
                 "The following options were queued and will take effect on the next X11 server reset:\n\n%s",
                 resetBuf);
        ErrorF("Subsequent arguments queued for next server reset:\n%s\n", resetBuf);
        X11ApplicationShowWarningAlert("Server Reset Required", alertMsg);
    }

    if (startupBuf[0] != '\0') {
        char alertMsg[2560];
        snprintf(alertMsg, sizeof(alertMsg),
                 "X11 is already running. The following options only apply at X11 startup and were ignored:\n\n%s",
                 startupBuf);
        ErrorF("Subsequent startup-only arguments ignored:\n%s\n", startupBuf);
        X11ApplicationShowWarningAlert("Options Require X11 Restart", alertMsg);
    }

    if (invalidBuf[0] != '\0') {
        char alertMsg[2560];
        snprintf(alertMsg, sizeof(alertMsg),
                 "The following command line options are invalid or unrecognized and were ignored:\n\n%s",
                 invalidBuf);
        ErrorF("Subsequent invalid/unrecognized arguments ignored:\n%s\n", invalidBuf);
        X11ApplicationShowWarningAlert("Invalid Command Line Options", alertMsg);
    }
}
