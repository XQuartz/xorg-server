/*
 * Accessibility elements for the managed X11 windows
 *
 * Copyright (c) 2026 Apple Inc. All rights reserved.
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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE ABOVE LISTED COPYRIGHT HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above copyright
 * holders shall not be used in advertising or otherwise to promote the sale,
 * use or other dealings in this Software without prior written authorization.
 */

#include "sanitizedCarbon.h"

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#import "X11AccessibilityWindow.h"

@implementation X11AccessibilityWindowState

- (instancetype) initWithNativeID:(uint32_t)native_id
                           title:(NSString *)title
                           frame:(CGRect)frame
                         subrole:(uint8_t)subrole
                           flags:(uint32_t)flags
{
    self = [super init];
    if (!self)
        return nil;

    _native_id = native_id;
    _title = [(title ? title : @"") copy];
    _frame = frame;
    _subrole = subrole;
    _flags = flags;
    return self;
}

- (OSX_BOOL) isEqual:(id)object
{
    X11AccessibilityWindowState * const other = object;

    if (other == self)
        return YES;
    if (![object isKindOfClass:X11AccessibilityWindowState.class])
        return NO;
    return _native_id == other.native_id && CGRectEqualToRect(_frame, other.frame) && _subrole == other.subrole &&
           _flags == other.flags && [_title isEqualToString:other.title];
}

- (NSUInteger) hash
{
    return _native_id;
}

- (void) dealloc
{
    [_title release];
    [super dealloc];
}

@end
