/* xpb-types-test.m -- unit tests for the pbproxy type helpers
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

#include <unistd.h>
#import "xpb-types.h"

#include <stdio.h>

static int failures;

/* Reports a failed condition with a message that says what went wrong. */
#define CHECK(cond, ...) do { \
        if (!(cond)) { \
            fprintf(stderr, "%s:%d: FAIL: %s: ", __FILE__, __LINE__, #cond); \
            fprintf(stderr, __VA_ARGS__); \
            fprintf(stderr, "\n"); \
            failures++; \
        } \
} while (0)

#define CHECK_UTI(target, expected) \
    CHECK([XPBUTIForTarget(target) isEqualToString:expected], "%s maps to %s, expected %s", \
          [target UTF8String], XPBUTIForTarget(target).UTF8String, [expected UTF8String])

static void
test_target_mapping(void)
{
    NSString *officePrivate = @"application/x-openoffice-embed-source-xml;windows_formatname=\"Star Embed Source\"";

    CHECK_UTI(@"UTF8_STRING", XPBUTIPlainText);
    CHECK_UTI(@"STRING", XPBUTIPlainText);
    CHECK_UTI(@"text/html", XPBUTIHTML);
    CHECK_UTI(@"text/html;charset=utf-8", XPBUTIHTML);
    CHECK_UTI(@"image/png", XPBUTIPNG);
    CHECK_UTI(@"text/uri-list", XPBUTIFileURL);
    CHECK(XPBUTIForTarget(@"TARGETS") == nil, "TARGETS is a meta target and has no UTI");
    CHECK(XPBUTIForTarget(@"TIMESTAMP") == nil, "TIMESTAMP is a meta target and has no UTI");
    CHECK(XPBUTIForTarget(officePrivate) == nil, "an unknown MIME type maps to %s",
          XPBUTIForTarget(officePrivate).UTF8String);
    CHECK(XPBUTIForTarget(@"_GTK_PRIVATE") == nil, "a toolkit-private atom has no UTI");
}

/* XQuartz#296: an owner that offers text and a rendering must give text. */
static void
test_choose_targets(void)
{
    NSDictionary *chosen = XPBChooseTargets(@[ @"TARGETS", @"image/png", @"STRING", @"UTF8_STRING",
                                               @"text/html", @"COMPOUND_TEXT", @"image/bmp" ]);

    CHECK([chosen[XPBUTIPlainText] isEqualToString:@"UTF8_STRING"], "plain text comes from %s, expected UTF8_STRING",
          [chosen[XPBUTIPlainText] UTF8String]);
    CHECK([chosen[XPBUTIHTML] isEqualToString:@"text/html"], "HTML comes from %s", [chosen[XPBUTIHTML] UTF8String]);
    CHECK([chosen[XPBUTIPNG] isEqualToString:@"image/png"], "image/png was dropped when text is present");
    CHECK(chosen[@"TARGETS"] == nil, "TARGETS was chosen as content");

    chosen = XPBChooseTargets(@[ @"STRING", @"TEXT" ]);
    CHECK([chosen[XPBUTIPlainText] isEqualToString:@"STRING"], "STRING must rank above TEXT, got %s",
          [chosen[XPBUTIPlainText] UTF8String]);
}

static void
test_targets_for_utis(void)
{
    NSArray *targets = XPBTargetsForUTIs(@[ XPBUTIPlainText, XPBUTIHTML, XPBStampType ]);
    const char *list = [targets componentsJoinedByString:@" "].UTF8String;

    CHECK([targets containsObject:@"UTF8_STRING"], "text offers no UTF8_STRING: %s", list);
    CHECK([targets containsObject:@"STRING"], "text offers no STRING: %s", list);
    CHECK([targets containsObject:@"COMPOUND_TEXT"], "text offers no COMPOUND_TEXT: %s", list);
    CHECK([targets containsObject:@"text/html"], "HTML is not offered: %s", list);
    CHECK(![targets containsObject:@"image/png"], "an image is offered for text: %s", list);
    CHECK([targets indexOfObject:@"UTF8_STRING"] == 0, "UTF8_STRING is not first: %s", list);

    targets = XPBTargetsForUTIs(@[ XPBUTITIFF ]);
    list = [targets componentsJoinedByString:@" "].UTF8String;
    CHECK([targets containsObject:@"image/png"], "TIFF is not offered as PNG: %s", list);
    CHECK([targets containsObject:@"image/tiff"], "TIFF is not offered as TIFF: %s", list);

    targets = XPBTargetsForUTIs(@[ XPBUTIFileURL ]);
    CHECK([targets containsObject:@"text/uri-list"], "a file URL is not offered as text/uri-list");
}

static void
test_conversion(void)
{
    NSString *source = nil;

    CHECK(XPBConversionForTarget(@"UTF8_STRING", @[ XPBUTIPlainText ], &source) == XPBConversionUTF8,
          "UTF8_STRING is not served as UTF-8");
    CHECK([source isEqualToString:XPBUTIPlainText], "UTF8_STRING reads %s", source.UTF8String);
    CHECK(XPBConversionForTarget(@"STRING", @[ XPBUTIPlainText ], &source) == XPBConversionLatin1,
          "STRING is not served as Latin-1");
    CHECK(XPBConversionForTarget(@"COMPOUND_TEXT", @[ XPBUTIPlainText ], &source) == XPBConversionCompoundText,
          "COMPOUND_TEXT is not converted");
    CHECK(XPBConversionForTarget(@"TEXT", @[ XPBUTIPlainText ], &source) == XPBConversionUTF8,
          "TEXT is not served as UTF-8");
    CHECK(XPBConversionForTarget(@"image/png", @[ XPBUTITIFF ], &source) == XPBConversionPNG,
          "image/png is not converted from TIFF");
    CHECK([source isEqualToString:XPBUTITIFF], "image/png reads %s", source.UTF8String);
    CHECK(XPBConversionForTarget(@"image/png", @[ XPBUTITIFF, XPBUTIPNG ], &source) == XPBConversionRaw,
          "image/png is converted although PNG is present");
    CHECK([source isEqualToString:XPBUTIPNG], "image/png reads %s", source.UTF8String);
    CHECK(XPBConversionForTarget(@"text/html", @[ XPBUTIHTML ], &source) == XPBConversionRaw,
          "text/html is not served from public.html");
    CHECK(XPBConversionForTarget(@"text/html", @[ XPBUTIPlainText ], &source) == XPBConversionNone,
          "text/html is served from plain text");
    CHECK(source == nil, "failed conversion set sourceUTI to %s", source.UTF8String);
    CHECK(XPBConversionForTarget(@"text/uri-list", @[ XPBUTIURL ], &source) == XPBConversionURIList,
          "text/uri-list is not served from public.url");
}

