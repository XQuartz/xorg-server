/* main.c -- X application launcher
 * Copyright (c) 2007 Jeremy Huddleston
 * Copyright (c) 2007-2012 Apple Inc. All rights reserved.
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

#include <CoreFoundation/CoreFoundation.h>

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <errno.h>
#include <X11/Xdefs.h>
#include <X11/Xfuncproto.h>

#include <assert.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <signal.h>
#include <spawn.h>
#include <pthread.h>
#include <os/log.h>
#include <crt_externs.h>
#include <sys/wait.h>

#include <dispatch/dispatch.h>

#include <sys/socket.h>
#include <sys/un.h>

#include <fcntl.h>

#include <mach/mach.h>
#include <mach/mach_error.h>
#include <servers/bootstrap.h>
#include "launchd_startx_glue.h"
#include "mach_startup.h"
#include "mach_startupServer.h"

#include <asl.h>

/* From darwinEvents.c ... but don't want to pull in all the server cruft */
void
DarwinListenOnOpenFD(int fd);

/* Called from X11Controller.m, declared in X11Application.h */
void
X11SessionServerReady(void);

extern aslclient aslc;

/* Ditto, from os/log.c */
extern void
ErrorF(const char *f, ...) _X_ATTRIBUTE_PRINTF(1, 2);
extern void
FatalError(const char *f, ...) _X_ATTRIBUTE_PRINTF(1, 2) _X_NORETURN;

extern int noPanoramiXExtension;

#ifdef COMPOSITE
extern Bool noCompositeExtension;
#endif

#define DEFAULT_CLIENT X11BINDIR "/xterm"
#define DEFAULT_STARTX X11BINDIR "/startx -- " X11BINDIR "/Xquartz"
#define DEFAULT_SHELL  "/bin/sh"

/* An on-demand launchd_startx job can take several seconds to respond. */
#define CHECKIN_TIMEOUT_SECONDS 20
/* Grace period to wait for the Xquartz stub after startx exits. A startx_script that hands off the server to another
 * process exits with status 0, so it gets a longer window.
 */
#define STARTX_FAILED_GRACE_SECONDS 2
#define STARTX_HANDOFF_GRACE_SECONDS 30

#define _STRINGIZE(s) #s
#define STRINGIZE(s) _STRINGIZE(s)

#ifndef XSERVER_VERSION
#define XSERVER_VERSION "?"
#endif

static char __crashreporter_info_buff__[4096] = { 0 };
static const char *__crashreporter_info__ __attribute__((__used__)) =
    &__crashreporter_info_buff__[0];
// This line just tells the linker to never strip this symbol (such as for space optimization)
asm (".desc ___crashreporter_info__, 0x10");

static const char *__crashreporter_info__base =
    "X.Org X Server " XSERVER_VERSION;

char *bundle_id_prefix = NULL;
static char *server_bootstrap_name = NULL;

#define DEBUG 1

/* This is in quartzStartup.c */
int
server_main(int argc, char **argv, char **envp);

static char *
command_from_prefs(const char *key, const char *default_value);
static char **
copy_environ(void);

static char *pref_app_to_run;
static char *pref_login_shell;
static char *pref_startx_script;


/*** Mach-O IPC Stuffs ***/

union MaxMsgSize {
    union __RequestUnion__mach_startup_subsystem req;
    union __ReplyUnion__mach_startup_subsystem rep;
};

static mach_port_t
checkin_or_register(char *bname)
{
    kern_return_t kr;
    mach_port_t mp;

    /* If we're started by launchd or the old mach_init */
    kr = bootstrap_check_in(bootstrap_port, bname, &mp);
    if (kr == KERN_SUCCESS)
        return mp;

    /* We probably were not started by launchd or the old mach_init */
    kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &mp);
    if (kr != KERN_SUCCESS) {
        ErrorF("mach_port_allocate(): %s\n", mach_error_string(kr));
        exit(EXIT_FAILURE);
    }

    kr = mach_port_insert_right(
        mach_task_self(), mp, mp, MACH_MSG_TYPE_MAKE_SEND);
    if (kr != KERN_SUCCESS) {
        ErrorF("mach_port_insert_right(): %s\n", mach_error_string(kr));
        exit(EXIT_FAILURE);
    }

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" // bootstrap_register
#endif
    kr = bootstrap_register(bootstrap_port, bname, mp);
#ifdef __clang__
#pragma clang diagnostic pop
#endif

    if (kr != KERN_SUCCESS) {
        ErrorF("bootstrap_register(): %s\n", mach_error_string(kr));
        exit(EXIT_FAILURE);
    }

    return mp;
}

