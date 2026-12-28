//
//  NSUserDefaults+XQuartzDefaults.m
//  XQuartz
//
//  Created by Jeremy Huddleston Sequoia on 2021.02.19.
//  Copyright (c) 2021 Apple Inc. All rights reserved.
//

#import "NSUserDefaults+XQuartzDefaults.h"
#import <dispatch/dispatch.h>

NSString * const XQPrefKeyAppsMenu = @"apps_menu";
NSString * const XQPrefKeyFakeButtons = @"enable_fake_buttons";
NSString * const XQPrefKeyFakeButton2 = @"fake_button2";
NSString * const XQPrefKeyFakeButton3 = @"fake_button3";
NSString * const XQPrefKeyKeyEquivs = @"enable_key_equivalents";
NSString * const XQPrefKeyFullscreenHotkeys = @"fullscreen_hotkeys";
NSString * const XQPrefKeyFullscreenMenu = @"fullscreen_menu";
NSString * const XQPrefKeySyncKeymap = @"sync_keymap";
NSString * const XQPrefKeyDepth = @"depth";
NSString * const XQPrefKeyNoAuth = @"no_auth";
NSString * const XQPrefKeyNoTCP = @"nolisten_tcp";
NSString * const XQPrefKeyDoneXinitCheck = @"done_xinit_check";
NSString * const XQPrefKeyNoQuitAlert = @"no_quit_alert";
NSString * const XQPrefKeyNoRANDRAlert = @"no_randr_alert";
NSString * const XQPrefKeyOptionSendsAlt = @"option_sends_alt";
NSString * const XQPrefKeyAppKitModifiers = @"appkit_modifiers";
NSString * const XQPrefKeyWindowItemModifiers = @"window_item_modifiers";
NSString * const XQPrefKeyRootless = @"rootless";
NSString * const XQPrefKeyRENDERExtension = @"enable_render_extension";
NSString * const XQPrefKeyTESTExtension = @"enable_test_extensions";
NSString * const XQPrefKeyLoginShell = @"login_shell";
NSString * const XQPrefKeyUpdateFeed = @"update_feed";
NSString * const XQPrefKeyClickThrough = @"wm_click_through";
NSString * const XQPrefKeyFocusFollowsMouse = @"wm_ffm";
NSString * const XQPrefKeyFocusOnNewWindow = @"wm_focus_on_new_window";

NSString * const XQPrefKeyScrollInDeviceDirection = @"scroll_in_device_direction";
NSString * const XQPrefKeySyncPasteboard = @"sync_pasteboard";
NSString * const XQPrefKeySyncPasteboardToClipboard = @"sync_pasteboard_to_clipboard";
NSString * const XQPrefKeySyncPasteboardToPrimary = @"sync_pasteboard_to_primary";
NSString * const XQPrefKeySyncClipboardToPasteBoard = @"sync_clipboard_to_pasteboard";
NSString * const XQPrefKeySyncPrimaryOnSelect = @"sync_primary_on_select";
NSString * const XQPrefKeySyncPasteboardConcealed = @"sync_pasteboard_concealed";
NSString * const XQPrefKeySyncPasteboardFromUntrustedClients = @"sync_pasteboard_from_untrusted_clients";
NSString * const XQPrefKeyDragAndDrop = @"drag_and_drop";

@implementation NSUserDefaults (XQDefaults)

+ (NSUserDefaults *)globalDefaults
{
    static dispatch_once_t once;
    static NSUserDefaults *defaults;

    dispatch_once(&once, ^{
        NSString * const defaultsDomain = @".GlobalPreferences";
        defaults = [[[NSUserDefaults alloc] initWithSuiteName:defaultsDomain] retain];

        NSDictionary<NSString *, id> * const defaultDefaultsDict = @{
            @"AppleSpacesSwitchOnActivate" : @(YES),
        };

        [defaults registerDefaults:defaultDefaultsDict];
    });

    return defaults;
}

