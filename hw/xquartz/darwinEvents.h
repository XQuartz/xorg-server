/*
 * Copyright (c) 2008 Apple, Inc.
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

#ifndef _DARWIN_EVENTS_H
#define _DARWIN_EVENTS_H

/* For extra precision of our cursor and other valuators */
#define XQ_VALUATOR_LIMIT (1 << 16)

Bool
xqEQInit(void);
void
xqEQFini(void);
void
xqInputReleaseButtonsAndKeys(DeviceIntPtr pDev);
void
xqSendTabletEvents(DeviceIntPtr pDev, int ev_type, int ev_button,
                   double pointer_x, double pointer_y, double pressure,
                   double tilt_x, double tilt_y);
void
xqSendPointerEvents(DeviceIntPtr pDev, int ev_type, int ev_button,
                    double pointer_x, double pointer_y,
                    double pointer_dx, double pointer_dy);
void
xqSendKeyboardEvents(int ev_type, int keycode);
void
xqSendScrollEvents(double scroll_x, double scroll_y);
void
xqUpdateModKeys(int flags);
void
xqListenOnOpenFD(int fd);

/*
 * Subtypes for the ET_XQuartz event type
 */
enum {
    XQEventReloadKeymap,     // Reload system keymap
    XQEventActivate,         // restore X drawing and cursor
    XQEventDeactivate,       // clip X drawing and switch to Aqua cursor
    XQEventSetRootClip,      // enable or disable drawing to the X screen
    XQEventQuit,             // kill the X server and release the display
    XQEventBringAllToFront,  // bring all X windows to front
    XQEventToggleFullscreen, // Enable/Disable fullscreen mode
    XQEventSetRootless,      // Set rootless mode
    XQEventSpaceChanged,     // Spaces changed
    XQEventListenOnOpenFD,   // Listen to the launchd fd (passed as arg)
    /*
     * AppleWM events
     */
    XQEventControllerNotify, // send an AppleWMControllerNotify event
    XQEventPasteboardNotify, // notify the WM to copy or paste
    XQEventReloadPreferences, // send AppleWMReloadPreferences
    /*
     * Xplugin notification events
     */
    XQEventDisplayChanged,   // display configuration has changed
    XQEventWindowState,      // window visibility state has changed
    XQEventWindowMoved,      // window has moved on screen
    XQEventAccessibilityAction, // do an accessibility action on a managed window
    XQEventReloadKeyRepeat,  // reload the system key repeat settings
};

/* Send one of the above events to the server thread. */
void
xqSendDDXEvent(int type, int argc, ...);

/* A mask of the modifiers that are in our X11 keyboard layout:
 * (Fn for example is just useful for 3button mouse emulation) */
extern int xqAllModifierMask;

/* A mask of the modifiers that are in our X11 keyboard layout:
 * (Fn for example is just useful for 3button mouse emulation) */
extern int xqX11ModifierMask;

/* The current state of the above listed modifiers */
extern int xqAllModifierFlags;

#endif  /* _DARWIN_EVENTS_H */
