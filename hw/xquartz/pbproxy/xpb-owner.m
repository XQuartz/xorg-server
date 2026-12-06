/* xpb-owner.m -- serves an X11 selection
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

#import "xpb-owner.h"
#import "xpb-requestor.h"

#include <X11/Xatom.h>

/* The INCR chunk size. Small chunks keep each request short. */
#define INCR_CHUNK_BYTES (256 * 1024)

@interface XPBOutgoingIncr : NSObject
@property (nonatomic) Window requestor;
@property (nonatomic) Atom property;
@property (nonatomic) Atom type;
@property (nonatomic) int format;
@property (nonatomic, strong) NSData *data;
@property (nonatomic) NSUInteger offset;
@property (nonatomic) BOOL sentEnd;
@property (nonatomic, strong) dispatch_source_t timer;
@end

@implementation XPBOutgoingIncr
@end

@implementation XPBOwner {
    XPBDisplay *_display;
    Window _window;
    /* Changes on each acquire, so that a late answer for an older ownership is refused. */
    NSUInteger _generation;
    NSMutableArray<XPBOutgoingIncr *> *_incrs;
}

- (instancetype)initWithDisplay:(XPBDisplay *)display window:(Window)window selection:(Atom)selection
{
    self = [super init];
    if (!self)
        return nil;

    _display = display;
    _window = window;
    _selection = selection;
    _incrs = [NSMutableArray array];
    return self;
}

- (void)dealloc
{
    for (XPBOutgoingIncr *incr in _incrs)
        dispatch_source_cancel(incr.timer);
}

- (BOOL)acquireWithSource:(id<XPBOwnerSource>)source time:(Time)time
{
    Display *dpy = _display.dpy;

    XSetSelectionOwner(dpy, _selection, _window, time);
    if (XGetSelectionOwner(dpy, _selection) != _window) {
        xpbproxy_log(OS_LOG_TYPE_ERROR, "could not take ownership of %s",
                     [_display nameOfAtom:_selection].UTF8String);
        return NO;
    }

    _generation++;
    _owned = YES;
    _acquiredTime = time;
    _source = source;
    return YES;
}

- (void)relinquish
{
    if (!_owned)
        return;

    _owned = NO;
    _source = nil;
    _generation++;

    /* The acquisition time makes the server ignore this request if a newer owner exists. */
    XSetSelectionOwner(_display.dpy, _selection, None, _acquiredTime);
}

- (void)sendNotify:(XSelectionRequestEvent *)request property:(Atom)property
{
    XEvent reply = { 0 };

    reply.xselection.type = SelectionNotify;
    reply.xselection.display = _display.dpy;
    reply.xselection.requestor = request->requestor;
    reply.xselection.selection = request->selection;
    reply.xselection.target = request->target;
    reply.xselection.property = property;
    reply.xselection.time = request->time;

    /* ICCCM 2.2: an empty event mask, and no propagation. */
    XSendEvent(_display.dpy, request->requestor, False, NoEventMask, &reply);
}

/* Writes a reply property, or starts INCR. Returns NO if the data cannot be sent. */
- (BOOL)writeData:(NSData *)data type:(Atom)type format:(int)format to:(Window)requestor property:(Atom)property
{
    size_t unit = format == 32 ? sizeof(long) : format == 16 ? sizeof(short) : 1;
    NSUInteger limit = MIN(_display.maxPropertyBytes, (NSUInteger)4 * 1024 * 1024);

    if (data.length <= limit || format != 8) {
        XChangeProperty(_display.dpy, requestor, property, type, format, PropModeReplace, data.bytes,
                        (int)(data.length / unit));
        return YES;
    }

    /* ICCCM 2.7.2: announce the size with an INCR property, then send chunks as the requestor deletes them. */
    XPBOutgoingIncr *incr = [XPBOutgoingIncr new];
    incr.requestor = requestor;
    incr.property = property;
    incr.type = type;
    incr.format = format;
    incr.data = data;

    __weak XPBOwner *weakSelf = self;
    __weak XPBOutgoingIncr *weakIncr = incr;
    incr.timer = XPBMakeTimer(_display.queue, XPBTransferTimeout, ^{
        XPBOwner *owner = weakSelf;
        XPBOutgoingIncr *timedOut = weakIncr;
        if (!owner || !timedOut)
            return;
        xpbproxy_log(OS_LOG_TYPE_DEFAULT, "INCR transfer to window 0x%lx timed out", timedOut.requestor);
        [owner finishIncr:timedOut];
        [owner->_display drain];
    });
    [_incrs addObject:incr];

    [_display selectPropertyEventsOnWindow:requestor];
    long size = (long)data.length;
    XChangeProperty(_display.dpy, requestor, property, [_display atom:@"INCR"], 32, PropModeReplace,
                    (unsigned char *)&size, 1);
    return YES;
}

