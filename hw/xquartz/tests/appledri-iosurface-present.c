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
 * Test client of the AppleDRI 1.2 IOSurface transport.  It makes a window with a child window, shares a ring of
 * IOSurfaces through the QuartzDRIRegistry agent, presents them, and reads the window back with GetImage.
 *
 * Build:
 *   clang -o appledri-iosurface-present appledri-iosurface-present.c -I/opt/X11/include -L/opt/X11/lib -lxcb \
 *       -framework IOSurface -framework CoreFoundation
 * Run (an agent must serve the Mach service name that the server was built with):
 *   DISPLAY=:53 ./appledri-iosurface-present <service-name>
 *
 * The program exits with 0 when every check passes.
 */

#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>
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
#define X_AppleDRICreateSharedSurface 10
#define X_AppleDRIPresentSharedSurface 11

#define AppleDRISurfaceNotifyBufferIdle 3
#define APPLE_DRI_CAP_IOSURFACE 1u

#define WIN_W 200
#define WIN_H 150
#define CHILD_X 10
#define CHILD_Y 10
#define CHILD_SIZE 40
#define CHILD_PIXEL 0x00ff0000u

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
static uint8_t dri_opcode, dri_first_event;

typedef struct {
    IOSurfaceRef surface[4];
    unsigned int count;
} Ring;

/* row_bytes is the row size to ask for, or 0 to let IOSurface choose it. */
static IOSurfaceRef
make_surface(unsigned int w, unsigned int h, uint32_t pixel_format, unsigned int row_bytes)
{
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
    int32_t values[5] = { (int32_t)w, (int32_t)h, 4, (int32_t)pixel_format, (int32_t)row_bytes };
    const void *keys[5] = { kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat,
                            kIOSurfaceBytesPerRow };
    IOSurfaceRef surface;
    int i;

    for (i = 0; i < (row_bytes != 0 ? 5 : 4); i++) {
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &values[i]);

        CFDictionarySetValue(props, keys[i], number);
        CFRelease(number);
    }
    surface = IOSurfaceCreate(props);
    CFRelease(props);
    return surface;
}

/* The pixel that buffer index shows at (x, y).  Alpha is 0 on purpose: a window of depth 24 must stay opaque. */
static uint32_t
pattern(unsigned int index, unsigned int x, unsigned int y)
{
    uint32_t r = 0x40 + 0x40 * index;

    return (r << 16) | ((uint32_t)(y & 0xff) << 8) | (uint32_t)(x & 0xff);
}

static int
make_ring(Ring *ring, unsigned int count, unsigned int w, unsigned int h, uint32_t pixel_format,
          unsigned int row_bytes)
{
    unsigned int i, x, y;

    memset(ring, 0, sizeof(*ring));
    for (i = 0; i < count; i++) {
        ring->surface[i] = make_surface(w, h, pixel_format, row_bytes);
        if (ring->surface[i] == NULL)
            return 0;
        ring->count = i + 1;

        IOSurfaceLock(ring->surface[i], 0, NULL);
        for (y = 0; y < h; y++) {
            uint32_t *row = (uint32_t *)((char *)IOSurfaceGetBaseAddress(ring->surface[i]) +
                                         y * IOSurfaceGetBytesPerRow(ring->surface[i]));

            for (x = 0; x < w; x++)
                row[x] = pattern(i, x, y);
        }
        IOSurfaceUnlock(ring->surface[i], 0, NULL);
    }
    return 1;
}

static void
free_ring(Ring *ring)
{
    unsigned int i;

    for (i = 0; i < ring->count; i++)
        CFRelease(ring->surface[i]);
    ring->count = 0;
}

/* Register the ring with the agent.  Return 1 and the cookie on success. */
static int
register_ring(xpc_connection_t agent, const Ring *ring, uint8_t cookie[16])
{
    xpc_object_t array = xpc_array_create(NULL, 0);
    xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_object_t reply;
    const uint8_t *uuid;
    unsigned int i;

    for (i = 0; i < ring->count; i++)
        xpc_array_append_value(array, IOSurfaceCreateXPCObject(ring->surface[i]));

    xpc_dictionary_set_string(request, "op", "register");
    xpc_dictionary_set_value(request, "token", array);

    reply = xpc_connection_send_message_with_reply_sync(agent, request);
    if (xpc_get_type(reply) != XPC_TYPE_DICTIONARY || !xpc_dictionary_get_bool(reply, "ok") ||
        (uuid = xpc_dictionary_get_uuid(reply, "cookie")) == NULL)
        return 0;

    memcpy(cookie, uuid, 16);
    return 1;
}

