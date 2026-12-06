/* xpb-requestor.m -- fetches X11 selections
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

#import "xpb-requestor.h"

const double XPBTransferTimeout = 5.0;

/* Bounds the number of property atoms that pbproxy interns. Atoms are never freed. */
#define MAX_TRANSFERS 64

typedef NS_ENUM(NSInteger, XPBTransferState) {
    XPBTransferWaitingForNotify,
    XPBTransferIncr,
};

@interface XPBTransfer : NSObject
@property (nonatomic) Atom selection;
@property (nonatomic) Atom target;
@property (nonatomic) Time time;
@property (nonatomic) Atom property;
@property (nonatomic) NSUInteger maxSize;
@property (nonatomic) XPBTransferState state;
@property (nonatomic) Atom type;
@property (nonatomic) int format;
@property (nonatomic, strong) NSMutableData *buffer;
@property (nonatomic, strong) NSMutableArray<XPBConvertResult> *completions;
@property (nonatomic, strong) dispatch_source_t timer;
@end

@implementation XPBTransfer
@end

@implementation XPBRequestor {
    NSMutableArray<XPBTransfer *> *_transfers;
    /* Free property atoms. */
    NSMutableArray<NSNumber *> *_freeProperties;
    /* Property -> the time it can be reused. An abandoned owner can still write to it until it gives up. */
    NSMutableDictionary<NSNumber *, NSDate *> *_quarantine;
    unsigned _propertyCount;
    BOOL _cancelled;
    Atom _incr;
}

- (instancetype)initWithDisplay:(XPBDisplay *)display
{
    Display *dpy = display.dpy;
    XSetWindowAttributes attributes = { 0 };

    self = [super init];
    if (!self)
        return nil;

    _display = display;
    _transfers = [NSMutableArray array];
    _freeProperties = [NSMutableArray array];
    _quarantine = [NSMutableDictionary dictionary];
    _incr = [display atom:@"INCR"];

    /* StructureNotifyMask reports a destroy: on an untrusted connection, any untrusted client can destroy it. */
    attributes.event_mask = PropertyChangeMask | StructureNotifyMask;
    _window = XCreateWindow(dpy, DefaultRootWindow(dpy), -10, -10, 1, 1, 0, CopyFromParent, InputOnly,
                            CopyFromParent, CWEventMask, &attributes);

    XStoreName(dpy, _window, "xpbproxy requestor");
    return self;
}

- (void)dealloc
{
    for (XPBTransfer *transfer in _transfers) {
        if (transfer.timer)
            dispatch_source_cancel(transfer.timer);
    }
}

- (Atom)takeProperty
{
    NSDate *now = [NSDate date];

    for (NSNumber *property in [_quarantine copy]) {
        if ([_quarantine[property] compare:now] != NSOrderedDescending) {
            [_quarantine removeObjectForKey:property];
            [_freeProperties addObject:property];
        }
    }

    if (_freeProperties.count) {
        Atom property = _freeProperties.firstObject.unsignedLongValue;
        [_freeProperties removeObjectAtIndex:0];
        return property;
    }
    if (_propertyCount < MAX_TRANSFERS) {
        NSString *name = [NSString stringWithFormat:@"_XQUARTZ_PBPROXY_%u", _propertyCount++];
        return [_display atom:name];
    }

    /* Every property is busy or quarantined. Reuse the quarantined one that waited longest. */
    NSNumber *oldest = [_quarantine keysSortedByValueUsingSelector:@selector(compare:)].firstObject;
    if (!oldest)
        return None;
    [_quarantine removeObjectForKey:oldest];
    return oldest.unsignedLongValue;
}

- (void)convertSelection:(Atom)selection
                  target:(Atom)target
                    time:(Time)time
                 maxSize:(NSUInteger)maxSize
              completion:(XPBConvertCompletion)completion
{
    [self convertSelection:selection target:target time:time maxSize:maxSize timeout:XPBTransferTimeout
                    result:^(NSData *data, Atom type, int format, BOOL timedOut) {
        completion(data, type, format);
    }];
}

