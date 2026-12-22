/* /bin/X - PatchworkOS X11-compatible X server.
 *
 * Runs in ring 3. Owns the screen, listens on the kernel message syscalls for
 * X11-style client requests (windows, draw commands, properties), composites
 * all windows into the screen backbuffer and sends keyboard, mouse, focus,
 * expose and configure events to clients and to the window manager
 * (/bin/wm, pid WM_PID).
 */

#include "lib.h"
#include "font.h"

static UINT32 *g_Front;
static UINT32 *g_Back;
static UINT32 g_Width;
static UINT32 g_Height;
static UINT32 g_Pitch;
static INT32  g_CursorX;
static INT32  g_CursorY;
static UINT32 g_Buttons;
static UINT32 g_FocusWin;
static UINT32 g_PointerWin;
static int    g_Dirty;
static INT32  g_DirtyX0, g_DirtyY0, g_DirtyX1, g_DirtyY1;
static INT32  g_ClipX0, g_ClipY0, g_ClipX1, g_ClipY1;

#define MAX_WINDOWS 24
#define MAX_CMDS    192
#define MAX_PROPS   4

/* Draw command types reuse the XREQ_* numbers. */
#define CMD_CLEAR  XREQ_CLEAR
#define CMD_FILL   XREQ_FILL
#define CMD_TEXT   XREQ_TEXT
#define CMD_CIRCLE XREQ_CIRCLE
#define CMD_RING   XREQ_RING
#define CMD_LINE   XREQ_LINE
#define CMD_RECT   XREQ_RECT

typedef struct {
    UINT32 Type;
    INT32  A, B, C, D;
    UINT32 Color;
    char   Text[X_TEXT_MAX];
} XCMD;

typedef struct {
    int  Used;
    char Name[24];
    char Value[X_TEXT_MAX];
} XPROP;

typedef struct {
    int    Used;
    UINT32 Id;
    UINT32 Owner;
    UINT32 FrameOf; /* client window id when this is a frame window, else 0 */
    int    Override;
    INT32  X, Y;
    UINT32 W, H;
    int    Mapped;
    UINT32 Order;
    UINT32 Background;
    char   Title[48];
    XPROP  Props[MAX_PROPS];
    XCMD   Cmds[MAX_CMDS];
    int    CmdCount;
} XWINDOW;

static XWINDOW g_Windows[MAX_WINDOWS];
static UINT32 g_NextOrder = 1;

static void mark_damage(INT32 x0, INT32 y0, INT32 x1, INT32 y1) {
    if (!g_Width || !g_Height) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (INT32)g_Width) x1 = (INT32)g_Width;
    if (y1 > (INT32)g_Height) y1 = (INT32)g_Height;
    if (x0 >= x1 || y0 >= y1) return;
    if (!g_Dirty) {
        g_Dirty = 1;
        g_DirtyX0 = x0;
        g_DirtyY0 = y0;
        g_DirtyX1 = x1;
        g_DirtyY1 = y1;
        return;
    }
    if (x0 < g_DirtyX0) g_DirtyX0 = x0;
    if (y0 < g_DirtyY0) g_DirtyY0 = y0;
    if (x1 > g_DirtyX1) g_DirtyX1 = x1;
    if (y1 > g_DirtyY1) g_DirtyY1 = y1;
}

static void mark_window_damage(XWINDOW *w) {
    if (!w || !w->Used) return;
    mark_damage(w->X - 2, w->Y - 2, w->X + (INT32)w->W + 2, w->Y + (INT32)w->H + 2);
}

/* ----------------------------------------------------------------------------
 * Drawing into the backbuffer with a clip rectangle
 * ------------------------------------------------------------------------- */

