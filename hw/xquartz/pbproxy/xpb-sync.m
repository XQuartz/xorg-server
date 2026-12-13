/* xpb-sync.m -- synchronizes X11 selections with the pasteboard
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

#include "pbproxy.h"

#define Cursor X_Cursor
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/applewm.h>
#undef Cursor

#import "xpb-sync.h"
#import "xpb-dnd.h"
#import "xpb-types.h"
#import "xpb-requestor.h"
#import "xpb-owner.h"
#import "xpb-pasteboard.h"
#import "NSUserDefaults+XQuartzDefaults.h"

/* The limit for a target that a paste asks for. */
#define FETCH_LIMIT ((NSUInteger)256 * 1024 * 1024)

/* The deadline for TARGETS on the trusted window before pbproxy asks again on the untrusted one. */
#define TRUSTED_PROBE_TIMEOUT 0.5

/* The limits for a SAVE_TARGETS request, per target and in total. */
#define SAVE_TARGET_LIMIT ((NSUInteger)64 * 1024 * 1024)
#define SAVE_TOTAL_LIMIT ((NSUInteger)128 * 1024 * 1024)

typedef struct {
    BOOL active;
    BOOL primary_on_grab;
    BOOL clipboard_to_pasteboard;
    BOOL pasteboard_to_primary;
    BOOL pasteboard_to_clipboard;
    BOOL allow_concealed;
} xpb_prefs;

/* The pasteboard adapter. Main thread only. */
static XPBPasteboard *
shared_pasteboard(void)
{
    static XPBPasteboard *pasteboard;

    NSCAssert(NSThread.isMainThread, @"pasteboard access off the main thread");
    if (!pasteboard)
        pasteboard = [XPBPasteboard new];
    return pasteboard;
}

/* One target of an X11 selection, as the owner sent it. */
@interface XPBCachedTarget : NSObject
@property (nonatomic, strong) NSData *data;
@property (nonatomic, copy) NSString *type;
@property (nonatomic) int format;
@end

@implementation XPBCachedTarget
@end

/* What pbproxy learned about one ownership of an X11 selection. */
@interface XPBCapture : NSObject
@property (nonatomic) Atom selection;
@property (nonatomic, copy) NSString *selectionName;
@property (nonatomic) Window owner;
@property (nonatomic) Time time;
/* The pasteboard change count when the X11 copy happened. Set and read on the main thread. */
@property (atomic) NSInteger baseChangeCount;
/* Set when a newer copy replaces this one. */
@property (atomic) BOOL superseded;
/* YES for the PRIMARY capture of Edit > Copy, which pbproxy also serves on CLIPBOARD. */
@property (nonatomic) BOOL fromMenuCopy;
/* YES if the owner did not answer TARGETS, so that the targets are a guess. Queue only. */
@property (nonatomic) BOOL guessedTargets;
/* UTI -> target, and every content target that the owner listed. Queue only. */
@property (nonatomic, copy) NSDictionary<NSString *, NSString *> *chosen;
@property (nonatomic, copy) NSArray<NSString *> *allTargets;
@property (nonatomic, strong) NSMutableDictionary<NSString *, XPBCachedTarget *> *cache;
/* The requestor that the owner answered. Queue only. */
@property (nonatomic, strong) XPBRequestor *requestor;
@end

@implementation XPBCapture
@end

@class XPBSync;

/* Serves the pasteboard to X11. Each request reads the pasteboard at that time. */
@interface XPBMacSource : NSObject <XPBOwnerSource>
@property (nonatomic, weak) XPBSync *sync;
@end

/* Serves the targets that pbproxy saved from an X11 owner that exited. */
@interface XPBSnapshotSource : NSObject <XPBOwnerSource>
@property (nonatomic, strong) XPBCapture *capture;
@end

/* Answers SAVE_TARGETS on CLIPBOARD_MANAGER. */
@interface XPBManagerSource : NSObject <XPBOwnerSource>
@property (nonatomic, weak) XPBSync *sync;
@end

@interface XPBSync ()
@property (atomic) BOOL macServingClipboard;
@property (atomic) BOOL macServingPrimary;
@property (atomic) BOOL allowConcealed;
- (nullable NSData *)compoundTextFromUTF8:(NSData *)utf8;
- (void)saveClipboardWithCompletion:(dispatch_block_t)completion;
@end

@implementation XPBSync {
    XPBDisplay *_requestorDisplay;
    Window _window;
    /* On the trusted connection, and on the untrusted one if it exists. */
    XPBRequestor *_requestor;
    XPBRequestor *_untrustedRequestor;
    XPBOwner *_clipboard;
    XPBOwner *_primary;
    XPBOwner *_manager;
    XPBDnD *_dnd;
    XPBMacSource *_macSource;
    XPBManagerSource *_managerSource;
    int _fixesBase;
    int _wmBase;
    xpb_prefs _prefs;
    BOOL _started;
    BOOL _closedHandlerCalled;
    BOOL _managerPaused;
    /* The value of sync_pasteboard_from_untrusted_clients when the session started. */
    BOOL _untrustedRequested;
    NSMutableDictionary<NSNumber *, XPBCapture *> *_captures;

    Atom _CLIPBOARD, _PRIMARY, _MANAGER, _TARGETS, _COMPOUND_TEXT;

    /* Main thread only. */
    xpb_prefs _mainPrefs;
    BOOL _loggedAccessDenied;
}

