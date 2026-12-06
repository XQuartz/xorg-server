/* xpb-pasteboard.m -- the NSPasteboard side of pbproxy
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

#import "xpb-pasteboard.h"
#import "xpb-types.h"
#include "pbproxy.h"

const double XPBPromiseTimeout = 5.0;

NSString *xpbproxy_pasteboard_name;

/* The general pasteboard, or the named one that a test asked for. */
static NSPasteboard *
xpb_pasteboard(void)
{
    return xpbproxy_pasteboard_name ? [NSPasteboard pasteboardWithName:xpbproxy_pasteboard_name]
                                    : NSPasteboard.generalPasteboard;
}

#define POLL_INTERVAL_SECONDS 0.5

@implementation XPBPromise {
    XPBResolver _resolver;
    NSData *_data;
    BOOL _resolving;
    BOOL _invalid;
    /* A wait that timed out makes later waits fail at once until this time, so that waits do not add up. */
    NSDate *_failUntil;
    NSMutableArray<dispatch_semaphore_t> *_waiters;
}

- (instancetype)initWithResolver:(XPBResolver)resolver
{
    self = [super init];
    if (!self)
        return nil;

    _resolver = [resolver copy];
    _waiters = [NSMutableArray array];
    return self;
}

- (NSData *)waitForData:(double)timeout
{
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    BOOL start = NO;

    if (timeout <= 0)
        timeout = 0;

    @synchronized (self) {
        if (_data || _invalid || (_failUntil && _failUntil.timeIntervalSinceNow > 0))
            return _data;
        [_waiters addObject:done];
        if (!_resolving) {
            _resolving = YES;
            start = YES;
        }
    }

    if (start) {
        __weak XPBPromise *weakSelf = self;
        _resolver(^(NSData *data) {
            XPBPromise *promise = weakSelf;
            NSArray<dispatch_semaphore_t> *waiters;

            if (!promise)
                return;
            @synchronized (promise) {
                promise->_resolving = NO;
                if (data)
                    promise->_data = data;
                waiters = [promise->_waiters copy];
            }
            for (dispatch_semaphore_t waiter in waiters)
                dispatch_semaphore_signal(waiter);
        });
    }

    long timedOut = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(timeout * NSEC_PER_SEC)));

    @synchronized (self) {
        [_waiters removeObject:done];
        if (timedOut && !_data)
            _failUntil = [NSDate dateWithTimeIntervalSinceNow:XPBPromiseTimeout];
        return _data;
    }
}

- (void)invalidate
{
    NSArray<dispatch_semaphore_t> *waiters;

    @synchronized (self) {
        _invalid = YES;
        waiters = [_waiters copy];
    }
    for (dispatch_semaphore_t waiter in waiters)
        dispatch_semaphore_signal(waiter);
}

@end

@implementation XPBPasteboardItem
@end

@class XPBPasteboard;

@interface XPBPasteboard ()
- (void)providerFinished:(id)provider;
@end

/* Supplies promised X11 data to the pasteboard, and reports when another app replaces it. */
@interface XPBProvider : NSObject <NSPasteboardItemDataProvider>
@property (nonatomic, copy) NSDictionary<NSString *, XPBPromise *> *promises;
@property (nonatomic, weak) XPBPasteboard *owner;
@end

@implementation XPBProvider

- (void)pasteboard:(NSPasteboard *)pasteboard item:(NSPasteboardItem *)item provideDataForType:(NSPasteboardType)type
{
    if ([type isEqualToString:XPBSentinelType]) {
        [item setData:[NSData data] forType:type];
        return;
    }

    NSData *data = [_promises[type] waitForData:XPBPromiseTimeout];
    if (data)
        [item setData:data forType:type];
    else
        xpbproxy_log(OS_LOG_TYPE_DEFAULT, "no X11 data for pasteboard type %s", type.UTF8String);
}

- (void)pasteboardFinishedWithDataProvider:(NSPasteboard *)pasteboard
{
    XPBPasteboard *owner = _owner;

    dispatch_async(dispatch_get_main_queue(), ^{
        [owner providerFinished:self];
    });
}

@end