static void draw_pixel(INT32 x, INT32 y, INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1,
                       UINT32 color) {
    if (x < cx0 || y < cy0 || x >= cx1 || y >= cy1) return;
    if (x < g_ClipX0 || y < g_ClipY0 || x >= g_ClipX1 || y >= g_ClipY1) return;
    if (x < 0 || y < 0 || x >= (INT32)g_Width || y >= (INT32)g_Height) return;
    g_Back[(UINT32)y * g_Pitch + (UINT32)x] = color;
}

static void draw_rect(INT32 x, INT32 y, INT32 w, INT32 h,
                      INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1, UINT32 color) {
    if (w <= 0 || h <= 0) return;
    INT32 x0 = x < cx0 ? cx0 : x;
    INT32 y0 = y < cy0 ? cy0 : y;
    INT32 x1 = x + w > cx1 ? cx1 : x + w;
    INT32 y1 = y + h > cy1 ? cy1 : y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 < g_ClipX0) x0 = g_ClipX0;
    if (y0 < g_ClipY0) y0 = g_ClipY0;
    if (x1 > g_ClipX1) x1 = g_ClipX1;
    if (y1 > g_ClipY1) y1 = g_ClipY1;
    if (x0 >= x1 || y0 >= y1) return;
    if (x1 > (INT32)g_Width) x1 = (INT32)g_Width;
    if (y1 > (INT32)g_Height) y1 = (INT32)g_Height;
    for (INT32 row = y0; row < y1; row++) {
        for (INT32 col = x0; col < x1; col++) {
            g_Back[(UINT32)row * g_Pitch + (UINT32)col] = color;
        }
    }
}