- (void)convertSelection:(Atom)selection
                  target:(Atom)target
                    time:(Time)time
                 maxSize:(NSUInteger)maxSize
                 timeout:(double)timeout
                  result:(XPBConvertResult)completion
{
    /* A closed connection cannot carry a conversion, and a cancelled requestor takes no new work. */
    if (_display.closed || _cancelled) {
        completion(nil, None, 0, NO);
        return;
    }

    for (XPBTransfer *transfer in _transfers) {
        if (transfer.selection == selection && transfer.target == target && transfer.time == time &&
            transfer.maxSize >= maxSize) {
            [transfer.completions addObject:[completion copy]];
            return;
        }
    }

    Atom property = [self takeProperty];
    if (property == None) {
        xpbproxy_log(OS_LOG_TYPE_ERROR, "too many selection transfers in progress");
        completion(nil, None, 0, NO);
        return;
    }

    XPBTransfer *transfer = [XPBTransfer new];
    transfer.selection = selection;
    transfer.target = target;
    transfer.time = time;
    transfer.property = property;
    transfer.maxSize = maxSize;
    transfer.state = XPBTransferWaitingForNotify;
    transfer.completions = [NSMutableArray arrayWithObject:[completion copy]];

    __weak XPBRequestor *weakSelf = self;
    __weak XPBTransfer *weakTransfer = transfer;
    transfer.timer = XPBMakeTimer(_display.queue, timeout, ^{
        XPBRequestor *requestor = weakSelf;
        XPBTransfer *timedOut = weakTransfer;
        if (!requestor || !timedOut)
            return;
        xpbproxy_log(OS_LOG_TYPE_DEFAULT, "transfer of %s from %s timed out",
                     [requestor.display nameOfAtom:timedOut.target].UTF8String,
                     [requestor.display nameOfAtom:timedOut.selection].UTF8String);
        /* An owner that started INCR answered, so a stall after that is not silence. */
        BOOL silent = timedOut.state == XPBTransferWaitingForNotify;
        [requestor finish:timedOut data:nil quarantine:YES timedOut:silent];
        [requestor.display drain];
    });

    [_transfers addObject:transfer];

    /* Delete a property that an earlier transfer left, so that it does not look like the reply. */
    XDeleteProperty(_display.dpy, _window, property);
    XConvertSelection(_display.dpy, selection, target, property, _window, time);

    /* The caller can be draining another connection, which flushes only that one. */
    XFlush(_display.dpy);
}

/* A quarantined property is not reused for a while: its owner can still write to it. */
- (void)finish:(XPBTransfer *)transfer data:(NSData *)data quarantine:(BOOL)quarantine timedOut:(BOOL)timedOut
{
    if (![_transfers containsObject:transfer])
        return;

    [_transfers removeObject:transfer];
    dispatch_source_cancel(transfer.timer);
    transfer.timer = nil;

    if (!_display.closed) {
        XDeleteProperty(_display.dpy, _window, transfer.property);
        XFlush(_display.dpy);
    }

    /* Owners give up on a stalled INCR transfer within a few transfer timeouts. */
    if (quarantine)
        _quarantine[@(transfer.property)] = [NSDate dateWithTimeIntervalSinceNow:4 * XPBTransferTimeout];
    else
        [_freeProperties insertObject:@(transfer.property) atIndex:0];

    for (XPBConvertResult completion in transfer.completions)
        completion(data, transfer.type, transfer.format, timedOut);
}

- (void)cancelAll
{
    _cancelled = YES;
    for (XPBTransfer *transfer in [_transfers copy])
        [self finish:transfer data:nil quarantine:YES timedOut:NO];
}

- (XPBTransfer *)transferForProperty:(Atom)property
{
    for (XPBTransfer *transfer in _transfers) {
        if (transfer.property == property)
            return transfer;
    }
    return nil;
}

