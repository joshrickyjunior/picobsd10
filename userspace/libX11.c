/* Tiny libX11 implementation for PatchworkOS. */

#include "libX11.h"
#include "lib.h"

#define MAX_TRACKED_WINDOWS 48

struct _XGC {
    unsigned long foreground;
    unsigned long background;
};

struct Display {
    int pid;
    Window next_id;
    struct {
        int used;
        Window win;
        int x, y;
        unsigned int w, h;
        unsigned long bg;
    } wins[MAX_TRACKED_WINDOWS];
};

static void track_window(Display *dpy, Window win, int x, int y,
                         unsigned int w, unsigned int h, unsigned long bg) {
    for (int i = 0; i < MAX_TRACKED_WINDOWS; i++) {
        if (dpy->wins[i].used && dpy->wins[i].win == win) {
            dpy->wins[i].x = x;
            dpy->wins[i].y = y;
            dpy->wins[i].w = w;
            dpy->wins[i].h = h;
            dpy->wins[i].bg = bg;
            return;
        }
    }
    for (int i = 0; i < MAX_TRACKED_WINDOWS; i++) {
        if (!dpy->wins[i].used) {
            dpy->wins[i].used = 1;
            dpy->wins[i].win = win;
            dpy->wins[i].x = x;
            dpy->wins[i].y = y;
            dpy->wins[i].w = w;
            dpy->wins[i].h = h;
            dpy->wins[i].bg = bg;
            return;
        }
    }
}

static int entry_index(Display *dpy, Window win) {
    for (int i = 0; i < MAX_TRACKED_WINDOWS; i++) {
        if (dpy->wins[i].used && dpy->wins[i].win == win) return i;
    }
    return -1;
}

static void request(Display *dpy, XMSG *m) {
    (void)dpy;
    msg_send(X_PID, m);
}

Display *XOpenDisplay(const char *name) {
    (void)name;
    Display *dpy = (Display *)calloc(1, sizeof(Display));
    if (!dpy) return NULL;
    dpy->pid = getpid();
    dpy->next_id = 0x10000UL + (Window)dpy->pid * 16UL;
    return dpy;
}

int XCloseDisplay(Display *dpy) {
    free(dpy);
    return 0;
}

int XFlush(Display *dpy) {
    (void)dpy;
    return 1;
}

int XSync(Display *dpy, int discard) {
    (void)dpy;
    (void)discard;
    return 1;
}

Window XCreateSimpleWindow(Display *dpy, Window parent, int x, int y,
                           unsigned int width, unsigned int height,
                           unsigned int border_width, unsigned long border,
                           unsigned long background) {
    (void)parent;
    (void)border_width;
    (void)border;
    Window id = dpy->next_id++;
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CREATE;
    m.Win = (UINT32)id;
    m.Flags = 0;
    m.X = x;
    m.Y = y;
    m.W = (INT32)width;
    m.H = (INT32)height;
    request(dpy, &m);
    track_window(dpy, id, x, y, width, height, background);
    return id;
}

Window XCreateWindowWithId(Display *dpy, Window id, int x, int y,
                           unsigned int width, unsigned int height,
                           unsigned long flags, Window frame_for,
                           const char *title) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CREATE;
    m.Win = (UINT32)id;
    m.Flags = (UINT32)flags;
    m.Param3 = (INT32)frame_for;
    m.X = x;
    m.Y = y;
    m.W = (INT32)width;
    m.H = (INT32)height;
    if (title) strncpy(m.Text, title, X_TEXT_MAX - 1);
    request(dpy, &m);
    track_window(dpy, id, x, y, width, height, 0);
    return id;
}

int XDestroyWindow(Display *dpy, Window win) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_DESTROY;
    m.Win = (UINT32)win;
    request(dpy, &m);
    int idx = entry_index(dpy, win);
    if (idx >= 0) dpy->wins[idx].used = 0;
    return 1;
}

int XMapWindow(Display *dpy, Window win) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_MAP;
    m.Win = (UINT32)win;
    request(dpy, &m);
    return 1;
}

int XUnmapWindow(Display *dpy, Window win) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_UNMAP;
    m.Win = (UINT32)win;
    request(dpy, &m);
    return 1;
}

int XMoveResizeWindow(Display *dpy, Window win, int x, int y,
                      unsigned int width, unsigned int height) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_MOVE;
    m.Win = (UINT32)win;
    m.X = x;
    m.Y = y;
    m.W = (INT32)width;
    m.H = (INT32)height;
    request(dpy, &m);
    int idx = entry_index(dpy, win);
    if (idx >= 0) {
        dpy->wins[idx].x = x;
        dpy->wins[idx].y = y;
        if (width > 0 && height > 0) {
            dpy->wins[idx].w = width;
            dpy->wins[idx].h = height;
        }
    } else {
        track_window(dpy, win, x, y, width, height, 0);
    }
    return 1;
}