/* Send an AppleDRI request.  The first four bytes of body are filled in by xcb. */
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
    if (error != NULL) {
        printf("  error code %u\n", error->error_code);
        free(error);
    }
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

/* Wait for a BufferIdle event.  Return 1 and the arguments when it comes. */
static int
wait_for_event_kind(int kind, uint32_t *uid, int *index)
{
    for (;;) {
        xcb_generic_event_t *ev = xcb_wait_for_event(conn);
        uint8_t *raw = (uint8_t *)ev;

        if (ev == NULL)
            return 0;
        if ((ev->response_type & 0x7f) == dri_first_event + 3 && raw[1] == kind) {
            memcpy(uid, raw + 12, 4);
            *index = raw[4];
            free(ev);
            return 1;
        }
        free(ev);
    }
}

/* Return the uid of the new surface, 0 when the server declined, or -1 when it sent an error. */
static int64_t
create_shared(xcb_window_t win, const uint8_t cookie[16], unsigned int w, unsigned int h, unsigned int nbuffers)
{
    uint8_t req[40];
    struct iovec iov[3];
    xcb_protocol_request_t request = { 1, &dri_ext, X_AppleDRICreateSharedSurface, 0 };
    xcb_generic_error_t *error = NULL;
    uint32_t value;
    uint8_t *reply;
    unsigned int seq;
    int64_t uid;

    memset(req, 0, sizeof(req));
    value = 0;
    memcpy(req + 4, &value, 4);     /* screen */
    value = win;
    memcpy(req + 8, &value, 4);     /* drawable */
    memcpy(req + 16, cookie, 16);
    memcpy(req + 32, &(uint16_t){ w }, 2);
    memcpy(req + 34, &(uint16_t){ h }, 2);
    req[36] = nbuffers;
    req[37] = 0;                    /* BGRA8 */

    iov[2].iov_base = req;
    iov[2].iov_len = sizeof(req);
    seq = xcb_send_request(conn, 0, &iov[2], &request);
    reply = xcb_wait_for_reply(conn, seq, &error);
    if (reply == NULL) {
        if (error != NULL)
            free(error);
        return -1;
    }
    memcpy(&value, reply + 16, 4);
    uid = value;
    free(reply);
    return uid;
}

static unsigned int
present(xcb_window_t win, unsigned int index, unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
    uint8_t req[24];

    memset(req, 0, sizeof(req));
    memcpy(req + 4, &(uint32_t){ 0 }, 4);
    memcpy(req + 8, &(uint32_t){ win }, 4);
    req[12] = index;
    req[13] = 0;
    memcpy(req + 14, &(uint16_t){ x }, 2);
    memcpy(req + 16, &(uint16_t){ y }, 2);
    memcpy(req + 18, &(uint16_t){ w }, 2);
    memcpy(req + 20, &(uint16_t){ h }, 2);
    return dri_send(X_AppleDRIPresentSharedSurface, req, sizeof(req), 1);
}

/* Read the window.  Return an array of w * h pixels, or NULL. */
static uint32_t *
read_window(xcb_window_t win, unsigned int w, unsigned int h)
{
    xcb_get_image_reply_t *reply = xcb_get_image_reply(
        conn, xcb_get_image(conn, XCB_IMAGE_FORMAT_Z_PIXMAP, win, 0, 0, w, h, ~0u), NULL);
    uint32_t *pixels;

    if (reply == NULL)
        return NULL;
    pixels = malloc((size_t)w * h * 4);
    memcpy(pixels, xcb_get_image_data(reply), (size_t)w * h * 4);
    free(reply);
    return pixels;
}

static int
in_child(unsigned int x, unsigned int y)
{
    return x >= CHILD_X && x < CHILD_X + CHILD_SIZE && y >= CHILD_Y && y < CHILD_Y + CHILD_SIZE;
}

