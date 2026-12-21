#ifndef LAUNCHD_STARTX_GLUE_H
#define LAUNCHD_STARTX_GLUE_H

#include <stdbool.h>

/* Result of a launchd_startx check-in. */
enum XQuartzCheckInError {
    XQUARTZ_CHECKIN_SUCCESS = 0,
    XQUARTZ_CHECKIN_ERROR_OTHER,
    XQUARTZ_CHECKIN_ERROR_UNAVAILABLE, /* The LaunchAgent is not loaded. */
    XQUARTZ_CHECKIN_ERROR_TIMED_OUT,
    XQUARTZ_CHECKIN_ERROR_BUSY,        /* Another process already holds the DISPLAY socket. */
    XQUARTZ_CHECKIN_ERROR_UNSUPPORTED, /* launchd_startx is using the legacy flow for this app. */
};

/* Invoked on a global dispatch queue when the check-in completes.
 * On success, error is XQUARTZ_CHECKIN_SUCCESS, fd is a file descriptor with FD_CLOEXEC set, and path is a malloc'd
 * string (or NULL).
 * On failure, error is a nonzero XQUARTZ_CHECKIN_ERROR_* code, fd is -1, and error_message is a malloc'd string.
 * The callback takes ownership of fd, path, and error_message.
 */
typedef void (^XQuartzCheckInCompletion)(int fd, char *path, bool launched_for_client, enum XQuartzCheckInError error,
                                         char *error_message);

/* Asynchronously checks in with launchd_startx and returns immediately. */
void
XQuartzCheckInWithLaunchdStartx(unsigned timeout_seconds, XQuartzCheckInCompletion completion);

#endif
