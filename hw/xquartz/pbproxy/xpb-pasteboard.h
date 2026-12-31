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

/* Optional pasteboard name for tests, overriding the general pasteboard. Set before starting sync. */
extern NSString * _Nullable xpbproxy_pasteboard_name;

/* Maximum time, in seconds, to wait for promised X11 data. */
extern const double XPBPromiseTimeout;

/* Starts an asynchronous fetch. Call done once on any thread with the data, or nil on failure. */
typedef void (^XPBResolver)(void (^done)(NSData * _Nullable data));

/*
 * Lazily fetched X11 data. A timed-out wait leaves the fetch running so a subsequent paste can use the result.
 * Failures are not cached, so a subsequent paste will retry.
 */
@interface XPBPromise : NSObject
- (instancetype)initWithResolver:(XPBResolver)resolver;
/* Blocks up to timeout seconds for the data. After a timeout, unresolved waits return nil immediately for XPBPromiseTimeout seconds. */
- (nullable NSData *)waitForData:(double)timeout;
/* Unblocks current waiters and causes unresolved waits to return nil immediately. */
- (void)invalidate;
@end

/* One pasteboard item. A type is either in data or in promises. */
@interface XPBPasteboardItem : NSObject
@property (nonatomic, copy) NSArray<NSString *> *types;
@property (nonatomic, copy) NSDictionary<NSString *, NSData *> *data;
@property (nonatomic, copy) NSDictionary<NSString *, XPBPromise *> *promises;
@end

/*
 * Main-thread wrapper around NSPasteboard. Because macOS has no public pasteboard-change notification (and AppKit
 * notifies a data provider of replacement only on the next pasteboard access), a 500 ms changeCount poll detects
 * external changes. Change detection never reads item data, because reading another app's data can trigger the
 * pasteboard access alert.
 */
@interface XPBPasteboard : NSObject

/* Called on the main thread for a change that pbproxy did not make. */
@property (nonatomic, copy, nullable) dispatch_block_t changedHandler;

@property (nonatomic, readonly) NSInteger changeCount;

/* YES while pbproxy's last write is still on the pasteboard. */
@property (nonatomic, readonly) BOOL holdsOwnWrite;

/*
 * Writes items to the pasteboard, attaching stamp to the first item. Returns NO without writing if another app wrote
 * after expectedChangeCount; pass NSNotFound to skip this check.
 */
- (BOOL)writeItems:(NSArray<XPBPasteboardItem *> *)items
             stamp:(NSData *)stamp
    expectedChangeCount:(NSInteger)expectedChangeCount;

/* YES if the content came from pbproxy: its last write, or a copy that carries its stamp type. */
- (BOOL)holdsOwnContent;

/* Types of all pasteboard items, without reading any item data. */
- (NSArray<NSString *> *)currentTypes;

/* The data of the first item that has the type. */
- (nullable NSData *)dataForType:(NSString *)type;

/* The file and web URLs of all items. */
- (NSArray<NSString *> *)urlStrings;

/* The first image on the pasteboard, converted to fileType. */
- (nullable NSData *)imageDataWithFileType:(NSBitmapImageFileType)fileType;

/* Treats the current content as seen, so that neither the poll nor a provider reports it as a change. */
- (void)markCurrentChangeSeen;

/* Invalidates all pending promises from pbproxy's last write (for example, when the backing X11 connection closes). */
- (void)invalidatePromises;

/* Checks for a pasteboard change immediately, as the poll timer does. */
- (void)checkForChange;

- (void)setPollingEnabled:(BOOL)enabled;

/* YES if the user set pasteboard access for XQuartz to Always Deny. */
- (BOOL)accessDenied;

@end

NS_ASSUME_NONNULL_END

#endif /* XPB_PASTEBOARD_H */