@implementation XPBPasteboard {
    NSInteger _ownChangeCount;
    NSInteger _lastSeenChangeCount;
    NSArray<XPBPasteboardItem *> *_ownItems;
    XPBProvider *_provider;
    dispatch_source_t _pollTimer;
}

- (instancetype)init
{
    self = [super init];
    if (!self)
        return nil;

    _ownChangeCount = -1;
    _lastSeenChangeCount = xpb_pasteboard().changeCount;
    return self;
}

- (void)dealloc
{
    if (_pollTimer)
        dispatch_source_cancel(_pollTimer);
}

- (NSInteger)changeCount
{
    return xpb_pasteboard().changeCount;
}

- (BOOL)holdsOwnWrite
{
    return _ownItems && self.changeCount == _ownChangeCount;
}

- (BOOL)writeItems:(NSArray<XPBPasteboardItem *> *)items
             stamp:(NSData *)stamp
    expectedChangeCount:(NSInteger)expectedChangeCount
{
    NSPasteboard *pb = xpb_pasteboard();
    NSInteger current = pb.changeCount;

    if (expectedChangeCount != NSNotFound && current != expectedChangeCount && current != _ownChangeCount) {
        /* A copy in another app is newer than the X11 selection. The newer copy wins. */
        xpbproxy_log(OS_LOG_TYPE_INFO, "pasteboard changed during the X11 fetch; keeping the newer content");
        return NO;
    }

    XPBProvider *provider = [XPBProvider new];
    NSMutableDictionary<NSString *, XPBPromise *> *allPromises = [NSMutableDictionary dictionary];
    NSMutableArray<NSPasteboardItem *> *pbItems = [NSMutableArray array];

    provider.owner = self;

    for (NSUInteger i = 0; i < items.count; i++) {
        XPBPasteboardItem *item = items[i];
        NSPasteboardItem *pbItem = [NSPasteboardItem new];
        NSMutableArray<NSString *> *promised = [NSMutableArray array];

        for (NSString *type in item.types) {
            NSData *data = item.data[type];
            if (data)
                [pbItem setData:data forType:type];
            else if (item.promises[type]) {
                [promised addObject:type];
                allPromises[type] = item.promises[type];
            }
        }

        if (i == 0) {
            [pbItem setData:stamp forType:XPBStampType];
            /* A provider on every write, so that AppKit reports when another app replaces it. */
            [promised addObject:XPBSentinelType];
        }

        if (promised.count)
            [pbItem setDataProvider:provider forTypes:promised];
        [pbItems addObject:pbItem];
    }
    provider.promises = allPromises;

    [pb clearContents];
    if (![pb writeObjects:pbItems])
        xpbproxy_log(OS_LOG_TYPE_ERROR, "could not write all X11 types to the pasteboard");

    _ownChangeCount = pb.changeCount;
    _lastSeenChangeCount = _ownChangeCount;
    _ownItems = [items copy];
    _provider = provider;
    return YES;
}

- (void)providerFinished:(id)provider
{
    /* The callback for a provider that pbproxy replaced itself is not a change. */
    if (provider != _provider)
        return;

    _provider = nil;
    [self checkForChange];
}

- (BOOL)holdsOwnContent
{
    if (self.holdsOwnWrite)
        return YES;
    return [xpb_pasteboard().types containsObject:XPBStampType];
}

- (NSArray<NSString *> *)currentTypes
{
    NSMutableOrderedSet<NSString *> *types = [NSMutableOrderedSet orderedSet];

    if (self.holdsOwnWrite) {
        for (XPBPasteboardItem *item in _ownItems)
            [types addObjectsFromArray:item.types];
        return types.array;
    }

    for (NSPasteboardItem *item in xpb_pasteboard().pasteboardItems)
        [types addObjectsFromArray:item.types];
    return types.array;
}

/*
 * Reads pbproxy's own write from the items, not from NSPasteboard. A read of pbproxy's own promise through NSPasteboard
 * waits on this thread's data provider, which this thread cannot run while it waits.
 */