- (instancetype)initWithDisplay:(XPBDisplay *)display requestorDisplay:(XPBDisplay *)requestorDisplay
{
    Display *dpy = display.dpy;
    int error_base, major = 0, minor = 0;
    XSetWindowAttributes attributes = { 0 };

    self = [super init];
    if (!self)
        return nil;

    /* AppleWM reports activation and Edit > Copy. A test server lacks it, and the rest still works. */
    if (!XAppleWMQueryExtension(dpy, &_wmBase, &error_base)) {
        xpbproxy_log(OS_LOG_TYPE_DEFAULT, "the server lacks the AppleWM extension");
        _wmBase = -1;
    }
    if (!XFixesQueryExtension(dpy, &_fixesBase, &error_base) || !XFixesQueryVersion(dpy, &major, &minor) ||
        major < 1) {
        xpbproxy_log(OS_LOG_TYPE_ERROR, "the server lacks the XFixes extension");
        return nil;
    }

    _display = display;
    _requestorDisplay = requestorDisplay ?: display;
    _captures = [NSMutableDictionary dictionary];

    _CLIPBOARD = [display atom:@"CLIPBOARD"];
    _PRIMARY = XA_PRIMARY;
    _MANAGER = [display atom:@"CLIPBOARD_MANAGER"];
    _TARGETS = [display atom:@"TARGETS"];
    _COMPOUND_TEXT = [display atom:@"COMPOUND_TEXT"];

    /* PropertyChangeMask for the server time. */
    attributes.event_mask = PropertyChangeMask;
    _window = XCreateWindow(dpy, DefaultRootWindow(dpy), -10, -10, 1, 1, 0, CopyFromParent, InputOnly,
                            CopyFromParent, CWEventMask, &attributes);
    XStoreName(dpy, _window, "xpbproxy");

    _requestor = [[XPBRequestor alloc] initWithDisplay:display];
    if (!_requestor)
        return nil;
    if (_requestorDisplay != display) {
        _untrustedRequestor = [[XPBRequestor alloc] initWithDisplay:_requestorDisplay];
        if (!_untrustedRequestor)
            return nil;
    }

    _clipboard = [[XPBOwner alloc] initWithDisplay:display window:_window selection:_CLIPBOARD];
    _primary = [[XPBOwner alloc] initWithDisplay:display window:_window selection:_PRIMARY];
    _manager = [[XPBOwner alloc] initWithDisplay:display window:_window selection:_MANAGER];

    _dnd = [[XPBDnD alloc] initWithDisplay:display window:_window];

    _macSource = [XPBMacSource new];
    _macSource.sync = self;
    _managerSource = [XPBManagerSource new];
    _managerSource.sync = self;

    __weak XPBSync *weakSelf = self;

    /*
     * While pbproxy served the pasteboard, each X11 request read it live, so nothing up to the loss is a new change.
     * The X11 copy that took the selection is newer.
     */
    _clipboard.lostHandler = ^{
        XPBSync *sync = weakSelf;
        BOOL wasServing = sync.macServingClipboard;
        sync.macServingClipboard = NO;
        [sync pasteboardLostSelectionWhileServing:wasServing];
    };
    _primary.lostHandler = ^{
        XPBSync *sync = weakSelf;
        BOOL wasServing = sync.macServingPrimary;
        sync.macServingPrimary = NO;
        [sync pasteboardLostSelectionWhileServing:wasServing];
    };
    _manager.lostHandler = ^{
        XPBSync *sync = weakSelf;
        if (!sync)
            return;
        xpbproxy_log(OS_LOG_TYPE_DEFAULT,
                     "another clipboard manager started; pausing CLIPBOARD to pasteboard sync until it exits");
        sync->_managerPaused = YES;
    };

    display.eventHandler = ^(XEvent *event) {
        [weakSelf handleEvent:event];
    };
    display.closedHandler = ^{
        [weakSelf connectionClosed];
    };
    _requestor.destroyedHandler = ^{
        [weakSelf connectionClosed];
    };
    _untrustedRequestor.destroyedHandler = ^{
        [weakSelf connectionClosed];
    };
    if (_requestorDisplay != display) {
        __weak XPBRequestor *weakRequestor = _untrustedRequestor;
        _requestorDisplay.eventHandler = ^(XEvent *event) {
            [weakRequestor handleEvent:event];
        };
        _requestorDisplay.closedHandler = ^{
            [weakSelf connectionClosed];
        };
        display.linkedDisplay = _requestorDisplay;
        _requestorDisplay.linkedDisplay = display;
    }

    return self;
}

- (void)connectionClosed
{
    if (_closedHandlerCalled)
        return;
    _closedHandlerCalled = YES;
    if (_closedHandler)
        _closedHandler();
}

- (void)start
{
    Display *dpy = _display.dpy;
    const unsigned long all = XFixesSetSelectionOwnerNotifyMask | XFixesSelectionWindowDestroyNotifyMask |
                              XFixesSelectionClientCloseNotifyMask;

    if (_wmBase >= 0)
        XAppleWMSelectInput(dpy, AppleWMActivationNotifyMask | AppleWMPasteboardNotifyMask);
    XFixesSelectSelectionInput(dpy, _window, _CLIPBOARD, all);
    XFixesSelectSelectionInput(dpy, _window, _PRIMARY, XFixesSetSelectionOwnerNotifyMask);
    XFixesSelectSelectionInput(dpy, _window, _MANAGER, all);

    __weak XPBSync *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        shared_pasteboard().changedHandler = ^{
            [weakSelf pasteboardChangedOnlyIfUnowned:NO];
        };
    });

    [_display start];
    if (_requestorDisplay != _display)
        [_requestorDisplay start];

    [self reloadPreferences];
    _started = YES;

    /* The preference work made round trips after the first drain. */
    [_display drain];
}

