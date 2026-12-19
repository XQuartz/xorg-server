/*
 * Copyright (c) 2026 Apple Inc.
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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

/*
 * Test client of the AppleDRI 1.3 hosted surface.  It makes a window, renders into a CAMetalLayer of its own CAContext,
 * registers the hosting token with the QuartzDRIRegistry agent, and asks the server to host the layer in the window.
 * It then animates the color of the layer and checks the replies and the events of the server.  The pixels reach the
 * screen without the server, so the program cannot read them back: look at the window while it runs.
 *
 * Build (the CAContext interface is private, so the private frameworks and the internal SDK are needed):
 *   SDK=$(xcrun --sdk macosx.internal --show-sdk-path)
 *   clang -fobjc-arc -isysroot $SDK -F $SDK/System/Library/PrivateFrameworks -I/opt/X11/include \
 *       -o appledri-layerhost-present appledri-layerhost-present.m -L/opt/X11/lib -lxcb \
 *       -framework Foundation -framework QuartzCore -framework CoreGraphics -framework SkyLight -framework Metal
 * Run (an agent must serve the Mach service name that the server was built with):
 *   DISPLAY=:53 ./appledri-layerhost-present <service-name> [seconds of animation]
 * The test expects the pixel scale in XQUARTZ_APPLEDRI_PIXEL_SCALE, the value that the server runs with, or 1 if unset.
 *
 * The program exits with 0 when every check passes, and with 77 when the server does not advertise layer hosting.
 */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <QuartzCore/CAContext.h>
#import <QuartzCore/CAHostingToken.h>
#import <SkyLight/SLSLegacy.h>
#import <CoreGraphics/CoreGraphics.h>

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/xcbext.h>
#include <xpc/xpc.h>

#define X_AppleDRIQueryVersion 0
#define X_AppleDRIDestroySurface 3
#define X_AppleDRIPresentSharedSurface 11
#define X_AppleDRICreateHostedSurface 12

#define AppleDRISurfaceNotifyChanged 0
#define AppleDRISurfaceNotifyBufferIdle 3
#define APPLE_DRI_CAP_CALAYERHOST 2u

#define WIN_W 240
#define WIN_H 160
#define SMALL_W 160
#define SMALL_H 100

#define BadValue 2
#define BadMatch 8

static int failures;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (cond) {                                                         \
            printf("PASS: " __VA_ARGS__);                                   \
        } else {                                                            \
            printf("FAIL: " __VA_ARGS__);                                   \
            failures++;                                                     \
        }                                                                   \
        printf("\n");                                                       \
    } while (0)

static xcb_connection_t *conn;
static xcb_extension_t dri_ext = { "Apple-DRI", 0 };
static uint8_t dri_first_event;

/* The context of the client.  The root layer of the context is the layer that the server hosts. */
static CAContext *context;
static CAMetalLayer *metal;
static id<MTLCommandQueue> queue;
static _Atomic int presented_count;

static void
setup_layer(unsigned int w, unsigned int h)
{
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (metal == nil) {
        context = [CAContext contextWithCGSConnection:CGSMainConnectionID() options:nil];
        metal = [CAMetalLayer layer];
        metal.device = MTLCreateSystemDefaultDevice();
        metal.pixelFormat = MTLPixelFormatBGRA8Unorm;
        metal.framebufferOnly = YES;
        /* The vsync of the display paces the frames, and the layer recycles its drawables. */
        metal.displaySyncEnabled = YES;
        metal.anchorPoint = CGPointZero;
        queue = [metal.device newCommandQueue];
        context.layer = metal;
    }
    metal.bounds = CGRectMake(0, 0, w, h);
    metal.drawableSize = CGSizeMake(w, h);
    [CATransaction commit];
    [CATransaction flush];
}

