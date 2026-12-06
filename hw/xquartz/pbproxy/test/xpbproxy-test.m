/* xpbproxy-test.m -- tests pasteboard sync from outside pbproxy
 *
 * Copyright (c) 2026 Apple Inc. All rights reserved.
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

/*
 * Acts as X11 clients and as a Mac app at the same time. X11 owners run on their own threads with their own
 * connections because a pasteboard read on the main thread can wait on pbproxy, which then fetches from one of those
 * owners. Run it with test/run-xpbproxy-test.sh.
 */

#import <AppKit/AppKit.h>

#define Cursor X_Cursor
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/security.h>
#undef Cursor

#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

static const char *display_name;
static NSPasteboard *pasteboard;
static int failures, passes, skips;

/* Owners and connections that a failed test left open. The runner closes them after each test. */
static NSMutableArray *live_owners;
static Display *leftover_display;

#pragma mark - Utilities

static double
now(void)
{
    return [NSDate timeIntervalSinceReferenceDate];
}

static int
ignore_x_errors(Display *dpy, XErrorEvent *event)
{
    return 0;
}

/* Polls a condition until it returns YES or the timeout expires. */
static BOOL
wait_until(double timeout, BOOL (^condition)(void))
{
    double end = now() + timeout;

    do {
        if (condition())
            return YES;
        usleep(20000);
    } while (now() < end);
    return condition();
}

static NSString *
unique(NSString *prefix)
{
    return [NSString stringWithFormat:@"%@ %@", prefix, [NSUUID UUID].UUIDString];
}

static NSData *
utf8(NSString *string)
{
    return [string dataUsingEncoding:NSUTF8StringEncoding];
}

static NSData *
big_text(NSUInteger length)
{
    NSMutableData *data = [NSMutableData dataWithLength:length];
    char *bytes = data.mutableBytes;

    for (NSUInteger i = 0; i < length; i++)
        bytes[i] = (i % 64 == 63) ? '\n' : 'a' + (char)(i % 26);
    return data;
}

static NSData *
tiny_png(void)
{
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                    pixelsWide:2
                                                                    pixelsHigh:2
                                                                 bitsPerSample:8
                                                               samplesPerPixel:4
                                                                      hasAlpha:YES
                                                                      isPlanar:NO
                                                                colorSpaceName:NSDeviceRGBColorSpace
                                                                   bytesPerRow:0
                                                                  bitsPerPixel:0];
    return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

#define CHECK(cond, ...) do { \
        if (!(cond)) { \
            fprintf(stderr, "    FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
            fprintf(stderr, __VA_ARGS__); \
            fprintf(stderr, "\n"); \
            return NO; \
        } \
} while (0)

#pragma mark - X11 owner on its own thread

typedef NS_ENUM(NSInteger, OwnerMode) {
    OwnerNormal,
    OwnerUnresponsive,   /* Never answers a request. */
    OwnerForceIncr,      /* Sends every reply with INCR, in small chunks. */
    OwnerDieMidIncr,     /* Starts INCR, sends one chunk, and exits. */
};

@interface IncrSend : NSObject
@property (nonatomic) Window requestor;
@property (nonatomic) Atom property;
@property (nonatomic) Atom type;
@property (nonatomic, strong) NSData *data;
@property (nonatomic) NSUInteger offset;
@property (nonatomic) BOOL sentEnd;
@property (nonatomic) double deadline;
@end

@implementation IncrSend
@end

@interface TestOwner : NSObject
@property (nonatomic, readonly) Window window;
@property (atomic, readonly) NSUInteger requests;
- (instancetype)initWithSelection:(NSString *)selection
                          targets:(NSDictionary<NSString *, NSData *> *)targets
                             mode:(OwnerMode)mode
                          display:(Display *)dpy;
- (BOOL)start;
/* Closes the connection, as an exiting client does. */
- (void)exitOwner;
@end

@implementation TestOwner {
    NSString *_selectionName;
    NSDictionary<NSString *, NSData *> *_targets;
    OwnerMode _mode;
    Display *_dpy;
    Atom _selection;
    Time _time;
    NSThread *_thread;
    dispatch_semaphore_t _started;
    dispatch_semaphore_t _stopped;
    volatile BOOL _stop;
    BOOL _joined;
    BOOL _acquired;
    NSMutableArray<IncrSend *> *_incrs;
}

