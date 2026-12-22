/* /bin/gears - PatchworkOS X11 demo client (libX11 + libc).
 *
 * Draws three counter-rotating gears with X11 draw calls. The layout follows
 * the window geometry, so the window can be resized. Rotation uses a 256-step
 * cosine table and advances one step per frame for smooth motion.
 */

#include "lib.h"
#include "libX11.h"

static Display *g_Dpy;
static GC       g_Gc;
static Window   g_Win;
static UINT32   g_Phase;
static INT32    g_W = 380;
static INT32    g_H = 320;

/* cos(i * 360 / 256) * 4096 */
static const INT32 g_Cos256[256] = {
     4096,  4095,  4091,  4085,  4076,  4065,  4052,  4036,
     4017,  3996,  3973,  3948,  3920,  3889,  3857,  3822,
     3784,  3745,  3703,  3659,  3612,  3564,  3513,  3461,
     3406,  3349,  3290,  3229,  3166,  3102,  3035,  2967,
     2896,  2824,  2751,  2675,  2598,  2520,  2440,  2359,
     2276,  2191,  2106,  2019,  1931,  1842,  1751,  1660,
     1567,  1474,  1380,  1285,  1189,  1092,   995,   897,
      799,   700,   601,   501,   401,   301,   201,   101,
        0,  -101,  -201,  -301,  -401,  -501,  -601,  -700,
     -799,  -897,  -995, -1092, -1189, -1285, -1380, -1474,
    -1567, -1660, -1751, -1842, -1931, -2019, -2106, -2191,
    -2276, -2359, -2440, -2520, -2598, -2675, -2751, -2824,
    -2896, -2967, -3035, -3102, -3166, -3229, -3290, -3349,
    -3406, -3461, -3513, -3564, -3612, -3659, -3703, -3745,
    -3784, -3822, -3857, -3889, -3920, -3948, -3973, -3996,
    -4017, -4036, -4052, -4065, -4076, -4085, -4091, -4095,
    -4096, -4095, -4091, -4085, -4076, -4065, -4052, -4036,
    -4017, -3996, -3973, -3948, -3920, -3889, -3857, -3822,
    -3784, -3745, -3703, -3659, -3612, -3564, -3513, -3461,
    -3406, -3349, -3290, -3229, -3166, -3102, -3035, -2967,
    -2896, -2824, -2751, -2675, -2598, -2520, -2440, -2359,
    -2276, -2191, -2106, -2019, -1931, -1842, -1751, -1660,
    -1567, -1474, -1380, -1285, -1189, -1092,  -995,  -897,
     -799,  -700,  -601,  -501,  -401,  -301,  -201,  -101,
        0,   101,   201,   301,   401,   501,   601,   700,
      799,   897,   995,  1092,  1189,  1285,  1380,  1474,
     1567,  1660,  1751,  1842,  1931,  2019,  2106,  2191,
     2276,  2359,  2440,  2520,  2598,  2675,  2751,  2824,
     2896,  2967,  3035,  3102,  3166,  3229,  3290,  3349,
     3406,  3461,  3513,  3564,  3612,  3659,  3703,  3745,
     3784,  3822,  3857,  3889,  3920,  3948,  3973,  3996,
     4017,  4036,  4052,  4065,  4076,  4085,  4091,  4095,
};

static void send_clear(UINT32 color) {
    XSetWindowBackground(g_Dpy, g_Win, color);
    XClearWindow(g_Dpy, g_Win);
}

static void send_shape(UINT32 type, INT32 cx, INT32 cy, INT32 radius, INT32 thickness,
                       UINT32 color) {
    XSetForeground(g_Dpy, g_Gc, color);
    if (type == XREQ_CIRCLE) {
        XFillCircle(g_Dpy, g_Win, g_Gc, cx, cy, (unsigned int)radius);
    } else {
        XDrawRing(g_Dpy, g_Win, g_Gc, cx, cy, (unsigned int)radius,
                  (unsigned int)thickness);
    }
}

static void send_line(INT32 x0, INT32 y0, INT32 x1, INT32 y1, UINT32 color) {
    XSetForeground(g_Dpy, g_Gc, color);
    XDrawLine(g_Dpy, g_Win, g_Gc, x0, y0, x1, y1);
}

static void send_rect(INT32 x, INT32 y, INT32 w, INT32 h, UINT32 color) {
    XSetForeground(g_Dpy, g_Gc, color);
    XDrawRectangle(g_Dpy, g_Win, g_Gc, x, y, (unsigned int)w, (unsigned int)h);
}

static void send_text(INT32 x, INT32 y, UINT32 color, const char *text) {
    XSetForeground(g_Dpy, g_Gc, color);
    XDrawString(g_Dpy, g_Win, g_Gc, x, y, text, -1);
}

static void send_title(void) {
    char title[32];
    snprintf(title, sizeof(title), "GEARS %uX%u", (unsigned int)g_W, (unsigned int)g_H);
    XStoreName(g_Dpy, g_Win, title);
}

static INT32 map_x(INT32 base, INT32 cx, INT32 scale) {
    return cx + ((base - 145) * scale) / 256;
}

static INT32 map_y(INT32 base, INT32 cy, INT32 scale) {
    return cy + ((base - 147) * scale) / 256;
}