- (void)stop
{
    for (XPBCapture *capture in _captures.allValues)
        capture.superseded = YES;
    [_captures removeAllObjects];
    [_requestor cancelAll];
    [_untrustedRequestor cancelAll];
    [_dnd stop];

    if (!_display.closed) {
        [_clipboard relinquish];
        [_primary relinquish];
        [_manager relinquish];
    }

    dispatch_async(dispatch_get_main_queue(), ^{
        XPBPasteboard *pasteboard = shared_pasteboard();
        pasteboard.changedHandler = nil;
        [pasteboard setPollingEnabled:NO];
        /* The connection that backs the promises closes now, so a paste must not wait on them. */
        [pasteboard invalidatePromises];
    });

    _display.eventHandler = nil;
    _display.closedHandler = nil;
    _requestorDisplay.eventHandler = nil;
    _requestorDisplay.closedHandler = nil;

    if (_requestorDisplay != _display)
        [_requestorDisplay close];
    [_display close];
}

#pragma mark - Preferences

- (void)reloadPreferences
{
    NSUserDefaults *defaults = NSUserDefaults.xquartzDefaults;
    xpb_prefs prefs;
    BOOL wasActive = _started && _prefs.active;

    prefs.active = [defaults boolForKey:XQuartzPrefKeySyncPasteboard];
#ifdef STANDALONE_XPBPROXY
    if (xpbproxy_is_standalone)
        prefs.active = YES;
#endif
    prefs.primary_on_grab = [defaults boolForKey:XQuartzPrefKeySyncPrimaryOnSelect];
    prefs.clipboard_to_pasteboard = [defaults boolForKey:XQuartzPrefKeySyncClipboardToPasteBoard];
    prefs.pasteboard_to_primary = [defaults boolForKey:XQuartzPrefKeySyncPasteboardToPrimary];
    prefs.pasteboard_to_clipboard = [defaults boolForKey:XQuartzPrefKeySyncPasteboardToClipboard];
    prefs.allow_concealed = [defaults boolForKey:XQuartzPrefKeySyncPasteboardConcealed];
    _prefs = prefs;

    /* The untrusted connection exists only from the session start, so a change needs a new session. */
    BOOL wantUntrusted = [defaults boolForKey:XQuartzPrefKeySyncPasteboardFromUntrustedClients];
    if (!_started)
        _untrustedRequested = wantUntrusted;
    else if (wantUntrusted != _untrustedRequested) {
        xpbproxy_log(OS_LOG_TYPE_DEFAULT, "sync_pasteboard_from_untrusted_clients changed; reconnecting");
        [self connectionClosed];
        return;
    }
    self.allowConcealed = prefs.allow_concealed;

    if (!prefs.active || !prefs.pasteboard_to_clipboard) {
        [_clipboard relinquish];
        self.macServingClipboard = NO;
    }
    if (!prefs.active || !prefs.pasteboard_to_primary) {
        [_primary relinquish];
        self.macServingPrimary = NO;
    }
    if (!prefs.active || !prefs.clipboard_to_pasteboard) {
        for (XPBCapture *capture in _captures.allValues)
            capture.superseded = YES;
        [_captures removeAllObjects];
    }

    [self claimManager];

    __weak XPBSync *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        XPBSync *sync = weakSelf;
        if (!sync)
            return;
        sync->_mainPrefs = prefs;
        [sync updatePolling];
        /* On start, give X11 the pasteboard where no X11 client owns a selection. */
        if (prefs.active && !wasActive)
            [sync pasteboardChangedOnlyIfUnowned:YES];
    });
}

#pragma mark - Drag and drop

- (void)dragPhase:(XPBDragPhase)phase x:(int)x y:(int)y fileURLs:(NSArray<NSString *> *)fileURLs
{
    /* The preference stops new drags only. A drag in progress must still end. */
    if (!_started)
        return;
    if (phase == XPBDragEnter && ![NSUserDefaults.xquartzDefaults boolForKey:XQuartzPrefKeyDragAndDrop])
        return;
    [_dnd dragPhase:phase x:x y:y fileURLs:fileURLs];
}

#pragma mark - Events

- (void)handleEvent:(XEvent *)event
{
    if ([_requestor handleEvent:event])
        return;
    if ([_dnd handleEvent:event])
        return;
    if ([_clipboard handleEvent:event] || [_primary handleEvent:event] || [_manager handleEvent:event])
        return;

    if (event->type == _fixesBase + XFixesSelectionNotify)
        [self selectionNotify:(XFixesSelectionNotifyEvent *)event];
    else if (_wmBase >= 0 && event->type >= _wmBase && event->type < _wmBase + AppleWMNumberEvents)
        [self appleWMNotify:(XAppleWMNotifyEvent *)event];
}

- (void)appleWMNotify:(XAppleWMNotifyEvent *)event
{
    int type = event->type - _wmBase;

    if (type == AppleWMActivationNotify && event->kind == AppleWMReloadPreferences) {
        [self reloadPreferences];
        return;
    }
    if (!_prefs.active)
        return;

    if (type == AppleWMActivationNotify && event->kind == AppleWMIsActive) {
        /* A fallback for the cases that neither the provider nor the poll covers, such as PRIMARY. */
        dispatch_async(dispatch_get_main_queue(), ^{
            [shared_pasteboard() checkForChange];
        });
    }
    else if (type == AppleWMPasteboardNotify && event->kind == AppleWMCopyToPasteboard) {
        /* Edit > Copy copies PRIMARY. */
        Window owner = XGetSelectionOwner(_display.dpy, _PRIMARY);
        if (owner != None && owner != _window)
            [self captureSelection:_PRIMARY owner:owner time:[_display serverTimeWithWindow:_window] then:nil]
                .fromMenuCopy = YES;
    }
}