- (instancetype)initWithSelection:(NSString *)selection
                          targets:(NSDictionary<NSString *, NSData *> *)targets
                             mode:(OwnerMode)mode
                          display:(Display *)dpy
{
    self = [super init];
    if (!self)
        return nil;

    _selectionName = selection;
    _targets = targets;
    _mode = mode;
    _dpy = dpy ?: XOpenDisplay(display_name);
    _started = dispatch_semaphore_create(0);
    _stopped = dispatch_semaphore_create(0);
    _incrs = [NSMutableArray array];
    return self;
}

- (BOOL)start
{
    if (!_dpy)
        return NO;

    [live_owners addObject:self];
    _thread = [[NSThread alloc] initWithTarget:self selector:@selector(run) object:nil];
    [_thread start];
    dispatch_semaphore_wait(_started, DISPATCH_TIME_FOREVER);
    return _acquired;
}

- (void)exitOwner
{
    /* The thread signals once when it closes its connection, even if it exits on its own. */
    _stop = YES;
    if (_thread && !_joined) {
        dispatch_semaphore_wait(_stopped, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
        _joined = YES;
    }
    [live_owners removeObject:self];
}

- (Time)serverTime
{
    Atom atom = XInternAtom(_dpy, "XPBTEST_TIME", False);
    XEvent event;

    XChangeProperty(_dpy, _window, atom, XA_STRING, 8, PropModeAppend, NULL, 0);
    XWindowEvent(_dpy, _window, PropertyChangeMask, &event);
    return event.xproperty.time;
}

- (void)notify:(XSelectionRequestEvent *)request property:(Atom)property
{
    XEvent reply = { 0 };

    reply.xselection.type = SelectionNotify;
    reply.xselection.requestor = request->requestor;
    reply.xselection.selection = request->selection;
    reply.xselection.target = request->target;
    reply.xselection.property = property;
    reply.xselection.time = request->time;
    XSendEvent(_dpy, request->requestor, False, NoEventMask, &reply);
}

- (void)answer:(XSelectionRequestEvent *)request
{
    Atom targetsAtom = XInternAtom(_dpy, "TARGETS", False);
    Atom property = request->property ?: request->target;
    char *raw = XGetAtomName(_dpy, request->target);
    NSString *target = raw ? [NSString stringWithUTF8String:raw] : @"";

    if (raw)
        XFree(raw);
    _requests++;

    if (_mode == OwnerUnresponsive)
        return;

    if (request->target == targetsAtom) {
        NSMutableArray *names = [NSMutableArray arrayWithObject:@"TARGETS"];
        [names addObjectsFromArray:_targets.allKeys];
        NSMutableData *atoms = [NSMutableData dataWithLength:names.count * sizeof(long)];
        long *values = atoms.mutableBytes;
        for (NSUInteger i = 0; i < names.count; i++)
            values[i] = (long)XInternAtom(_dpy, [names[i] UTF8String], False);
        XChangeProperty(_dpy, request->requestor, property, XA_ATOM, 32, PropModeReplace, atoms.bytes,
                        (int)names.count);
        [self notify:request property:property];
        return;
    }

    NSData *data = _targets[target];
    if (!data) {
        [self notify:request property:None];
        return;
    }

    BOOL incr = _mode == OwnerForceIncr || _mode == OwnerDieMidIncr || data.length > 64 * 1024;
    if (!incr) {
        XChangeProperty(_dpy, request->requestor, property, request->target, 8, PropModeReplace, data.bytes,
                        (int)data.length);
        [self notify:request property:property];
        return;
    }

    IncrSend *send = [IncrSend new];
    send.requestor = request->requestor;
    send.property = property;
    send.type = request->target;
    send.data = data;
    send.deadline = now() + 10;
    [_incrs addObject:send];

    long size = (long)data.length;
    XSelectInput(_dpy, request->requestor, PropertyChangeMask);
    XChangeProperty(_dpy, request->requestor, property, XInternAtom(_dpy, "INCR", False), 32, PropModeReplace,
                    (unsigned char *)&size, 1);
    [self notify:request property:property];
}

- (void)propertyDeleted:(XPropertyEvent *)event
{
    NSUInteger chunk = (_mode == OwnerForceIncr || _mode == OwnerDieMidIncr) ? 4096 : 65536;

    for (IncrSend *send in [_incrs copy]) {
        if (send.requestor != event->window || send.property != event->atom)
            continue;
        if (send.sentEnd) {
            [_incrs removeObject:send];
            return;
        }
        NSUInteger length = MIN(chunk, send.data.length - send.offset);
        XChangeProperty(_dpy, send.requestor, send.property, send.type, 8, PropModeReplace,
                        (const unsigned char *)send.data.bytes + send.offset, (int)length);
        send.offset += length;
        send.sentEnd = (length == 0);
        send.deadline = now() + 10;
        if (_mode == OwnerDieMidIncr && send.offset > 0)
            _stop = YES;
        return;
    }
}

- (void)run
{
    @autoreleasepool {
        XSetWindowAttributes attributes = { 0 };

        attributes.event_mask = PropertyChangeMask;
        _window = XCreateWindow(_dpy, DefaultRootWindow(_dpy), 0, 0, 1, 1, 0, CopyFromParent, InputOnly,
                                CopyFromParent, CWEventMask, &attributes);
        _selection = XInternAtom(_dpy, _selectionName.UTF8String, False);
        _time = [self serverTime];
        XSetSelectionOwner(_dpy, _selection, _window, _time);
        _acquired = XGetSelectionOwner(_dpy, _selection) == _window;
        XFlush(_dpy);
        dispatch_semaphore_signal(_started);

        while (!_stop) {
            @autoreleasepool {
                fd_set fds;
                struct timeval tv = { 0, 20000 };
                int fd = ConnectionNumber(_dpy);

                FD_ZERO(&fds);
                FD_SET(fd, &fds);
                if (!XPending(_dpy))
                    select(fd + 1, &fds, NULL, NULL, &tv);

                while (!_stop && XPending(_dpy)) {
                    XEvent event;
                    XNextEvent(_dpy, &event);
                    if (event.type == SelectionRequest)
                        [self answer:&event.xselectionrequest];
                    else if (event.type == PropertyNotify && event.xproperty.state == PropertyDelete)
                        [self propertyDeleted:&event.xproperty];
                }
                for (IncrSend *send in [_incrs copy]) {
                    if (now() > send.deadline)
                        [_incrs removeObject:send];
                }
                XFlush(_dpy);
            }
        }

        XCloseDisplay(_dpy);
        _dpy = NULL;
        dispatch_semaphore_signal(_stopped);
    }
}

@end

#pragma mark - X11 requestor on the main thread

static Display *req_dpy;
static Window req_window;

static Atom
atom(const char *name)
{
    return XInternAtom(req_dpy, name, False);
}

static Window
selection_owner(const char *selection)
{
    return XGetSelectionOwner(req_dpy, atom(selection));
}

static BOOL
next_event(XEvent *event, double end)
{
    while (now() < end) {
        if (XPending(req_dpy)) {
            XNextEvent(req_dpy, event);
            return YES;
        }
        fd_set fds;
        struct timeval tv = { 0, 20000 };
        int fd = ConnectionNumber(req_dpy);
        FD_ZERO(&fds);
        FD_SET(fd, &fds);
        select(fd + 1, &fds, NULL, NULL, &tv);
    }
    return NO;
}

static NSData *
read_property(Atom property, Atom *type)
{
    NSMutableData *data = [NSMutableData data];
    long offset = 0;
    unsigned long remaining = 0;
    int format = 0;

    do {
        unsigned char *chunk = NULL;
        unsigned long count = 0;
        if (XGetWindowProperty(req_dpy, req_window, property, offset, 1 << 20, False, AnyPropertyType, type,
                               &format, &count, &remaining, &chunk) != Success)
            return nil;
        size_t unit = format == 32 ? sizeof(long) : format == 16 ? sizeof(short) : 1;
        if (chunk) {
            [data appendBytes:chunk length:count * unit];
            XFree(chunk);
        }
        offset += (long)(count * (unsigned long)format / 32);
    } while (remaining > 0);
    XDeleteProperty(req_dpy, req_window, property);
    return data;
}

/* Converts a selection, handling INCR transfers. Returns nil on refusal or timeout. */
static NSData *
convert(const char *selection, const char *target, double timeout, Atom *typeOut)
{
    Atom property = atom("XPBTEST_REPLY");
    Atom incr = atom("INCR");
    Atom type = None;
    double end = now() + timeout;
    XEvent event;

    XDeleteProperty(req_dpy, req_window, property);
    XConvertSelection(req_dpy, atom(selection), atom(target), property, req_window, CurrentTime);
    XFlush(req_dpy);

    while (next_event(&event, end)) {
        if (event.type != SelectionNotify || event.xselection.requestor != req_window)
            continue;
        if (event.xselection.property == None)
            return nil;

        NSData *data = read_property(property, &type);
        if (type != incr) {
            if (typeOut)
                *typeOut = type;
            return data;
        }

        NSMutableData *all = [NSMutableData data];
        while (next_event(&event, end)) {
            if (event.type != PropertyNotify || event.xproperty.window != req_window ||
                event.xproperty.atom != property || event.xproperty.state != PropertyNewValue)
                continue;
            NSData *chunk = read_property(property, &type);
            if (chunk.length == 0) {
                if (typeOut)
                    *typeOut = type;
                return all;
            }
            [all appendData:chunk];
        }
        return nil;
    }
    return nil;
}

static NSArray<NSString *> *
targets_of(const char *selection)
{
    Atom type = None;
    NSData *data = convert(selection, "TARGETS", 3, &type);
    NSMutableArray *names = [NSMutableArray array];
    const long *values = data.bytes;

    for (NSUInteger i = 0; i < data.length / sizeof(long); i++) {
        char *name = XGetAtomName(req_dpy, (Atom)values[i]);
        if (name) {
            [names addObject:[NSString stringWithUTF8String:name]];
            XFree(name);
        }
    }
    return names;
}

/* Waits until pbproxy (any owner other than notOurs) owns the selection. */
static BOOL
wait_for_pbproxy_owner(const char *selection, Window notOurs, double timeout)
{
    return wait_until(timeout, ^BOOL {
        Window owner = selection_owner(selection);
        return owner != None && owner != notOurs;
    });
}

static BOOL
pasteboard_has_string(NSString *string, double timeout)
{
    return wait_until(timeout, ^BOOL {
        return [[pasteboard stringForType:NSPasteboardTypeString] isEqualToString:string];
    });
}

static void
set_pasteboard_string(NSString *string, NSArray<NSString *> *extraTypes)
{
    [pasteboard clearContents];
    [pasteboard declareTypes:[@[ NSPasteboardTypeString ] arrayByAddingObjectsFromArray:extraTypes] owner:nil];
    [pasteboard setString:string forType:NSPasteboardTypeString];
    for (NSString *type in extraTypes)
        [pasteboard setData:[NSData data] forType:type];
}

#pragma mark - Tests

/* All offered targets sync to the pasteboard, and pbproxy leaves the X11 owner in place. */
static BOOL
test_x11_to_pasteboard(void)
{
    NSString *text = unique(@"hello from X11");
    NSData *html = utf8(@"<b>hello</b>");
    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(text), @"text/html": html }
                                                       mode:OwnerNormal
                                                    display:NULL];

    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(text, 3), "pasteboard has %s",
          [pasteboard stringForType:NSPasteboardTypeString].UTF8String);
    CHECK([[pasteboard dataForType:@"public.html"] isEqualToData:html], "public.html missing or wrong");
    CHECK([pasteboard.types containsObject:@"org.xquartz.pbproxy.source"], "no provenance stamp");
    CHECK(selection_owner("CLIPBOARD") == owner.window, "pbproxy took CLIPBOARD from a live owner");
    [owner exitOwner];
    return YES;
}