static INT32 scale_px(INT32 value, INT32 scale) {
    return (value * scale + 128) / 256;
}

static void draw_gear(INT32 cx, INT32 cy, INT32 radius, UINT32 phase,
                      UINT32 tooth_color, UINT32 ring_color) {
    INT32 thickness = radius / 4;
    if (thickness < 3) thickness = 3;
    INT32 hub = radius / 4;
    if (hub < 3) hub = 3;
    INT32 orbit = radius + radius / 6 + 2;
    INT32 tooth = (radius * 6) / 38;
    if (tooth < 2) tooth = 2;

    send_shape(XREQ_RING, cx, cy, radius, thickness, ring_color);
    send_shape(XREQ_CIRCLE, cx, cy, hub, 0, ring_color);
    for (UINT32 k = 0; k < 8; k++) {
        UINT32 idx = (phase + k * 32) & 255; /* 8 teeth, 45 degrees apart */
        INT32 tx = cx + (g_Cos256[(idx + 192) & 255] * orbit) / 4096;
        INT32 ty = cy - (g_Cos256[idx] * orbit) / 4096;
        send_shape(XREQ_CIRCLE, tx, ty, tooth, 0, tooth_color);
    }
}

static void redraw(void) {
    send_clear(0x00151922);
    send_rect(2, 2, g_W - 4, g_H - 4, 0x00384A63);

    char title[40];
    UINTN pos = append_str(title, 0, sizeof(title), "GEARS ");
    pos = append_u64(title, pos, sizeof(title), (UINT64)g_W);
    pos = append_str(title, pos, sizeof(title), "X");
    append_u64(title, pos, sizeof(title), (UINT64)g_H);
    send_text(24, 10, 0x00FFFFFF, title);

    int show_footer = g_H >= 200;
    if (show_footer) {
        INT32 line_y = g_H - 42;
        if (line_y > 34) send_line(24, line_y, g_W - 24, line_y, 0x00405070);
        send_text(24, g_H - 28, 0x00C0C0C0,
                  g_W >= 420 ? "DRAG TITLE BAR - DRAG CORNER TO RESIZE" : "RESIZE CORNER");
    }

    /* Fit the original 200x185 gear layout into the current client area. */
    INT32 top = 32;
    INT32 bottom = show_footer ? 50 : 16;
    INT32 avail_w = g_W - 24;
    INT32 avail_h = g_H - top - bottom;
    if (avail_w < 40) avail_w = 40;
    if (avail_h < 40) avail_h = 40;
    INT32 sx = (avail_w * 256) / 200;
    INT32 sy = (avail_h * 256) / 185;
    INT32 scale = sx < sy ? sx : sy;
    if (scale < 64) scale = 64;
    INT32 cx = g_W / 2;
    INT32 cy = top + avail_h / 2;

    draw_gear(map_x(95, cx, scale), map_y(108, cy, scale), scale_px(38, scale),
              g_Phase, 0x006BB6F0, 0x002F7CC4);
    draw_gear(map_x(196, cx, scale), map_y(108, cy, scale), scale_px(34, scale),
              (256 - g_Phase) & 255, 0x00F2A35E, 0x00C46A3B);
    draw_gear(map_x(145, cx, scale), map_y(194, cy, scale), scale_px(34, scale),
              (g_Phase + 128) & 255, 0x0080D2A0, 0x004C9B72);
}

static void apply_geometry(INT32 w, INT32 h) {
    if (w < 40 || h < 40) return;
    if (w == g_W && h == g_H) return;
    g_W = w;
    g_H = h;
    redraw();
    send_title();
}

void user_main(const BOOT_INFO *info) {
    (void)info;
    g_Dpy = XOpenDisplay(NULL);
    if (!g_Dpy) exit(1);
    g_Gc = XCreateGC(g_Dpy, 0, 0, NULL);
    if (!g_Gc) exit(1);
    g_Phase = 0;

    int pid = getpid();
    g_Win = XCreateSimpleWindow(g_Dpy, 0,
                                840 - (pid % 4) * 40,
                                60 + (pid % 4) * 30,
                                (unsigned int)g_W, (unsigned int)g_H,
                                0, 0, 0x00151922);
    XStoreName(g_Dpy, g_Win, "GEARS");
    XSetProperty(g_Dpy, g_Win, "RESIZABLE=1");
    XMapWindow(g_Dpy, g_Win);

    redraw();
    XGetGeometryAsync(g_Dpy, g_Win);

    for (;;) {
        XEvent ev;
        while (XNextEvent(g_Dpy, &ev)) {
            XMSG *msg = &ev.raw;
            if (msg->Type == XEV_CLOSE && msg->Win == (UINT32)g_Win) exit(0);
            if ((msg->Type == XEV_CONFIGURE_NOTIFY || msg->Type == XEV_GEOMETRY) &&
                msg->Win == (UINT32)g_Win) {
                apply_geometry(msg->W, msg->H);
            } else if (msg->Type == XEV_EXPOSE && msg->Win == (UINT32)g_Win) {
                redraw();
            }
        }
        g_Phase = (g_Phase + 1) & 255;
        redraw();
        sched_yield();
    }
}
