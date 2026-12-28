//
//  NSUserDefaults+XQuartzDefaults.h
//  XQuartz
//
//  Created by Jeremy Huddleston Sequoia on 2021.02.19.
//  Copyright (c) 2021 Apple Inc. All rights reserved.
//

#import <Foundation/Foundation.h>

extern NSString * const XQPrefKeyAppsMenu;
extern NSString * const XQPrefKeyFakeButtons;
extern NSString * const XQPrefKeyFakeButton2;
extern NSString * const XQPrefKeyFakeButton3;
extern NSString * const XQPrefKeyKeyEquivs;
extern NSString * const XQPrefKeyFullscreenHotkeys;
extern NSString * const XQPrefKeyFullscreenMenu;
extern NSString * const XQPrefKeySyncKeymap;
extern NSString * const XQPrefKeyDepth;
extern NSString * const XQPrefKeyNoAuth;
extern NSString * const XQPrefKeyNoTCP;
extern NSString * const XQPrefKeyDoneXinitCheck;
extern NSString * const XQPrefKeyNoQuitAlert;
extern NSString * const XQPrefKeyNoRANDRAlert;
extern NSString * const XQPrefKeyOptionSendsAlt;
extern NSString * const XQPrefKeyAppKitModifiers;
extern NSString * const XQPrefKeyWindowItemModifiers;
extern NSString * const XQPrefKeyRootless;
extern NSString * const XQPrefKeyRENDERExtension;
extern NSString * const XQPrefKeyTESTExtension;
extern NSString * const XQPrefKeyLoginShell;
extern NSString * const XQPrefKeyClickThrough;
extern NSString * const XQPrefKeyFocusFollowsMouse;
extern NSString * const XQPrefKeyFocusOnNewWindow;

extern NSString * const XQPrefKeyScrollInDeviceDirection;
extern NSString * const XQPrefKeySyncPasteboard;
extern NSString * const XQPrefKeySyncPasteboardToClipboard;
extern NSString * const XQPrefKeySyncPasteboardToPrimary;
extern NSString * const XQPrefKeySyncClipboardToPasteBoard;
extern NSString * const XQPrefKeySyncPrimaryOnSelect;
extern NSString * const XQPrefKeySyncPasteboardConcealed;
extern NSString * const XQPrefKeySyncPasteboardFromUntrustedClients;
extern NSString * const XQPrefKeyDragAndDrop;

@interface NSUserDefaults (XQDefaults)

+ (NSUserDefaults *)globalDefaults;
+ (NSUserDefaults *)dockDefaults;
+ (NSUserDefaults *)xqDefaults;

@end