- (void)selectionNotify:(XFixesSelectionNotifyEvent *)event
{
    BOOL ownerChanged = event->subtype == XFixesSetSelectionOwnerNotify;

    if (!_prefs.active)
        return;

    if (event->selection == _MANAGER) {
        if (ownerChanged && event->owner != None && event->owner != _window) {
            /* The lost handler already paused sync if pbproxy owned it. */
            _managerPaused = _prefs.clipboard_to_pasteboard;
        }
        else if (!ownerChanged || event->owner == None) {
            [self claimManager];
        }
        return;
    }

    /* pbproxy's own ownership changes need no action. */
    if (ownerChanged && event->owner == _window)
        return;

    if (event->selection == _CLIPBOARD) {
        if (!ownerChanged) {
            [self clipboardOwnerGone];
        }
        else if (event->owner != None && _prefs.clipboard_to_pasteboard && !_managerPaused) {
            [self captureSelection:_CLIPBOARD owner:event->owner time:event->timestamp then:nil];
        }
        else {
            /* The capture describes an earlier owner, so its exit must not bring back that data. */
            _captures[@(_CLIPBOARD)].superseded = YES;
            [_captures removeObjectForKey:@(_CLIPBOARD)];
        }
    }
    else if (event->selection == _PRIMARY) {
        if (ownerChanged && event->owner != None && _prefs.primary_on_grab)
            [self captureSelection:_PRIMARY owner:event->owner time:event->timestamp then:nil];
    }
}

#pragma mark - CLIPBOARD_MANAGER

- (void)claimManager
{
    if (!_prefs.active || !_prefs.clipboard_to_pasteboard) {
        [_manager relinquish];
        _managerPaused = NO;
        return;
    }
    if (_manager.owned)
        return;

    Window owner = XGetSelectionOwner(_display.dpy, _MANAGER);
    if (owner != None && owner != _window) {
        if (!_managerPaused)
            xpbproxy_log(OS_LOG_TYPE_DEFAULT, "window 0x%lx is the clipboard manager; pausing CLIPBOARD to "
                         "pasteboard sync until it exits", owner);
        _managerPaused = YES;
        return;
    }

    _managerPaused = ![_manager acquireWithSource:_managerSource time:[_display serverTimeWithWindow:_window]];
    if (!_managerPaused)
        xpbproxy_log(OS_LOG_TYPE_INFO, "pbproxy is the clipboard manager");
}

/* freedesktop.org ClipboardManager: fetch every target of CLIPBOARD before the owner exits. */
- (void)saveClipboardWithCompletion:(dispatch_block_t)completion
{
    Window owner = XGetSelectionOwner(_display.dpy, _CLIPBOARD);
    XPBCapture *capture = _captures[@(_CLIPBOARD)];
    __weak XPBSync *weakSelf = self;

    if (owner == None || owner == _window || !_prefs.clipboard_to_pasteboard) {
        completion();
        return;
    }

    /*
     * With publish, the capture is new here, so nothing else writes it to the pasteboard. The targets go one at a
     * time, each limited to the budget that remains, so that the total limit holds before the data arrives.
     */
    void (^saveAll)(XPBCapture *, BOOL) = ^(XPBCapture *saved, BOOL publish) {
        XPBSync *sync = weakSelf;
        if (!sync || !saved || !saved.allTargets.count) {
            completion();
            return;
        }
        NSArray<NSString *> *targets = saved.allTargets;
        __block NSUInteger index = 0;
        __block NSUInteger total = 0;
        /* The chain holds itself until the last step clears it. Each fetch calls back, also when it fails. */
        __block void (^next)(void);
        next = ^{
            XPBSync *strongSync = weakSelf;
            NSUInteger budget = total >= SAVE_TOTAL_LIMIT ? 0 : SAVE_TOTAL_LIMIT - total;
            /* -stop supersedes every capture before it cancels the transfers, which ends the chain. */
            /* A closed display fails each fetch at once, so stop instead of recursing through every target. */
            if (!strongSync || saved.superseded || strongSync.display.closed || index >= targets.count ||
                budget == 0) {
                xpbproxy_log(OS_LOG_TYPE_INFO, "saved %lu CLIPBOARD targets for an exiting owner",
                             (unsigned long)saved.cache.count);
                if (publish && strongSync && !saved.superseded)
                    [strongSync publishCapture:saved];
                completion();
                next = nil;
                return;
            }
            NSString *target = targets[index++];
            [strongSync fetchTarget:target capture:saved maxSize:MIN(SAVE_TARGET_LIMIT, budget)
                         completion:^(XPBCachedTarget *entry) {
                total += entry.data.length;
                next();
            }];
        };
        next();
    };

    if (capture && capture.owner == owner && capture.allTargets && !capture.superseded) {
        saveAll(capture, NO);
        return;
    }
    [self captureSelection:_CLIPBOARD owner:owner time:[_display serverTimeWithWindow:_window]
                      then:^(XPBCapture *saved) {
        saveAll(saved, YES);
    }];
}

#pragma mark - X11 to pasteboard

- (NSArray<NSString *> *)targetNamesFromData:(NSData *)data type:(Atom)type format:(int)format
{
    if (!data || format != 32 || (type != XA_ATOM && type != _TARGETS)) {
        /* An owner that does not answer TARGETS often still answers these. */
        return @[ @"UTF8_STRING", @"STRING" ];
    }

    NSMutableArray<NSString *> *names = [NSMutableArray array];
    for (NSNumber *atom in XPBAtomsFromData(data)) {
        NSString *name = [_display nameOfAtom:atom.unsignedLongValue];
        if (name)
            [names addObject:name];
    }
    return names;
}

/* The content targets that SAVE_TARGETS keeps: everything but the meta targets. */
static NSArray<NSString *> *
content_targets(NSArray<NSString *> *names)
{
    NSSet *meta = [NSSet setWithArray:@[ @"TARGETS", @"TIMESTAMP", @"MULTIPLE", @"SAVE_TARGETS", @"DELETE",
                                         @"INSERT_SELECTION", @"INSERT_PROPERTY", @"_GTK_SELECTION_ID" ]];
    NSMutableArray<NSString *> *targets = [NSMutableArray array];

    for (NSString *name in names) {
        if (![meta containsObject:name])
            [targets addObject:name];
    }
    return targets;
}

