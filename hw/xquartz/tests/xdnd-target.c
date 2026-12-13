/*
 * xdnd-target.c -- a minimal XDND target for testing drops from the Finder
 *
 * Creates a window that is aware of XDND version 5, accepts a drag, reads text/uri-list on a drop, prints the URIs, and
 * answers XdndFinished.  Drag a file from the Finder onto the window.
 *
 * Build:
 *   cc -o xdnd-target xdnd-target.c $(pkg-config --cflags --libs x11)
 * Run:
 *   DISPLAY=:0 ./xdnd-target [seconds]
 */

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static Display *dpy;
static Window win;
static Window source;
static int source_version;
static Atom aware, enter, position, status, leave, drop, finished, selection, copy_action, uri_list, prop;

static void
send_status(int accept)
{
    XEvent ev = { 0 };

    ev.xclient.type = ClientMessage;
    ev.xclient.window = source;
    ev.xclient.message_type = status;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (long)win;
    ev.xclient.data.l[1] = accept ? 1 : 0;
    ev.xclient.data.l[4] = accept ? (long)copy_action : None;
    XSendEvent(dpy, source, False, NoEventMask, &ev);
    XFlush(dpy);
}

static void
send_finished(int ok)
{
    XEvent ev = { 0 };

    ev.xclient.type = ClientMessage;
    ev.xclient.window = source;
    ev.xclient.message_type = finished;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (long)win;
    ev.xclient.data.l[1] = ok ? 1 : 0;
    ev.xclient.data.l[2] = ok ? (long)copy_action : None;
    XSendEvent(dpy, source, False, NoEventMask, &ev);
    XFlush(dpy);
}

int
main(int argc, char **argv)
{
    long version = 5;
    int seconds = argc > 1 ? atoi(argv[1]) : 120;
    Time drop_time = CurrentTime;
    time_t end;

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "cannot open the display\n");
        return 1;
    }
    aware = XInternAtom(dpy, "XdndAware", False);
    enter = XInternAtom(dpy, "XdndEnter", False);
    position = XInternAtom(dpy, "XdndPosition", False);
    status = XInternAtom(dpy, "XdndStatus", False);
    leave = XInternAtom(dpy, "XdndLeave", False);
    drop = XInternAtom(dpy, "XdndDrop", False);
    finished = XInternAtom(dpy, "XdndFinished", False);
    selection = XInternAtom(dpy, "XdndSelection", False);
    copy_action = XInternAtom(dpy, "XdndActionCopy", False);
    uri_list = XInternAtom(dpy, "text/uri-list", False);
    prop = XInternAtom(dpy, "XDND_TARGET_DATA", False);

    win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 200, 200, 400, 300, 1, BlackPixel(dpy, 0),
                              WhitePixel(dpy, 0));
    XStoreName(dpy, win, "xdnd-target");
    XChangeProperty(dpy, win, aware, XA_ATOM, 32, PropModeReplace, (unsigned char *)&version, 1);
    XSelectInput(dpy, win, StructureNotifyMask);
    XMapWindow(dpy, win);
    XFlush(dpy);
    printf("window 0x%lx\n", win);
    fflush(stdout);

    end = time(NULL) + seconds;
    while (time(NULL) < end) {
        XEvent ev;

        if (!XPending(dpy)) {
            struct timespec ts = { 0, 20 * 1000 * 1000 };

            nanosleep(&ts, NULL);
            continue;
        }
        XNextEvent(dpy, &ev);

        if (ev.type == ClientMessage && ev.xclient.message_type == enter) {
            source = (Window)ev.xclient.data.l[0];
            source_version = (int)(ev.xclient.data.l[1] >> 24);
            printf("XdndEnter from 0x%lx version %d\n", source, source_version);
        }
        else if (ev.type == ClientMessage && ev.xclient.message_type == position) {
            long xy = ev.xclient.data.l[2];

            printf("XdndPosition (%ld,%ld)\n", (xy >> 16) & 0xffff, xy & 0xffff);
            send_status(1);
        }
        else if (ev.type == ClientMessage && ev.xclient.message_type == leave) {
            printf("XdndLeave\n");
        }
        else if (ev.type == ClientMessage && ev.xclient.message_type == drop) {
            drop_time = (Time)ev.xclient.data.l[2];
            printf("XdndDrop\n");
            XConvertSelection(dpy, selection, uri_list, prop, win, drop_time);
            XFlush(dpy);
        }
        else if (ev.type == SelectionNotify) {
            Atom type;
            int format;
            unsigned long count, after;
            unsigned char *data = NULL;

            if (ev.xselection.property == None) {
                printf("the source refused text/uri-list\n");
                send_finished(0);
            }
            else {
                XGetWindowProperty(dpy, win, prop, 0, 65536, True, AnyPropertyType, &type, &format, &count, &after,
                                   &data);
                printf("dropped:\n%.*s\n", (int)count, data ? (char *)data : "");
                XFree(data);
                send_finished(1);
            }
        }
        fflush(stdout);
    }
    return 0;
}