/*** $DISPLAY handoff ***/
static int
accept_fd_handoff(int connected_fd)
{
    int launchd_fd;

    char databuf[] = "display";
    struct iovec iov[1];

    union {
        struct cmsghdr hdr;
        char bytes[CMSG_SPACE(sizeof(int))];
    } buf;

    struct msghdr msg;
    struct cmsghdr *cmsg;

    iov[0].iov_base = databuf;
    iov[0].iov_len = sizeof(databuf);

    msg.msg_iov = iov;
    msg.msg_iovlen = 1;
    msg.msg_control = buf.bytes;
    msg.msg_controllen = sizeof(buf);
    msg.msg_name = 0;
    msg.msg_namelen = 0;
    msg.msg_flags = 0;

    cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));

    msg.msg_controllen = cmsg->cmsg_len;

    *((int *)CMSG_DATA(cmsg)) = -1;

    if (recvmsg(connected_fd, &msg, 0) < 0) {
        ErrorF(
            "X11.app: Error receiving $DISPLAY file descriptor.  recvmsg() error: %s\n",
            strerror(errno));
        return -1;
    }

    launchd_fd = *((int *)CMSG_DATA(cmsg));

    return launchd_fd;
}

typedef struct {
    int fd;
    string_t filename;
} socket_handoff_t;

/* This thread accepts an incoming connection and hands off the file
 * descriptor for the new connection to accept_fd_handoff()
 */
static void
socket_handoff(socket_handoff_t *handoff_data)
{

    int launchd_fd = -1;
    int connected_fd;

    /* Now actually get the passed file descriptor from this connection
     * If we encounter an error, keep listening.
     */
    while (launchd_fd == -1) {
        connected_fd = accept(handoff_data->fd, NULL, NULL);
        if (connected_fd == -1) {
            ErrorF(
                "X11.app: Failed to accept incoming connection on socket (fd=%d): %s\n",
                handoff_data->fd, strerror(errno));
            sleep(2);
            continue;
        }

        launchd_fd = accept_fd_handoff(connected_fd);
        if (launchd_fd == -1)
            ErrorF(
                "X11.app: Error receiving $DISPLAY file descriptor, no descriptor received?  Waiting for another connection.\n");

        close(connected_fd);
    }

    close(handoff_data->fd);
    unlink(handoff_data->filename);
    free(handoff_data);

    ErrorF(
        "X11.app Handing off fd to server thread via DarwinListenOnOpenFD(%d)\n",
        launchd_fd);
    DarwinListenOnOpenFD(launchd_fd);

}

static int
create_socket(char *filename_out)
{
    struct sockaddr_un servaddr_un;
    struct sockaddr *servaddr;
    socklen_t servaddr_len;
    int ret_fd;
    size_t try, try_max;

    for (try = 0, try_max = 5; try < try_max; try++) {
        tmpnam(filename_out);

        /* Setup servaddr_un */
        memset(&servaddr_un, 0, sizeof(struct sockaddr_un));
        servaddr_un.sun_family = AF_UNIX;
        strlcpy(servaddr_un.sun_path, filename_out,
                sizeof(servaddr_un.sun_path));

        servaddr = (struct sockaddr *)&servaddr_un;
        servaddr_len = sizeof(struct sockaddr_un) -
                       sizeof(servaddr_un.sun_path) + strlen(filename_out);

        ret_fd = socket(PF_UNIX, SOCK_STREAM, 0);
        if (ret_fd == -1) {
            ErrorF(
                "X11.app: Failed to create socket (try %d / %d): %s - %s\n",
                (int)try + 1, (int)try_max, filename_out, strerror(errno));
            continue;
        }

        if (bind(ret_fd, servaddr, servaddr_len) != 0) {
            ErrorF("X11.app: Failed to bind socket: %d - %s\n", errno,
                   strerror(
                       errno));
            close(ret_fd);
            return 0;
        }

        if (listen(ret_fd, 10) != 0) {
            ErrorF("X11.app: Failed to listen to socket: %s - %d - %s\n",
                   filename_out, errno, strerror(
                       errno));
            close(ret_fd);
            return 0;
        }

#ifdef DEBUG
        ErrorF("X11.app: Listening on socket for fd handoff:  (%d) %s\n",
               ret_fd,
               filename_out);
#endif

        return ret_fd;
    }

    return 0;
}

static int launchd_socket_handed_off = 0;

/* State shared between the check-in callback, startup queue, and main thread, guarded by session_lock:
 *  - session_display_fd / session_display_path: DISPLAY socket received from launchd_startx before server startup.
 *  - server_start_requested: set when the Xquartz stub asks us to start the server (confirming startx reached it).
 *  - session_checkin_pending / session_server_ready: gate launching app_to_run until both events have occurred.
 */
static pthread_mutex_t session_lock = PTHREAD_MUTEX_INITIALIZER;
static int session_display_fd = -1;
static char *session_display_path = NULL;
static atomic_int server_start_requested = 0;
static bool session_checkin_pending = false; /* Waiting for launchd_startx check-in to complete. */
static bool session_server_ready = false;

/* Nonzero while we still need to launch app_to_run once the server is ready. */
static atomic_int run_client_when_ready = 0;

/* Snapshot of environ for app_to_run, captured in do_start_x11_server() before server threads call setenv().
 * Guarded by session_lock.
 */
static char **session_client_env = NULL;