int XMoveWindow(Display *dpy, Window win, int x, int y) {
    int idx = entry_index(dpy, win);
    unsigned int w = idx >= 0 ? dpy->wins[idx].w : 0;
    unsigned int h = idx >= 0 ? dpy->wins[idx].h : 0;
    (void)w;
    (void)h;
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_MOVE;
    m.Win = (UINT32)win;
    m.X = x;
    m.Y = y;
    m.W = 0;
    m.H = 0;
    request(dpy, &m);
    if (idx >= 0) {
        dpy->wins[idx].x = x;
        dpy->wins[idx].y = y;
    }
    return 1;
}

int XResizeWindow(Display *dpy, Window win, unsigned int width, unsigned int height) {
    int idx = entry_index(dpy, win);
    int x = idx >= 0 ? dpy->wins[idx].x : 0;
    int y = idx >= 0 ? dpy->wins[idx].y : 0;
    return XMoveResizeWindow(dpy, win, x, y, width, height);
}

int XStoreName(Display *dpy, Window win, const char *name) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_SET_TITLE;
    m.Win = (UINT32)win;
    if (name) strncpy(m.Text, name, X_TEXT_MAX - 1);
    request(dpy, &m);
    return 1;
}

int XSetProperty(Display *dpy, Window win, const char *text) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_SET_PROPERTY;
    m.Win = (UINT32)win;
    if (text) strncpy(m.Text, text, X_TEXT_MAX - 1);
    request(dpy, &m);
    return 1;
}

int XChangeProperty(Display *dpy, Window win, const char *name, const char *value) {
    char text[X_TEXT_MAX];
    snprintf(text, sizeof(text), "%s=%s", name ? name : "", value ? value : "");
    return XSetProperty(dpy, win, text);
}

int XSetWindowBackground(Display *dpy, Window win, unsigned long color) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_SET_BACKGROUND;
    m.Win = (UINT32)win;
    m.Color = (UINT32)color;
    request(dpy, &m);
    int idx = entry_index(dpy, win);
    if (idx >= 0) dpy->wins[idx].bg = color;
    return 1;
}

int XClearWindow(Display *dpy, Window win) {
    int idx = entry_index(dpy, win);
    unsigned long color = idx >= 0 ? dpy->wins[idx].bg : 0;
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CLEAR;
    m.Win = (UINT32)win;
    m.Color = (UINT32)color;
    request(dpy, &m);
    return 1;
}

int XResetWindow(Display *dpy, Window win) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_RESET;
    m.Win = (UINT32)win;
    request(dpy, &m);
    return 1;
}

int XFocusWindow(Display *dpy, Window win) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_FOCUS;
    m.Win = (UINT32)win;
    request(dpy, &m);
    return 1;
}

int XGetGeometryAsync(Display *dpy, Window win) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_GET_GEOMETRY;
    m.Win = (UINT32)win;
    request(dpy, &m);
    return 1;
}

GC XCreateGC(Display *dpy, Window win, unsigned long mask, XGCValues *values) {
    (void)dpy;
    (void)win;
    (void)mask;
    GC gc = (GC)malloc(sizeof(struct _XGC));
    if (!gc) return NULL;
    gc->foreground = values ? values->foreground : 0;
    gc->background = values ? values->background : 0;
    return gc;
}

int XFreeGC(Display *dpy, GC gc) {
    (void)dpy;
    free(gc);
    return 1;
}

int XSetForeground(Display *dpy, GC gc, unsigned long color) {
    (void)dpy;
    if (gc) gc->foreground = color;
    return 1;
}

int XSetBackground(Display *dpy, GC gc, unsigned long color) {
    (void)dpy;
    if (gc) gc->background = color;
    return 1;
}

int XFillRectangle(Display *dpy, Window win, GC gc, int x, int y,
                   unsigned int width, unsigned int height) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_FILL;
    m.Win = (UINT32)win;
    m.X = x;
    m.Y = y;
    m.W = (INT32)width;
    m.H = (INT32)height;
    m.Color = gc ? (UINT32)gc->foreground : 0;
    request(dpy, &m);
    return 1;
}

int XDrawRectangle(Display *dpy, Window win, GC gc, int x, int y,
                   unsigned int width, unsigned int height) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_RECT;
    m.Win = (UINT32)win;
    m.X = x;
    m.Y = y;
    m.W = (INT32)width;
    m.H = (INT32)height;
    m.Color = gc ? (UINT32)gc->foreground : 0;
    request(dpy, &m);
    return 1;
}

