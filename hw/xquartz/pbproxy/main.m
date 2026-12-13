/* main.m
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

#include "pbproxy.h"
#import "xpb-drag.h"
#import "xpb-sync.h"
#import "xpb-x11.h"
#import "NSUserDefaults+XQuartzDefaults.h"

#define Cursor X_Cursor
#include <X11/extensions/security.h>
#undef Cursor

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char *display;

#ifdef STANDALONE_XPBPROXY
BOOL xpbproxy_is_standalone = NO;
#endif

/* All X11 work of pbproxy runs on this serial queue. */
static dispatch_queue_t xpb_queue;

/* The current session. Queue only. */
static XPBSync *current_sync;

void
xpbproxy_log(os_log_type_t type, const char *fmt, ...)
{
    static os_log_t log;
    static dispatch_once_t once;
    char *msg = NULL;
    va_list args;

    dispatch_once(&once, ^{
        log = os_log_create(BUNDLE_ID_PREFIX ".X11", "pbproxy");
    });

    if (!os_log_type_enabled(log, type))
        return;

    va_start(args, fmt);
    if (vasprintf(&msg, fmt, args) < 0)
        msg = NULL;
    va_end(args);

    if (msg) {
        /* Messages from ErrorF callers end in a newline, which os_log does not need. */
        size_t len = strlen(msg);
        if (len && msg[len - 1] == '\n')
            msg[len - 1] = '\0';
        os_log_with_type(log, type, "%{public}s", msg);
        free(msg);
    }
}

static int
x_error_handler(Display *dpy, XErrorEvent *errevent)
{
    char text[128] = "";

    /*
     * Errors are routine here: a requestor or owner can exit at any time. Log them, so that a failed transfer leaves
     * evidence.
     */
    XGetErrorText(dpy, errevent->error_code, text, sizeof(text));
    xpbproxy_log(OS_LOG_TYPE_DEFAULT, "X error: %s (request %u.%u, resource 0x%lx, serial %lu)", text,
                 errevent->request_code, errevent->minor_code, errevent->resourceid, errevent->serial);
    return 0;
}

/* Set when a connection breaks before XPBDisplay takes it over. Supervisor thread only. */
static BOOL setup_connection_broke;

static int
setup_io_error_handler(Display *dpy)
{
    xpbproxy_log(OS_LOG_TYPE_ERROR, "lost the connection to the X server");
    return 0;
}

/* Xlib's default exit handler calls exit(), which in X11.bin ends the X server. */
static void
setup_io_error_exit(Display *dpy, void *user_data)
{
    setup_connection_broke = YES;
}

/*
 * The first launch after an install can take more than a few seconds to start the server, so wait for it with backoff
 * and no limit.
 */
static Display *
open_display(void)
{
    useconds_t delay = 250000;

    for (;;) {
        Display *dpy = XOpenDisplay(NULL);

        if (!dpy && display) {
            char name[32];
            snprintf(name, sizeof(name), ":%s", display);
            setenv("DISPLAY", name, TRUE);
            dpy = XOpenDisplay(name);
        }
        if (dpy) {
            XSetIOErrorExitHandler(dpy, setup_io_error_exit, NULL);
            return dpy;
        }

        usleep(delay);
        if (delay < 4000000)
            delay *= 2;
    }
}

/*
 * Opens a second connection with an untrusted authorization. The SECURITY extension lets an untrusted (ssh -X) client
 * write a property on, and send an event to, an untrusted window only. A requestor window on this connection lets such
 * an owner answer pbproxy. Returns NULL if the server lacks SECURITY.
 */