/* Session startup threads log via os_log because ErrorF() is not synchronized until the server opens its log. */
static os_log_t
session_log_handle(void)
{
    static dispatch_once_t once;
    static os_log_t log;

    dispatch_once(&once, ^ {
                      log = os_log_create(server_bootstrap_name ?: BUNDLE_ID_PREFIX ".X11", "session");
                  });

    return log;
}

#define session_log(...)       os_log(session_log_handle(), __VA_ARGS__)
#define session_log_error(...) os_log_error(session_log_handle(), __VA_ARGS__)

/* Stash the DISPLAY socket for the server, or hand it off immediately if the server has already started. Takes
 * ownership of path.
 */
static void
session_publish_display(int fd, char *path)
{
    pthread_mutex_lock(&session_lock);
    if (!atomic_load(&server_start_requested)) {
        session_display_fd = fd;
        session_display_path = path;
        fd = -1;
        path = NULL;
    }
    pthread_mutex_unlock(&session_lock);

    if (fd != -1) {
        session_log("Server already started; handing off the DISPLAY socket (fd %d)", fd);
        DarwinListenOnOpenFD(fd);
        free(path);
    }
}

/* Claim the DISPLAY socket for server startup. Returns false if the server was already started. */
static bool
session_take_display(int *fd, char **path)
{
    bool first;

    pthread_mutex_lock(&session_lock);
    first = !atomic_exchange(&server_start_requested, 1);
    *fd = session_display_fd;
    *path = session_display_path;
    session_display_fd = -1;
    session_display_path = NULL;
    pthread_mutex_unlock(&session_lock);

    return first;
}

/* Without a launchd socket, use the display name from the server arguments so children (pbproxy, app_to_run) connect
 * to it.
 */
static void
set_display_from_args(string_array_t argv, mach_msg_type_number_t argc)
{
    mach_msg_type_number_t arg;

    for (arg = 1; arg < argc; arg++) {
        if (argv[arg][0] == ':') {
            ErrorF("X11.app: Setting DISPLAY to %s\n", argv[arg]);
            setenv("DISPLAY", argv[arg], 1);
            return;
        }
    }

    ErrorF("X11.app: No display name in arguments; unsetting DISPLAY\n");
    unsetenv("DISPLAY");
}

kern_return_t
do_request_fd_handoff_socket(mach_port_t port, string_t filename)
{
    socket_handoff_t *handoff_data;

    launchd_socket_handed_off = 1;

    handoff_data = (socket_handoff_t *)calloc(1, sizeof(socket_handoff_t));
    if (!handoff_data) {
        ErrorF("X11.app: Error allocating memory for handoff_data\n");
        return KERN_FAILURE;
    }

    handoff_data->fd = create_socket(handoff_data->filename);
    if (!handoff_data->fd) {
        free(handoff_data);
        return KERN_FAILURE;
    }

    strlcpy(filename, handoff_data->filename, STRING_T_SIZE);

    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT,
                                             0), ^ {
                       socket_handoff(handoff_data);
                   });

#ifdef DEBUG
    ErrorF(
        "X11.app: Thread created for handoff.  Returning success to tell caller to connect and push the fd.\n");
#endif

    return KERN_SUCCESS;
}

kern_return_t
do_request_pid(mach_port_t port, int *my_pid)
{
    *my_pid = getpid();
    return KERN_SUCCESS;
}

/*** Server Startup ***/
kern_return_t
do_start_x11_server(mach_port_t port, string_array_t argv,
                    mach_msg_type_number_t argvCnt,
                    string_array_t envp,
                    mach_msg_type_number_t envpCnt)
{
    /* And now back to char ** */
    char **_argv = alloca((argvCnt + 1) * sizeof(char *));
    char **_envp = alloca((envpCnt + 1) * sizeof(char *));
    size_t i;
    int display_fd;
    char *display_path;

    /* Start the server only once; a second request would re-enter server_main() inside the nested run loop. */
    if (!session_take_display(&display_fd, &display_path)) {
        ErrorF("X11.app: Server already started; ignoring duplicate start request\n");
        return KERN_FAILURE;
    }

    if (display_fd != -1) {
        /* Hand off the DISPLAY socket from launchd_startx to the server. */
        if (display_path)
            setenv("DISPLAY", display_path, 1);
        else
            set_display_from_args(argv, argvCnt);
        launchd_socket_handed_off = 1;
        ErrorF("X11.app: Server listening on DISPLAY socket (fd %d)\n", display_fd);
        DarwinListenOnOpenFD(display_fd);
    }
    else if (!launchd_socket_handed_off) {
        set_display_from_args(argv, argvCnt);
    }
    free(display_path);

    if (atomic_load(&run_client_when_ready)) {
        char **client_env = copy_environ();

        pthread_mutex_lock(&session_lock);
        session_client_env = client_env;
        pthread_mutex_unlock(&session_lock);
    }

    ErrorF("X11.app: do_start_x11_server(): argc=%d\n", argvCnt);
    for (i = 0; i < argvCnt; i++) {
        _argv[i] = argv[i];
        ErrorF("\targv[%u] = %s\n", (unsigned)i, argv[i]);
    }
    _argv[argvCnt] = NULL;

    for (i = 0; i < envpCnt; i++) {
        _envp[i] = envp[i];
    }
    _envp[envpCnt] = NULL;

    if (server_main(argvCnt, _argv, _envp) == 0)
        return KERN_SUCCESS;
    else
        return KERN_FAILURE;
}