/* Render one frame of a single color.  Return 1 if the layer gave a drawable. */
static int
render_frame(double r, double g, double b)
{
    id<CAMetalDrawable> drawable = [metal nextDrawable];
    MTLRenderPassDescriptor *pass;
    id<MTLCommandBuffer> commands;

    if (drawable == nil)
        return 0;

    pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = drawable.texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(r, g, b, 1);
    commands = [queue commandBuffer];
    [[commands renderCommandEncoderWithDescriptor:pass] endEncoding];
    [drawable addPresentedHandler:^(id<MTLDrawable> d) {
        (void)d;
        atomic_fetch_add(&presented_count, 1);
    }];
    [commands presentDrawable:drawable];
    [commands commit];
    return 1;
}

/* Animate for the given time and return the number of frames that the layer took. */
static int
animate(double seconds)
{
    uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + (uint64_t)(seconds * 1e9);
    int frames = 0;

    while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < end) {
        double phase = (frames % 120) / 120.0;

        if (render_frame(phase, 1 - phase, 0.5))
            frames++;
    }
    return frames;
}

/*
 * Register a hosting token (or another value) with the agent and return the cookie.  A nil value registers the hosting
 * token of the context.
 */
static int
register_token(xpc_connection_t agent, xpc_object_t value, uint8_t cookie[16])
{
    xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_object_t reply;
    const uint8_t *uuid;

    if (value == nil)
        value = [context.hostingToken createXPCRepresentation];

    xpc_dictionary_set_string(request, "op", "register");
    xpc_dictionary_set_value(request, "token", value);

    reply = xpc_connection_send_message_with_reply_sync(agent, request);
    if (xpc_get_type(reply) != XPC_TYPE_DICTIONARY || !xpc_dictionary_get_bool(reply, "ok") ||
        (uuid = xpc_dictionary_get_uuid(reply, "cookie")) == NULL)
        return 0;

    memcpy(cookie, uuid, 16);
    return 1;
}

static unsigned int
dri_send(uint8_t minor, void *body, size_t length, int checked)
{
    struct iovec iov[3];
    xcb_protocol_request_t request = { 1, &dri_ext, minor, 1 };

    iov[2].iov_base = body;
    iov[2].iov_len = length;
    return xcb_send_request(conn, checked ? XCB_REQUEST_CHECKED : 0, &iov[2], &request);
}

static uint8_t *
dri_call(uint8_t minor, void *body, size_t length)
{
    struct iovec iov[3];
    xcb_protocol_request_t request = { 1, &dri_ext, minor, 0 };
    xcb_generic_error_t *error = NULL;
    unsigned int seq;
    uint8_t *reply;

    iov[2].iov_base = body;
    iov[2].iov_len = length;
    seq = xcb_send_request(conn, 0, &iov[2], &request);
    reply = xcb_wait_for_reply(conn, seq, &error);
    free(error);
    return reply;
}

/* Return the X error code that a checked request caused, or 0. */
static int
check_error(unsigned int seq)
{
    xcb_void_cookie_t cookie = { seq };
    xcb_generic_error_t *error = xcb_request_check(conn, cookie);
    int code = 0;

    if (error != NULL) {
        code = error->error_code;
        free(error);
    }
    return code;
}

/* Round trip to the server, so that every event of the earlier requests is in the queue. */
static void
sync_server(void)
{
    free(xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), NULL));
}

/* The display and the pixel scale of the last Changed event that wait_for_changed() or drain_changed() took. */
static unsigned int last_display, last_scale;

/*
 * Wait up to the given time for a Changed event of surface uid.  Return 1 and the window size when it comes.  If want_w
 * is not 0, wait for an event with that size.
 */
static int
wait_for_changed(uint32_t uid, unsigned int want_w, unsigned int *w, unsigned int *h, double seconds)
{
    uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + (uint64_t)(seconds * 1e9);

    do {
        xcb_generic_event_t *ev;

        while ((ev = xcb_poll_for_event(conn)) != NULL) {
            uint8_t *raw = (uint8_t *)ev;
            uint32_t arg;
            uint16_t width, height;

            if ((ev->response_type & 0x7f) == dri_first_event + 3 && raw[1] == AppleDRISurfaceNotifyChanged) {
                memcpy(&arg, raw + 12, 4);
                memcpy(&width, raw + 16, 2);
                memcpy(&height, raw + 18, 2);
                if (arg == uid && (want_w == 0 || width == want_w)) {
                    memcpy(&last_display, raw + 20, 4);
                    memcpy(&last_scale, raw + 24, 2);
                    *w = width;
                    *h = height;
                    free(ev);
                    return 1;
                }
                free(ev);
                continue;
            }
            free(ev);
        }
        usleep(5000);
    } while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < end);

    return 0;
}