/* XQuartz#296: a copy offering both text and an image preserves both types. */
static BOOL
test_text_and_image(void)
{
    NSData *png = tiny_png();
    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(@"1"), @"image/png": png }
                                                       mode:OwnerNormal
                                                    display:NULL];

    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(@"1", 3), "pasteboard has %s",
          [pasteboard stringForType:NSPasteboardTypeString].UTF8String);
    CHECK([pasteboard.types containsObject:@"public.png"], "public.png missing");
    CHECK([[pasteboard dataForType:@"public.png"] isEqualToData:png], "promised PNG did not resolve");
    CHECK(selection_owner("CLIPBOARD") == owner.window, "pbproxy took CLIPBOARD");
    NSData *back = convert("CLIPBOARD", "UTF8_STRING", 3, NULL);
    CHECK([back isEqualToData:utf8(@"1")], "an X11 paste no longer gets the text");
    [owner exitOwner];
    return YES;
}

/* text/uri-list becomes one pasteboard item per URI. */
static BOOL
test_uri_list(void)
{
    NSData *list = utf8(@"file:///tmp/a\r\nhttps://www.xquartz.org/\r\n");
    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"text/uri-list": list }
                                                       mode:OwnerNormal
                                                    display:NULL];

    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(wait_until(3, ^BOOL { return pasteboard.pasteboardItems.count == 2; }), "expected 2 items, got %lu",
          (unsigned long)pasteboard.pasteboardItems.count);
    CHECK([[pasteboard.pasteboardItems[0] stringForType:@"public.file-url"] isEqualToString:@"file:///tmp/a"],
          "first item is not the file URL");
    CHECK([[pasteboard.pasteboardItems[1] stringForType:@"public.url"] isEqualToString:@"https://www.xquartz.org/"],
          "second item is not the web URL");
    [owner exitOwner];
    return YES;
}