/*** Session startup ***/

/* Copy environ so the startup thread does not race with setenv()/unsetenv() calls in the server. */
static char **
copy_environ(void)
{
    char **env = *_NSGetEnviron();
    size_t count, i;
    char **copy;

    for (count = 0; env && env[count]; count++) ;

    copy = calloc(count + 1, sizeof(char *));
    if (!copy)
        FatalError("X11.app: Memory allocation failure\n");

    for (i = 0; i < count; i++) {
        copy[i] = strdup(env[i]);
        if (!copy[i])
            FatalError("X11.app: Memory allocation failure\n");
    }

    return copy;
}

static void
free_environ(char **env)
{
    size_t i;

    for (i = 0; env[i]; i++)
        free(env[i]);
    free(env);
}

/* Run command via the login shell with /dev/null on stdin, inheriting only stdout and stderr. Returns the child PID,
 * or -1 on error.
 */
static pid_t
spawn_in_shell(const char *command, char *const *envp)
{
    char *const newargv[] = { pref_login_shell, (char *)"-c", (char *)command, NULL };
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t actions;
    sigset_t default_signals, no_signals;
    pid_t pid = -1;
    int err;
    int i;

    session_log("Launching %{public}s:", command);
    for (i = 0; newargv[i]; i++) {
        session_log("\targv[%d] = %{public}s", i, newargv[i]);
    }

    err = posix_spawnattr_init(&attr);
    if (err != 0) {
        session_log_error("posix_spawnattr_init failed: %{public}s", strerror(err));
        return -1;
    }

    err = posix_spawn_file_actions_init(&actions);
    if (err != 0) {
        session_log_error("posix_spawn_file_actions_init failed: %{public}s", strerror(err));
        posix_spawnattr_destroy(&attr);
        return -1;
    }

    /* Reset SIGPIPE and the signal mask so the session does not inherit the server's signal disposition. */
    sigemptyset(&default_signals);
    sigaddset(&default_signals, SIGPIPE);
    sigemptyset(&no_signals);

    err = posix_spawnattr_setsigdefault(&attr, &default_signals);
    if (err == 0)
        err = posix_spawnattr_setsigmask(&attr, &no_signals);
    if (err == 0)
        err = posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF |
                                       POSIX_SPAWN_SETSIGMASK);
    if (err == 0)
        err = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    if (err == 0)
        err = posix_spawn_file_actions_addinherit_np(&actions, STDOUT_FILENO);
    if (err == 0)
        err = posix_spawn_file_actions_addinherit_np(&actions, STDERR_FILENO);
    if (err == 0)
        err = posix_spawnp(&pid, newargv[0], &actions, &attr, newargv, envp);

    if (err != 0) {
        session_log_error("Couldn't spawn %{public}s: %{public}s", newargv[0], strerror(err));
        pid = -1;
    }

    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);

    return pid;
}

/* Wait for a child process and log its exit status. Returns the waitpid() status, or -1 on error. */
static int
reap_child(pid_t pid, const char *command)
{
    int status;

    while (waitpid(pid, &status, 0) == -1) {
        if (errno != EINTR) {
            session_log_error("waitpid(%d) failed: %{public}s", (int)pid, strerror(errno));
            return -1;
        }
    }

    if (WIFEXITED(status))
        session_log("%{public}s exited with status %d", command, WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        session_log("%{public}s was killed by signal %d", command, WTERMSIG(status));

    return status;
}

/* Alert the user that startx exited before starting the X server. status is from waitpid(), or -1. */
static void
show_startx_failure(const char *command, int status)
{
    CFStringRef header = CFSTR("XQuartz could not start the X server.");
    CFStringRef cfcommand = CFStringCreateWithCString(NULL, command, kCFStringEncodingUTF8);
    CFStringRef cause;
    CFStringRef message;

    if (status != -1 && WIFEXITED(status))
        cause = CFStringCreateWithFormat(NULL, NULL, CFSTR("exited with status %d"), WEXITSTATUS(status));
    else if (status != -1 && WIFSIGNALED(status))
        cause = CFStringCreateWithFormat(NULL, NULL, CFSTR("was killed by signal %d"), WTERMSIG(status));
    else
        cause = CFSTR("ended");

    message = CFStringCreateWithFormat(NULL, NULL,
                                       CFSTR("The command \"%@\" %@ before starting the X server. "
                                             "Check the system log for its output."),
                                       cfcommand ? cfcommand : CFSTR("startx_script"), cause);

    CFUserNotificationDisplayAlert(0, kCFUserNotificationStopAlertLevel, NULL, NULL, NULL, header, message,
                                   CFSTR("OK"), NULL, NULL, NULL);

    if (message)
        CFRelease(message);
    if (cause)
        CFRelease(cause);
    if (cfcommand)
        CFRelease(cfcommand);
}

/* startx exited. If the Xquartz stub does not connect within the grace period, alert the user on the main thread and
 * quit so the DISPLAY socket is released.
 */
static void
startx_exited(const char *command, int status)
{
    char *failed_command;
    int grace = (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0) ? STARTX_HANDOFF_GRACE_SECONDS
                                                                               : STARTX_FAILED_GRACE_SECONDS;

    if (atomic_load(&server_start_requested))
        return;

    /* A startx script that backgrounds the server can exit before the stub connects. */
    failed_command = strdup(command);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, grace * NSEC_PER_SEC), dispatch_get_main_queue(), ^ {
                       if (!atomic_load(&server_start_requested)) {
                           show_startx_failure(failed_command ? failed_command : "startx_script", status);
                           exit(EXIT_FAILURE);
                       }
                       free(failed_command);
                   });
}