/*
 * Check every pixel of the window against expect.  A pixel in the child window must keep the pixel of the child, so
 * the GL image stays under its children.  Only the 24 low bits count, because the window has depth 24.
 */
static int
verify_window(xcb_window_t win, unsigned int w, unsigned int h,
              uint32_t (*expect)(unsigned int x, unsigned int y, void *data), void *data)
{
    uint32_t *pixels = read_window(win, w, h);
    unsigned int x, y, bad = 0;

    if (pixels == NULL)
        return 0;

    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint32_t want = in_child(x, y) ? CHILD_PIXEL : expect(x, y, data);

            if ((pixels[y * w + x] & 0xffffff) != (want & 0xffffff)) {
                if (bad++ < 3)
                    printf("  pixel (%u,%u) is 0x%06x, expected 0x%06x\n", x, y, pixels[y * w + x] & 0xffffff,
                           want & 0xffffff);
            }
        }
    }
    free(pixels);
    return bad == 0;
}

static uint32_t
expect_full0(unsigned int x, unsigned int y, void *data)
{
    (void)data;
    return pattern(0, x, y);
}

typedef struct {
    unsigned int x, y, w, h;
} Box;

/* Buffer 1 in the damage box, buffer 0 elsewhere. */
static uint32_t
expect_damage1(unsigned int x, unsigned int y, void *data)
{
    const Box *box = data;

    if (x >= box->x && x < box->x + box->w && y >= box->y && y < box->y + box->h)
        return pattern(1, x, y);
    return pattern(0, x, y);
}

static uint32_t
expect_buffer1(unsigned int x, unsigned int y, void *data)
{
    (void)data;
    return pattern(1, x, y);
}

/* Check every pixel of a window without children against the pattern of buffer index. */
static int
verify_plain(xcb_window_t win, unsigned int w, unsigned int h, unsigned int index)
{
    uint32_t *pixels = read_window(win, w, h);
    unsigned int x, y, bad = 0;

    if (pixels == NULL)
        return 0;
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint32_t want = pattern(index, x, y);

            if ((pixels[y * w + x] & 0xffffff) != (want & 0xffffff)) {
                if (bad++ < 3)
                    printf("  pixel (%u,%u) is 0x%06x, expected 0x%06x\n", x, y, pixels[y * w + x] & 0xffffff,
                           want & 0xffffff);
            }
        }
    }
    free(pixels);
    return bad == 0;
}

/*
 * Present a ring of w x h surfaces with rows of row_bytes bytes (0 lets IOSurface choose) in a window of its own.
 * Return 1 if the server accepted the ring, 0 if it refused it, and -1 if the test could not run.
 */