static Display *
open_untrusted_display(Display *trusted, XSecurityAuthorization *authId)
{
    XSecurityAuthorizationAttributes attributes = { 0 };
    int major = 0, minor = 0;
    Display *dpy;

    if (!XSecurityQueryExtension(trusted, &major, &minor)) {
        xpbproxy_log(OS_LOG_TYPE_DEFAULT, "the server lacks SECURITY; fetching selections as a trusted client");
        return NULL;
    }

    Xauth *in = XSecurityAllocXauth();
    if (!in)
        return NULL;
    in->name = "MIT-MAGIC-COOKIE-1";
    in->name_length = (unsigned short)strlen(in->name);
    attributes.trust_level = XSecurityClientUntrusted;

    Xauth *out = XSecurityGenerateAuthorization(trusted, in, XSecurityTrustLevel, &attributes, authId);
    XSecurityFreeXauth(in);
    if (!out) {
        xpbproxy_log(OS_LOG_TYPE_ERROR, "could not generate an untrusted authorization");
        return NULL;
    }

    /* XSetAuthorization is process-wide. Only this thread opens displays, and it restores the default at once. */
    XSetAuthorization(out->name, out->name_length, out->data, out->data_length);
    dpy = XOpenDisplay(DisplayString(trusted));
    XSetAuthorization(NULL, 0, NULL, 0);
    XSecurityFreeXauth(out);
    if (dpy)
        XSetIOErrorExitHandler(dpy, setup_io_error_exit, NULL);

    if (!dpy) {
        xpbproxy_log(OS_LOG_TYPE_ERROR, "could not connect as an untrusted client");
        XSecurityRevokeAuthorization(trusted, *authId);
        *authId = 0;
    }
    return dpy;
}

int
xpbproxy_run(void)
{
    static dispatch_once_t once;

    dispatch_once(&once, ^{
        xpb_queue = dispatch_queue_create(BUNDLE_ID_PREFIX ".X11.pbproxy", DISPATCH_QUEUE_SERIAL);
        XSetErrorHandler(x_error_handler);
        XSetIOErrorHandler(setup_io_error_handler);
    });

    for (;;) {
        @autoreleasepool {
            Display *dpy;
            Display *untrustedDpy = NULL;
            XSecurityAuthorization authId = 0;
            dispatch_semaphore_t closed = dispatch_semaphore_create(0);
            __block BOOL started = NO;
            __block BOOL broke = NO;

            setup_connection_broke = NO;
            dpy = open_display();

            if ([NSUserDefaults.xquartzDefaults boolForKey:XQuartzPrefKeySyncPasteboardFromUntrustedClients])
                untrustedDpy = open_untrusted_display(dpy, &authId);

            dispatch_sync(xpb_queue, ^{
                XPBDisplay *trusted = [[XPBDisplay alloc] initWithDisplay:dpy queue:xpb_queue name:@"trusted"];
                XPBDisplay *untrusted = nil;
                if (untrustedDpy)
                    untrusted = [[XPBDisplay alloc] initWithDisplay:untrustedDpy queue:xpb_queue name:@"untrusted"];

                XPBSync *sync = [[XPBSync alloc] initWithDisplay:trusted requestorDisplay:untrusted];
                broke = setup_connection_broke || trusted.closed || untrusted.closed;
                if (!sync || broke) {
                    if (authId && !broke)
                        XSecurityRevokeAuthorization(dpy, authId);
                    [untrusted close];
                    [trusted close];
                    return;
                }
                sync.closedHandler = ^{
                    dispatch_semaphore_signal(closed);
                };
                current_sync = sync;
                [sync start];
                started = YES;
            });

            /* A connection that broke during setup gets a new session, as one that breaks later does. */
            if (!started && !broke) {
                xpbproxy_log(OS_LOG_TYPE_ERROR, "pbproxy cannot run on this X server");
                return EXIT_FAILURE;
            }
            if (!started) {
                sleep(1);
                continue;
            }

            dispatch_semaphore_wait(closed, DISPATCH_TIME_FOREVER);

            dispatch_sync(xpb_queue, ^{
                [current_sync stop];
                current_sync = nil;
            });
        }

        sleep(1);
    }
}

void
xpbproxy_drag(XPBDragPhase phase, int x, int y, CFArrayRef fileURLs)
{
    if (!xpb_queue)
        return;

    /* The queue runs later, and until then the answer of the last drag must not reach the Finder. */
    if (phase == XPBDragEnter)
        xpbproxy_drag_clear_accepting();

    NSArray<NSString *> *urls = [(__bridge NSArray<NSString *> *)fileURLs copy];

    dispatch_async(xpb_queue, ^{
        XPBSync *sync = current_sync;

        [sync dragPhase:phase x:x y:y fileURLs:urls];
        [sync.display drain];
    });
}

void
xpbproxy_reload_preferences(void)
{
    if (!xpb_queue)
        return;

    dispatch_async(xpb_queue, ^{
        [current_sync reloadPreferences];
        [current_sync.display drain];
    });
}
