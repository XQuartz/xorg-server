/*
 * Copyright (C) 2002-2012 Apple, Inc.
 * Copyright (c) 2001-2004 Greg Parker. All Rights Reserved.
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
 *
 * Except as contained in this notice, the name(s) of the above copyright
 * holders shall not be used in advertising or otherwise to promote the sale,
 * use or other dealings in this Software without prior written authorization.
 */

#ifndef XQ_DDX_H
#define XQ_DDX_H

#include <IOKit/IOTypes.h>
#include <X11/Xdefs.h>
#include <X11/Xfuncproto.h>

#include "inputstr.h"
#include "pixmap.h"
#include "privates.h"
#include "screenint.h"
#include "scrnintstr.h"
#include "window.h"
#include <X11/extensions/XKB.h>
#include <asl.h>

#include "xqFramebuffer.h"

// From xqDDX.c
void
xqPrintBanner(void);
int
xqParseModifierList(const char *constmodifiers, int separatelr);
void
xqAdjustScreenOrigins(ScreenInfo *pScreenInfo);

#define XQ_FRAMEBUFFER_PRIV(pScreen) ((XQFramebufferPtr) \
                                      dixLookupPrivate(&pScreen->devPrivates, \
                                                       xqFramebufferKey))

/*
 * Global variables from xqDDX.c
 */
extern DevPrivateKeyRec xqFramebufferKeyRec;
#define xqFramebufferKey (&xqFramebufferKeyRec)
extern int xqScreensFound;
extern io_connect_t xqParamConnect;
extern int xqEventReadFD;
extern int xqEventWriteFD;
extern DeviceIntPtr xqPointer;
extern DeviceIntPtr xqTabletCursor;
extern DeviceIntPtr xqTabletStylus;
extern DeviceIntPtr xqTabletEraser;
extern DeviceIntPtr xqKeyboard;

// User preferences
extern int xqFakeButtons;
extern int xqFakeMouse2Mask;
extern int xqFakeMouse3Mask;
extern unsigned int xqAppKitModMask;
extern unsigned int xqWindowItemModMask;
extern int xqSyncKeymap;
extern int xqDesiredDepth;

// location of X11's (0,0) point in global screen coordinates
extern int xqMainScreenX;
extern int xqMainScreenY;

// bundle-main.c
extern char *xqBundleIdPrefix;

_X_ATTRIBUTE_PRINTF(6, 7)
extern void
xqASLLog(int level, const char *subsystem, const char *file,
         const char *function, int line, const char *fmt,
         ...);

#define XQ_ASL_LOG(level, subsystem, msg, args ...) xqASLLog(level, subsystem, \
                                                             __FILE__, \
                                                             __FUNCTION__, \
                                                             __LINE__, msg, \
                                                             ## args)
#define XQ_DEBUG_LOG(msg, args ...)                 XQ_ASL_LOG(ASL_LEVEL_DEBUG, \
                                                               "XQuartz", msg, \
                                                               ## args)
#define XQ_TRACE()                                  XQ_DEBUG_LOG("XQ_TRACE")

/*
 * Screen functions
 */
void
xqAddPseudoramiXScreens(int *x, int *y, int *width, int *height, ScreenPtr pScreen);
Bool
xqIsX11Window(int windowNumber);

/*
 * Cursor functions
 */
Bool
xqInitCursor(ScreenPtr pScreen);
void
xqSuspendXCursor(ScreenPtr pScreen);
void
xqResumeXCursor(ScreenPtr pScreen);

/*
 * Extension functions
 */
void
AppleDRIExtensionInit(void);

extern Bool xqFullscreenVisible; /* Are the windows visible (predicated on !rootless) */
extern Bool xqServerVisible;     /* Is the server visible ... TODO: Refactor to "active" */
extern Bool xqEnableKeyEquivalents;
extern Bool xqRootlessDefault;  /* Is our default mode rootless? */
extern Bool xqIsRootless;       /* Is our current mode rootless (or FS)? */
extern Bool xqFullscreenMenu;   /* Show the menu bar (autohide) while in FS */
extern Bool xqFullscreenDisableHotkeys;
extern Bool xqOptionSendsAlt;   /* Alt or Mode_switch? */

extern int32_t xqShieldingWindowLevel; /* CGShieldingWindowLevel() or 0 */

// Other shared data
extern DevPrivateKeyRec xqRandRScreenKeyRec;
#define xqRandRScreenKey (&xqRandRScreenKeyRec)
extern int xqMenuBarHeight;

Bool
xqAddScreen(int index, ScreenPtr pScreen);
Bool
xqSetupScreen(int index, ScreenPtr pScreen);
void
xqInitOutput(int argc, char **argv);
void
xqInitInput(int argc, char **argv);
void
xqInitServer(int argc, char **argv, char **envp);
void
xqUpdateScreens(void);

void
xqShow(void);
void
xqHide(void);
void
xqSetRootClip(int mode);
void
xqSpaceChanged(uint32_t space_id);

void
xqSetRootless(Bool state);
void
xqShowFullscreen(Bool state);

int
xqServerMain(int argc, char **argv, char **envp);

#endif  /* XQ_DDX_H */