/* Run command in the login shell and reap it via a dispatch source so no thread blocks in waitpid().
 * Returns false if spawning failed.
 */
static bool
run_in_shell(const char *command, char *const *envp, dispatch_queue_t queue, bool is_startx)
{
    pid_t pid;
    char *name;
    dispatch_source_t source;

    name = strdup(command);
    if (!name) {
        session_log_error("Memory allocation failure");
        return false;
    }

    pid = spawn_in_shell(command, envp);
    if (pid == -1) {
        free(name);
        return false;
    }

    source = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, pid, DISPATCH_PROC_EXIT, queue);
    assert(source);

    dispatch_source_set_event_handler(source, ^ {
                                          int status = reap_child(pid, name);

                                          if (is_startx)
                                              startx_exited(name, status);
                                          dispatch_source_cancel(source);
                                      });
    dispatch_source_set_cancel_handler(source, ^ {
                                           free(name);
                                           dispatch_release(source);
                                       });
    dispatch_resume(source);
    return true;
}

/* Launch app_to_run once both the server is ready and the check-in has completed (which tells us whether a client
 * triggered the launch, in which case we skip app_to_run). Whichever event arrives second triggers the launch.
 */
static void
session_run_client_if_ready(void)
{
    char **client_env = NULL;

    pthread_mutex_lock(&session_lock);
    if (session_server_ready && !session_checkin_pending) {
        client_env = session_client_env;
        session_client_env = NULL;
    }
    pthread_mutex_unlock(&session_lock);

    if (!client_env) {
        return;
    }
    if (atomic_exchange(&run_client_when_ready, 0)) {
        run_in_shell(pref_app_to_run, client_env, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), false);
    }
    free_environ(client_env);
}

/* Handle the launchd_startx check-in result. On success, stash the socket for the server or hand it off if the server
 * is already running. On failure, the server falls back to the display name passed by the Xquartz stub.
 */
static void
checkin_completed(int fd, char *path, bool launched_for_client, enum XQuartzCheckInError error, char *message)
{
    if (error != XQUARTZ_CHECKIN_SUCCESS) {
        /* After a timeout, launchd_startx may still treat this process as the holder even though we are not serving
         * the socket.
         */
        switch (error) {
        case XQUARTZ_CHECKIN_ERROR_BUSY:
            session_log("Another process holds the DISPLAY socket; this server will use its own display");
            break;
        case XQUARTZ_CHECKIN_ERROR_TIMED_OUT:
            session_log_error("Timed out waiting for launchd_startx; clients connecting to the DISPLAY socket may "
                              "hang: %{public}s", message ?: "unknown error");
            break;
        default:
            session_log_error("Check-in with launchd_startx failed: %{public}s", message ?: "unknown error");
            break;
        }
        free(message);
    }
    else {
        session_log("Received DISPLAY socket from launchd_startx (fd %d, path %{public}s)", fd, path ?: "unknown");

        if (launched_for_client) {
            atomic_store(&run_client_when_ready, 0);
        }
        session_publish_display(fd, path);
    }

    pthread_mutex_lock(&session_lock);
    session_checkin_pending = false;
    pthread_mutex_unlock(&session_lock);
    session_run_client_if_ready();
}

/* Runs on the startup queue so the Mach IPC thread stays unblocked.
 * envp is main()'s environment; session_env is the environment inherited by the session.
 */