/* A Mac copy reaches X11, and the change shows up without activation. */
static BOOL
test_pasteboard_to_x11(void)
{
    NSString *text = unique(@"from the Mac é");
    NSData *html = utf8(@"<i>mac</i>");
    double start = now();

    [pasteboard clearContents];
    [pasteboard declareTypes:@[ NSPasteboardTypeString, NSPasteboardTypeHTML ] owner:nil];
    [pasteboard setString:text forType:NSPasteboardTypeString];
    [pasteboard setData:html forType:NSPasteboardTypeHTML];

    CHECK(wait_until(3, ^BOOL {
        NSData *data = convert("CLIPBOARD", "UTF8_STRING", 1, NULL);
        return [data isEqualToData:utf8(text)];
    }), "X11 did not get the Mac copy");
    printf("    (pasteboard change reached X11 in %.0f ms)\n", (now() - start) * 1000);

    NSArray *targets = targets_of("CLIPBOARD");
    CHECK([targets containsObject:@"UTF8_STRING"] && [targets containsObject:@"text/html"] &&
          [targets containsObject:@"TIMESTAMP"] && [targets containsObject:@"COMPOUND_TEXT"],
          "TARGETS is %s", [targets componentsJoinedByString:@" "].UTF8String);
    CHECK([convert("CLIPBOARD", "text/html", 3, NULL) isEqualToData:html], "text/html wrong");

    NSData *latin1 = convert("CLIPBOARD", "STRING", 3, NULL);
    CHECK([latin1 isEqualToData:[text dataUsingEncoding:NSISOLatin1StringEncoding]], "STRING is not Latin-1");

    Atom type = None;
    NSData *timestamp = convert("CLIPBOARD", "TIMESTAMP", 3, &type);
    CHECK(timestamp.length == sizeof(long) && type == XA_INTEGER, "TIMESTAMP is not an INTEGER");
    return YES;
}

