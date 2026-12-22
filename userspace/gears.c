/* /bin/gears - PatchworkOS X11 demo client.
 *
 * Creates a window on /bin/X and draws three counter-rotating gears with
 * X11-style draw requests (rings and circles). The gears animate by moving
 * the tooth circles around the rings.
 */

#include "lib.h"

static UINT32 g_Win;
static UINT32 g_Phase;
static UINT32 g_Tick;

#define GEAR_W 380
#define GEAR_H 320

/* cos(i * 22.5 degrees) * 256 */
static const INT32 g_Cos[16] = {
    256, 237, 181, 98, 0, -98, -181, -237,
    -256, -237, -181, -98, 0, 98, 181, 237
};

static void xreq(XMSG *m) {
    m->Win = g_Win;
    msg_send(X_PID, m);
}

static void send_shape(UINT32 type, INT32 cx, INT32 cy, INT32 radius, INT32 thickness,
                       UINT32 color) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = type;
    m.X = cx;
    m.Y = cy;
    m.Param1 = radius;
    m.Param2 = thickness;
    m.Color = color;
    xreq(&m);
}

static void send_text(INT32 x, INT32 y, UINT32 color, const char *text) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_TEXT;
    m.X = x;
    m.Y = y;
    m.Color = color;
    str_copy(m.Text, text, X_TEXT_MAX);
    xreq(&m);
}

static void draw_gear(INT32 cx, INT32 cy, INT32 radius, UINT32 phase,
                      UINT32 tooth_color, UINT32 ring_color) {
    send_shape(XREQ_RING, cx, cy, radius, 10, ring_color);
    send_shape(XREQ_CIRCLE, cx, cy, 10, 0, ring_color);
    for (UINT32 k = 0; k < 8; k++) {
        UINT32 idx = (phase + k * 2) & 15;
        /* sin(a) = cos(a - 90 degrees), 4 steps of 22.5 degrees. */
        INT32 tx = cx + (g_Cos[(idx + 12) & 15] * (radius + 6)) / 256;
        INT32 ty = cy - (g_Cos[idx] * (radius + 6)) / 256;
        send_shape(XREQ_CIRCLE, tx, ty, 6, 0, tooth_color);
    }
}

static void redraw(void) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CLEAR;
    m.Color = 0x00151922;
    xreq(&m);
    send_text(40, 10, 0x00FFFFFF, "GEARS - /BIN/GEARS");
    draw_gear(95, 108, 38, g_Phase, 0x006BB6F0, 0x002F7CC4);
    draw_gear(196, 108, 34, (16 - g_Phase) & 15, 0x00F2A35E, 0x00C46A3B);
    draw_gear(145, 194, 34, (g_Phase + 8) & 15, 0x0080D2A0, 0x004C9B72);
    send_text(48, 286, 0x00C0C0C0, "DRAG THE TITLE BAR - X11 CLIENT");
}

void user_main(const BOOT_INFO *info) {
    (void)info;
    g_Win = sys_getpid();
    g_Phase = 0;
    g_Tick = 0;

    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CREATE;
    m.Win = g_Win;
    m.X = 840 - (INT32)(g_Win % 4) * 40;
    m.Y = 60 + (INT32)(g_Win % 4) * 30;
    m.W = GEAR_W;
    m.H = GEAR_H;
    str_copy(m.Text, "GEARS", X_TEXT_MAX);
    xreq(&m);

    memset(&m, 0, sizeof(m));
    m.Type = XREQ_MAP;
    xreq(&m);

    redraw();

    for (;;) {
        XMSG msg;
        while (msg_recv(&msg) > 0) {
            if (msg.Type == XEV_CLOSE) sys_exit(0);
        }
        g_Tick++;
        if ((g_Tick % 6) == 0) {
            g_Phase = (g_Phase + 1) & 15;
            redraw();
        }
        sys_yield();
    }
}