+ (NSUserDefaults *)dockDefaults
{
    static dispatch_once_t once;
    static NSUserDefaults *defaults;

    dispatch_once(&once, ^{
        NSString * const defaultsDomain = @"com.apple.dock";
        defaults = [[[NSUserDefaults alloc] initWithSuiteName:defaultsDomain] retain];

        NSDictionary<NSString *, id> * const defaultDefaultsDict = @{
            @"workspaces" : @(NO),
        };

        [defaults registerDefaults:defaultDefaultsDict];
    });

    return defaults;
}

+ (NSUserDefaults *)xqDefaults
{
    static dispatch_once_t once;
    static NSUserDefaults *defaults;

    dispatch_once(&once, ^{
        NSString * const defaultsDomain = @(BUNDLE_ID_PREFIX ".X11");
        NSString * const defaultDefaultsDomain = NSBundle.mainBundle.bundleIdentifier;
        if ([defaultsDomain isEqualToString:defaultDefaultsDomain]) {
            defaults = [NSUserDefaults.standardUserDefaults retain];
        } else {
            defaults = [[[NSUserDefaults alloc] initWithSuiteName:defaultsDomain] retain];
        }

        NSString *defaultWindowItemModifiers = @"command";
        NSString * const defaultWindowItemModifiersLocalized = NSLocalizedString(@"window item modifiers", @"window item modifiers");
        if (![defaultWindowItemModifiersLocalized isEqualToString:@"window item modifiers"]) {
            defaultWindowItemModifiers = defaultWindowItemModifiersLocalized;
        }

        NSDictionary<NSString *, id> * const defaultDefaultsDict = @{
            XQPrefKeyFakeButtons : @(NO),
            // XQPrefKeyFakeButton2 nil default
            // XQPrefKeyFakeButton3 nil default
            XQPrefKeyKeyEquivs : @(YES),
            XQPrefKeyFullscreenHotkeys : @(NO),
            XQPrefKeyFullscreenMenu : @(NO),
            XQPrefKeySyncKeymap : @(NO),
            XQPrefKeyDepth : @(-1),
            XQPrefKeyNoAuth : @(NO),
            XQPrefKeyNoTCP : @(NO),
            XQPrefKeyDoneXinitCheck : @(NO),
            XQPrefKeyNoQuitAlert : @(NO),
            XQPrefKeyNoRANDRAlert : @(NO),
            XQPrefKeyOptionSendsAlt : @(NO),
            // XQPrefKeyAppKitModifiers nil default
            XQPrefKeyWindowItemModifiers : defaultWindowItemModifiers,
            XQPrefKeyRootless : @(YES),
            XQPrefKeyRENDERExtension : @(YES),
            XQPrefKeyTESTExtension : @(NO),
            XQPrefKeyLoginShell : @"/bin/sh",
            XQPrefKeyClickThrough : @(NO),
            XQPrefKeyFocusFollowsMouse : @(NO),
            XQPrefKeyFocusOnNewWindow : @(YES),

            XQPrefKeyScrollInDeviceDirection : @(NO),
            XQPrefKeySyncPasteboard : @(YES),
            XQPrefKeySyncPasteboardToClipboard : @(YES),
            XQPrefKeySyncPasteboardToPrimary : @(YES),
            XQPrefKeySyncClipboardToPasteBoard : @(YES),
            XQPrefKeySyncPrimaryOnSelect : @(NO),
            XQPrefKeySyncPasteboardConcealed : @(NO),
            XQPrefKeySyncPasteboardFromUntrustedClients : @(YES),
            XQPrefKeyDragAndDrop : @(YES),
        };

        [defaults registerDefaults:defaultDefaultsDict];

        NSString * const systemDefaultsPlistPath = [@(XQUARTZ_DATA_DIR) stringByAppendingPathComponent:@"defaults.plist"];
        NSDictionary <NSString *, id> * const systemDefaultsDict = [NSDictionary dictionaryWithContentsOfFile:systemDefaultsPlistPath];
        [defaults registerDefaults:systemDefaultsDict];
    });

    return defaults;
}

@end