/* While pbproxy owns CLIPBOARD, each paste reads the current pasteboard contents (e.g., pbcopy in an xterm). */
static BOOL
test_live_read(void)
{
    NSString *text = unique(@"live");

    CHECK(wait_for_pbproxy_owner("CLIPBOARD", None, 3), "pbproxy does not own CLIPBOARD");
    set_pasteboard_string(text, @[]);
    CHECK([convert("CLIPBOARD", "UTF8_STRING", 3, NULL) isEqualToData:utf8(text)], "the paste was stale");
    return YES;
}

/* Text larger than the eager limit is promised on the pasteboard and fetched on demand via INCR. */
static BOOL
test_large_x11_to_pasteboard(void)
{
    NSData *text = big_text(3 * 1024 * 1024);
    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": text }
                                                       mode:OwnerNormal
                                                    display:NULL];

    NSInteger before = pasteboard.changeCount;

    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(wait_until(3, ^BOOL {
        return pasteboard.changeCount != before && [pasteboard.types containsObject:NSPasteboardTypeString];
    }), "no text type on the pasteboard");
    NSData *pasted = [pasteboard dataForType:NSPasteboardTypeString];
    CHECK([pasted isEqualToData:text], "the large text did not resolve: got %lu of %lu bytes",
          (unsigned long)pasted.length, (unsigned long)text.length);
    [owner exitOwner];
    return YES;
}

