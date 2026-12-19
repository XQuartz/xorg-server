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
#include "quartz.h"

static char dynamic_display_buf[16];
static int quartz_dummy_displayfd = -1;

void
QuartzSetDummyDisplayFD(int fd)
{
    quartz_dummy_displayfd = fd;
}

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

static void
CloseTempXtransConns(XtransConnInfo *conns, int count)
{
    if (!conns)
        return;
    for (int i = 0; i < count; i++) {
        if (conns[i])
            _XSERVTransClose(conns[i]);
    }
    free(conns);
}

Bool
StartListeningWithDynamicDisplay(void)
{
    int partial = 0;
    int count = 0;
    XtransConnInfo *conns = NULL;
    char port[20];

    if (NoListenAll == FALSE)
        return FALSE;

    if (displayfd >= 0 && !explicit_display) {
        /* Replicate CreateWellKnownSockets() dynamic display search */
        Bool found = FALSE;
        for (int d = 0; d < 65536 - X_TCP_PORT; d++) {
            snprintf(port, sizeof(port), "%d", d);
            partial = 0;
            count = 0;
            conns = NULL;

            if (_XSERVTransMakeAllCOTSServerListeners(port, &partial, &count, &conns) >= 0 &&
                !partial && count > 0) {
                snprintf(dynamic_display_buf, sizeof(dynamic_display_buf), "%d", d);
                display = dynamic_display_buf;
                LogSetDisplay();

                found = TRUE;
                break;
            }
            CloseTempXtransConns(conns, count);
            conns = NULL;
            count = 0;
        }

        if (!found && PartialNetwork) {
            for (int d = 0; d < 1024; d++) {
                snprintf(port, sizeof(port), "%d", d);
                partial = 0;
                count = 0;
                conns = NULL;

                if (_XSERVTransMakeAllCOTSServerListeners(port, &partial, &count, &conns) >= 0 &&
                    count > 0) {
                    snprintf(dynamic_display_buf, sizeof(dynamic_display_buf), "%d", d);
                    display = dynamic_display_buf;
                    LogSetDisplay();

                    found = TRUE;
                    break;
                }
                CloseTempXtransConns(conns, count);
                conns = NULL;
                count = 0;
            }
        }

        if (!found) {
            ErrorF("Failed to find an available display for -displayfd\n");
            return FALSE;
        }
    } else {
        /* Fixed display number (explicit :N or no displayfd) */
        snprintf(port, sizeof(port), "%d", atoi(display));
        if (_XSERVTransMakeAllCOTSServerListeners(port, &partial, &count, &conns) < 0 ||
            count <= 0 || (!PartialNetwork && partial)) {
            CloseTempXtransConns(conns, count);
            ErrorF("Failed to bind listening sockets for display %s\n", display);
            return FALSE;
        }
    }

    /* Acquire /tmp/.X<d>-lock now that display is chosen */
    NoListenAll = FALSE;
    LockServer();

    /* Register all created listening FDs synchronously on the X11 thread */
    for (int i = 0; i < count; i++) {
        int fd = _XSERVTransGetConnectionNumber(conns[i]);
        _XSERVTransSetOption(conns[i], TRANS_CLOSEONEXEC, 0);
        ListenOnOpenFD(fd, 0);
        if (!_XSERVTransIsLocal(conns[i]))
            DefineSelf(fd);
        FreeTempXtransConn(conns[i]);
    }
    free(conns);

    /* Record display in environment unless launchd already provided a socket path */
    if (!getenv("DISPLAY")) {
        char env_display[32];
        snprintf(env_display, sizeof(env_display), ":%s", display);
        setenv("DISPLAY", env_display, FALSE);
    }

    /* Close dummy /dev/null displayfd without writing if CLI did not supply -displayfd */
    if (quartz_dummy_displayfd >= 0) {
        if (displayfd == quartz_dummy_displayfd) {
            close(displayfd);
            displayfd = -1;
        } else {
            close(quartz_dummy_displayfd);
        }
        quartz_dummy_displayfd = -1;
    }

    /* Notify parent waiting on real -displayfd and/or SIGUSR1 */
    if (displayfd >= 0) {
        char out[16];
        int len = snprintf(out, sizeof(out), "%s\n", display);
        if (write(displayfd, out, len) != len) {
            ErrorF("Failed to write display number to displayfd %d\n", displayfd);
        }
        close(displayfd);
        displayfd = -1;
    }

    /* Apply host access rules for the active display */
    ResetHosts(display);
    NotifyParentProcess();
    return TRUE;
}