static int
present_ring_in_window(xpc_connection_t agent, unsigned int w, unsigned int h, unsigned int row_bytes,
                       int expect_accept, const char *what)
{
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
    xcb_window_t win = xcb_generate_id(conn);
    uint32_t value = 0x00102030;
    uint8_t cookie[16];
    uint32_t uid_event;
    unsigned int seq;
    int index, code, ok = 1;
    int64_t uid;
    Ring ring;

    xcb_create_window(conn, XCB_COPY_FROM_PARENT, win, screen->root, 100, 100, w, h, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, XCB_CW_BACK_PIXEL, &value);
    xcb_map_window(conn, win);
    xcb_flush(conn);
    free(xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), NULL));
    usleep(300000);

    if (!make_ring(&ring, 2, w, h, 'BGRA', row_bytes) || !register_ring(agent, &ring, cookie)) {
        CHECK(0, "%s: made and registered the ring", what);
        xcb_destroy_window(conn, win);
        return -1;
    }
    if (row_bytes != 0 && IOSurfaceGetBytesPerRow(ring.surface[0]) != row_bytes) {
        printf("SKIP: %s: IOSurface rounded the row from %u to %zu bytes\n", what, row_bytes,
               IOSurfaceGetBytesPerRow(ring.surface[0]));
        free_ring(&ring);
        xcb_destroy_window(conn, win);
        return -1;
    }

    uid = create_shared(win, cookie, w, h, 2);
    if (!expect_accept) {
        CHECK(uid == 0, "%s: the surfaces are refused, uid 0 (%lld)", what, (long long)uid);
        free_ring(&ring);
        xcb_destroy_window(conn, win);
        return 0;
    }
    CHECK(uid > 0, "%s: CreateSharedSurface returned uid 0x%llx", what, (long long)uid);
    if (uid <= 0) {
        free_ring(&ring);
        xcb_destroy_window(conn, win);
        return 0;
    }

    seq = present(win, 0, 0, 0, 0, 0);
    code = check_error(seq);
    CHECK(code == 0, "%s: Present of buffer 0 had no error (%d)", what, code);
    CHECK(wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) && index == 0,
          "%s: buffer 0 went idle", what);
    ok = verify_plain(win, w, h, 0);
    CHECK(ok, "%s: the window shows buffer 0 in all %ux%u pixels", what, w, h);

    seq = present(win, 1, 0, 0, 0, 0);
    code = check_error(seq);
    CHECK(code == 0 && wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) && index == 1,
          "%s: Present of buffer 1 had no error and went idle (%d)", what, code);
    CHECK(verify_plain(win, w, h, 1), "%s: the window shows buffer 1", what);

    /* A band of rows. The pixels outside the band must keep buffer 1. */
    seq = present(win, 0, 5, h / 2, 7, h / 4);
    code = check_error(seq);
    CHECK(code == 0 && wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) && index == 0,
          "%s: Present of a band of buffer 0 had no error (%d)", what, code);
    {
        uint32_t *pixels = read_window(win, w, h);
        unsigned int x, y, bad = 0;

        if (pixels != NULL) {
            for (y = 0; y < h; y++) {
                for (x = 0; x < w; x++) {
                    int in_band = y >= h / 2 && y < h / 2 + h / 4;

                    /* The server may widen the damage to whole rows, so inside the band both buffers are fine. */
                    if (!in_band && (pixels[y * w + x] & 0xffffff) != (pattern(1, x, y) & 0xffffff))
                        bad++;
                    if (in_band && (pixels[y * w + x] & 0xffffff) != (pattern(0, x, y) & 0xffffff) &&
                        (pixels[y * w + x] & 0xffffff) != (pattern(1, x, y) & 0xffffff))
                        bad++;
                    if (in_band && x >= 5 && x < 12 && (pixels[y * w + x] & 0xffffff) != (pattern(0, x, y) & 0xffffff))
                        bad++;
                }
            }
            free(pixels);
        }
        CHECK(pixels != NULL && bad == 0, "%s: the band of buffer 0 shows and the rest keeps buffer 1 (%u bad)", what,
              bad);
    }

    free_ring(&ring);
    xcb_destroy_window(conn, win);
    xcb_flush(conn);
    return ok;
}

