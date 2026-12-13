/* xpb-types.m -- X11 selection targets, pasteboard types, and sync policy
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

#import "xpb-types.h"

#import <CoreServices/CoreServices.h>
#include <sys/sysctl.h>
#include <unistd.h>

/* UTType requires macOS 11+, which is newer than our deployment target. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

NSString * const XPBStampType = @"org.xquartz.pbproxy.source";
NSString * const XPBSentinelType = @"org.xquartz.pbproxy.sentinel";

NSString * const XPBUTIPlainText = @"public.utf8-plain-text";
NSString * const XPBUTIHTML = @"public.html";
NSString * const XPBUTIRTF = @"public.rtf";
NSString * const XPBUTIFileURL = @"public.file-url";
NSString * const XPBUTIURL = @"public.url";
NSString * const XPBUTIPNG = @"public.png";
NSString * const XPBUTIJPEG = @"public.jpeg";
NSString * const XPBUTITIFF = @"public.tiff";

const NSUInteger XPBEagerFetchLimit = 16384;

/* Fixed mappings. Other MIME types go through Launch Services. */
static NSDictionary<NSString *, NSString *> *
fixed_target_utis(void)
{
    static NSDictionary *map;
    static dispatch_once_t once;

    dispatch_once(&once, ^{
        map = @{
            @"UTF8_STRING": XPBUTIPlainText,
            @"text/plain;charset=utf-8": XPBUTIPlainText,
            @"text/plain;charset=UTF-8": XPBUTIPlainText,
            @"STRING": XPBUTIPlainText,
            @"TEXT": XPBUTIPlainText,
            @"COMPOUND_TEXT": XPBUTIPlainText,
            @"text/plain": XPBUTIPlainText,
            @"text/html": XPBUTIHTML,
            @"text/rtf": XPBUTIRTF,
            @"text/richtext": XPBUTIRTF,
            @"application/rtf": XPBUTIRTF,
            @"text/uri-list": XPBUTIFileURL,
            @"image/png": XPBUTIPNG,
            @"image/jpeg": XPBUTIJPEG,
            @"image/tiff": XPBUTITIFF,
            @"image/bmp": @"com.microsoft.bmp",
            @"image/gif": @"com.compuserve.gif",
        };
    });
    return map;
}

/* Targets that carry no content of their own, and toolkit-private targets. */
static BOOL
is_meta_target(NSString *target)
{
    static NSSet *meta;
    static dispatch_once_t once;

    dispatch_once(&once, ^{
        meta = [NSSet setWithArray:@[ @"TARGETS", @"TIMESTAMP", @"MULTIPLE", @"SAVE_TARGETS",
                                      @"DELETE", @"INSERT_SELECTION", @"INSERT_PROPERTY" ]];
    });
    return [meta containsObject:target] || ![target containsString:@"/"];
}