/*
 * Starts a capture of a new ownership. then runs after TARGETS, with nil if the owner had no usable targets. Without
 * then, the capture goes to the pasteboard.
 */
- (XPBCapture *)captureSelection:(Atom)selection
                           owner:(Window)owner
                            time:(Time)time
                            then:(void (^)(XPBCapture *))then
{
    XPBCapture *capture = [XPBCapture new];
    __weak XPBSync *weakSelf = self;

    _captures[@(selection)].superseded = YES;
    _captures[@(selection)] = capture;

    capture.selection = selection;
    capture.selectionName = [_display nameOfAtom:selection] ?: @"?";
    capture.owner = owner;
    capture.time = time;
    capture.baseChangeCount = NSNotFound;
    capture.cache = [NSMutableDictionary dictionary];

    dispatch_async(dispatch_get_main_queue(), ^{
        capture.baseChangeCount = shared_pasteboard().changeCount;
    });

    void (^targetsReceived)(NSData *, Atom, int) = ^(NSData *data, Atom type, int format) {
        XPBSync *sync = weakSelf;
        if (!sync || capture.superseded) {
            if (then)
                then(nil);
            return;
        }

        NSArray<NSString *> *names = [sync targetNamesFromData:data type:type format:format];
        capture.guessedTargets = (data == nil);
        capture.allTargets = content_targets(names);
        capture.chosen = XPBChooseTargets(names);

        if (then) {
            then(capture);
            return;
        }
        if (!capture.chosen.count) {
            xpbproxy_log(OS_LOG_TYPE_INFO, "%s owner 0x%lx offers no type that the pasteboard carries",
                         capture.selectionName.UTF8String, owner);
            return;
        }
        [sync fetchEagerTargetsOf:capture];
    };

    /*
     * Ask on the trusted window first: untrusted clients can write to the untrusted window, so a local copy must not
     * pass through it. An untrusted owner cannot answer on the trusted window, so ask it again on the untrusted one.
     */
    capture.requestor = _requestor;
    if (!_untrustedRequestor) {
        [_requestor convertSelection:selection target:_TARGETS time:time maxSize:65536 completion:targetsReceived];
        return capture;
    }

    XPBRequestor *untrusted = _untrustedRequestor;
    Atom targetsAtom = _TARGETS;
    [_requestor convertSelection:selection target:_TARGETS time:time maxSize:65536 timeout:TRUSTED_PROBE_TIMEOUT
                          result:^(NSData *data, Atom type, int format, BOOL timedOut) {
        /* Only silence means an untrusted owner. A trusted owner that refuses gets no second request. */
        if (data || !timedOut || capture.superseded) {
            targetsReceived(data, type, format);
            return;
        }
        capture.requestor = untrusted;
        [untrusted convertSelection:selection target:targetsAtom time:time maxSize:65536
                         completion:targetsReceived];
    }];

    return capture;
}

- (void)fetchTarget:(NSString *)target
            capture:(XPBCapture *)capture
            maxSize:(NSUInteger)maxSize
         completion:(void (^)(XPBCachedTarget * _Nullable entry))completion
{
    XPBCachedTarget *cached = capture.cache[target];
    XPBDisplay *display = _display;

    if (cached) {
        completion(cached);
        return;
    }

    [capture.requestor ?: _requestor convertSelection:capture.selection target:[display atom:target]
                                                 time:capture.time maxSize:maxSize
                                           completion:^(NSData *data, Atom type, int format) {
        XPBCachedTarget *entry = nil;
        if (data) {
            entry = [XPBCachedTarget new];
            entry.data = data;
            entry.type = [display nameOfAtom:type] ?: target;
            entry.format = format;
            capture.cache[target] = entry;
        }
        completion(entry);
    }];
}

/* Small text survives an exit of the owner, so fetch it now. A larger target fails the fetch and stays a promise. */
- (void)fetchEagerTargetsOf:(XPBCapture *)capture
{
    NSMutableArray<NSString *> *eager = [NSMutableArray array];
    __weak XPBSync *weakSelf = self;

    for (NSString *uti in @[ XPBUTIPlainText, XPBUTIHTML, XPBUTIRTF, XPBUTIFileURL ]) {
        if (capture.chosen[uti])
            [eager addObject:capture.chosen[uti]];
    }

    if (!eager.count) {
        [self publishCapture:capture];
        return;
    }

    __block NSUInteger pending = eager.count;
    for (NSString *target in eager) {
        [self fetchTarget:target capture:capture maxSize:XPBEagerFetchLimit completion:^(XPBCachedTarget *entry) {
            if (--pending == 0)
                [weakSelf publishCapture:capture];
        }];
    }
}

- (NSData *)utf8FromCompoundText:(NSData *)data
{
    XTextProperty property = { 0 };
    char **list = NULL;
    int count = 0;

    property.value = (unsigned char *)data.bytes;
    property.encoding = _COMPOUND_TEXT;
    property.format = 8;
    property.nitems = data.length;

    if (Xutf8TextPropertyToTextList(_display.dpy, &property, &list, &count) < Success || !list)
        return nil;

    NSMutableData *utf8 = [NSMutableData data];
    for (int i = 0; i < count; i++)
        [utf8 appendBytes:list[i] length:strlen(list[i])];
    XFreeStringList(list);
    return utf8;
}

- (NSData *)compoundTextFromUTF8:(NSData *)utf8
{
    NSMutableData *terminated = [utf8 mutableCopy];
    XTextProperty property = { 0 };
    char *list[1];

    [terminated appendBytes:"" length:1];
    list[0] = terminated.mutableBytes;

    /* A positive result counts characters that COMPOUND_TEXT cannot hold. The rest still converts. */
    if (Xutf8TextListToTextProperty(_display.dpy, list, 1, XCompoundTextStyle, &property) < Success)
        return nil;

    NSData *data = [NSData dataWithBytes:property.value length:property.nitems];
    XFree(property.value);
    return data;
}