int XDrawLine(Display *dpy, Window win, GC gc, int x1, int y1, int x2, int y2) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_LINE;
    m.Win = (UINT32)win;
    m.X = x1;
    m.Y = y1;
    m.W = x2;
    m.H = y2;
    m.Color = gc ? (UINT32)gc->foreground : 0;
    request(dpy, &m);
    return 1;
}

int XDrawString(Display *dpy, Window win, GC gc, int x, int y,
                const char *text, int length) {
    if (!text) return 0;
    if (length < 0) length = (int)strlen(text);
    int off = 0;
    while (off < length) {
        XMSG m;
        memset(&m, 0, sizeof(m));
        m.Type = XREQ_TEXT;
        m.Win = (UINT32)win;
        m.X = x + off * 8;
        m.Y = y;
        m.Color = gc ? (UINT32)gc->foreground : 0;
        int n = 0;
        while (off < length && n + 1 < X_TEXT_MAX) m.Text[n++] = text[off++];
        m.Text[n] = 0;
        request(dpy, &m);
    }
    return 1;
}

int XFillCircle(Display *dpy, Window win, GC gc, int cx, int cy, unsigned int radius) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CIRCLE;
    m.Win = (UINT32)win;
    m.X = cx;
    m.Y = cy;
    m.Param1 = (INT32)radius;
    m.Color = gc ? (UINT32)gc->foreground : 0;
    request(dpy, &m);
    return 1;
}

int XDrawRing(Display *dpy, Window win, GC gc, int cx, int cy,
              unsigned int radius, unsigned int thickness) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_RING;
    m.Win = (UINT32)win;
    m.X = cx;
    m.Y = cy;
    m.Param1 = (INT32)radius;
    m.Param2 = (INT32)thickness;
    m.Color = gc ? (UINT32)gc->foreground : 0;
    request(dpy, &m);
    return 1;
}

int XNextEvent(Display *dpy, XEvent *event) {
    if (!dpy || !event) return 0;
    XMSG m;
    if (msg_recv(&m) <= 0) return 0;
    memset(event, 0, sizeof(*event));
    event->raw = m;
    event->window = (Window)m.Win;
    event->x = m.X;
    event->y = m.Y;
    event->width = (unsigned int)(m.W > 0 ? m.W : 0);
    event->height = (unsigned int)(m.H > 0 ? m.H : 0);
    event->state = (unsigned int)m.Param1;
    event->keysym = (unsigned long)m.Param2;
    strncpy(event->text, m.Text, X_TEXT_MAX - 1);

    switch (m.Type) {
        case XEV_KEY:
            event->type = m.Param3 ? KeyPress : KeyRelease;
            event->keycode = (unsigned int)(m.Param1 & 0xff);
            break;
        case XEV_BUTTON:
            event->type = m.Param3 ? ButtonPress : ButtonRelease;
            event->button = (unsigned int)m.Param1;
            break;
        case XEV_MOTION:
            event->type = MotionNotify;
            event->state = (unsigned int)m.Param1;
            break;
        case XEV_MOUSE:
            if (m.Param2 == 1) {
                event->type = m.Param3 ? ButtonPress : ButtonRelease;
                event->button = (unsigned int)m.Param1;
            } else {
                event->type = MotionNotify;
            }
            event->x_root = m.X;
            event->y_root = m.Y;
            break;
        case XEV_EXPOSE:
            event->type = Expose;
            break;
        case XEV_WINDOW:
            event->type = MapRequest;
            event->flags = m.Flags;
            break;
        case XEV_FOCUS:
            event->type = FocusIn;
            break;
        case XEV_FOCUS_IN:
            event->type = FocusIn;
            break;
        case XEV_FOCUS_OUT:
            event->type = FocusOut;
            break;
        case XEV_CONFIGURE:
        case XEV_CONFIGURE_NOTIFY:
        case XEV_GEOMETRY:
            event->type = ConfigureNotify;
            break;
        case XEV_RENAME:
            event->type = PropertyNotify;
            break;
        case XEV_CLOSE:
        case XEV_DESTROY_NOTIFY:
            event->type = DestroyNotify;
            break;
        case XEV_MAP_NOTIFY:
            event->type = MapNotify;
            break;
        case XEV_UNMAP_NOTIFY:
            event->type = UnmapNotify;
            break;
        case XEV_ENTER:
            event->type = EnterNotify;
            break;
        case XEV_LEAVE:
            event->type = LeaveNotify;
            break;
        default:
            event->type = PatchworkProtocolEvent;
            break;
    }
    return 1;
}
