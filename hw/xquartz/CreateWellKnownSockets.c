//
//  CreateWellKnownSockets.c
//  Xquartz
//
//  Created by John on 12/18/26.
//


#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <X11/Xos.h>
#include "os.h"
#include "opaque.h"

#define XSERV_t
#define TRANS_SERVER
#define TRANS_REOPEN
#include <X11/Xtrans/Xtrans.h>
#include <X11/Xtrans/Xtransint.h>

#include "darwinEvents.h"

extern const char *display;
extern int displayfd;
extern Bool NoListenAll;

static char dynamic_display_buf[16];

static void
FreeTempXtransConn(XtransConnInfo ci)
{
    if (!ci)
        return;
    free(ci->addr);
    free(ci->peeraddr);
    free(ci->port);
    free(ci);
}

Bool
StartListeningWithDynamicDisplay(void)
{
    int count = 0;
    XtransConnInfo *conns = NULL;
    char port[20];

    if(NoListenAll == FALSE)
        return FALSE;

    if (displayfd >= 0) {
        /* Replicate CreateWellKnownSockets() dynamic display search */
        Bool found = FALSE;
        for (int d = 0; d < 65535; d++) {
            snprintf(port, sizeof(port), "%d", d);
            count = 0;
            conns = NULL;

            if (_XSERVTransMakeAllCOTSServerListeners(port, &count, &count, &conns) >= 0 && count > 0) {
                /* Verify all requested transports bound cleanly; if partial, close and try next */
                snprintf(dynamic_display_buf, sizeof(dynamic_display_buf), "%d", d);
                display = dynamic_display_buf;

                found = TRUE;
                break;
            }
        }

        if (!found) {
            ErrorF("Failed to find an available display for -displayfd\n");
            return FALSE;
        }
    } else {
        /* Fixed display number (already locked in OsInit) */
        snprintf(port, sizeof(port), "%s", display);
        if (_XSERVTransMakeAllCOTSServerListeners(port, &count, &count, &conns) < 0 || count <= 0) {
            ErrorF("Failed to bind listening sockets for display %s\n", display);
            return FALSE;
        }
    }

    /* Acquire /tmp/.X<d>-lock now that display is chosen */
    LockServer();

    /* Register all created listening FDs with DIX/OS */
    for (int i = 0; i < count; i++) {
        int fd = _XSERVTransGetConnectionNumber(conns[i]);
        //ListenOnOpenFD(fd, 0);
        DarwinListenOnOpenFD(fd);
        FreeTempXtransConn(conns[i]);
    }
    free(conns);

    /* Notify parent waiting on -displayfd */
    if (displayfd >= 0) {
        char out[16];
        int len = snprintf(out, sizeof(out), "%s\n", display);
        if (write(displayfd, out, len) != len) {
            ErrorF("Failed to write display number to displayfd %d\n", displayfd);
        }
        close(displayfd);
        displayfd = -1;
    }
    NoListenAll = FALSE;

    /* Apply host access rules for the active display */
    ResetHosts(display);
    return TRUE;
}