static void
startup_trigger(int argc, char **argv, char **envp, char **session_env, dispatch_queue_t queue)
{
    char **startx_env;
    size_t count, i, j;

    /* Take care of the case where we're called like a normal DDX */
    if (argc > 1 && argv[1][0] == ':') {
        kern_return_t kr;
        mach_port_t mp;
        string_array_t newenvp;
        string_array_t newargv;

        /* We need to count envp */
        int envpc;
        for (envpc = 0; envp[envpc]; envpc++) ;

        /* The caller runs its own clients. */
        atomic_store(&run_client_when_ready, 0);
        pthread_mutex_lock(&session_lock);
        session_checkin_pending = false;
        pthread_mutex_unlock(&session_lock);

        /* We have fixed-size string lengths due to limitations in IPC,
         * so we need to copy our argv and envp.
         */
        newargv = (string_array_t)calloc(argc > 0 ? argc : 1, sizeof(string_t));
        newenvp = (string_array_t)calloc(envpc > 0 ? envpc : 1, sizeof(string_t));

        if (!newargv || !newenvp) {
            free(newargv);
            free(newenvp);
            session_log_error("Memory allocation failure");
            return;
        }

        for (i = 0; i < argc; i++) {
            strlcpy(newargv[i], argv[i], STRING_T_SIZE);
        }
        for (i = 0; i < envpc; i++) {
            strlcpy(newenvp[i], envp[i], STRING_T_SIZE);
        }

        kr = bootstrap_look_up(bootstrap_port, server_bootstrap_name, &mp);
        if (kr != KERN_SUCCESS) {
            free(newargv);
            free(newenvp);
            session_log_error("bootstrap_look_up(%{public}s): %{public}s", server_bootstrap_name,
                              bootstrap_strerror(kr));
            return;
        }

        kr = start_x11_server(mp, newargv, argc, newenvp, envpc);
        if (kr != KERN_SUCCESS)
            session_log_error("start_x11_server: %{public}s", mach_error_string(kr));
        mach_port_deallocate(mach_task_self(), mp);
        free(newargv);
        free(newenvp);
        return;
    }

    /* Check in for the DISPLAY socket without blocking startx. The server takes the socket if it arrives first;
     * otherwise the callback hands it to the running server.
     */
    XQuartzCheckInWithLaunchdStartx(CHECKIN_TIMEOUT_SECONDS,
                                    ^(int fd, char *path, bool launched_for_client,
                                      enum XQuartzCheckInError error, char *message) {
                                        checkin_completed(fd, path, launched_for_client, error, message);
                                    });

    if (atomic_load(&server_start_requested)) {
        session_log("Server already started; skipping startx.");
        return;
    }

    /* Start the server without inheriting an external DISPLAY so startx selects its own. */
    session_log("Starting X server.");

    for (count = 0; session_env[count]; count++) ;

    startx_env = calloc(count + 1, sizeof(char *));
    if (!startx_env) {
        session_log_error("Memory allocation failure");
        startx_exited(pref_startx_script, -1);
        return;
    }

    for (i = 0, j = 0; i < count; i++) {
        if (strncmp(session_env[i], "DISPLAY=", 8) != 0)
            startx_env[j++] = session_env[i];
    }

    if (!run_in_shell(pref_startx_script, startx_env, queue, true))
        startx_exited(pref_startx_script, -1);
    free(startx_env);
}

/* Called on the main thread once the server is ready. Launches app_to_run with the server's DISPLAY. */
void
X11SessionServerReady(void)
{
    pthread_mutex_lock(&session_lock);
    session_server_ready = true;
    pthread_mutex_unlock(&session_lock);
    session_run_client_if_ready();
}

typedef struct {
    int argc;
    char **argv;
    char **envp;
    char **session_env;
} startup_params_t;

/* Start the session on a private serial queue so the main thread remains free to service Mach IPC when the Xquartz
 * stub spawned by startx connects.
 */
static void
launch_session(int argc, char **argv, char **envp)
{
    startup_params_t *params;
    dispatch_queue_t queue;

    pref_app_to_run = command_from_prefs("app_to_run", DEFAULT_CLIENT);
    assert(pref_app_to_run);

    pref_login_shell = command_from_prefs("login_shell", DEFAULT_SHELL);
    assert(pref_login_shell);

    pref_startx_script = command_from_prefs("startx_script", DEFAULT_STARTX);
    assert(pref_startx_script);

    atomic_store(&run_client_when_ready, 1);
    pthread_mutex_lock(&session_lock);
    session_checkin_pending = true;
    pthread_mutex_unlock(&session_lock);

    params = calloc(1, sizeof(*params));
    assert(params);
    params->argc = argc;
    params->argv = argv;
    params->envp = envp;
    params->session_env = copy_environ();

    queue = dispatch_queue_create(BUNDLE_ID_PREFIX ".X11.startup", DISPATCH_QUEUE_SERIAL);
    assert(queue);

    dispatch_async(queue, ^ {
                       startup_trigger(params->argc, params->argv, params->envp, params->session_env, queue);

                       free_environ(params->session_env);
                       free(params);
                   });
    dispatch_release(queue);
}