/* Take the events in the queue after a round trip.  Return 1 if a Changed event of surface uid was among them, and set
 * last_display and last_scale from the last one.
 */
static int
drain_changed(uint32_t uid)
{
    xcb_generic_event_t *ev;
    int got = 0;

    sync_server();
    usleep(100000);
    sync_server();
    while ((ev = xcb_poll_for_event(conn)) != NULL) {
        uint8_t *raw = (uint8_t *)ev;
        uint32_t arg;

        memcpy(&arg, raw + 12, 4);
        if ((ev->response_type & 0x7f) == dri_first_event + 3 && raw[1] == AppleDRISurfaceNotifyChanged && arg == uid) {
            memcpy(&last_display, raw + 20, 4);
            memcpy(&last_scale, raw + 24, 2);
            got = 1;
        }
        free(ev);
    }
    return got;
}

/* Count the BufferIdle events in the queue.  The server sends none for a hosted surface. */
static int
count_buffer_idle(void)
{
    xcb_generic_event_t *ev;
    int count = 0;

    sync_server();
    while ((ev = xcb_poll_for_event(conn)) != NULL) {
        uint8_t *raw = (uint8_t *)ev;

        if ((ev->response_type & 0x7f) == dri_first_event + 3 && raw[1] == AppleDRISurfaceNotifyBufferIdle)
            count++;
        free(ev);
    }
    return count;
}

static int last_error;

/* Return the uid of the new surface, 0 when the server declined, or -1 when it sent an error (in last_error). */
static int64_t
create_hosted(xcb_window_t win, const uint8_t cookie[16], unsigned int w, unsigned int h, unsigned int nbuffers,
              unsigned int format)
{
    uint8_t req[40];
    struct iovec iov[3];
    xcb_protocol_request_t request = { 1, &dri_ext, X_AppleDRICreateHostedSurface, 0 };
    xcb_generic_error_t *error = NULL;
    uint32_t value;
    uint8_t *reply;
    unsigned int seq;
    int64_t uid;

    memset(req, 0, sizeof(req));
    value = win;
    memcpy(req + 8, &value, 4);     /* drawable */
    memcpy(req + 16, cookie, 16);
    memcpy(req + 32, &(uint16_t){ w }, 2);
    memcpy(req + 34, &(uint16_t){ h }, 2);
    req[36] = nbuffers;
    req[37] = format;

    iov[2].iov_base = req;
    iov[2].iov_len = sizeof(req);
    seq = xcb_send_request(conn, XCB_REQUEST_CHECKED, &iov[2], &request);
    reply = xcb_wait_for_reply(conn, seq, &error);
    if (reply == NULL) {
        last_error = error != NULL ? error->error_code : 0;
        free(error);
        return -1;
    }
    memcpy(&value, reply + 16, 4);
    uid = value;
    free(reply);
    return uid;
}

static unsigned int
present(xcb_window_t win, unsigned int index)
{
    uint8_t req[24];

    memset(req, 0, sizeof(req));
    memcpy(req + 8, &(uint32_t){ win }, 4);
    req[12] = index;
    return dri_send(X_AppleDRIPresentSharedSurface, req, sizeof(req), 1);
}