- (NSData *)ownDataForType:(NSString *)type deadline:(NSDate *)deadline
{
    for (XPBPasteboardItem *item in _ownItems) {
        NSData *data = item.data[type];
        if (data)
            return data;
        XPBPromise *promise = item.promises[type];
        if (promise)
            return [promise waitForData:deadline.timeIntervalSinceNow];
    }
    return nil;
}

- (NSData *)dataForType:(NSString *)type
{
    if ([type isEqualToString:@"NSStringPboardType"])
        type = NSPasteboardTypeString;

    if (self.holdsOwnWrite)
        return [self ownDataForType:type deadline:[NSDate dateWithTimeIntervalSinceNow:XPBPromiseTimeout]];

    for (NSPasteboardItem *item in xpb_pasteboard().pasteboardItems) {
        if ([item.types containsObject:type])
            return [item dataForType:type];
    }
    return nil;
}

- (NSArray<NSString *> *)urlStrings
{
    NSMutableArray<NSString *> *urls = [NSMutableArray array];

    if (self.holdsOwnWrite) {
        /* One deadline for all items: the main thread waits on X11 here. */
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:XPBPromiseTimeout];
        for (XPBPasteboardItem *item in _ownItems) {
            for (NSString *type in @[ XPBUTIFileURL, XPBUTIURL ]) {
                NSData *data = item.data[type] ?: [item.promises[type] waitForData:deadline.timeIntervalSinceNow];
                NSString *url = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
                if (url.length) {
                    [urls addObject:url];
                    break;
                }
            }
        }
        return urls;
    }

    for (NSPasteboardItem *item in xpb_pasteboard().pasteboardItems) {
        NSString *url = [item stringForType:XPBUTIFileURL] ?: [item stringForType:XPBUTIURL];
        if (url.length)
            [urls addObject:url];
    }
    return urls;
}

- (NSData *)imageDataWithFileType:(NSBitmapImageFileType)fileType
{
    NSArray<NSString *> *types = [self currentTypes];
    NSData *source = nil;

    /* Read only the first image type present, so that the main thread waits on at most one promise. */
    for (NSString *type in @[ XPBUTIPNG, XPBUTITIFF, XPBUTIJPEG ]) {
        if ([types containsObject:type]) {
            source = [self dataForType:type];
            break;
        }
    }
    if (!source)
        return nil;

    NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:source];
    return [rep representationUsingType:fileType properties:@{}];
}

- (void)invalidatePromises
{
    for (XPBPasteboardItem *item in _ownItems) {
        for (XPBPromise *promise in item.promises.allValues)
            [promise invalidate];
    }
}

- (void)checkForChange
{
    NSInteger current = self.changeCount;

    if (current == _lastSeenChangeCount)
        return;
    _lastSeenChangeCount = current;

    /* Another app replaced pbproxy's write, so its X11 data is no longer needed. */
    if (current != _ownChangeCount) {
        _ownItems = nil;
        _provider = nil;
    }

    if (current == _ownChangeCount || [self holdsOwnContent])
        return;

    if (_changedHandler)
        _changedHandler();
}

- (void)markCurrentChangeSeen
{
    _lastSeenChangeCount = self.changeCount;
}

- (void)setPollingEnabled:(BOOL)enabled
{
    if (enabled == (_pollTimer != nil))
        return;

    if (!enabled) {
        dispatch_source_cancel(_pollTimer);
        _pollTimer = nil;
        return;
    }

    __weak XPBPasteboard *weakSelf = self;
    _pollTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    uint64_t interval = (uint64_t)(POLL_INTERVAL_SECONDS * NSEC_PER_SEC);
    dispatch_source_set_timer(_pollTimer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)interval), interval,
                              NSEC_PER_SEC / 10);
    dispatch_source_set_event_handler(_pollTimer, ^{
        [weakSelf checkForChange];
    });
    dispatch_resume(_pollTimer);
}

- (BOOL)accessDenied
{
#if defined(MAC_OS_VERSION_15_4) && MAC_OS_X_VERSION_MAX_ALLOWED >= MAC_OS_VERSION_15_4
    if (@available(macOS 15.4, *))
        return xpb_pasteboard().accessBehavior == NSPasteboardAccessBehaviorAlwaysDeny;
#endif
    return NO;
}

@end