/* The pasteboard bytes for a UTI from the target that the owner sent. Queue only. */
- (NSData *)pasteboardDataForEntry:(XPBCachedTarget *)entry target:(NSString *)target uti:(NSString *)uti
{
    if ([uti isEqualToString:XPBUTIPlainText]) {
        /* The reply type names the encoding. A TEXT reply can be any of them. */
        NSString *encoding = entry.type;
        if (![@[ @"UTF8_STRING", @"STRING", @"COMPOUND_TEXT" ] containsObject:encoding])
            encoding = target;
        if ([encoding isEqualToString:@"COMPOUND_TEXT"] || [encoding isEqualToString:@"TEXT"])
            return [self utf8FromCompoundText:entry.data];
        return XPBUTF8FromTargetData(encoding, entry.data) ?: entry.data;
    }
    if ([uti isEqualToString:XPBUTIFileURL]) {
        NSString *first = XPBParseURIList(entry.data).firstObject;
        return [first dataUsingEncoding:NSUTF8StringEncoding];
    }
    return entry.data;
}

- (XPBPromise *)promiseForCapture:(XPBCapture *)capture target:(NSString *)target uti:(NSString *)uti
{
    __weak XPBSync *weakSelf = self;
    XPBDisplay *display = _display;

    return [[XPBPromise alloc] initWithResolver:^(void (^done)(NSData *)) {
        [display perform:^{
            XPBSync *sync = weakSelf;
            if (!sync || (capture.superseded && !capture.cache[target])) {
                done(nil);
                return;
            }
            [sync fetchTarget:target capture:capture maxSize:FETCH_LIMIT completion:^(XPBCachedTarget *entry) {
                done(entry ? [sync pasteboardDataForEntry:entry target:target uti:uti] : nil);
            }];
        } fallback:^{
            done(nil);
        }];
    }];
}

- (void)addUTI:(NSString *)uti target:(NSString *)target capture:(XPBCapture *)capture
        toTypes:(NSMutableArray *)types data:(NSMutableDictionary *)data promises:(NSMutableDictionary *)promises
{
    XPBCachedTarget *entry = capture.cache[target];

    if (entry) {
        NSData *bytes = [self pasteboardDataForEntry:entry target:target uti:uti];
        if (!bytes)
            return;
        data[uti] = bytes;
    }
    else {
        promises[uti] = [self promiseForCapture:capture target:target uti:uti];
    }
    [types addObject:uti];
}

