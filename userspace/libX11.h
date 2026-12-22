/* Tiny libX11 for PatchworkOS.
 *
 * X11-style display, window, GC, drawing and event API on top of the kernel
 * message protocol used by /bin/X. It keeps the common Xlib shape
 * (XOpenDisplay, XCreateSimpleWindow, XMapWindow, XNextEvent, ...) without
 * trying to be a full Xlib implementation.
 */

#ifndef PATCHWORK_LIBX11_H
#define PATCHWORK_LIBX11_H

#include "libc.h"

typedef struct Display Display;
typedef unsigned long Window;
typedef unsigned long Drawable;
typedef unsigned long Pixmap;
typedef unsigned long Atom;
typedef struct _XGC *GC;

/* X11 event type numbers used by this tiny libX11. */
#define KeyPress          2
#define KeyRelease        3
#define ButtonPress       4
#define ButtonRelease     5
#define MotionNotify      6
#define EnterNotify       7
#define LeaveNotify       8
#define FocusIn           9
#define FocusOut          10
#define Expose            12
#define DestroyNotify     17
#define UnmapNotify       18
#define MapNotify         19
#define MapRequest        20
#define ConfigureNotify   22
#define PropertyNotify    28
#define ClientMessage     33
#define PatchworkProtocolEvent 100

typedef struct {
    unsigned long foreground;
    unsigned long background;
} XGCValues;

typedef struct {
    int type;
    Window window;
    int x, y;
    int x_root, y_root;
    unsigned int width, height;
    unsigned int state, button, keycode;
    unsigned long keysym;
    unsigned long flags;
    char text[X_TEXT_MAX];
    XMSG raw;
} XEvent;

Display *XOpenDisplay(const char *name);
int XCloseDisplay(Display *dpy);
int XFlush(Display *dpy);
int XSync(Display *dpy, int discard);

Window XCreateSimpleWindow(Display *dpy, Window parent, int x, int y,
                           unsigned int width, unsigned int height,
                           unsigned int border_width, unsigned long border,
                           unsigned long background);
/* PatchworkOS extension: explicit id, flags bit0 override, bit1 frame,
 * frame_for = client window id for frame windows. */
Window XCreateWindowWithId(Display *dpy, Window id, int x, int y,
                           unsigned int width, unsigned int height,
                           unsigned long flags, Window frame_for,
                           const char *title);
int XDestroyWindow(Display *dpy, Window win);
int XMapWindow(Display *dpy, Window win);
int XUnmapWindow(Display *dpy, Window win);
int XMoveResizeWindow(Display *dpy, Window win, int x, int y,
                      unsigned int width, unsigned int height);
int XMoveWindow(Display *dpy, Window win, int x, int y);
int XResizeWindow(Display *dpy, Window win, unsigned int width, unsigned int height);
int XStoreName(Display *dpy, Window win, const char *name);
int XSetProperty(Display *dpy, Window win, const char *text);
int XChangeProperty(Display *dpy, Window win, const char *name, const char *value);
int XSetWindowBackground(Display *dpy, Window win, unsigned long color);
int XClearWindow(Display *dpy, Window win);
int XResetWindow(Display *dpy, Window win);
int XFocusWindow(Display *dpy, Window win);
int XGetGeometryAsync(Display *dpy, Window win);

GC XCreateGC(Display *dpy, Window win, unsigned long mask, XGCValues *values);
int XFreeGC(Display *dpy, GC gc);
int XSetForeground(Display *dpy, GC gc, unsigned long color);
int XSetBackground(Display *dpy, GC gc, unsigned long color);
int XFillRectangle(Display *dpy, Window win, GC gc, int x, int y,
                   unsigned int width, unsigned int height);
int XDrawRectangle(Display *dpy, Window win, GC gc, int x, int y,
                   unsigned int width, unsigned int height);
int XDrawLine(Display *dpy, Window win, GC gc, int x1, int y1, int x2, int y2);
int XDrawString(Display *dpy, Window win, GC gc, int x, int y,
                const char *text, int length);
/* PatchworkOS circle/ring drawing extensions. */
int XFillCircle(Display *dpy, Window win, GC gc, int cx, int cy, unsigned int radius);
int XDrawRing(Display *dpy, Window win, GC gc, int cx, int cy,
              unsigned int radius, unsigned int thickness);

/* Non-blocking: returns 1 when an event was read, 0 when the queue is empty. */
int XNextEvent(Display *dpy, XEvent *event);

#endif