- (void)finishIncr:(XPBOutgoingIncr *)incr
{
    dispatch_source_cancel(incr.timer);
    [_incrs removeObject:incr];
    [_display deselectPropertyEventsOnWindow:incr.requestor];
}

- (BOOL)handleIncrPropertyNotify:(XPropertyEvent *)event
{
    if (event->state != PropertyDelete)
        return NO;

    for (XPBOutgoingIncr *incr in [_incrs copy]) {
        if (incr.requestor != event->window || incr.property != event->atom)
            continue;

        if (incr.sentEnd) {
            [self finishIncr:incr];
            return YES;
        }

        NSUInteger length = MIN((NSUInteger)INCR_CHUNK_BYTES, incr.data.length - incr.offset);
        XChangeProperty(_display.dpy, incr.requestor, incr.property, incr.type, 8, PropModeReplace,
                        (const unsigned char *)incr.data.bytes + incr.offset, (int)length);
        incr.offset += length;
        /* The zero-length chunk after the last data chunk ends the transfer. */
        incr.sentEnd = (length == 0);
        XPBRearmTimer(incr.timer, XPBTransferTimeout);
        return YES;
    }
    return NO;
}

/* Answers one target. Calls the completion on the queue with the property, or None on failure. */
- (void)answerTarget:(Atom)target
           requestor:(Window)requestor
            property:(Atom)property
          completion:(void (^)(Atom property))completion
{
    XPBDisplay *display = _display;
    NSUInteger generation = _generation;
    __weak XPBOwner *weakSelf = self;

    if (target == [display atom:@"TIMESTAMP"]) {
        long time = (long)_acquiredTime;
        XChangeProperty(display.dpy, requestor, property, XA_INTEGER, 32, PropModeReplace,
                        (unsigned char *)&time, 1);
        completion(property);
        return;
    }

    if (target == [display atom:@"TARGETS"]) {
        [_source owner:self targetsWithCompletion:^(NSArray<NSString *> *names) {
            [display perform:^{
                XPBOwner *owner = weakSelf;
                if (!owner || owner->_generation != generation) {
                    completion(None);
                    return;
                }
                NSMutableArray<NSNumber *> *atoms = [NSMutableArray array];
                for (NSString *name in [@[ @"TARGETS", @"TIMESTAMP", @"MULTIPLE" ] arrayByAddingObjectsFromArray:names])
                    [atoms addObject:@([display atom:name])];
                NSData *data = XPBDataFromAtoms(atoms);
                XChangeProperty(display.dpy, requestor, property, XA_ATOM, 32, PropModeReplace, data.bytes,
                                (int)atoms.count);
                completion(property);
            }];
        }];
        return;
    }

    NSString *name = [display nameOfAtom:target];
    if (!name) {
        completion(None);
        return;
    }

    [_source owner:self dataForTarget:name completion:^(NSData *data, NSString *type, int format) {
        [display perform:^{
            XPBOwner *owner = weakSelf;
            if (!owner || owner->_generation != generation || !data) {
                completion(None);
                return;
            }
            Atom typeAtom = type ? [display atom:type] : target;
            BOOL ok = [owner writeData:data type:typeAtom format:format ?: 8 to:requestor property:property];
            completion(ok ? property : None);
        }];
    }];
}