/* Writes a capture to the pasteboard: fetched data now, everything else as promises. */
- (void)publishCapture:(XPBCapture *)capture
{
    NSMutableArray<NSString *> *types = [NSMutableArray array];
    NSMutableDictionary<NSString *, NSData *> *data = [NSMutableDictionary dictionary];
    NSMutableDictionary<NSString *, XPBPromise *> *promises = [NSMutableDictionary dictionary];
    NSMutableArray<XPBPasteboardItem *> *items = [NSMutableArray array];
    NSMutableArray<NSString *> *order = [NSMutableArray arrayWithObjects:XPBUTIPlainText, XPBUTIHTML, XPBUTIRTF, nil];

    if (capture.superseded)
        return;

    /* A refusal of both TARGETS and the guessed text means no data, so do not replace the pasteboard. */
    if (capture.guessedTargets && !capture.cache.count) {
        xpbproxy_log(OS_LOG_TYPE_INFO, "%s owner 0x%lx refused the conversion", capture.selectionName.UTF8String,
                     capture.owner);
        return;
    }

    for (NSString *uti in [capture.chosen.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
        if (![order containsObject:uti] && ![uti isEqualToString:XPBUTIFileURL])
            [order addObject:uti];
    }

    for (NSString *uti in order) {
        NSString *target = capture.chosen[uti];
        if (target)
            [self addUTI:uti target:target capture:capture toTypes:types data:data promises:promises];
    }

    /* Each URI of text/uri-list is one pasteboard item, as Finder writes them. */
    NSString *uriTarget = capture.chosen[XPBUTIFileURL];
    NSArray<NSString *> *extraURIs = @[];
    if (uriTarget) {
        XPBCachedTarget *entry = capture.cache[uriTarget];
        NSArray<NSString *> *uris = entry ? XPBParseURIList(entry.data) : nil;
        if (uris.count) {
            NSString *uti = XPBUTIForURIString(uris[0]);
            data[uti] = [uris[0] dataUsingEncoding:NSUTF8StringEncoding];
            [types addObject:uti];
            extraURIs = [uris subarrayWithRange:NSMakeRange(1, uris.count - 1)];
        }
        else if (!entry) {
            [self addUTI:XPBUTIFileURL target:uriTarget capture:capture toTypes:types data:data promises:promises];
        }
    }

    if (!types.count)
        return;

    XPBPasteboardItem *first = [XPBPasteboardItem new];
    first.types = types;
    first.data = data;
    first.promises = promises;
    [items addObject:first];

    for (NSString *uri in extraURIs) {
        NSString *uti = XPBUTIForURIString(uri);
        XPBPasteboardItem *item = [XPBPasteboardItem new];
        item.types = @[ uti ];
        item.data = @{ uti: [uri dataUsingEncoding:NSUTF8StringEncoding] };
        item.promises = @{};
        [items addObject:item];
    }

    NSData *stamp = XPBMakeStamp(capture.selectionName, capture.time);
    BOOL primaryToClipboard = capture.fromMenuCopy && _prefs.pasteboard_to_clipboard;
    __weak XPBSync *weakSelf = self;

    xpbproxy_log(OS_LOG_TYPE_INFO, "copying %s from window 0x%lx to the pasteboard (%lu types)",
                 capture.selectionName.UTF8String, capture.owner, (unsigned long)types.count);

    dispatch_async(dispatch_get_main_queue(), ^{
        XPBSync *sync = weakSelf;
        if (!sync || capture.superseded)
            return;

        XPBPasteboard *pasteboard = shared_pasteboard();
        if (![pasteboard writeItems:items stamp:stamp expectedChangeCount:capture.baseChangeCount]) {
            /* The newer pasteboard content wins, so give it to X11. */
            [sync pasteboardChangedOnlyIfUnowned:NO];
            return;
        }
        [sync updatePolling];

        /* Edit > Copy put PRIMARY on the pasteboard. Serve it on CLIPBOARD too. */
        if (primaryToClipboard) {
            [sync.display perform:^{
                [weakSelf servePasteboardOn:@[ @(sync->_CLIPBOARD) ] onlyIfUnowned:NO changeCount:NSNotFound];
            }];
        }
    });
}

/*
 * XFixes reports a destroyed window or a closed client only for the current owner, and it sends no owner window. A
 * newer owner supersedes the capture, so the current capture belongs to the owner that went away.
 */
- (void)clipboardOwnerGone
{
    XPBCapture *capture = _captures[@(_CLIPBOARD)];
    Window oldOwner = capture.owner;

    if (capture && !capture.superseded && capture.cache.count && _prefs.clipboard_to_pasteboard && !_managerPaused) {
        XPBSnapshotSource *snapshot = [XPBSnapshotSource new];
        snapshot.capture = capture;
        if ([_clipboard acquireWithSource:snapshot time:[_display serverTimeWithWindow:_window]]) {
            xpbproxy_log(OS_LOG_TYPE_INFO, "CLIPBOARD owner 0x%lx exited; serving %lu saved targets", oldOwner,
                         (unsigned long)capture.cache.count);
            self.macServingClipboard = NO;
            [self updatePollingOnMain];
            return;
        }
    }

    if (_prefs.pasteboard_to_clipboard)
        [self servePasteboardOn:@[ @(_CLIPBOARD) ] onlyIfUnowned:YES changeCount:NSNotFound];
}

#pragma mark - Pasteboard to X11

/* Main thread. A pasteboard change that pbproxy did not make. */
- (void)pasteboardChangedOnlyIfUnowned:(BOOL)onlyIfUnowned
{
    XPBPasteboard *pasteboard = shared_pasteboard();

    if (!_mainPrefs.active || (!_mainPrefs.pasteboard_to_clipboard && !_mainPrefs.pasteboard_to_primary))
        return;

    if ([pasteboard accessDenied]) {
        if (!_loggedAccessDenied)
            xpbproxy_log(OS_LOG_TYPE_DEFAULT, "pasteboard access is set to deny; pasteboard to X11 sync is off");
        _loggedAccessDenied = YES;
        return;
    }

    XPBContentPolicy policy = XPBContentPolicyForTypes([pasteboard currentTypes]);
    if (policy == XPBContentTransient || (policy == XPBContentConcealed && !_mainPrefs.allow_concealed)) {
        xpbproxy_log(OS_LOG_TYPE_INFO, "pasteboard content is transient or concealed; not offered to X11");
        return;
    }

    NSMutableArray<NSNumber *> *selections = [NSMutableArray array];
    if (_mainPrefs.pasteboard_to_clipboard)
        [selections addObject:@(_CLIPBOARD)];
    if (_mainPrefs.pasteboard_to_primary)
        [selections addObject:@(_PRIMARY)];

    __weak XPBSync *weakSelf = self;
    NSInteger changeCount = pasteboard.changeCount;
    [_display perform:^{
        [weakSelf servePasteboardOn:selections onlyIfUnowned:onlyIfUnowned changeCount:changeCount];
    }];
}

/*
 * changeCount is the pasteboard change that asks for the claim, or NSNotFound. An X11 copy that pbproxy captured at
 * or after that change is newer, so pbproxy leaves that selection to its owner.
 */
- (void)servePasteboardOn:(NSArray<NSNumber *> *)selections
            onlyIfUnowned:(BOOL)onlyIfUnowned
              changeCount:(NSInteger)changeCount
{
    Time time = CurrentTime;

    if (!_prefs.active)
        return;

    /* Process X11 copies that arrived before this block ran, so that their captures exist. */
    if (changeCount != NSNotFound) {
        [_display drain];
        /* The drain can reload the preferences. */
        if (!_prefs.active)
            return;
    }

    /*
     * Read the time before the owner test. If a client takes the selection after the test, its later time makes the
     * server refuse this claim.
     */
    if (onlyIfUnowned)
        time = [_display serverTimeWithWindow:_window];

    for (NSNumber *selection in selections) {
        Atom atom = selection.unsignedLongValue;
        XPBOwner *owner = atom == _CLIPBOARD ? _clipboard : _primary;
        BOOL allowed = atom == _CLIPBOARD ? _prefs.pasteboard_to_clipboard : _prefs.pasteboard_to_primary;

        if (!allowed)
            continue;
        if (onlyIfUnowned && XGetSelectionOwner(_display.dpy, atom) != None)
            continue;

        XPBCapture *capture = _captures[selection];
        if (changeCount != NSNotFound && capture && !capture.superseded &&
            (capture.baseChangeCount == NSNotFound || capture.baseChangeCount >= changeCount)) {
            xpbproxy_log(OS_LOG_TYPE_INFO, "an X11 copy on %s is newer than the pasteboard change",
                         capture.selectionName.UTF8String);
            continue;
        }
        if (time == CurrentTime)
            time = [_display serverTimeWithWindow:_window];
        if (![owner acquireWithSource:_macSource time:time])
            continue;

        if (atom == _CLIPBOARD) {
            _captures[@(_CLIPBOARD)].superseded = YES;
            [_captures removeObjectForKey:@(_CLIPBOARD)];
            self.macServingClipboard = YES;
        }
        else {
            _captures[@(_PRIMARY)].superseded = YES;
            [_captures removeObjectForKey:@(_PRIMARY)];
            self.macServingPrimary = YES;
        }
        xpbproxy_log(OS_LOG_TYPE_INFO, "serving the pasteboard on %s", [_display nameOfAtom:atom].UTF8String);
    }

    [self updatePollingOnMain];
}

- (void)pasteboardLostSelectionWhileServing:(BOOL)wasServing
{
    __weak XPBSync *weakSelf = self;

    dispatch_async(dispatch_get_main_queue(), ^{
        if (wasServing)
            [shared_pasteboard() markCurrentChangeSeen];
        [weakSelf updatePolling];
    });
}

- (void)updatePollingOnMain
{
    __weak XPBSync *weakSelf = self;

    dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf updatePolling];
    });
}