/** Setup the environment we want our child processes to inherit */
static void
ensure_path(const char *dir)
{
    char buf[1024], *temp;

    /* Make sure /usr/X11/bin is in the $PATH */
    temp = getenv("PATH");
    if (temp == NULL || temp[0] == 0) {
        snprintf(buf, sizeof(buf),
                 "/bin:/sbin:/usr/bin:/usr/sbin:/usr/local/bin:%s",
                 dir);
        setenv("PATH", buf, TRUE);
    }
    else if (strnstr(temp, X11BINDIR, sizeof(temp)) == NULL) {
        snprintf(buf, sizeof(buf), "%s:%s", temp, dir);
        setenv("PATH", buf, TRUE);
    }
}

static void
setup_console_redirect(const char *bundle_id)
{
    char *asl_sender;
    char *asl_facility;

    asprintf(&asl_sender, "%s.server", bundle_id);
    assert(asl_sender);

    asl_facility = strdup(bundle_id);
    assert(asl_facility);
    if (strcmp(asl_facility + strlen(asl_facility) - 4, ".X11") == 0)
        asl_facility[strlen(asl_facility) - 4] = '\0';

    assert(aslc = asl_open(asl_sender, asl_facility, ASL_OPT_NO_DELAY));
    free(asl_sender);
    free(asl_facility);

    asl_set_filter(aslc, ASL_FILTER_MASK_UPTO(ASL_LEVEL_WARNING));

    asl_log_descriptor(aslc, NULL, ASL_LEVEL_INFO, STDOUT_FILENO, ASL_LOG_DESCRIPTOR_WRITE);
    asl_log_descriptor(aslc, NULL, ASL_LEVEL_NOTICE, STDERR_FILENO, ASL_LOG_DESCRIPTOR_WRITE);
}

static void
setup_env(void)
{
    char *temp;
    const char *pds = NULL;
    const char *disp = getenv("DISPLAY");
    size_t len;

    /* Pass on our prefs domain to startx and its inheritors (mainly for
     * quartz-wm and the Xquartz stub's MachIPC)
     */
    CFBundleRef bundle = CFBundleGetMainBundle();
    if (bundle) {
        CFStringRef pd = CFBundleGetIdentifier(bundle);
        if (pd) {
            pds = CFStringGetCStringPtr(pd, 0);
        }
    }

    /* fallback to hardcoded value if we can't discover it */
    if (!pds) {
        pds = BUNDLE_ID_PREFIX ".X11";
    }

    setup_console_redirect(pds);

    server_bootstrap_name = strdup(pds);
    if (!server_bootstrap_name) {
        ErrorF("X11.app: Memory allocation error.\n");
        exit(1);
    }
    setenv("X11_PREFS_DOMAIN", server_bootstrap_name, 1);

    len = strlen(server_bootstrap_name);
    bundle_id_prefix = malloc(sizeof(char) * (len - 3));
    if (!bundle_id_prefix) {
        ErrorF("X11.app: Memory allocation error.\n");
        exit(1);
    }
    strlcpy(bundle_id_prefix, server_bootstrap_name, len - 3);

    /* We need to unset DISPLAY if it is not our socket */
    if (disp) {
        /* s = basename(disp) */
        const char *d, *s;
        for (s = NULL, d = disp; *d; d++) {
            if (*d == '/')
                s = d + 1;
        }

        if (s && *s) {
            if (strcmp(bundle_id_prefix,
                       "org.x") == 0 && strcmp(s, ":0") == 0) {
                ErrorF(
                    "X11.app: Detected old style launchd DISPLAY, please update XQuartzInit.\n");
            }
            else {
                temp = (char *)malloc(sizeof(char) * len);
                if (!temp) {
                    ErrorF(
                        "X11.app: Memory allocation error creating space for socket name test.\n");
                    exit(1);
                }
                strlcpy(temp, bundle_id_prefix, len);
                strlcat(temp, ":0", len);

                if (strcmp(temp, s) != 0) {
                    /* If we don't have a match, unset it. */
                    ErrorF(
                        "X11.app: DISPLAY (\"%s\") does not match our id (\"%s\"), unsetting.\n",
                        disp, bundle_id_prefix);
                    unsetenv("DISPLAY");
                }
                free(temp);
            }
        }
        else {
            /* The DISPLAY environment variable is not formatted like a launchd socket, so reset. */
            ErrorF(
                "X11.app: DISPLAY does not look like a launchd set variable, unsetting.\n");
            unsetenv("DISPLAY");
        }
    }

    /* Make sure PATH is right */
    ensure_path(X11BINDIR);

    /* cd $HOME */
    temp = getenv("HOME");
    if (temp != NULL && temp[0] != '\0')
        chdir(temp);
}

/* Dispatch one Mach IPC message on the main run loop so the main dispatch queue stays active. Because
 * do_start_x11_server() runs the server, the reply to start_x11_server is sent only when the server exits.
 */