static void draw_line(INT32 x0, INT32 y0, INT32 x1, INT32 y1, UINT32 color,
                      INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1) {
    INT32 dx = x1 > x0 ? x1 - x0 : x0 - x1;
    INT32 sx = x0 < x1 ? 1 : -1;
    INT32 dy = y1 > y0 ? y0 - y1 : y1 - y0;
    INT32 sy = y0 < y1 ? 1 : -1;
    INT32 err = dx + dy;
    for (;;) {
        draw_pixel(x0, y0, cx0, cy0, cx1, cy1, color);
        if (x0 == x1 && y0 == y1) break;
        INT32 e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void draw_rect_outline(INT32 x, INT32 y, INT32 w, INT32 h, UINT32 color,
                              INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1) {
    if (w <= 0 || h <= 0) return;
    draw_rect(x, y, w, 1, cx0, cy0, cx1, cy1, color);
    draw_rect(x, y + h - 1, w, 1, cx0, cy0, cx1, cy1, color);
    if (h > 2) {
        draw_rect(x, y + 1, 1, h - 2, cx0, cy0, cx1, cy1, color);
        draw_rect(x + w - 1, y + 1, 1, h - 2, cx0, cy0, cx1, cy1, color);
    }
}

static void draw_char(INT32 x, INT32 y, char ch, UINT32 color,
                      INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1) {
    UINT8 uc = (UINT8)ch;
    if (uc >= 128) uc = '?';
    const UINT8 *glyph = g_FullFont8x16[uc];
    switch (uc) {
        case 'd': glyph = g_FontLowerD; break;
        case 'n': glyph = g_FontLowerN; break;
        case 'o': glyph = g_FontLowerO; break;
        case 't': glyph = g_FontLowerT; break;
        case 'u': glyph = g_FontLowerU; break;
        case 'w': glyph = g_FontLowerW; break;
    }
    for (int row = 0; row < 16; row++) {
        UINT8 line = glyph[row];
        for (int col = 0; col < 8; col++) {
            if (line & (0x80 >> col)) {
                draw_pixel(x + col, y + row, cx0, cy0, cx1, cy1, color);
            }
        }
    }
}

static void draw_text(INT32 x, INT32 y, const char *text, UINT32 color,
                      INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1) {
    while (*text) {
        draw_char(x, y, char_upper(*text++), color, cx0, cy0, cx1, cy1);
        x += 8;
    }
}

static void draw_circle(INT32 cx, INT32 cy, INT32 radius, UINT32 color,
                        INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1) {
    if (radius < 0) return;
    INT32 r2 = radius * radius;
    for (INT32 dy = -radius; dy <= radius; dy++) {
        for (INT32 dx = -radius; dx <= radius; dx++) {
            if (dx * dx + dy * dy <= r2) {
                draw_pixel(cx + dx, cy + dy, cx0, cy0, cx1, cy1, color);
            }
        }
    }
}

static void draw_ring(INT32 cx, INT32 cy, INT32 radius, INT32 thickness, UINT32 color,
                      INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1) {
    if (radius < 0 || thickness <= 0) return;
    INT32 inner = radius - thickness;
    INT32 outer2 = radius * radius;
    INT32 inner2 = inner > 0 ? inner * inner : 0;
    for (INT32 dy = -radius; dy <= radius; dy++) {
        for (INT32 dx = -radius; dx <= radius; dx++) {
            INT32 d2 = dx * dx + dy * dy;
            if (d2 <= outer2 && (inner <= 0 || d2 >= inner2)) {
                draw_pixel(cx + dx, cy + dy, cx0, cy0, cx1, cy1, color);
            }
        }
    }
}

/* ----------------------------------------------------------------------------
 * Window drawing and compositing
 * ------------------------------------------------------------------------- */

static XWINDOW *find_window(UINT32 id) {
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (g_Windows[i].Used && g_Windows[i].Id == id) return &g_Windows[i];
    }
    return NULL;
}

static void draw_window(XWINDOW *w) {
    INT32 wx0 = w->X;
    INT32 wy0 = w->Y;
    INT32 wx1 = w->X + (INT32)w->W;
    INT32 wy1 = w->Y + (INT32)w->H;
    for (int i = 0; i < w->CmdCount; i++) {
        XCMD *c = &w->Cmds[i];
        switch (c->Type) {
            case CMD_CLEAR:
                draw_rect(wx0, wy0, (INT32)w->W, (INT32)w->H, wx0, wy0, wx1, wy1, c->Color);
                break;
            case CMD_FILL:
                draw_rect(wx0 + c->A, wy0 + c->B, c->C, c->D, wx0, wy0, wx1, wy1, c->Color);
                break;
            case CMD_TEXT:
                draw_text(wx0 + c->A, wy0 + c->B, c->Text, c->Color, wx0, wy0, wx1, wy1);
                break;
            case CMD_CIRCLE:
                draw_circle(wx0 + c->A, wy0 + c->B, c->C, c->Color, wx0, wy0, wx1, wy1);
                break;
            case CMD_RING:
                draw_ring(wx0 + c->A, wy0 + c->B, c->C, c->D, c->Color, wx0, wy0, wx1, wy1);
                break;
            case CMD_LINE:
                draw_line(wx0 + c->A, wy0 + c->B, wx0 + c->C, wy0 + c->D, c->Color,
                          wx0, wy0, wx1, wy1);
                break;
            case CMD_RECT:
                draw_rect_outline(wx0 + c->A, wy0 + c->B, c->C, c->D, c->Color,
                                  wx0, wy0, wx1, wy1);
                break;
        }
    }
}

static void draw_cursor(void) {
    INT32 x = g_CursorX;
    INT32 y = g_CursorY;
    for (INT32 row = 0; row < 15; row++) {
        for (INT32 col = 0; col <= row && col < 10; col++) {
            draw_pixel(x + col, y + row, 0, 0, (INT32)g_Width, (INT32)g_Height, 0x00FFFFFF);
        }
    }
    for (INT32 i = 0; i < 15; i++) {
        draw_pixel(x, y + i, 0, 0, (INT32)g_Width, (INT32)g_Height, 0x00000000);
        if (i < 10) draw_pixel(x + i, y + i, 0, 0, (INT32)g_Width, (INT32)g_Height, 0x00000000);
    }
}

static void present(void) {
    UINT32 *dst = g_Front;
    UINT32 *src = g_Back;
    for (INT32 row = g_DirtyY0; row < g_DirtyY1; row++) {
        UINT32 *d = dst + (UINTN)row * g_Pitch;
        UINT32 *s = src + (UINTN)row * g_Pitch;
        for (INT32 col = g_DirtyX0; col < g_DirtyX1; col++) d[col] = s[col];
    }
}

/* Redraw only the damaged rectangle of all mapped windows in stacking order.
 * A frame sits just above its own client window. */
static void compose(void) {
    g_ClipX0 = g_DirtyX0;
    g_ClipY0 = g_DirtyY0;
    g_ClipX1 = g_DirtyX1;
    g_ClipY1 = g_DirtyY1;
    draw_rect(0, 0, (INT32)g_Width, (INT32)g_Height, 0, 0, (INT32)g_Width, (INT32)g_Height,
              0x00008080);
    draw_text(12, 12, "PATCHWORKOS X11 - /BIN/X", 0x00FFFFFF, 0, 0,
              (INT32)g_Width, (INT32)g_Height);

    UINT32 last = 0;
    for (;;) {
        XWINDOW *next = NULL;
        for (int i = 0; i < MAX_WINDOWS; i++) {
            XWINDOW *w = &g_Windows[i];
            if (!w->Used || !w->Mapped || w->Order <= last) continue;
            if (!next || w->Order < next->Order) next = w;
        }
        if (!next) break;
        draw_window(next);
        last = next->Order;
    }
    draw_cursor();
    present();
}

/* ----------------------------------------------------------------------------
 * Events and properties
 * ------------------------------------------------------------------------- */

static void send_error(XMSG *req, INT32 code) {
    if (req->Sender < 1 || req->Sender > MAX_PROCESSES) return;
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = XEV_ERROR;
    ev.Win = req->Win;
    ev.Param1 = (INT32)req->Type;
    ev.Param2 = code;
    msg_send(req->Sender, &ev);
}

static void send_expose(XWINDOW *w) {
    if (!w || !w->Mapped || w->Override) return;
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = XEV_EXPOSE;
    ev.Win = w->Id;
    ev.X = 0;
    ev.Y = 0;
    ev.W = (INT32)w->W;
    ev.H = (INT32)w->H;
    msg_send(w->Owner, &ev);
}

static void send_focus_event(UINT32 win, UINT32 type) {
    if (win == 0) return;
    XWINDOW *w = find_window(win);
    if (!w || w->Override) return;
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = type;
    ev.Win = win;
    msg_send(w->Owner, &ev);
}

static XPROP *find_property(XWINDOW *w, const char *name) {
    for (int i = 0; i < MAX_PROPS; i++) {
        if (w->Props[i].Used && str_equal(w->Props[i].Name, name)) return &w->Props[i];
    }
    return NULL;
}

/* Returns 1 on success, 0 if the property table is full. */
static int set_property(XWINDOW *w, const char *name, const char *value) {
    XPROP *p = find_property(w, name);
    if (!p) {
        for (int i = 0; i < MAX_PROPS; i++) {
            if (!w->Props[i].Used) { p = &w->Props[i]; break; }
        }
    }
    if (!p) return 0;
    memset(p, 0, sizeof(*p));
    p->Used = 1;
    str_copy(p->Name, name, sizeof(p->Name));
    str_copy(p->Value, value, sizeof(p->Value));
    return 1;
}

static void notify_focus(void) {
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = XEV_FOCUS;
    ev.Win = g_FocusWin;
    msg_send(WM_PID, &ev);
}

/* Put the window and then its frame on top of the stacking order. */
static void raise_window(XWINDOW *w) {
    w->Order = g_NextOrder++;
    mark_window_damage(w);
    for (int i = 0; i < MAX_WINDOWS; i++) {
        XWINDOW *frame = &g_Windows[i];
        if (frame->Used && frame->FrameOf == w->Id) {
            frame->Order = g_NextOrder++;
            mark_window_damage(frame);
        }
    }
}

static void set_focus(UINT32 id) {
    UINT32 old = g_FocusWin;
    g_FocusWin = id;
    if (old != g_FocusWin) {
        send_focus_event(old, XEV_FOCUS_OUT);
        send_focus_event(g_FocusWin, XEV_FOCUS_IN);
        notify_focus();
    }
}

static void focus_window(UINT32 id) {
    XWINDOW *w = find_window(id);
    if (!w || !w->Mapped || w->Override) return;
    raise_window(w);
    set_focus(w->Id);
}

/* Focus the topmost mapped normal window (0 if there is none). */
static void focus_topmost(void) {
    XWINDOW *best = NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        XWINDOW *w = &g_Windows[i];
        if (!w->Used || !w->Mapped || w->Override) continue;
        if (!best || w->Order > best->Order) best = w;
    }
    if (best) raise_window(best);
    set_focus(best ? best->Id : 0);
}