NSString *
XPBUTIForTarget(NSString *target)
{
    NSString *uti = fixed_target_utis()[target];
    if (uti)
        return uti;

    if (is_meta_target(target))
        return nil;

    /* Strip MIME parameters, such as a charset, before the lookup. */
    NSString *mime = [[target componentsSeparatedByString:@";"].firstObject
                      stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    CFStringRef found = UTTypeCreatePreferredIdentifierForTag(kUTTagClassMIMEType,
                                                              (__bridge CFStringRef)mime, NULL);
    NSString *result = CFBridgingRelease(found);

    /* A dynamic UTI means that Launch Services does not know the type. */
    if (!result || [result hasPrefix:@"dyn."])
        return nil;
    return result;
}

NSInteger
XPBTargetPreference(NSString *target)
{
    static NSDictionary<NSString *, NSNumber *> *ranks;
    static dispatch_once_t once;

    dispatch_once(&once, ^{
        ranks = @{
            @"UTF8_STRING": @100,
            @"text/plain;charset=utf-8": @90,
            @"text/plain;charset=UTF-8": @90,
            @"COMPOUND_TEXT": @50,
            @"STRING": @40,
            @"TEXT": @30,
            @"text/plain": @20,
            @"text/rtf": @60,
            @"application/rtf": @50,
            @"text/richtext": @40,
        };
    });
    NSNumber *rank = ranks[target];
    return rank ? rank.integerValue : 10;
}

NSDictionary<NSString *, NSString *> *
XPBChooseTargets(NSArray<NSString *> *targets)
{
    NSMutableDictionary<NSString *, NSString *> *chosen = [NSMutableDictionary dictionary];

    for (NSString *target in targets) {
        NSString *uti = XPBUTIForTarget(target);
        if (!uti)
            continue;

        NSString *current = chosen[uti];
        if (!current || XPBTargetPreference(target) > XPBTargetPreference(current))
            chosen[uti] = target;
    }
    return chosen;
}

static BOOL
is_image_uti(NSString *uti)
{
    return [uti isEqualToString:XPBUTIPNG] || [uti isEqualToString:XPBUTIJPEG] ||
           [uti isEqualToString:XPBUTITIFF];
}

static BOOL
has_url(NSArray<NSString *> *utis)
{
    return [utis containsObject:XPBUTIFileURL] || [utis containsObject:XPBUTIURL];
}

NSArray<NSString *> *
XPBTargetsForUTIs(NSArray<NSString *> *utis)
{
    NSMutableOrderedSet<NSString *> *targets = [NSMutableOrderedSet orderedSet];

    if ([utis containsObject:XPBUTIPlainText] || [utis containsObject:@"NSStringPboardType"]) {
        [targets addObjectsFromArray:@[ @"UTF8_STRING", @"text/plain;charset=utf-8",
                                        @"COMPOUND_TEXT", @"STRING", @"TEXT" ]];
    }
    if ([utis containsObject:XPBUTIHTML])
        [targets addObject:@"text/html"];
    if ([utis containsObject:XPBUTIRTF])
        [targets addObject:@"text/rtf"];
    if (has_url(utis))
        [targets addObject:@"text/uri-list"];

    for (NSString *uti in utis) {
        if (is_image_uti(uti)) {
            [targets addObject:@"image/png"];
            [targets addObject:@"image/jpeg"];
        }
    }
    if ([utis containsObject:XPBUTITIFF])
        [targets addObject:@"image/tiff"];

    /* Offer any other UTI that maps cleanly to a MIME type as-is. */
    for (NSString *uti in utis) {
        if ([uti isEqualToString:XPBStampType] || [uti isEqualToString:XPBSentinelType])
            continue;
        NSString *mime = CFBridgingRelease(UTTypeCopyPreferredTagWithClass((__bridge CFStringRef)uti,
                                                                           kUTTagClassMIMEType));
        if (mime && [XPBUTIForTarget(mime) isEqualToString:uti])
            [targets addObject:mime];
    }
    return targets.array;
}

XPBConversion
XPBConversionForTarget(NSString *target, NSArray<NSString *> *utis, NSString **sourceUTI)
{
    BOOL text = [utis containsObject:XPBUTIPlainText];
    NSString *textUTI = text ? XPBUTIPlainText : @"NSStringPboardType";

    *sourceUTI = nil;

    if (text || [utis containsObject:@"NSStringPboardType"]) {
        *sourceUTI = textUTI;
        /* ICCCM lets the owner pick the encoding for TEXT. GTK and Qt answer with UTF-8. */
        if ([target isEqualToString:@"UTF8_STRING"] || [target isEqualToString:@"TEXT"] ||
            [target isEqualToString:@"text/plain;charset=utf-8"] ||
            [target isEqualToString:@"text/plain;charset=UTF-8"])
            return XPBConversionUTF8;
        if ([target isEqualToString:@"STRING"])
            return XPBConversionLatin1;
        if ([target isEqualToString:@"COMPOUND_TEXT"])
            return XPBConversionCompoundText;
        *sourceUTI = nil;
    }

    if ([target isEqualToString:@"text/uri-list"]) {
        if (!has_url(utis))
            return XPBConversionNone;
        *sourceUTI = [utis containsObject:XPBUTIFileURL] ? XPBUTIFileURL : XPBUTIURL;
        return XPBConversionURIList;
    }

    if ([target isEqualToString:@"image/png"] || [target isEqualToString:@"image/jpeg"]) {
        NSString *exact = [target isEqualToString:@"image/png"] ? XPBUTIPNG : XPBUTIJPEG;
        if ([utis containsObject:exact]) {
            *sourceUTI = exact;
            return XPBConversionRaw;
        }
        for (NSString *uti in @[ XPBUTITIFF, XPBUTIPNG, XPBUTIJPEG ]) {
            if ([utis containsObject:uti]) {
                *sourceUTI = uti;
                return [exact isEqualToString:XPBUTIPNG] ? XPBConversionPNG : XPBConversionJPEG;
            }
        }
        return XPBConversionNone;
    }

    NSString *uti = XPBUTIForTarget(target);
    if (uti && [utis containsObject:uti]) {
        *sourceUTI = uti;
        return XPBConversionRaw;
    }
    return XPBConversionNone;
}

NSData *
XPBUTF8FromTargetData(NSString *target, NSData *data)
{
    NSStringEncoding encoding;

    if ([target isEqualToString:@"UTF8_STRING"] || [target hasPrefix:@"text/plain;charset=utf-8"] ||
        [target hasPrefix:@"text/plain;charset=UTF-8"] || [target isEqualToString:@"text/plain"])
        encoding = NSUTF8StringEncoding;
    else if ([target isEqualToString:@"STRING"])
        encoding = NSISOLatin1StringEncoding;
    else
        return nil;

    NSString *string = [[NSString alloc] initWithData:data encoding:encoding];
    if (!string && encoding == NSUTF8StringEncoding) {
        /* An owner that labels Latin-1 as UTF-8 still gives readable text. */
        string = [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
    }
    return [string dataUsingEncoding:NSUTF8StringEncoding];
}

NSData *
XPBLatin1FromUTF8(NSData *utf8)
{
    NSString *string = [[NSString alloc] initWithData:utf8 encoding:NSUTF8StringEncoding];
    if (!string)
        return [NSData data];

    NSMutableData *out = [NSMutableData dataWithCapacity:string.length];
    NSUInteger length = string.length;

    for (NSUInteger i = 0; i < length; i++) {
        unichar c = [string characterAtIndex:i];
        uint8_t byte = c < 0x100 ? (uint8_t)c : '?';

        /* A surrogate pair is one character, so it becomes one '?'. */
        if (CFStringIsSurrogateHighCharacter(c) && i + 1 < length &&
            CFStringIsSurrogateLowCharacter([string characterAtIndex:i + 1]))
            i++;
        [out appendBytes:&byte length:1];
    }
    return out;
}

NSArray<NSString *> *
XPBParseURIList(NSData *data)
{
    NSString *text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    NSMutableArray<NSString *> *uris = [NSMutableArray array];

    if (!text)
        return uris;

    for (NSString *raw in [text componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSString *line = [raw stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if (line.length == 0 || [line hasPrefix:@"#"])
            continue;
        [uris addObject:line];
    }
    return uris;
}

NSData *
XPBMakeURIList(NSArray<NSString *> *uris)
{
    NSMutableString *text = [NSMutableString string];

    for (NSString *uri in uris)
        [text appendFormat:@"%@\r\n", uri];
    return [text dataUsingEncoding:NSUTF8StringEncoding];
}

NSString *
XPBUTIForURIString(NSString *uri)
{
    return [uri.lowercaseString hasPrefix:@"file:"] ? XPBUTIFileURL : XPBUTIURL;
}

NSString *
XPBHostIdentity(void)
{
    static NSString *identity;
    static dispatch_once_t once;

    dispatch_once(&once, ^{
        char session[64] = "";
        size_t size = sizeof(session);

        /* Per boot, not persisted, so that the stamp does not track the user across boots. */
        if (sysctlbyname("kern.bootsessionuuid", session, &size, NULL, 0) != 0 || size == 0) {
            identity = [NSString stringWithFormat:@"pid-%d:%u", getpid(), getuid()];
            return;
        }
        session[sizeof(session) - 1] = '\0';
        identity = [NSString stringWithFormat:@"%s:%u", session, getuid()];
    });
    return identity;
}

NSData *
XPBMakeStamp(NSString *selection, unsigned long time)
{
    NSDictionary *stamp = @{
        @"identity": XPBHostIdentity(),
        @"origin": @"x11",
        @"selection": selection,
        @"time": @(time),
    };
    return [NSPropertyListSerialization dataWithPropertyList:stamp
                                                      format:NSPropertyListBinaryFormat_v1_0
                                                     options:0
                                                       error:NULL];
}

XPBContentPolicy
XPBContentPolicyForTypes(NSArray<NSString *> *types)
{
    /*
     * See https://nspasteboard.org for marker definitions. Universal Clipboard
     * content is allowed because X11 does not forward it back, so it cannot
     * form a sync loop.
     */
    static NSSet *transient, *concealed;
    static dispatch_once_t once;

    dispatch_once(&once, ^{
        transient = [NSSet setWithArray:@[ @"org.nspasteboard.TransientType",
                                           @"org.nspasteboard.AutoGeneratedType",
                                           @"de.petermaurer.TransientPasteboardType",
                                           @"com.typeit4me.clipping",
                                           @"Pasteboard generator type" ]];
        concealed = [NSSet setWithArray:@[ @"org.nspasteboard.ConcealedType",
                                           @"com.agilebits.onepassword" ]];
    });

    for (NSString *type in types) {
        if ([transient containsObject:type])
            return XPBContentTransient;
    }
    for (NSString *type in types) {
        if ([concealed containsObject:type])
            return XPBContentConcealed;
    }
    return XPBContentAllowed;
}

BOOL
XPBClientMachineIsLocal(NSString *machine)
{
    char host[256] = "";

    if (machine.length == 0)
        return YES;
    if ([machine isEqualToString:@"localhost"])
        return YES;
    if (gethostname(host, sizeof(host) - 1) != 0)
        return YES;

    /* The client can record the short name or the full name of the host. */
    NSString *local = @(host);
    if ([machine caseInsensitiveCompare:local] == NSOrderedSame)
        return YES;

    NSString *shortLocal = [local componentsSeparatedByString:@"."].firstObject;
    NSString *shortMachine = [machine componentsSeparatedByString:@"."].firstObject;
    return [shortLocal caseInsensitiveCompare:shortMachine] == NSOrderedSame;
}