static void
test_text(void)
{
    NSData *latin1 = [NSData dataWithBytes:"caf\xe9" length:4];
    NSData *utf8 = XPBUTF8FromTargetData(@"STRING", latin1);
    NSData *back = XPBLatin1FromUTF8([@"café ☃ 😀" dataUsingEncoding:NSUTF8StringEncoding]);

    CHECK([utf8 isEqualToData:[@"café" dataUsingEncoding:NSUTF8StringEncoding]], "Latin-1 to UTF-8 gave %s",
          utf8.description.UTF8String);
    CHECK(XPBUTF8FromTargetData(@"text/html", latin1) == nil, "text/html was decoded as plain text");
    CHECK([back isEqualToData:[NSData dataWithBytes:"caf\xe9 ? ?" length:8]],
          "UTF-8 to Latin-1 gave %s, expected one '?' per character outside Latin-1", back.description.UTF8String);
}

static void
test_uri_list(void)
{
    NSData *list = [@"# comment\r\nfile:///tmp/a\r\n\r\nhttps://www.xquartz.org/\n"
                    dataUsingEncoding:NSUTF8StringEncoding];
    NSData *expected = [@"file:///tmp/a\r\nhttps://www.xquartz.org/\r\n" dataUsingEncoding:NSUTF8StringEncoding];
    NSArray *uris = XPBParseURIList(list);

    CHECK(uris.count == 2, "parsed %lu URIs, expected 2", (unsigned long)uris.count);
    if (uris.count != 2)
        return;
    CHECK([uris[0] isEqualToString:@"file:///tmp/a"], "first URI is %s", [uris[0] UTF8String]);
    CHECK([XPBUTIForURIString(uris[0]) isEqualToString:XPBUTIFileURL], "a file: URI is not a file URL");
    CHECK([XPBUTIForURIString(uris[1]) isEqualToString:XPBUTIURL], "an https: URI is not a web URL");
    CHECK([XPBMakeURIList(uris) isEqualToData:expected], "text/uri-list does not use CRLF line endings");
}

static void
test_stamp(void)
{
    NSData *stamp = XPBMakeStamp(@"CLIPBOARD", 1234);
    NSDictionary *plist = [NSPropertyListSerialization propertyListWithData:stamp options:0 format:NULL error:NULL];

    CHECK([plist isKindOfClass:NSDictionary.class], "the stamp is not a property list dictionary");
    CHECK([plist[@"identity"] isEqualToString:XPBHostIdentity()], "stamp has unexpected identity %s",
          [plist[@"identity"] description].UTF8String);
    CHECK([plist[@"selection"] isEqualToString:@"CLIPBOARD"], "stamp has unexpected selection %s",
          [plist[@"selection"] description].UTF8String);
}

static void
test_content_policy(void)
{
    CHECK(XPBContentPolicyForTypes(@[ XPBUTIPlainText ]) == XPBContentAllowed, "plain text is withheld");
    CHECK(XPBContentPolicyForTypes(@[ XPBUTIPlainText, @"org.nspasteboard.ConcealedType" ]) == XPBContentConcealed,
          "concealed content is not marked concealed");
    CHECK(XPBContentPolicyForTypes(@[ @"org.nspasteboard.TransientType", @"org.nspasteboard.ConcealedType" ]) ==
          XPBContentTransient, "the transient marker does not take precedence");
    CHECK(XPBContentPolicyForTypes(@[ XPBUTIPlainText, @"com.apple.is-remote-clipboard" ]) == XPBContentAllowed,
          "Universal Clipboard content is withheld");
}

static void
test_client_machine(void)
{
    char host[256] = "";
    gethostname(host, sizeof(host) - 1);
    NSString *local = @(host);
    NSString *shortName = [local componentsSeparatedByString:@"."].firstObject;

    CHECK(XPBClientMachineIsLocal(@""), "a client with no machine name is not local");
    CHECK(XPBClientMachineIsLocal(@"localhost"), "localhost is not local");
    CHECK(XPBClientMachineIsLocal(local), "the full host name %s is not local", local.UTF8String);
    CHECK(XPBClientMachineIsLocal(shortName), "the short host name %s is not local", shortName.UTF8String);
    CHECK(XPBClientMachineIsLocal([shortName stringByAppendingString:@".example.com"]),
          "the short name with another domain is not local");
    CHECK(!XPBClientMachineIsLocal(@"no-such-host.invalid"), "another host is reported as local");
}

int
main(void)
{
    @autoreleasepool {
        test_target_mapping();
        test_choose_targets();
        test_targets_for_utis();
        test_conversion();
        test_text();
        test_uri_list();
        test_stamp();
        test_content_policy();
        test_client_machine();
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("All xpb-types tests passed.\n");
    return 0;
}
