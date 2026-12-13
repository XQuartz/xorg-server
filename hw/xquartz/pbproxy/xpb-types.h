/* xpb-types.h -- X11 selection targets, pasteboard types, and sync policy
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

/* Pure helpers with no X11 or NSPasteboard dependencies, so unit tests can link them standalone. */

#ifndef XPB_TYPES_H
#define XPB_TYPES_H 1

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/* Custom marker UTIs that pbproxy writes to the pasteboard. */
extern NSString * const XPBStampType;
extern NSString * const XPBSentinelType;

extern NSString * const XPBUTIPlainText;
extern NSString * const XPBUTIHTML;
extern NSString * const XPBUTIRTF;
extern NSString * const XPBUTIFileURL;
extern NSString * const XPBUTIURL;
extern NSString * const XPBUTIPNG;
extern NSString * const XPBUTIJPEG;
extern NSString * const XPBUTITIFF;

/* Maximum size in bytes of a target that pbproxy fetches eagerly before a paste request. */
extern const NSUInteger XPBEagerFetchLimit;

/* Conversion used to produce an X11 target's data from a pasteboard UTI. */
typedef NS_ENUM(NSInteger, XPBConversion) {
    XPBConversionNone = 0,      /* No source for the target. */
    XPBConversionRaw,           /* Copy the bytes of the UTI. */
    XPBConversionUTF8,          /* Plain text as UTF-8. */
    XPBConversionLatin1,        /* Plain text as ISO 8859-1, lossy. */
    XPBConversionCompoundText,  /* Plain text as COMPOUND_TEXT (needs Xlib). */
    XPBConversionPNG,           /* Any image as PNG. */
    XPBConversionJPEG,          /* Any image as JPEG. */
    XPBConversionURIList,       /* File and web URLs as text/uri-list. */
};

/*
 * Returns the UTI for an X11 target name, or nil if the target is unsupported.
 * text/uri-list maps to XPBUTIFileURL; callers should parse the list into
 * individual URIs and classify each one with XPBUTIForURIString().
 */
NSString * _Nullable
XPBUTIForTarget(NSString *target);

/* Ranks targets that map to the same UTI. A higher value is a better source. */
NSInteger
XPBTargetPreference(NSString *target);

/*
 * Picks the target to fetch for each UTI from an owner's TARGETS list. Returns UTI -> target name. Targets with no UTI
 * are left out.
 */
NSDictionary<NSString *, NSString *> *
XPBChooseTargets(NSArray<NSString *> *targets);

/* The X11 targets that pbproxy offers for a set of pasteboard UTIs, in a stable order. */
NSArray<NSString *> *
XPBTargetsForUTIs(NSArray<NSString *> *utis);

/*
 * Determines the source UTI and conversion needed to produce an X11 target from
 * a set of pasteboard UTIs. Sets *sourceUTI to the chosen UTI, or nil when
 * returning XPBConversionNone.
 */
XPBConversion
XPBConversionForTarget(NSString *target, NSArray<NSString *> *utis,
                       NSString * _Nullable * _Nonnull sourceUTI);

/* Converts the bytes of a text target to UTF-8. Returns nil for a target that is not plain text. */
NSData * _Nullable
XPBUTF8FromTargetData(NSString *target, NSData *data);

/* Converts UTF-8 to ISO 8859-1. Characters outside ISO 8859-1 become '?'. */
NSData *
XPBLatin1FromUTF8(NSData *utf8);

/* Parses text/uri-list (RFC 2483). Comment lines and empty lines are left out. */
NSArray<NSString *> *
XPBParseURIList(NSData *data);

/* Builds text/uri-list from URL strings. */
NSData *
XPBMakeURIList(NSArray<NSString *> *uris);

/* Returns XPBUTIFileURL for a file: URL and XPBUTIURL for any other URL. */
NSString *
XPBUTIForURIString(NSString *uri);

/* Whether a WM_CLIENT_MACHINE value names this Mac. A client on another host cannot read the dragged files. */
BOOL
XPBClientMachineIsLocal(NSString *machine);

/* The identity of this boot session and user. Two processes on the same Mac get the same value. */
NSString *
XPBHostIdentity(void);

/* The provenance stamp for content that pbproxy copies from an X11 selection. */
NSData *
XPBMakeStamp(NSString *selection, unsigned long time);

/* Whether pasteboard content may be synced to X11, and why not if withheld. */
typedef NS_ENUM(NSInteger, XPBContentPolicy) {
    XPBContentAllowed = 0,
    XPBContentTransient,  /* A transient or auto-generated pasteboard marker. */
    XPBContentConcealed,  /* A marker for a password or other secret. */
};

/* Classifies pasteboard content by its UTIs. */
XPBContentPolicy
XPBContentPolicyForTypes(NSArray<NSString *> *types);

NS_ASSUME_NONNULL_END

#endif /* XPB_TYPES_H */
