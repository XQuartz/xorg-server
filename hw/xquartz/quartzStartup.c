/**************************************************************
 *
 * Startup code for the Quartz Darwin X Server
 * Copyright (c) 2008-2012 Apple Inc. All rights reserved.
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

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <fcntl.h>
#include <unistd.h>
#include <CoreFoundation/CoreFoundation.h>
#include "X11Controller.h"
#include "X11Application.h"
#include "darwin.h"
#include "darwinEvents.h"
#include "quartz.h"
#include "opaque.h"
#include "extinit.h"
#include "micmap.h"

#include <assert.h>

#include <pthread.h>

int
dix_main(int argc, char **argv, char **envp);

struct arg {
    int argc;
    char **argv;
    char **envp;
    dispatch_semaphore_t runloop_ready;
};

_X_NORETURN
static void
server_thread(void *arg)
{
    struct arg args = *((struct arg *)arg);
    free(arg);
    XQuartzInitRunLoop();
    dispatch_semaphore_signal(args.runloop_ready);
    exit(dix_main(args.argc, args.argv, args.envp));
}

static pthread_t
create_thread(void *func, void *arg)
{
    pthread_attr_t attr;
    pthread_t tid;

    pthread_attr_init(&attr);
    pthread_attr_setscope(&attr, PTHREAD_SCOPE_SYSTEM);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (&pthread_attr_set_qos_class_np) {
        pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INTERACTIVE, 0);
    }
    pthread_create(&tid, &attr, func, arg);
    pthread_attr_destroy(&attr);

    return tid;
}

/* Starts the X11 Server thread. */
/* called from X11ApplicationMain() */
void
QuartzInitServer(int argc, char **argv, char **envp)
{
    int fd[2];

    /* The server must not run the PanoramiX operations. */
    noPanoramiXExtension = TRUE;

#ifdef COMPOSITE
    /* https://gitlab.freedesktop.org/xorg/xserver/-/issues/1409 */
    noCompositeExtension = TRUE;
#endif

    /* Defer socket creation until the X11 runloop is up via StartListeningWithDynamicDisplay() */
    NoListenAll = TRUE;
    PartialNetwork = TRUE;
    if (displayfd < 0) {
        int dummy_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (dummy_fd >= 0) {
            displayfd = dummy_fd;
            QuartzSetDummyDisplayFD(dummy_fd);
        }
    }

    // Make a pipe to pass events
    assert(pipe(fd) == 0);
    darwinEventReadFD = fd[0];
    darwinEventWriteFD = fd[1];
    fcntl(darwinEventReadFD, F_SETFL, O_NONBLOCK);
    fcntl(darwinEventWriteFD, F_SETFL, O_NONBLOCK);

    /* Ensure the FD handoff queue exists (suspended) before any handoffs can arrive */
    DarwinInitFDAddQueue();

    struct arg *args = (struct arg *)malloc(sizeof(struct arg));
    if (!args)
        FatalError("Could not allocate memory.\n");

    dispatch_semaphore_t runloop_ready = dispatch_semaphore_create(0);
    if (!runloop_ready)
        FatalError("Could not allocate semaphore.\n");

    args->argc = argc;
    args->argv = argv;
    args->envp = envp;
    args->runloop_ready = runloop_ready;

    if (!create_thread(server_thread, args)) {
        dispatch_release(runloop_ready);
        free(args);
        FatalError("can't create secondary thread\n");
    }

    /* Wait only for server_thread to capture its CFRunLoop before returning to AppKit. */
    dispatch_semaphore_wait(runloop_ready, DISPATCH_TIME_FOREVER);
    dispatch_release(runloop_ready);

    XQuartzPerformOnX11Thread(^{
        StartListeningWithDynamicDisplay();
        X11ApplicationStartPBProxy();
    });

    /* Block signals on the AppKit thread that the X11 expects to handle on its thread */
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGALRM);
#ifdef BUSFAULT
    sigaddset(&set, SIGBUS);
#endif
    pthread_sigmask(SIG_BLOCK, &set, NULL);
}