int
main(int argc, char **argv)
{
    @autoreleasepool {
        const char *service = argc > 1 ? argv[1] : "org.xquartz.QuartzDRIRegistry";
        double seconds = argc > 2 ? atof(argv[2]) : 3.0;
        xcb_screen_t *screen;
        xcb_window_t win;
        const xcb_query_extension_reply_t *ext;
        xpc_connection_t agent;
        uint8_t cookie[16], unknown[16];
        uint8_t *reply;
        uint32_t values[3];
        unsigned int seq, w = 0, h = 0;
        int64_t uid, uid2;
        int code, frames;

        setvbuf(stdout, NULL, _IOLBF, 0);
        conn = xcb_connect(NULL, NULL);
        if (xcb_connection_has_error(conn)) {
            printf("FAIL: cannot connect to the X server\n");
            return 2;
        }
        screen = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;

        ext = xcb_get_extension_data(conn, &dri_ext);
        if (ext == NULL || !ext->present) {
            printf("FAIL: no Apple-DRI extension\n");
            return 2;
        }
        dri_first_event = ext->first_event;

        /* Version and capabilities. */
        {
            uint8_t req[4] = { 0 };
            uint16_t major, minor;
            uint32_t caps;

            reply = dri_call(X_AppleDRIQueryVersion, req, sizeof(req));
            CHECK(reply != NULL, "QueryVersion has a reply");
            memcpy(&major, reply + 8, 2);
            memcpy(&minor, reply + 10, 2);
            memcpy(&caps, reply + 16, 4);
            CHECK(major == 1 && minor >= 3, "protocol version is %u.%u", major, minor);
            printf("INFO: capabilities 0x%x\n", caps);
            free(reply);
            if ((caps & APPLE_DRI_CAP_CALAYERHOST) == 0) {
                printf("SKIP: the server does not advertise layer hosting\n");
                return failures == 0 ? 77 : 1;
            }
        }

        agent = xpc_connection_create_mach_service(service, NULL, 0);
        xpc_connection_set_event_handler(agent, ^(xpc_object_t event) { (void)event; });
        xpc_connection_activate(agent);

        win = xcb_generate_id(conn);
        values[0] = 0x00102030;
        values[1] = XCB_EVENT_MASK_STRUCTURE_NOTIFY;
        xcb_create_window(conn, XCB_COPY_FROM_PARENT, win, screen->root, 100, 100, WIN_W, WIN_H, 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
                          XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);
        xcb_map_window(conn, win);
        xcb_flush(conn);
        sync_server();
        usleep(300000);

        setup_layer(WIN_W, WIN_H);
        CHECK(render_frame(1, 0, 0), "rendered a first frame");

        /* Errors that need no token. */
        memset(unknown, 0x5a, sizeof(unknown));
        uid = create_hosted(win, unknown, WIN_W, WIN_H, 0, 0);
        CHECK(uid == 0, "an unknown cookie gives uid 0 (%lld)", (long long)uid);

        CHECK(register_token(agent, nil, cookie), "registered the hosting token");
        uid = create_hosted(win, cookie, 0, WIN_H, 0, 0);
        CHECK(uid == -1 && last_error == BadValue, "a width of 0 is BadValue (%d)", last_error);
        uid = create_hosted(win, cookie, WIN_W, WIN_H, 2, 0);
        CHECK(uid == -1 && last_error == BadValue, "2 buffers is BadValue (%d)", last_error);
        uid = create_hosted(win, cookie, WIN_W, WIN_H, 0, 1);
        CHECK(uid == -1 && last_error == BadValue, "format 1 is BadValue (%d)", last_error);
        uid = create_hosted(screen->root, cookie, WIN_W, WIN_H, 0, 0);
        CHECK(uid == -1 && last_error == 10, "the root window is BadAccess (%d)", last_error);

        /* Entries that are not hosting tokens give uid 0.  An array is the entry of a set of IOSurfaces. */
        {
            xpc_object_t array = xpc_array_create(NULL, 0);
            xpc_object_t dictionary = xpc_dictionary_create(NULL, NULL, 0);
            uint8_t other[16];

            xpc_array_append_value(array, xpc_int64_create(1));
            CHECK(register_token(agent, array, other), "registered an array");
            uid2 = create_hosted(win, other, WIN_W, WIN_H, 0, 0);
            CHECK(uid2 == 0, "an array entry gives uid 0 (%lld)", (long long)uid2);

            xpc_dictionary_set_int64(dictionary, "unrelated", 1);
            CHECK(register_token(agent, dictionary, other), "registered a dictionary that is no hosting token");
            uid2 = create_hosted(win, other, WIN_W, WIN_H, 0, 0);
            CHECK(uid2 == 0, "a dictionary that is no hosting token gives uid 0 (%lld)", (long long)uid2);
        }

        /* The hosting token of the client.  Each create gets a fresh cookie. */
        CHECK(register_token(agent, nil, cookie), "registered the hosting token again");
        uid = create_hosted(win, cookie, WIN_W, WIN_H, 0, 0);
        CHECK(uid > 0, "CreateHostedSurface returned uid 0x%llx", (long long)uid);
        CHECK(wait_for_changed((uint32_t)uid, 0, &w, &h, 2.0) && w == WIN_W && h == WIN_H,
              "a Changed event with the window size %ux%u follows the create", w, h);

        {
            CGDirectDisplayID active[8];
            uint32_t nactive = 0;
            unsigned int expected_scale = getenv("XQUARTZ_APPLEDRI_PIXEL_SCALE") != NULL
                                          ? (unsigned int)atoi(getenv("XQUARTZ_APPLEDRI_PIXEL_SCALE")) : 1;
            unsigned int seen[8];
            unsigned int nseen = 0;
            int all_active = 1, all_events = 1;

            CGGetActiveDisplayList(8, active, &nactive);

            /*
             * The create answers with the display of the window and the pixel scale of the server.  The display is 0
             * for a window that no display shows, which includes the corners of the root that no display covers.
             */
            {
                int known = last_display == 0;

                for (uint32_t i = 0; i < nactive; i++)
                    known |= active[i] == last_display;
                CHECK(known, "the Changed event names an active display or none (%u)", last_display);
                CHECK(last_scale == expected_scale, "the Changed event has pixel scale %u (expected %u)", last_scale,
                      expected_scale);
            }

            /* The display follows the window.  Walk the window over the whole root and collect the displays. */
            for (int xi = 0; xi < 8; xi++) {
                for (int yi = 0; yi < 4; yi++) {
                    uint32_t pos[2] = { xi * (screen->width_in_pixels - WIN_W) / 7,
                                        yi * (screen->height_in_pixels - WIN_H) / 3 };
                    int known, listed = 0;

                    xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, pos);
                    xcb_flush(conn);
                    if (!drain_changed((uint32_t)uid)) {
                        all_events = 0;
                        continue;
                    }
                    known = last_display == 0;
                    for (uint32_t i = 0; i < nactive; i++)
                        known |= active[i] == last_display;
                    printf("INFO: window at %d,%d is on display %u\n", pos[0], pos[1], last_display);
                    all_active &= known;
                    for (unsigned int i = 0; i < nseen; i++)
                        listed |= seen[i] == last_display;
                    if (!listed && last_display != 0 && nseen < 8)
                        seen[nseen++] = last_display;
                }
            }
            CHECK(all_events, "each move of the window sent a Changed event");
            CHECK(all_active, "each Changed event named an active display or none");
            CHECK(nseen >= (nactive > 1 ? 2 : 1), "the window was on %u of %u displays", nseen, nactive);

            {
                uint32_t home[2] = { 100, 100 };

                xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, home);
                xcb_flush(conn);
                drain_changed((uint32_t)uid);
            }
        }

        frames = animate(seconds);
        CHECK(frames > 0, "animated %d frames in %.1f s", frames, seconds);
        printf("INFO: %d presented handlers ran\n", atomic_load(&presented_count));

        /* Present has no effect on a hosted surface: no error and no BufferIdle event. */
        seq = present(win, 0);
        code = check_error(seq);
        CHECK(code == 0, "Present of a hosted surface had no error (%d)", code);
        CHECK(count_buffer_idle() == 0, "Present of a hosted surface sent no BufferIdle event");

        /* The window resizes, and the client resizes its layer on the Changed event. */
        {
            uint32_t size[2] = { SMALL_W, SMALL_H };

            xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
            xcb_flush(conn);
            CHECK(wait_for_changed((uint32_t)uid, SMALL_W, &w, &h, 2.0) && h == SMALL_H,
                  "a Changed event with the new size %ux%u follows the resize", w, h);
            setup_layer(SMALL_W, SMALL_H);
            CHECK(animate(1.0) > 0, "animated after the resize");
        }

        /* Unmap hides the layer and map brings it back.  The server keeps the surface. */
        xcb_unmap_window(conn, win);
        xcb_flush(conn);
        sync_server();
        usleep(300000);
        xcb_map_window(conn, win);
        xcb_flush(conn);
        sync_server();
        CHECK(animate(1.0) > 0, "animated after an unmap and a map");
        seq = present(win, 0);
        code = check_error(seq);
        CHECK(code == 0, "the surface survived the unmap (%d)", code);

        /* A second create for the window replaces the layer. */
        CHECK(register_token(agent, nil, cookie), "registered the hosting token for a replacement");
        uid2 = create_hosted(win, cookie, SMALL_W, SMALL_H, 0, 0);
        CHECK(uid2 > 0 && uid2 != uid, "a second create gives a new uid 0x%llx (old 0x%llx)", (long long)uid2,
              (long long)uid);
        CHECK(animate(1.0) > 0, "animated the replacement");

        /* Destroy: a later Present fails.  The client that destroys does not get a Destroyed event. */
        {
            uint8_t req[12] = { 0 };

            memcpy(req + 8, &(uint32_t){ win }, 4);
            seq = dri_send(X_AppleDRIDestroySurface, req, sizeof(req), 1);
            code = check_error(seq);
            CHECK(code == 0, "DestroySurface had no error (%d)", code);
        }
        seq = present(win, 0);
        code = check_error(seq);
        CHECK(code == BadMatch, "Present after the destroy is BadMatch (%d)", code);

        /* The window goes away with a live layer, and the server has to stay up. */
        CHECK(register_token(agent, nil, cookie), "registered the hosting token for the last create");
        uid = create_hosted(win, cookie, SMALL_W, SMALL_H, 0, 0);
        CHECK(uid > 0, "CreateHostedSurface after the destroy returned uid 0x%llx", (long long)uid);
        xcb_destroy_window(conn, win);
        xcb_flush(conn);
        {
            xcb_get_input_focus_reply_t *r = xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), NULL);

            CHECK(r != NULL, "the server survives the destroy of a window with a hosted layer");
            free(r);
        }

        /* The client goes away with a live layer. */
        win = xcb_generate_id(conn);
        values[0] = 0x00102030;
        xcb_create_window(conn, XCB_COPY_FROM_PARENT, win, screen->root, 100, 100, WIN_W, WIN_H, 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, XCB_CW_BACK_PIXEL, values);
        xcb_map_window(conn, win);
        xcb_flush(conn);
        CHECK(register_token(agent, nil, cookie), "registered the hosting token for the disconnect");
        uid = create_hosted(win, cookie, WIN_W, WIN_H, 0, 0);
        CHECK(uid > 0, "CreateHostedSurface before the disconnect returned uid 0x%llx", (long long)uid);
        xcb_disconnect(conn);

        conn = xcb_connect(NULL, NULL);
        CHECK(!xcb_connection_has_error(conn), "the server accepts a new connection after the disconnect");
        if (!xcb_connection_has_error(conn)) {
            uint8_t req[4] = { 0 };

            reply = dri_call(X_AppleDRIQueryVersion, req, sizeof(req));
            CHECK(reply != NULL, "the server answers after the disconnect");
            free(reply);
            xcb_disconnect(conn);
        }

        printf("%s\n", failures == 0 ? "ALL PASSED" : "FAILURES");
        return failures == 0 ? 0 : 1;
    }
}