static void add_cmd(XWINDOW *w, UINT32 type, INT32 a, INT32 b, INT32 c, INT32 d,
                    UINT32 color, const char *text) {
    if (w->CmdCount >= MAX_CMDS) return;
    XCMD *cmd = &w->Cmds[w->CmdCount++];
    cmd->Type = type;
    cmd->A = a;
    cmd->B = b;
    cmd->C = c;
    cmd->D = d;
    cmd->Color = color;
    if (text) str_copy(cmd->Text, text, X_TEXT_MAX);
    else cmd->Text[0] = 0;
}

static XWINDOW *requested_window(XMSG *m) {
    XWINDOW *w = find_window(m->Win);
    if (!w) {
        send_error(m, XERR_BAD_WINDOW);
        return NULL;
    }
    return w;
}

static void handle_request(XMSG *m) {
    XWINDOW *before = find_window(m->Win);
    if (before) mark_window_damage(before);
    switch (m->Type) {
        case XREQ_CREATE: {
            if (m->Win == 0 || find_window(m->Win)) {
                send_error(m, XERR_BAD_REQUEST);
                return;
            }
            XWINDOW *w = NULL;
            for (int i = 0; i < MAX_WINDOWS; i++) {
                if (!g_Windows[i].Used) { w = &g_Windows[i]; break; }
            }
            if (!w) { send_error(m, XERR_BAD_REQUEST); return; }
            memset(w, 0, sizeof(*w));
            w->Used = 1;
            w->Id = m->Win;
            w->Owner = m->Sender;
            w->Override = (m->Flags & 1) ? 1 : 0;
            w->FrameOf = (m->Flags & 2) ? (UINT32)m->Param3 : 0;
            w->X = m->X;
            w->Y = m->Y;
            w->W = (UINT32)m->W;
            w->H = (UINT32)m->H;
            w->Background = 0x00000000;
            w->Order = g_NextOrder++;
            str_copy(w->Title, m->Text, sizeof(w->Title));
            mark_window_damage(w);
            if (!w->Override) {
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_WINDOW;
                ev.Win = w->Id;
                ev.Flags = m->Flags;
                ev.X = w->X;
                ev.Y = w->Y;
                ev.W = (INT32)w->W;
                ev.H = (INT32)w->H;
                str_copy(ev.Text, w->Title, X_TEXT_MAX);
                msg_send(WM_PID, &ev);
            }
            g_Dirty = 1;
            return;
        }
        case XREQ_MAP: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            int was_mapped = w->Mapped;
            w->Mapped = 1;
            w->Order = g_NextOrder++; /* newly mapped windows come to the front */
            if (!w->Override && !was_mapped) {
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_MAP_NOTIFY;
                ev.Win = w->Id;
                msg_send(w->Owner, &ev);
                send_expose(w);
            }
            mark_window_damage(w);
            if (g_FocusWin == 0 && !w->Override) focus_window(w->Id);
            return;
        }
        case XREQ_UNMAP: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            int was_mapped = w->Mapped;
            w->Mapped = 0;
            if (!w->Override && was_mapped) {
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_UNMAP_NOTIFY;
                ev.Win = w->Id;
                msg_send(w->Owner, &ev);
            }
            if (g_FocusWin == w->Id) focus_topmost();
            return;
        }
        case XREQ_MOVE: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            int resized = 0;
            w->X = m->X;
            w->Y = m->Y;
            if (m->W > 0 && m->H > 0) {
                if (w->W != (UINT32)m->W || w->H != (UINT32)m->H) resized = 1;
                w->W = (UINT32)m->W;
                w->H = (UINT32)m->H;
            }
            mark_window_damage(w);
            if (!w->Override) {
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_CONFIGURE;
                ev.Win = w->Id;
                ev.X = w->X;
                ev.Y = w->Y;
                ev.W = (INT32)w->W;
                ev.H = (INT32)w->H;
                msg_send(WM_PID, &ev);

                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_CONFIGURE_NOTIFY;
                ev.Win = w->Id;
                ev.X = w->X;
                ev.Y = w->Y;
                ev.W = (INT32)w->W;
                ev.H = (INT32)w->H;
                msg_send(w->Owner, &ev);
                if (resized) send_expose(w);
            }
            return;
        }
        case XREQ_DESTROY: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            UINT32 id = w->Id;
            int owner = (int)w->Owner;
            int was_focus = (g_FocusWin == id);
            int override = w->Override;
            if (!override) {
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_CLOSE;
                ev.Win = id;
                msg_send(w->Owner, &ev);
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_DESTROY_NOTIFY;
                ev.Win = id;
                msg_send((UINT32)owner, &ev);
            }
            if (was_focus) send_focus_event(id, XEV_FOCUS_OUT);
            if (g_PointerWin == id) g_PointerWin = 0;
            w->Used = 0;
            if (was_focus) {
                g_FocusWin = 0;
                focus_topmost();
            }
            return;
        }
        case XREQ_CLEAR: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            w->CmdCount = 0;
            add_cmd(w, CMD_CLEAR, 0, 0, 0, 0, m->Color, NULL);
            return;
        }
        case XREQ_RESET: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            w->CmdCount = 0;
            return;
        }
        case XREQ_FILL: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            add_cmd(w, CMD_FILL, m->X, m->Y, m->W, m->H, m->Color, NULL);
            return;
        }
        case XREQ_TEXT: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            add_cmd(w, CMD_TEXT, m->X, m->Y, 0, 0, m->Color, m->Text);
            return;
        }
        case XREQ_CIRCLE: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            add_cmd(w, CMD_CIRCLE, m->X, m->Y, m->Param1, 0, m->Color, NULL);
            return;
        }
        case XREQ_RING: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            add_cmd(w, CMD_RING, m->X, m->Y, m->Param1, m->Param2, m->Color, NULL);
            return;
        }
        case XREQ_LINE: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            add_cmd(w, CMD_LINE, m->X, m->Y, m->W, m->H, m->Color, NULL);
            return;
        }
        case XREQ_RECT: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            add_cmd(w, CMD_RECT, m->X, m->Y, m->W, m->H, m->Color, NULL);
            return;
        }
        case XREQ_SET_BACKGROUND: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            w->Background = m->Color;
            return;
        }
        case XREQ_SET_TITLE: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            if (m->Text[0]) str_copy(w->Title, m->Text, sizeof(w->Title));
            set_property(w, "WM_NAME", w->Title);
            if (!w->Override) {
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_RENAME;
                ev.Win = w->Id;
                str_copy(ev.Text, w->Title, X_TEXT_MAX);
                msg_send(WM_PID, &ev);
            }
            return;
        }
        case XREQ_GET_GEOMETRY: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            if (m->Sender < 1 || m->Sender > MAX_PROCESSES) return;
            XMSG ev;
            memset(&ev, 0, sizeof(ev));
            ev.Type = XEV_GEOMETRY;
            ev.Win = w->Id;
            ev.X = w->X;
            ev.Y = w->Y;
            ev.W = (INT32)w->W;
            ev.H = (INT32)w->H;
            msg_send(m->Sender, &ev);
            return;
        }
        case XREQ_SET_PROPERTY: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            char name[24];
            char value[X_TEXT_MAX];
            int eq = -1;
            for (int i = 0; m->Text[i] && i < X_TEXT_MAX; i++) {
                if (m->Text[i] == '=') { eq = i; break; }
            }
            if (eq < 0) {
                str_copy(name, m->Text, sizeof(name));
                value[0] = 0;
            } else {
                int n = eq < 23 ? eq : 23;
                for (int i = 0; i < n; i++) name[i] = m->Text[i];
                name[n] = 0;
                str_copy(value, m->Text + eq + 1, sizeof(value));
            }
            if (!name[0] || !set_property(w, name, value)) send_error(m, XERR_BAD_VALUE);
            if (str_equal(name, "WM_NAME")) {
                str_copy(w->Title, value, sizeof(w->Title));
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_RENAME;
                ev.Win = w->Id;
                str_copy(ev.Text, w->Title, X_TEXT_MAX);
                msg_send(WM_PID, &ev);
            }
            return;
        }
        case XREQ_GET_PROPERTY: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            if (m->Sender < 1 || m->Sender > MAX_PROCESSES) return;
            XPROP *p = find_property(w, m->Text);
            XMSG ev;
            memset(&ev, 0, sizeof(ev));
            ev.Type = XEV_PROPERTY;
            ev.Win = w->Id;
            ev.Param1 = p ? 1 : 0;
            if (p) str_copy(ev.Text, p->Value, sizeof(ev.Text));
            msg_send(m->Sender, &ev);
            return;
        }
        case XREQ_DELETE_PROPERTY: {
            XWINDOW *w = requested_window(m);
            if (!w) return;
            XPROP *p = find_property(w, m->Text);
            if (p) p->Used = 0;
            return;
        }
        case XREQ_BELL:
            return;
        case XREQ_FOCUS:
            if (!find_window(m->Win)) { send_error(m, XERR_BAD_WINDOW); return; }
            focus_window(m->Win);
            return;
        default:
            send_error(m, XERR_BAD_REQUEST);
            return;
    }
}

