/* app-main.m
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
#import "xpb-pasteboard.h"

#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Stubs */
char *display = NULL;

static void __attribute__((noreturn))
signal_handler(int sig)
{
    _exit(EXIT_SUCCESS);
}

static void *
run_thread(void *arg)
{
    exit(xpbproxy_run());
    return NULL;
}

int
main(int argc, const char *argv[])
{
    pthread_t thread;
    static dispatch_source_t hup;

    xpbproxy_is_standalone = YES;

    /* -pasteboard NAME syncs with a private pasteboard so tests leave the general pasteboard untouched. */
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "-pasteboard") == 0)
            xpbproxy_pasteboard_name = [[NSString alloc] initWithUTF8String:argv[++i]];
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    signal(SIGPIPE, SIG_IGN);

    /* SIGHUP reloads the preferences. */
    signal(SIGHUP, SIG_IGN);
    hup = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGHUP, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(hup, ^{
        xpbproxy_reload_preferences();
    });
    dispatch_resume(hup);

    /* The pasteboard work runs on the main thread, so the X11 work gets its own. */
    if (pthread_create(&thread, NULL, run_thread, NULL) != 0)
        return EXIT_FAILURE;

    CFRunLoopRun();
    return EXIT_SUCCESS;
}
