/* xpb-requestor.h -- fetches X11 selections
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

#ifndef XPB_REQUESTOR_H
#define XPB_REQUESTOR_H 1

#import "xpb-x11.h"

NS_ASSUME_NONNULL_BEGIN

/* The deadline for one conversion, and for each INCR chunk. */
extern const double XPBTransferTimeout;

/*
 * Called on the display's queue. data is nil if the owner refused, did not answer in time, or exceeded the size limit.
 * For format 32, data is an array of long values.
 */
typedef void (^XPBConvertCompletion)(NSData * _Nullable data, Atom type, int format);

/* Like XPBConvertCompletion, with timedOut set to YES if the owner sent no reply before the deadline. */
typedef void (^XPBConvertResult)(NSData * _Nullable data, Atom type, int format, BOOL timedOut);

/*
 * Converts selections into properties on its own window. Each conversion uses its own property and has its own deadline
 * and INCR state, so concurrent conversions do not interfere. Requests for the same selection, target, and time share
 * one conversion.
 */
@interface XPBRequestor : NSObject

/* Creates the requestor window. Call on the display's queue. */
- (nullable instancetype)initWithDisplay:(XPBDisplay *)display;

@property (nonatomic, readonly) XPBDisplay *display;
@property (nonatomic, readonly) Window window;

/* Called on the queue if another client destroys the window. The requestor is unusable after that. */
@property (nonatomic, copy, nullable) dispatch_block_t destroyedHandler;

- (void)convertSelection:(Atom)selection
                  target:(Atom)target
                    time:(Time)time
                 maxSize:(NSUInteger)maxSize
              completion:(XPBConvertCompletion)completion;

/* Like -convertSelection:target:time:maxSize:completion:, with a custom deadline for the first reply instead of XPBTransferTimeout. */
- (void)convertSelection:(Atom)selection
                  target:(Atom)target
                    time:(Time)time
                 maxSize:(NSUInteger)maxSize
                 timeout:(double)timeout
                  result:(XPBConvertResult)result;

/* Returns YES if the event belongs to this requestor. */
- (BOOL)handleEvent:(XEvent *)event;

/* Fails all in-progress conversions and rejects any future ones. */
- (void)cancelAll;

@end

NS_ASSUME_NONNULL_END

#endif /* XPB_REQUESTOR_H */