/* ----------------------------------------------------------------------------
 * Input
 * ------------------------------------------------------------------------- */

static void send_mouse_event(INT32 is_button, INT32 press) {
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = XEV_MOUSE;
    ev.X = g_CursorX;
    ev.Y = g_CursorY;
    ev.Param1 = (INT32)g_Buttons;
    ev.Param2 = is_button;
    ev.Param3 = press;
    msg_send(WM_PID, &ev);
}

static XWINDOW *client_window_at(INT32 x, INT32 y) {
    XWINDOW *hit = NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        XWINDOW *w = &g_Windows[i];
        if (!w->Used || !w->Mapped || w->Override) continue;
        if (x >= w->X && x < w->X + (INT32)w->W &&
            y >= w->Y && y < w->Y + (INT32)w->H) {
            if (!hit || w->Order > hit->Order) hit = w;
        }
    }
    return hit;
}

static void send_client_pointer_event(XWINDOW *w, UINT32 type, INT32 p1, INT32 p3) {
    if (!w) return;
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = type;
    ev.Win = w->Id;
    ev.X = g_CursorX - w->X;
    ev.Y = g_CursorY - w->Y;
    ev.Param1 = p1;
    ev.Param3 = p3;
    msg_send(w->Owner, &ev);
}

static INT32 keysym_for_char(INT32 ch) {
    switch (ch) {
        case '\b': return 0xff08; /* BackSpace */
        case '\t': return 0xff09; /* Tab */
        case '\r':
        case '\n': return 0xff0d; /* Return */
        case 0x1b: return 0xff1b; /* Escape */
        default: return ch & 0xff;
    }
}