/* Reads and deletes a property. Returns nil on an error. Format 32 data comes back from Xlib as an array of long. */
- (NSData *)readProperty:(Atom)property type:(Atom *)type format:(int *)format limit:(NSUInteger)limit
{
    NSMutableData *data = [NSMutableData data];
    long offset = 0;
    unsigned long remaining = 0;

    do {
        unsigned char *chunk = NULL;
        unsigned long count = 0;
        size_t unit;

        if (XGetWindowProperty(_display.dpy, _window, property, offset, 65536, False, AnyPropertyType,
                               type, format, &count, &remaining, &chunk) != Success)
            return nil;

        /* ICCCM 2.4: a reply whose property is gone is a failure, not empty data. */
        if (*type == None) {
            if (chunk)
                XFree(chunk);
            return nil;
        }

        unit = *format == 32 ? sizeof(long) : *format == 16 ? sizeof(short) : 1;
        if (chunk) {
            [data appendBytes:chunk length:count * unit];
            XFree(chunk);
        }

        /* The offset counts 32-bit units of the property, whatever the format. */
        offset += (long)(count * (unsigned long)*format / 32);

        if (data.length > limit)
            return nil;
    } while (remaining > 0);

    XDeleteProperty(_display.dpy, _window, property);
    return data;
}

- (void)handleNotify:(XSelectionEvent *)event
{
    XPBTransfer *transfer = nil;

    if (event->property != None) {
        transfer = [self transferForProperty:event->property];
        /* Another client can write the reply property and send a SelectionNotify of its own. */
        if (transfer && (transfer.selection != event->selection || transfer.target != event->target))
            return;
    }
    else {
        /* The owner refused. Match the oldest conversion of that selection and target. */
        for (XPBTransfer *candidate in _transfers) {
            if (candidate.state == XPBTransferWaitingForNotify && candidate.selection == event->selection &&
                candidate.target == event->target) {
                transfer = candidate;
                break;
            }
        }
    }

    if (!transfer || transfer.state != XPBTransferWaitingForNotify)
        return;

    if (event->property == None) {
        [self finish:transfer data:nil quarantine:NO timedOut:NO];
        return;
    }

    Atom type = None;
    int format = 0;
    NSData *data = [self readProperty:transfer.property type:&type format:&format limit:transfer.maxSize];

    transfer.type = type;
    transfer.format = format;

    if (!data) {
        [self finish:transfer data:nil quarantine:NO timedOut:NO];
        return;
    }

    if (type == _incr) {
        /* The value is a lower bound on the size. Deleting the property started the transfer. */
        unsigned long hint = data.length >= sizeof(long) ? (unsigned long)*(const long *)data.bytes : 0;
        if (hint > transfer.maxSize) {
            /* The owner keeps writing chunks to this property, so do not reuse it soon. */
            [self finish:transfer data:nil quarantine:YES timedOut:NO];
            return;
        }
        transfer.state = XPBTransferIncr;
        transfer.buffer = [NSMutableData dataWithCapacity:hint];
        XPBRearmTimer(transfer.timer, XPBTransferTimeout);
        return;
    }

    [self finish:transfer data:data quarantine:NO timedOut:NO];
}

- (void)handlePropertyNotify:(XPropertyEvent *)event
{
    if (event->state != PropertyNewValue)
        return;

    XPBTransfer *transfer = [self transferForProperty:event->atom];
    if (!transfer || transfer.state != XPBTransferIncr)
        return;

    Atom type = None;
    int format = 0;
    NSUInteger room = transfer.maxSize - transfer.buffer.length;
    NSData *chunk = [self readProperty:transfer.property type:&type format:&format limit:room];

    if (!chunk) {
        [self finish:transfer data:nil quarantine:YES timedOut:NO];
        return;
    }

    transfer.type = type;
    transfer.format = format;

    if (chunk.length == 0) {
        /* A zero-length chunk ends an INCR transfer. */
        [self finish:transfer data:transfer.buffer quarantine:NO timedOut:NO];
        return;
    }

    [transfer.buffer appendData:chunk];
    XPBRearmTimer(transfer.timer, XPBTransferTimeout);
}

- (BOOL)handleEvent:(XEvent *)event
{
    switch (event->type) {
    case SelectionNotify:
        if (event->xselection.requestor != _window)
            return NO;
        [self handleNotify:&event->xselection];
        return YES;

    case PropertyNotify:
        if (event->xproperty.window != _window)
            return NO;
        [self handlePropertyNotify:&event->xproperty];
        return YES;

    case DestroyNotify:
        if (event->xdestroywindow.window != _window)
            return NO;
        xpbproxy_log(OS_LOG_TYPE_ERROR, "a client destroyed the requestor window");
        [self cancelAll];
        if (_destroyedHandler)
            _destroyedHandler();
        return YES;

    default:
        return NO;
    }
}

@end