int
main(int argc, char **argv)
{
    const char *service = argc > 1 ? argv[1] : "org.xquartz.QuartzDRIRegistry";
    xcb_screen_t *screen;
    xcb_window_t win, child;
    xcb_connection_t *c;
    const xcb_query_extension_reply_t *ext;
    xpc_connection_t agent;
    uint8_t cookie[16], unknown[16];
    uint8_t *reply;
    uint32_t values[3];
    uint32_t uid_event;
    int index, code;
    int64_t uid, uid2;
    unsigned int seq;
    Ring ring;
    Box box = { 60, 60, 30, 20 };

    setvbuf(stdout, NULL, _IOLBF, 0);
    c = conn = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(c)) {
        printf("FAIL: cannot connect to the X server\n");
        return 2;
    }
    screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;

    ext = xcb_get_extension_data(c, &dri_ext);
    if (ext == NULL || !ext->present) {
        printf("FAIL: no Apple-DRI extension\n");
        return 2;
    }
    dri_opcode = ext->major_opcode;
    dri_first_event = ext->first_event;
    (void)dri_opcode;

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
        CHECK(major == 1 && minor >= 2, "protocol version is %u.%u", major, minor);
        CHECK((caps & APPLE_DRI_CAP_IOSURFACE) != 0, "capabilities 0x%x have the IOSurface bit", caps);
        free(reply);
        if ((caps & APPLE_DRI_CAP_IOSURFACE) == 0)
            return 1;
    }

    agent = xpc_connection_create_mach_service(service, NULL, 0);
    xpc_connection_set_event_handler(agent, ^(xpc_object_t event) { (void)event; });
    xpc_connection_activate(agent);

    /* A window with a child window that has its own pixels. */
    win = xcb_generate_id(c);
    values[0] = 0x00102030;
    xcb_create_window(c, XCB_COPY_FROM_PARENT, win, screen->root, 100, 100, WIN_W, WIN_H, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, XCB_CW_BACK_PIXEL, values);
    child = xcb_generate_id(c);
    values[0] = CHILD_PIXEL;
    xcb_create_window(c, XCB_COPY_FROM_PARENT, child, win, CHILD_X, CHILD_Y, CHILD_SIZE, CHILD_SIZE, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, XCB_CW_BACK_PIXEL, values);
    xcb_map_window(c, child);
    xcb_map_window(c, win);
    xcb_flush(c);
    {
        /* Let the server paint the backgrounds. */
        xcb_get_input_focus_reply_t *r = xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL);

        free(r);
        usleep(300000);
    }

    /* Create a surface of 3 buffers and present the whole of buffer 0. */
    CHECK(make_ring(&ring, 3, WIN_W, WIN_H, 'BGRA', 0), "made 3 IOSurfaces");
    CHECK(register_ring(agent, &ring, cookie), "registered the ring");
    uid = create_shared(win, cookie, WIN_W, WIN_H, 3);
    CHECK(uid > 0, "CreateSharedSurface returned uid 0x%llx", (long long)uid);

    seq = present(win, 0, 0, 0, 0, 0);
    code = check_error(seq);
    CHECK(code == 0, "Present of buffer 0 had no error (%d)", code);
    CHECK(wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) && index == 0 &&
          uid_event == (uint32_t)uid, "BufferIdle for buffer 0 of the uid (index %d, uid 0x%x)", index, uid_event);
    CHECK(verify_window(win, WIN_W, WIN_H, expect_full0, NULL), "window shows buffer 0, child window on top");

    /* Damage of buffer 1 changes the box only. */
    seq = present(win, 1, box.x, box.y, box.w, box.h);
    code = check_error(seq);
    CHECK(code == 0, "Present of buffer 1 with damage had no error (%d)", code);
    CHECK(wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) && index == 1,
          "BufferIdle for buffer 1");
    CHECK(verify_window(win, WIN_W, WIN_H, expect_damage1, &box), "window shows only the damage of buffer 1");

    /* Damage that reaches over the edge is clipped, and a damage over the child leaves the child. */
    seq = present(win, 1, 0, 0, 0xffff, 0xffff);
    code = check_error(seq);
    CHECK(code == 0, "Present with damage over the edge had no error (%d)", code);
    CHECK(wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) && index == 1,
          "BufferIdle after the clipped damage");
    CHECK(verify_window(win, WIN_W, WIN_H, expect_buffer1, NULL), "window shows buffer 1, child window on top");

    /* Errors of the protocol and of the run time. */
    seq = present(win, 3, 0, 0, 0, 0);
    code = check_error(seq);
    CHECK(code == 2, "Present of buffer 3 of 3 is BadValue (%d)", code);

    memset(unknown, 0x5a, sizeof(unknown));
    uid2 = create_shared(win, unknown, WIN_W, WIN_H, 3);
    CHECK(uid2 == 0, "an unknown cookie gives uid 0 (%lld)", (long long)uid2);

    {
        Ring wrong;

        CHECK(make_ring(&wrong, 3, WIN_W - 8, WIN_H, 'BGRA', 0), "made 3 IOSurfaces of the wrong width");
        CHECK(register_ring(agent, &wrong, cookie), "registered the wrong ring");
        uid2 = create_shared(win, cookie, WIN_W, WIN_H, 3);
        CHECK(uid2 == 0, "surfaces of the wrong width give uid 0 (%lld)", (long long)uid2);
        free_ring(&wrong);

        CHECK(make_ring(&wrong, 3, WIN_W, WIN_H, 'RGBA', 0), "made 3 IOSurfaces of the wrong format");
        CHECK(register_ring(agent, &wrong, cookie), "registered the wrong format ring");
        uid2 = create_shared(win, cookie, WIN_W, WIN_H, 3);
        CHECK(uid2 == 0, "surfaces of the wrong format give uid 0 (%lld)", (long long)uid2);
        free_ring(&wrong);

        CHECK(make_ring(&wrong, 2, WIN_W, WIN_H, 'BGRA', 0), "made 2 IOSurfaces for a request of 3");
        CHECK(register_ring(agent, &wrong, cookie), "registered the short ring");
        uid2 = create_shared(win, cookie, WIN_W, WIN_H, 3);
        CHECK(uid2 == 0, "a short ring gives uid 0 (%lld)", (long long)uid2);
        free_ring(&wrong);
    }

    /* The old surface stays valid after the failed creates. */
    seq = present(win, 0, 0, 0, 0, 0);
    code = check_error(seq);
    CHECK(code == 0 && wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) &&
          uid_event == (uint32_t)uid, "the old surface works after failed creates (%d)", code);

    /* Resize: the window and the surfaces change together. */
    {
        Ring small;
        uint32_t size[2] = { 120, 80 };

        xcb_configure_window(c, win, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
        xcb_flush(c);
        CHECK(make_ring(&small, 2, 120, 80, 'BGRA', 0), "made 2 IOSurfaces of 120x80");
        CHECK(register_ring(agent, &small, cookie), "registered the small ring");
        uid2 = create_shared(win, cookie, 120, 80, 2);
        CHECK(uid2 > 0 && uid2 != uid, "a resize gives a new uid 0x%llx (old 0x%llx)", (long long)uid2,
              (long long)uid);

        seq = present(win, 1, 0, 0, 0, 0);
        code = check_error(seq);
        CHECK(code == 0 && wait_for_event_kind(AppleDRISurfaceNotifyBufferIdle, &uid_event, &index) &&
              index == 1 && uid_event == (uint32_t)uid2, "BufferIdle carries the new uid");
        CHECK(verify_window(win, 120, 80, expect_buffer1, NULL), "window shows the small buffer 1");

        seq = present(win, 2, 0, 0, 0, 0);
        code = check_error(seq);
        CHECK(code == 2, "Present of buffer 2 of 2 is BadValue (%d)", code);

        /* Destroy: a later Present fails.  The client that destroys does not get a Destroyed event. */
        {
            uint8_t req[12] = { 0 };

            memcpy(req + 8, &(uint32_t){ win }, 4);
            seq = dri_send(X_AppleDRIDestroySurface, req, sizeof(req), 1);
            code = check_error(seq);
            CHECK(code == 0, "DestroySurface had no error (%d)", code);
        }
        seq = present(win, 0, 0, 0, 0, 0);
        code = check_error(seq);
        CHECK(code == 8, "Present after the destroy is BadMatch (%d)", code);
        free_ring(&small);
    }

    /* Row sizes.  fb reads the rows of a pixmap in units of 8 bytes, so a tight odd width needs its own path. */
    present_ring_in_window(agent, 333, 77, 333 * 4, 1, "odd width 333x77 with tight rows");
    present_ring_in_window(agent, 97, 31, 97 * 4, 1, "odd width 97x31 with tight rows");
    present_ring_in_window(agent, 334, 77, 334 * 4, 1, "even width 334x77 with tight rows");
    present_ring_in_window(agent, 333, 77, 0, 1, "odd width 333x77 with the rows IOSurface chose");
    /* A row that is neither 8 byte aligned nor tight stays refused. */
    present_ring_in_window(agent, 334, 77, 334 * 4 + 4, 0, "row of 334x77 that is neither aligned nor tight");

    /* The window goes away with a live surface, and the server has to stay up. */
    CHECK(register_ring(agent, &ring, cookie), "registered the first ring again");
    uid = create_shared(win, cookie, WIN_W, WIN_H, 3);
    CHECK(uid > 0, "CreateSharedSurface after the destroy returned uid 0x%llx", (long long)uid);
    xcb_destroy_window(c, win);
    xcb_flush(c);
    {
        xcb_get_input_focus_reply_t *r = xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL);

        CHECK(r != NULL, "the server survives the destroy of a window with a surface");
        free(r);
    }

    free_ring(&ring);
    xcb_disconnect(c);
    printf("%s\n", failures == 0 ? "ALL PASSED" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