/* ICCCM 2.6.2: MULTIPLE lists (target, property) pairs in the request property. */
- (void)answerMultiple:(XSelectionRequestEvent *)request
{
    XPBDisplay *display = _display;
    XSelectionRequestEvent saved = *request;
    Atom type = None;
    int format = 0;
    unsigned long count = 0, remaining = 0;
    unsigned char *raw = NULL;

    if (request->property == None ||
        XGetWindowProperty(display.dpy, request->requestor, request->property, 0, 1024, False, AnyPropertyType,
                           &type, &format, &count, &remaining, &raw) != Success || format != 32 || count < 2) {
        if (raw)
            XFree(raw);
        [self sendNotify:request property:None];
        return;
    }

    NSMutableData *pairs = [NSMutableData dataWithBytes:raw length:count * sizeof(long)];
    XFree(raw);

    long *values = pairs.mutableBytes;
    unsigned long npairs = count / 2;
    __block unsigned long pending = npairs;
    __weak XPBOwner *weakSelf = self;

    for (unsigned long i = 0; i < npairs; i++) {
        unsigned long index = i;
        if ((Atom)values[2 * i + 1] == None) {
            /* A pair needs a property. Mark it failed, as for a failed conversion. */
            values[2 * i + 1] = None;
            if (--pending == 0) {
                XChangeProperty(display.dpy, request->requestor, request->property, type, 32, PropModeReplace,
                                pairs.bytes, (int)(npairs * 2));
                [self sendNotify:request property:request->property];
            }
            continue;
        }
        [self answerTarget:(Atom)values[2 * i]
                 requestor:request->requestor
                  property:(Atom)values[2 * i + 1]
                completion:^(Atom property) {
            XPBOwner *owner = weakSelf;
            long *pairValues = pairs.mutableBytes;
            if (property == None)
                pairValues[2 * index + 1] = None;
            if (--pending > 0 || !owner)
                return;
            XSelectionRequestEvent original = saved;
            XChangeProperty(display.dpy, original.requestor, original.property, type, 32, PropModeReplace,
                            pairs.bytes, (int)(npairs * 2));
            [owner sendNotify:&original property:original.property];
        }];
    }
}

- (void)handleRequest:(XSelectionRequestEvent *)request
{
    /* ICCCM 2.2: refuse a request from before this ownership. */
    /* An ownership taken at CurrentTime has no time to compare. */
    if (!_owned || (request->time != CurrentTime && _acquiredTime != CurrentTime &&
                    XPBTimeIsBefore(request->time, _acquiredTime))) {
        [self sendNotify:request property:None];
        return;
    }

    if (request->target == [_display atom:@"MULTIPLE"]) {
        [self answerMultiple:request];
        return;
    }

    /* An obsolete client sends None as the property. ICCCM 2.2 says to use the target. */
    XSelectionRequestEvent saved = *request;
    Atom property = request->property != None ? request->property : request->target;
    __weak XPBOwner *weakSelf = self;

    [self answerTarget:request->target requestor:request->requestor property:property completion:^(Atom result) {
        XSelectionRequestEvent original = saved;
        [weakSelf sendNotify:&original property:result];
    }];
}

- (BOOL)handleEvent:(XEvent *)event
{
    switch (event->type) {
    case SelectionRequest:
        if (event->xselectionrequest.owner != _window || event->xselectionrequest.selection != _selection)
            return NO;
        [self handleRequest:&event->xselectionrequest];
        return YES;

    case SelectionClear:
        if (event->xselectionclear.window != _window || event->xselectionclear.selection != _selection)
            return NO;
        /* A clear from before the current ownership is stale. */
        if (_owned && (_acquiredTime == CurrentTime || !XPBTimeIsBefore(event->xselectionclear.time, _acquiredTime))) {
            _owned = NO;
            _source = nil;
            _generation++;
            if (_lostHandler)
                _lostHandler();
        }
        return YES;

    case PropertyNotify:
        return [self handleIncrPropertyNotify:&event->xproperty];

    default:
        return NO;
    }
}

@end
