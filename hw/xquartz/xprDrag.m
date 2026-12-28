/* xprDrag.m -- receive files dragged from the Finder onto X11 windows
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

/*
 * An X11 window is a window server window with no NSWindow, so AppKit cannot register it for drags. libXplugin
 * registers each frame as a drop target and calls drag_handler() on the main thread for each step of a drag.
 * pbproxy turns the steps into XDND.
 */

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#import <Cocoa/Cocoa.h>

#define XP_NO_X_HEADERS 1
#include <Xplugin.h>

#include "xprDrag.h"
#include "pbproxy/xpb-drag.h"
#import "NSUserDefaults+XQuartzDefaults.h"

#if XPLUGIN_VERSION >= 9

/* Main thread only. The libXplugin window ID of the active drag target, or 0. */
static xp_window_id drag_window;

/* Returns the file URLs on the drag pasteboard, or an empty array if none are present. */
static NSArray<NSURL *> *
dragged_file_urls(NSString *pasteboardName)
{
    NSPasteboard *pasteboard = pasteboardName ? [NSPasteboard pasteboardWithName:pasteboardName] : nil;
    NSArray<NSURL *> *urls = [pasteboard readObjectsForClasses:@[ NSURL.class ]
                                                       options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
    NSMutableArray<NSURL *> *paths = [NSMutableArray arrayWithCapacity:urls.count];

    for (NSURL *url in urls) {
        /* A file reference URL (file:///.file/id=...) means nothing to an X11 client. */
        [paths addObject:url.filePathURL ?: url];
    }
    return paths;
}

/* The destination sets the drag cursor, as AppKit does for its own windows. Returns whether a drop is accepted. */
static xp_bool
update_drop_feedback(void)
{
    BOOL accepting = xpbproxy_drag_accepting();

    [(accepting ? NSCursor.dragCopyCursor : NSCursor.arrowCursor) set];
    return accepting;
}

static xp_bool
drag_handler(const xp_drag_event *event, void *data)
{
    int x, y;

    switch (event->type) {
    case XP_DRAG_ENTER: {
        NSString *pasteboardName = event->pasteboard_name ? @(event->pasteboard_name) : nil;
        NSArray<NSString *> *urls = [dragged_file_urls(pasteboardName) valueForKey:@"absoluteString"];

        if (!xprDragGlobalToRoot(event->x, event->y, &x, &y))
            return 0;
        drag_window = event->window;
        /* xpbproxy_drag copies the array. */
        xpbproxy_drag(XPBDragEnter, x, y, (__bridge CFArrayRef)urls);
        return update_drop_feedback();
    }
    case XP_DRAG_MOVE:
        if (event->window != drag_window || !xprDragGlobalToRoot(event->x, event->y, &x, &y))
            return 0;
        xpbproxy_drag(XPBDragMove, x, y, NULL);
        return update_drop_feedback();
    case XP_DRAG_LEAVE:
        /* The leave for one window can arrive after the enter for the next one. */
        if (event->window != drag_window)
            return 0;
        [NSCursor.arrowCursor set];
        drag_window = 0;
        xpbproxy_drag(XPBDragLeave, 0, 0, NULL);
        return 0;
    case XP_DRAG_PREPARE:
        return event->window == drag_window && xpbproxy_drag_accepting();
    case XP_DRAG_DROP:
        /* No leave event follows a drop, so end the drag explicitly if the drop cannot be forwarded to pbproxy. */
        if (event->window == drag_window && xprDragGlobalToRoot(event->x, event->y, &x, &y))
            xpbproxy_drag(XPBDragDrop, x, y, NULL);
        else
            xpbproxy_drag(XPBDragLeave, 0, 0, NULL);
        drag_window = 0;
        return 0;
    }
    return 0;
}

void
xprDragFrameCreated(unsigned int window)
{
#if XPLUGIN_VERSION_MIN_REQUIRED < 9
    /* xp_window_set_drag_handler() links weakly here, so call it only if the loaded libXplugin has it. */
    if (xp_api_version() < 9)
        return;
#endif

    /* The preference applies to frames created after a change. */
    if (![NSUserDefaults.xquartzDefaults boolForKey:XQuartzPrefKeyDragAndDrop])
        return;

    (void)xp_window_set_drag_handler(window, drag_handler, NULL);
}

void
xprDragFrameDestroyed(unsigned int window)
{
    /* libXplugin removes the handler with the window and sends no leave, so end a drag over the frame here. */
    dispatch_async(dispatch_get_main_queue(), ^{
        if (drag_window == window) {
            drag_window = 0;
            xpbproxy_drag(XPBDragLeave, 0, 0, NULL);
        }
    });
}

#else /* XPLUGIN_VERSION < 9 */

void
xprDragFrameCreated(unsigned int window)
{
}

void
xprDragFrameDestroyed(unsigned int window)
{
}

#endif /* XPLUGIN_VERSION >= 9 */