/* pbproxy sends data larger than one request with INCR. */
static BOOL
test_large_pasteboard_to_x11(void)
{
    NSData *text = big_text(8 * 1024 * 1024);
    NSString *string = [[NSString alloc] initWithData:text encoding:NSUTF8StringEncoding];

    set_pasteboard_string(string, @[]);

    /* pbproxy can still serve the earlier copy until it sees the change. */
    __block NSData *back = nil;
    CHECK(wait_until(20, ^BOOL {
        back = convert("CLIPBOARD", "UTF8_STRING", 10, NULL);
        return back.length == text.length;
    }), "got %lu bytes", (unsigned long)back.length);
    CHECK([back isEqualToData:text], "the large text is corrupt");
    return YES;
}

/* XQuartz#142: an owner that never answers does not stop later copies. */
static BOOL
test_unresponsive_owner(void)
{
    NSString *text = unique(@"after the unresponsive owner");
    TestOwner *silent = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                     targets:@{ @"UTF8_STRING": utf8(@"never sent") }
                                                        mode:OwnerUnresponsive
                                                     display:NULL];

    CHECK([silent start], "could not own CLIPBOARD");
    CHECK(wait_until(3, ^BOOL { return silent.requests > 0; }), "pbproxy never asked the silent owner");

    /* Wait past the 5-second deadline. A wedged pbproxy then misses the next copy. */
    sleep(6);

    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(text) }
                                                       mode:OwnerNormal
                                                    display:NULL];
    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(text, 3), "sync stopped after the unresponsive owner");
    [silent exitOwner];
    [owner exitOwner];
    return YES;
}

/* An owner that exits in the middle of INCR does not stop later copies. */
static BOOL
test_owner_dies_mid_incr(void)
{
    NSString *text = unique(@"after the INCR owner died");
    TestOwner *dying = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": big_text(12 * 1024) }
                                                       mode:OwnerDieMidIncr
                                                    display:NULL];

    CHECK([dying start], "could not own CLIPBOARD");
    CHECK(wait_until(3, ^BOOL { return dying.requests > 1; }), "pbproxy never asked for the data");
    [dying exitOwner];

    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(text) }
                                                       mode:OwnerNormal
                                                    display:NULL];
    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(text, 3), "sync stopped after the owner died mid-INCR");
    [owner exitOwner];
    return YES;
}

/* Text that pbproxy fetched survives the exit of its owner. */
static BOOL
test_owner_exit_keeps_text(void)
{
    NSString *text = unique(@"keep me");
    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(text) }
                                                       mode:OwnerNormal
                                                    display:NULL];

    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(text, 3), "the copy did not reach the pasteboard");
    Window window = owner.window;
    [owner exitOwner];

    CHECK(wait_for_pbproxy_owner("CLIPBOARD", window, 3), "pbproxy did not take CLIPBOARD after the exit");
    CHECK([convert("CLIPBOARD", "UTF8_STRING", 3, NULL) isEqualToData:utf8(text)], "the text was lost");
    return YES;
}

/* freedesktop.org ClipboardManager: SAVE_TARGETS preserves every target, including private ones. */
static BOOL
test_save_targets(void)
{
    NSString *text = unique(@"saved");
    NSData *private = big_text(100 * 1024);
    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(text),
                                                               @"application/x-xpbproxy-test": private }
                                                       mode:OwnerNormal
                                                    display:NULL];

    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(text, 3), "the copy did not reach the pasteboard");
    CHECK(selection_owner("CLIPBOARD_MANAGER") != None, "nobody owns CLIPBOARD_MANAGER");

    Atom type = None;
    NSData *reply = convert("CLIPBOARD_MANAGER", "SAVE_TARGETS", 10, &type);
    CHECK(reply != nil, "SAVE_TARGETS was refused");

    Window window = owner.window;
    [owner exitOwner];
    CHECK(wait_for_pbproxy_owner("CLIPBOARD", window, 3), "pbproxy did not take CLIPBOARD after the exit");
    CHECK([convert("CLIPBOARD", "application/x-xpbproxy-test", 5, NULL) isEqualToData:private],
          "the private target was not saved");
    return YES;
}

