/* xpb-pasteboard.h -- the NSPasteboard side of pbproxy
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

#ifndef XPB_PASTEBOARD_H
#define XPB_PASTEBOARD_H 1

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

/* A pasteboard to use instead of the general pasteboard, for tests. Set before the sync starts. */
extern NSString * _Nullable xpbproxy_pasteboard_name;

/* The deadline for a paste that waits on X11 data. */
extern const double XPBPromiseTimeout;

/* Starts a fetch. done runs once, on any thread, with nil on failure. */
typedef void (^XPBResolver)(void (^done)(NSData * _Nullable data));

/*
 * Data that X11 supplies on demand. A wait that times out leaves the fetch running, so the next paste finds the result.
 * A failure is not kept, so the next paste tries again.
 */
@interface XPBPromise : NSObject
- (instancetype)initWithResolver:(XPBResolver)resolver;
/* Blocks the caller for at most the timeout. After a timeout, waits fail at once for XPBPromiseTimeout. */
- (nullable NSData *)waitForData:(double)timeout;
/* Fails every wait, now and later. */
- (void)invalidate;
@end

/* One pasteboard item. A type is either in data or in promises. */
@interface XPBPasteboardItem : NSObject
@property (nonatomic, copy) NSArray<NSString *> *types;
@property (nonatomic, copy) NSDictionary<NSString *, NSData *> *data;
@property (nonatomic, copy) NSDictionary<NSString *, XPBPromise *> *promises;
@end

/*
 * The general pasteboard, used on the main thread only. macOS has no public pasteboard change notification, and AppKit
 * tells a data provider about a replacement only on the next pasteboard use, so a 500 ms changeCount poll finds
 * changes. A change test never reads data: a read of another app's data can show the pasteboard access alert.
 */
@interface XPBPasteboard : NSObject

/* Called on the main thread for a change that pbproxy did not make. */
@property (nonatomic, copy, nullable) dispatch_block_t changedHandler;

@property (nonatomic, readonly) NSInteger changeCount;

/* YES while pbproxy's last write is still on the pasteboard. */
@property (nonatomic, readonly) BOOL holdsOwnWrite;

/*
 * Writes items, with the stamp on the first item. Returns NO, and writes nothing, if another app wrote after
 * expectedChangeCount. Pass NSNotFound to skip the test.
 */
- (BOOL)writeItems:(NSArray<XPBPasteboardItem *> *)items
             stamp:(NSData *)stamp
    expectedChangeCount:(NSInteger)expectedChangeCount;

/* YES if the content came from pbproxy: its last write, or a copy that carries its stamp type. */
- (BOOL)holdsOwnContent;

/* The types of all items, without a read of any data. */
- (NSArray<NSString *> *)currentTypes;

/* The data of the first item that has the type. */
- (nullable NSData *)dataForType:(NSString *)type;

/* The file and web URLs of all items. */
- (NSArray<NSString *> *)urlStrings;

/* The first image on the pasteboard, converted. */
- (nullable NSData *)imageDataWithFileType:(NSBitmapImageFileType)fileType;

/* Treats the current content as seen, so that neither the poll nor a provider reports it as a change. */
- (void)markCurrentChangeSeen;

/* Fails the promises of pbproxy's write, for example when the X11 connection that backs them closes. */
- (void)invalidatePromises;

/* Tests for a change now, as the poll does. */
- (void)checkForChange;

- (void)setPollingEnabled:(BOOL)enabled;

/* YES if the user set pasteboard access for XQuartz to Always Deny. */
- (BOOL)accessDenied;

@end

NS_ASSUME_NONNULL_END

#endif /* XPB_PASTEBOARD_H */