/*
 * Main thread. While pbproxy serves the pasteboard on a selection, each X11 request reads it at that time, so that
 * selection needs no poll.
 */
- (void)updatePolling
{
    BOOL needClipboard = _mainPrefs.pasteboard_to_clipboard && !self.macServingClipboard;
    BOOL needPrimary = _mainPrefs.pasteboard_to_primary && !self.macServingPrimary;

    [shared_pasteboard() setPollingEnabled:_mainPrefs.active && (needClipboard || needPrimary)];
}

@end

#pragma mark - Sources

@implementation XPBMacSource

/* Main thread. The pasteboard UTIs that pbproxy offers to X11, or nil. */
static NSArray<NSString *> *
allowed_types(BOOL allowConcealed)
{
    XPBPasteboard *pasteboard = shared_pasteboard();

    if ([pasteboard accessDenied])
        return nil;

    NSArray<NSString *> *types = [pasteboard currentTypes];
    XPBContentPolicy policy = XPBContentPolicyForTypes(types);
    if (policy == XPBContentTransient || (policy == XPBContentConcealed && !allowConcealed))
        return nil;
    return types;
}

- (void)owner:(XPBOwner *)owner targetsWithCompletion:(void (^)(NSArray<NSString *> *))completion
{
    BOOL allowConcealed = self.sync.allowConcealed;

    dispatch_async(dispatch_get_main_queue(), ^{
        NSArray<NSString *> *types = allowed_types(allowConcealed);
        completion(types ? XPBTargetsForUTIs(types) : @[]);
    });
}

- (void)owner:(XPBOwner *)owner
    dataForTarget:(NSString *)target
       completion:(void (^)(NSData *, NSString *, int))completion
{
    XPBSync *sync = self.sync;
    BOOL allowConcealed = sync.allowConcealed;
    __weak XPBSync *weakSync = sync;

    dispatch_async(dispatch_get_main_queue(), ^{
        NSArray<NSString *> *types = allowed_types(allowConcealed);
        XPBPasteboard *pasteboard = shared_pasteboard();
        NSString *source = nil;

        if (!types) {
            completion(nil, nil, 0);
            return;
        }

        switch (XPBConversionForTarget(target, types, &source)) {
        case XPBConversionUTF8:
            completion([pasteboard dataForType:source], [target isEqualToString:@"TEXT"] ? @"UTF8_STRING" : target, 8);
            return;

        case XPBConversionLatin1: {
            NSData *utf8 = [pasteboard dataForType:source];
            completion(utf8 ? XPBLatin1FromUTF8(utf8) : nil, @"STRING", 8);
            return;
        }

        case XPBConversionCompoundText: {
            NSData *utf8 = [pasteboard dataForType:source];
            XPBSync *strongSync = weakSync;
            if (!utf8 || !strongSync) {
                completion(nil, nil, 0);
                return;
            }
            /* Xlib does the conversion, so it runs on the queue. */
            [strongSync.display perform:^{
                completion([weakSync compoundTextFromUTF8:utf8], @"COMPOUND_TEXT", 8);
            }];
            return;
        }

        case XPBConversionRaw:
            completion([pasteboard dataForType:source], target, 8);
            return;

        case XPBConversionPNG:
            completion([pasteboard imageDataWithFileType:NSBitmapImageFileTypePNG], target, 8);
            return;

        case XPBConversionJPEG:
            completion([pasteboard imageDataWithFileType:NSBitmapImageFileTypeJPEG], target, 8);
            return;

        case XPBConversionURIList: {
            NSArray<NSString *> *urls = [pasteboard urlStrings];
            completion(urls.count ? XPBMakeURIList(urls) : nil, target, 8);
            return;
        }

        case XPBConversionNone:
        default:
            completion(nil, nil, 0);
            return;
        }
    });
}

@end

@implementation XPBSnapshotSource

- (void)owner:(XPBOwner *)owner targetsWithCompletion:(void (^)(NSArray<NSString *> *))completion
{
    completion(self.capture.cache.allKeys);
}

- (void)owner:(XPBOwner *)owner
    dataForTarget:(NSString *)target
       completion:(void (^)(NSData *, NSString *, int))completion
{
    XPBCachedTarget *entry = self.capture.cache[target];

    completion(entry.data, entry.type, entry.format);
}

@end

@implementation XPBManagerSource

- (void)owner:(XPBOwner *)owner targetsWithCompletion:(void (^)(NSArray<NSString *> *))completion
{
    completion(@[ @"SAVE_TARGETS" ]);
}

- (void)owner:(XPBOwner *)owner
    dataForTarget:(NSString *)target
       completion:(void (^)(NSData *, NSString *, int))completion
{
    if (![target isEqualToString:@"SAVE_TARGETS"]) {
        completion(nil, nil, 0);
        return;
    }

    /* A side-effect target answers with an empty property of type NULL (ICCCM 2.6.3). */
    [self.sync saveClipboardWithCompletion:^{
        completion([NSData data], @"NULL", 32);
    }];
}

@end