/* Another clipboard manager pauses CLIPBOARD-to-pasteboard sync, and its exit resumes it. */
static BOOL
test_second_clipboard_manager(void)
{
    Display *dpy = XOpenDisplay(display_name);
    CHECK(dpy != NULL, "cannot open the display");
    leftover_display = dpy;
    Window manager = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    NSString *paused = unique(@"while paused");
    NSString *resumed = unique(@"resumed");

    XSetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD_MANAGER", False), manager, CurrentTime);
    XSync(dpy, False);
    usleep(300000);

    TestOwner *first = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(paused) }
                                                       mode:OwnerNormal
                                                    display:NULL];
    CHECK([first start], "could not own CLIPBOARD");
    CHECK(!pasteboard_has_string(paused, 1.5), "pbproxy synced while another manager ran");
    [first exitOwner];

    XCloseDisplay(dpy);
    leftover_display = NULL;
    CHECK(wait_until(3, ^BOOL { return selection_owner("CLIPBOARD_MANAGER") != None; }),
          "pbproxy did not claim CLIPBOARD_MANAGER again");

    TestOwner *second = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                     targets:@{ @"UTF8_STRING": utf8(resumed) }
                                                        mode:OwnerNormal
                                                     display:NULL];
    CHECK([second start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(resumed, 3), "sync did not resume");
    [second exitOwner];
    return YES;
}

/* A concealed Mac copy, such as a password, stays off X11. */
static BOOL
test_concealed(void)
{
    NSString *secret = unique(@"hunter2");

    set_pasteboard_string(unique(@"before the secret"), @[]);
    CHECK(wait_until(3, ^BOOL { return selection_owner("CLIPBOARD") != None; }), "nobody owns CLIPBOARD");

    set_pasteboard_string(secret, @[ @"org.nspasteboard.ConcealedType" ]);
    usleep(1500000);

    NSData *pasted = convert("CLIPBOARD", "UTF8_STRING", 2, NULL);
    CHECK(![pasted isEqualToData:utf8(secret)], "X11 could read the concealed copy");
    CHECK(![targets_of("CLIPBOARD") containsObject:@"UTF8_STRING"] || pasted == nil ||
          ![pasted isEqualToData:utf8(secret)], "TARGETS offered the concealed copy");
    return YES;
}

/* A Mac image reaches X11 as PNG. */
static BOOL
test_image_to_x11(void)
{
    NSImage *image = [[NSImage alloc] initWithData:tiny_png()];

    [pasteboard clearContents];
    [pasteboard declareTypes:@[ NSPasteboardTypeTIFF ] owner:nil];
    [pasteboard setData:image.TIFFRepresentation forType:NSPasteboardTypeTIFF];

    __block NSData *png = nil;
    CHECK(wait_until(3, ^BOOL {
        png = convert("CLIPBOARD", "image/png", 1, NULL);
        return png.length > 0;
    }), "no image/png from pbproxy");
    CHECK([NSBitmapImageRep imageRepWithData:png] != nil, "image/png does not decode");
    return YES;
}

/* An untrusted (ssh -X) owner can answer pbproxy. Needs the SECURITY extension. */
static BOOL
test_untrusted_owner(void)
{
    int major = 0, minor = 0;

    if (!XSecurityQueryExtension(req_dpy, &major, &minor)) {
        printf("    (skipped: the server lacks SECURITY)\n");
        skips++;
        return YES;
    }

    XSecurityAuthorizationAttributes attributes = { 0 };
    XSecurityAuthorization authId = 0;
    Xauth *in = XSecurityAllocXauth();
    CHECK(in != NULL, "out of memory");
    in->name = "MIT-MAGIC-COOKIE-1";
    in->name_length = (unsigned short)strlen(in->name);
    attributes.trust_level = XSecurityClientUntrusted;

    Xauth *out = XSecurityGenerateAuthorization(req_dpy, in, XSecurityTrustLevel, &attributes, &authId);
    XSecurityFreeXauth(in);
    CHECK(out != NULL, "could not generate an untrusted authorization");

    XSetAuthorization(out->name, out->name_length, out->data, out->data_length);
    Display *untrusted = XOpenDisplay(display_name);
    XSetAuthorization(NULL, 0, NULL, 0);
    XSecurityFreeXauth(out);
    CHECK(untrusted != NULL, "could not connect as an untrusted client");

    NSString *text = unique(@"from an untrusted client");
    TestOwner *owner = [[TestOwner alloc] initWithSelection:@"CLIPBOARD"
                                                    targets:@{ @"UTF8_STRING": utf8(text) }
                                                       mode:OwnerNormal
                                                    display:untrusted];
    CHECK([owner start], "could not own CLIPBOARD");
    CHECK(pasteboard_has_string(text, 3), "the untrusted copy did not reach the pasteboard");
    [owner exitOwner];
    return YES;
}

