/* C bridge to the XQuartzInit check-in API for X11.bin. */

#import <XQuartzInit/XQuartzInit.h>

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "launchd_startx_glue.h"

void
XQuartzCheckInWithLaunchdStartx(unsigned timeout_seconds, XQuartzCheckInCompletion completion)
{
    /* Compiled without ARC; copying the outer completionHandler block copies completion as well. */
    [XQICheckIn checkInWithTimeout:timeout_seconds
                 completionHandler:^(XQICheckIn *checkIn, NSError *checkInError) {
        @autoreleasepool {
            if (checkIn != nil) {
                /* NSFileHandle closes its descriptor on deallocation, so duplicate it for the callback. Start above
                 * STDERR_FILENO so posix_spawn file actions never collide with stdio descriptors.
                 */
                int copy = fcntl(checkIn.displaySocket.fileDescriptor, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);

                if (copy >= 0) {
                    const char *path_utf8 = checkIn.displaySocketPath.UTF8String;
                    char *path = path_utf8 ? strdup(path_utf8) : NULL;

                    completion(copy, path, checkIn.launchedForClient, XQUARTZ_CHECKIN_SUCCESS, NULL);
                }
                else {
                    completion(-1, NULL, false, XQUARTZ_CHECKIN_ERROR_OTHER,
                               strdup("Failed to duplicate the DISPLAY socket."));
                }
                return;
            }

            enum XQuartzCheckInError error = XQUARTZ_CHECKIN_ERROR_OTHER;

            if ([checkInError.domain isEqualToString:XQIErrorDomain]) {
                switch ((XQIErrorCode)checkInError.code) {
                case XQIErrorUnavailable:
                    error = XQUARTZ_CHECKIN_ERROR_UNAVAILABLE;
                    break;
                case XQIErrorTimedOut:
                    error = XQUARTZ_CHECKIN_ERROR_TIMED_OUT;
                    break;
                case XQIErrorBusy:
                    error = XQUARTZ_CHECKIN_ERROR_BUSY;
                    break;
                case XQIErrorUnsupported:
                    error = XQUARTZ_CHECKIN_ERROR_UNSUPPORTED;
                    break;
                default:
                    break;
                }
            }
            completion(-1, NULL, false, error,
                       strdup(checkInError.localizedDescription.UTF8String ?: "Unknown error."));
        }
    }];
}