static void send_key(INT32 ch, INT32 press) {
    if (g_FocusWin == 0) return;
    XWINDOW *w = find_window(g_FocusWin);
    if (!w || !w->Mapped) return;
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = XEV_KEY;
    ev.Win = w->Id;
    ev.Param1 = (INT32)(INT8)ch;
    ev.Param2 = keysym_for_char(ch);
    ev.Param3 = press ? 1 : 0;
    msg_send(w->Owner, &ev);
}

static void handle_input(void) {
    INPUT_EVENT events[16];
    INT64 count = sys_poll_input(events, 16);
    for (INT64 i = 0; i < count; i++) {
        if (events[i].Type == 0) {
            send_key((INT32)(INT8)events[i].A, events[i].B ? 1 : 0);
            continue;
        }
        INT32 old_cx = g_CursorX, old_cy = g_CursorY;
        g_CursorX += events[i].A;
        g_CursorY += events[i].B;
        if (g_CursorX < 0) g_CursorX = 0;
        if (g_CursorY < 0) g_CursorY = 0;
        if (g_CursorX >= (INT32)g_Width) g_CursorX = (INT32)g_Width - 1;
        if (g_CursorY >= (INT32)g_Height) g_CursorY = (INT32)g_Height - 1;

        /* Pointer enter/leave and motion events for client windows. */
        XWINDOW *under = client_window_at(g_CursorX, g_CursorY);
        UINT32 under_id = under ? under->Id : 0;
        if (under_id != g_PointerWin) {
            if (g_PointerWin != 0) {
                XWINDOW *old = find_window(g_PointerWin);
                if (old && !old->Override) {
                    XMSG ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.Type = XEV_LEAVE;
                    ev.Win = old->Id;
                    msg_send(old->Owner, &ev);
                }
            }
            if (under) {
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_ENTER;
                ev.Win = under->Id;
                ev.X = g_CursorX - under->X;
                ev.Y = g_CursorY - under->Y;
                msg_send(under->Owner, &ev);
            }
            g_PointerWin = under_id;
        }
        if (under) send_client_pointer_event(under, XEV_MOTION, (INT32)g_Buttons, 0);

        UINT32 buttons = events[i].Buttons & 1;
        if (buttons != g_Buttons) {
            g_Buttons = buttons;
            send_mouse_event(1, buttons ? 1 : 0);
            if (under) send_client_pointer_event(under, XEV_BUTTON, 1, buttons ? 1 : 0);
            if (buttons) {
                /* Focus and raise the topmost normal window under the cursor. */
                if (under) focus_window(under->Id);
            }
        } else if (buttons) {
            send_mouse_event(0, 1);
        }
        mark_damage(old_cx - 1, old_cy - 1, old_cx + 16, old_cy + 16);
        mark_damage(g_CursorX - 1, g_CursorY - 1, g_CursorX + 16, g_CursorY + 16);
    }
}

/* ----------------------------------------------------------------------------
 * Main
 * ------------------------------------------------------------------------- */

void user_main(const BOOT_INFO *info) {
    if (!info || info->Magic != BOOTINFO_MAGIC) sys_exit(1);
    g_Front = (UINT32 *)(UINTN)info->FramebufferVirtual;
    g_Back = (UINT32 *)(UINTN)info->BackbufferBase;
    g_Width = info->Width;
    g_Height = info->Height;
    g_Pitch = info->Pitch;
    g_CursorX = (INT32)(g_Width / 2);
    g_CursorY = (INT32)(g_Height / 2);
    mark_damage(0, 0, (INT32)g_Width, (INT32)g_Height);

    for (;;) {
        handle_input();
        XMSG msg;
        while (msg_recv(&msg) > 0) handle_request(&msg);
        if (g_Dirty) {
            compose();
            g_Dirty = 0;
        }
        sys_yield();
    }
}
