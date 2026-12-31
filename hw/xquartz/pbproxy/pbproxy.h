/* pbproxy.h
 *
 * Copyright (c) 2002-2026 Apple Inc. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation files
 * (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT.  IN NO EVENT SHALL THE ABOVE LISTED COPYRIGHT
 * HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above
 * copyright holders shall not be used in advertising or otherwise to
 * promote the sale, use or other dealings in this Software without
 * prior written authorization.
 */

#ifndef PBPROXY_H
#define PBPROXY_H 1

#import  <Foundation/Foundation.h>

#include <os/log.h>

#define  Cursor X_Cursor
#undef _SHAPE_H_
#include <X11/Xfuncproto.h>
#include <X11/Xlib.h>
#undef   Cursor

#ifdef STANDALONE_XPBPROXY
/*
 * YES in the standalone xpbproxy, which then ignores the sync_pasteboard preference. To develop xpbproxy with XQuartz
 * running, turn sync off in XQuartz's preferences, then run the standalone program.
 */
extern BOOL xpbproxy_is_standalone;
#endif

/* from main.m */

/*
 * Connects to the X server and runs selection synchronization. Reconnects after a lost connection, returning only on
 * a fatal error.
 */
extern int
xpbproxy_run(void);

/* Reloads the preferences. Safe to call from any thread. */
extern void
xpbproxy_reload_preferences(void);

/* Shared os_log handle used throughout pbproxy. */
extern os_log_t
xpbproxy_log_handle(void);

/*
 * Wrap os_log directly so format strings stay at the call site.
 * Use %{public}s for non-sensitive strings.
 */
#define XPB_LOG(...) os_log(xpbproxy_log_handle(), __VA_ARGS__)
#define XPB_LOG_INFO(...) os_log_info(xpbproxy_log_handle(), __VA_ARGS__)
#define XPB_LOG_ERROR(...) os_log_error(xpbproxy_log_handle(), __VA_ARGS__)

#endif /* PBPROXY_H */
