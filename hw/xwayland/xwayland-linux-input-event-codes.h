/*
 * Linux input event codes used by the Xwayland input handlers.
 *
 * Wayland sends these codes on every platform. Use the system definitions on Linux and
 * fall back to the stable kernel ABI values elsewhere.
 */

#ifndef XWAYLAND_LINUX_INPUT_EVENT_CODES_H
#define XWAYLAND_LINUX_INPUT_EVENT_CODES_H

#include <xwayland-config.h>

#if defined(__linux__)
#include <linux/input.h>
#endif

#ifndef BTN_LEFT
#define BTN_LEFT        0x110
#endif

#ifndef BTN_RIGHT
#define BTN_RIGHT       0x111
#endif

#ifndef BTN_MIDDLE
#define BTN_MIDDLE      0x112
#endif

#ifndef BTN_SIDE
#define BTN_SIDE        0x113
#endif

#ifndef KEY_LEFTCTRL
#define KEY_LEFTCTRL    29
#endif

#ifndef KEY_LEFTSHIFT
#define KEY_LEFTSHIFT   42
#endif

#ifndef KEY_RIGHTSHIFT
#define KEY_RIGHTSHIFT  54
#endif

#ifndef KEY_RIGHTCTRL
#define KEY_RIGHTCTRL   97
#endif

#endif /* XWAYLAND_LINUX_INPUT_EVENT_CODES_H */
