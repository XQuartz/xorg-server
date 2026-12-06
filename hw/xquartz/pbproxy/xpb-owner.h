/* xpb-owner.h -- serves an X11 selection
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

#ifndef XPB_OWNER_H
#define XPB_OWNER_H 1

#import "xpb-x11.h"

NS_ASSUME_NONNULL_BEGIN

@class XPBOwner;

/*
 * Supplies the content of a selection. The completions can run on any thread. TARGETS, TIMESTAMP, and MULTIPLE are the
 * owner's, so a source does not list them. A type name of nil means the target name.
 */
@protocol XPBOwnerSource <NSObject>
- (void)owner:(XPBOwner *)owner targetsWithCompletion:(void (^)(NSArray<NSString *> *targets))completion;
- (void)owner:(XPBOwner *)owner
    dataForTarget:(NSString *)target
       completion:(void (^)(NSData * _Nullable data, NSString * _Nullable type, int format))completion;
@end

/*
 * Owns one selection on a shared window. Answers TARGETS, TIMESTAMP, and MULTIPLE itself, refuses requests older than
 * its ownership (ICCCM 2.2), and sends data larger than one request with INCR.
 */
@interface XPBOwner : NSObject

- (instancetype)initWithDisplay:(XPBDisplay *)display window:(Window)window selection:(Atom)selection;

@property (nonatomic, readonly) Atom selection;
@property (nonatomic, readonly, getter=isOwned) BOOL owned;
@property (nonatomic, readonly) Time acquiredTime;
@property (nonatomic, readonly, strong, nullable) id<XPBOwnerSource> source;

/* Called on the queue when another client takes the selection. */
@property (nonatomic, copy, nullable) dispatch_block_t lostHandler;

/* Takes the selection at a server time. Returns NO if the server refused. */
- (BOOL)acquireWithSource:(id<XPBOwnerSource>)source time:(Time)time;

/* Gives the selection up, if this owner still has it. */
- (void)relinquish;

/* Returns YES if the event belongs to this owner. */
- (BOOL)handleEvent:(XEvent *)event;

@end

NS_ASSUME_NONNULL_END

#endif /* XPB_OWNER_H */