static void
mach_startup_callback(CFMachPortRef port, void *msg, CFIndex size, void *info)
{
    mach_msg_header_t *request = (mach_msg_header_t *)msg;
    mach_msg_size_t reply_size = sizeof(union MaxMsgSize) + MAX_TRAILER_SIZE;
    mig_reply_error_t *reply = calloc(1, reply_size);

    if (!reply) {
        ErrorF("X11.app: Memory allocation failure\n");
        mach_msg_destroy(request);
        return;
    }

    (void)mach_startup_server(request, &reply->Head);

    if (reply->RetCode != KERN_SUCCESS) {
        if (reply->RetCode == MIG_NO_REPLY) {
            free(reply);
            return;
        }

        /* Destroy the request payload while preserving the reply port. */
        request->msgh_remote_port = MACH_PORT_NULL;
        mach_msg_destroy(request);
    }

    if (reply->Head.msgh_remote_port != MACH_PORT_NULL) {
        mach_msg_return_t mr = mach_msg(&reply->Head, MACH_SEND_MSG, reply->Head.msgh_size, 0, MACH_PORT_NULL,
                                        MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);

        if (mr != MACH_MSG_SUCCESS) {
            ErrorF("X11.app: Failed to send Mach reply: %s\n", mach_error_string(mr));
            mach_msg_destroy(&reply->Head);
        }
    }

    free(reply);
}

/*** Main ***/
int
main(int argc, char **argv, char **envp)
{
    bool listenOnly = false;
    int i;
    mach_port_t mp;

    /* Ignore SIGPIPE */
    signal(SIGPIPE, SIG_IGN);

    /* Setup our environment for our children */
    setup_env();

    /* The server must not run the PanoramiX operations. */
    noPanoramiXExtension = TRUE;

#ifdef COMPOSITE
    /* https://gitlab.freedesktop.org/xorg/xserver/-/issues/1409 */
    noCompositeExtension = TRUE;
#endif

    /* Setup the initial crasherporter info */
    strlcpy(__crashreporter_info_buff__, __crashreporter_info__base,
            sizeof(__crashreporter_info_buff__));

    ErrorF("X11.app: main(): argc=%d\n", argc);
    for (i = 0; i < argc; i++) {
        ErrorF("\targv[%u] = %s\n", (unsigned)i, argv[i]);
        if (!strcmp(argv[i], "--listenonly")) {
            listenOnly = true;
        }
    }

    mp = checkin_or_register(server_bootstrap_name);
    if (mp == MACH_PORT_NULL) {
        ErrorF("NULL mach service: %s", server_bootstrap_name);
        return EXIT_FAILURE;
    }

    /* Check if we need to do something other than listen, and make another
     * thread handle it.
     */
    if (!listenOnly) {
        launch_session(argc, argv, envp);
    }

    /* Main event loop. CFRunLoopRun() keeps the main dispatch queue active until the server takes over the main
     * thread.
     */
    ErrorF("Waiting for startup parameters via Mach IPC.\n");
    {
        Boolean should_free = FALSE;
        CFMachPortRef cf_port = CFMachPortCreateWithPort(NULL, mp, mach_startup_callback, NULL, &should_free);
        CFRunLoopSourceRef source = cf_port ? CFMachPortCreateRunLoopSource(NULL, cf_port, 0) : NULL;

        if (!source) {
            ErrorF("%s.X11(mp): Failed to create run loop source\n", BUNDLE_ID_PREFIX);
            return EXIT_FAILURE;
        }

        CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopCommonModes);
        CFRunLoopRun();
    }

    /* Reached only if the run loop stops. */
    ErrorF("%s.X11(mp): Main run loop exited unexpectedly\n", BUNDLE_ID_PREFIX);
    return EXIT_FAILURE;
}

static char *
command_from_prefs(const char *key, const char *default_value)
{
    char *command = NULL;

    CFStringRef cfKey;
    CFPropertyListRef PlistRef;

    if (!key)
        return NULL;

    cfKey = CFStringCreateWithCString(NULL, key, kCFStringEncodingASCII);

    if (!cfKey)
        return NULL;

    PlistRef = CFPreferencesCopyAppValue(cfKey,
                                         kCFPreferencesCurrentApplication);

    if ((PlistRef == NULL) ||
        (CFGetTypeID(PlistRef) != CFStringGetTypeID())) {
        CFStringRef cfDefaultValue = CFStringCreateWithCString(
            NULL, default_value, kCFStringEncodingASCII);
        int len = strlen(default_value) + 1;

        if (!cfDefaultValue)
            goto command_from_prefs_out;

        CFPreferencesSetAppValue(cfKey, cfDefaultValue,
                                 kCFPreferencesCurrentApplication);
        CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
        CFRelease(cfDefaultValue);

        command = (char *)malloc(len * sizeof(char));
        if (!command)
            goto command_from_prefs_out;
        strcpy(command, default_value);
    }
    else {
        int len = CFStringGetLength((CFStringRef)PlistRef) + 1;
        command = (char *)malloc(len * sizeof(char));
        if (!command)
            goto command_from_prefs_out;
        CFStringGetCString((CFStringRef)PlistRef, command, len,
                           kCFStringEncodingASCII);
    }

command_from_prefs_out:
    if (PlistRef)
        CFRelease(PlistRef);
    if (cfKey)
        CFRelease(cfKey);
    return command;
}