#pragma mark - Main

typedef BOOL (*test_fn)(void);

static const struct {
    const char *name;
    test_fn fn;
} tests[] = {
    { "x11-to-pasteboard", test_x11_to_pasteboard },
    { "text-and-image", test_text_and_image },
    { "uri-list", test_uri_list },
    { "pasteboard-to-x11", test_pasteboard_to_x11 },
    { "live-read", test_live_read },
    { "large-x11-to-pasteboard", test_large_x11_to_pasteboard },
    { "large-pasteboard-to-x11", test_large_pasteboard_to_x11 },
    { "unresponsive-owner", test_unresponsive_owner },
    { "owner-dies-mid-incr", test_owner_dies_mid_incr },
    { "owner-exit-keeps-text", test_owner_exit_keeps_text },
    { "save-targets", test_save_targets },
    { "second-clipboard-manager", test_second_clipboard_manager },
    { "concealed", test_concealed },
    { "image-to-x11", test_image_to_x11 },
    { "untrusted-owner", test_untrusted_owner },
};

static void __attribute__((noreturn))
usage(void)
{
    fprintf(stderr, "usage: xpbproxy-test [-display NAME] [-pasteboard NAME|general] [-only TEST[,TEST...]]\n"
                    "Tests:");
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
        fprintf(stderr, " %s", tests[i].name);
    fprintf(stderr, "\n");
    exit(2);
}

int
main(int argc, const char *argv[])
{
    @autoreleasepool {
        const char *pasteboard_name = "org.xquartz.pbproxy.test";
        const char *only = NULL;

        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "-display") && i + 1 < argc)
                display_name = argv[++i];
            else if (!strcmp(argv[i], "-pasteboard") && i + 1 < argc)
                pasteboard_name = argv[++i];
            else if (!strcmp(argv[i], "-only") && i + 1 < argc)
                only = argv[++i];
            else
                usage();
        }

        pasteboard = strcmp(pasteboard_name, "general") ? [NSPasteboard pasteboardWithName:@(pasteboard_name)]
                                                        : NSPasteboard.generalPasteboard;

        XSetErrorHandler(ignore_x_errors);
        req_dpy = XOpenDisplay(display_name);
        if (!req_dpy) {
            fprintf(stderr, "cannot open display %s\n", display_name ?: getenv("DISPLAY"));
            return 77;
        }
        XSetWindowAttributes attributes = { 0 };
        attributes.event_mask = PropertyChangeMask;
        req_window = XCreateWindow(req_dpy, DefaultRootWindow(req_dpy), 0, 0, 1, 1, 0, CopyFromParent, InputOnly,
                                   CopyFromParent, CWEventMask, &attributes);

        /* The caller started pbproxy, so if it never comes up, treat that as a failure. */
        if (!wait_until(10, ^BOOL { return selection_owner("CLIPBOARD_MANAGER") != None; })) {
            fprintf(stderr, "pbproxy is not running: nobody owns CLIPBOARD_MANAGER\n");
            return 1;
        }

        live_owners = [NSMutableArray array];

        for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
            if (only && ![[@(only) componentsSeparatedByString:@","] containsObject:@(tests[i].name)])
                continue;
            printf("%s\n", tests[i].name);
            fflush(stdout);
            @autoreleasepool {
                if (tests[i].fn()) {
                    passes++;
                    printf("    ok\n");
                }
                else {
                    failures++;
                }
                for (TestOwner *owner in [live_owners copy])
                    [owner exitOwner];
                if (leftover_display) {
                    XCloseDisplay(leftover_display);
                    leftover_display = NULL;
                }
            }
            fflush(stdout);
        }

        printf("%d passed, %d failed, %d skipped\n", passes - skips, failures, skips);
        return failures ? 1 : 0;
    }
}
