/* /bin/X - PatchworkOS X11-compatible X server.
 *
 * Runs in ring 3. Owns the screen, listens on the kernel message syscalls for
 * X11-style client requests (windows, draw commands), composites all windows
 * into the screen backbuffer and sends keyboard and mouse events to clients
 * and to the window manager (/bin/wm, pid WM_PID).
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
static int    g_Dirty = 1;

#define MAX_WINDOWS 24
#define MAX_CMDS    192

/* Draw command types reuse the XREQ_* numbers. */
#define CMD_CLEAR  XREQ_CLEAR
#define CMD_FILL   XREQ_FILL
#define CMD_TEXT   XREQ_TEXT
#define CMD_CIRCLE XREQ_CIRCLE
#define CMD_RING   XREQ_RING

typedef struct {
    UINT32 Type;
    INT32  A, B, C, D;
    UINT32 Color;
    char   Text[X_TEXT_MAX];
} XCMD;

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
    char   Title[48];
    XCMD   Cmds[MAX_CMDS];
    int    CmdCount;
} XWINDOW;

static XWINDOW g_Windows[MAX_WINDOWS];
static UINT32 g_NextOrder = 1;

/* ----------------------------------------------------------------------------
 * Drawing into the backbuffer with a clip rectangle
 * ------------------------------------------------------------------------- */

static void draw_pixel(INT32 x, INT32 y, INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1,
                       UINT32 color) {
    if (x < cx0 || y < cy0 || x >= cx1 || y >= cy1) return;
    if (x < 0 || y < 0 || x >= (INT32)g_Width || y >= (INT32)g_Height) return;
    g_Back[(UINT32)y * g_Pitch + (UINT32)x] = color;
}

static void draw_rect(INT32 x, INT32 y, INT32 w, INT32 h,
                      INT32 cx0, INT32 cy0, INT32 cx1, INT32 cy1, UINT32 color) {
    INT32 x0 = x < cx0 ? cx0 : x;
    INT32 y0 = y < cy0 ? cy0 : y;
    INT32 x1 = x + w > cx1 ? cx1 : x + w;
    INT32 y1 = y + h > cy1 ? cy1 : y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (INT32)g_Width) x1 = (INT32)g_Width;
    if (y1 > (INT32)g_Height) y1 = (INT32)g_Height;
    for (INT32 row = y0; row < y1; row++) {
        for (INT32 col = x0; col < x1; col++) {
            g_Back[(UINT32)row * g_Pitch + (UINT32)col] = color;
        }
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
    for (UINT32 row = 0; row < g_Height; row++) {
        UINT32 *d = dst + (UINTN)row * g_Pitch;
        UINT32 *s = src + (UINTN)row * g_Pitch;
        for (UINT32 col = 0; col < g_Width; col++) d[col] = s[col];
    }
}

/* Draw all mapped windows in one stacking order. A frame sits just above its
 * own client window, so frames never show through other windows. */
static void compose(void) {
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
 * Client requests
 * ------------------------------------------------------------------------- */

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

static XWINDOW *requested_window(UINT32 id) {
    XWINDOW *w = find_window(id);
    if (w) g_Dirty = 1;
    return w;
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
    for (int i = 0; i < MAX_WINDOWS; i++) {
        XWINDOW *frame = &g_Windows[i];
        if (frame->Used && frame->FrameOf == w->Id) frame->Order = g_NextOrder++;
    }
}

static void focus_window(UINT32 id) {
    XWINDOW *w = find_window(id);
    if (!w || !w->Mapped || w->Override) return;
    UINT32 old = g_FocusWin;
    g_FocusWin = w->Id;
    raise_window(w);
    g_Dirty = 1;
    if (old != g_FocusWin) notify_focus();
}

/* Focus the topmost mapped normal window (0 if there is none). */
static void focus_topmost(void) {
    XWINDOW *best = NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        XWINDOW *w = &g_Windows[i];
        if (!w->Used || !w->Mapped || w->Override) continue;
        if (!best || w->Order > best->Order) best = w;
    }
    UINT32 old = g_FocusWin;
    g_FocusWin = best ? best->Id : 0;
    if (best) raise_window(best);
    g_Dirty = 1;
    if (old != g_FocusWin) notify_focus();
}

static void handle_request(XMSG *m) {
    switch (m->Type) {
        case XREQ_CREATE: {
            if (m->Win == 0 || find_window(m->Win)) return;
            XWINDOW *w = NULL;
            for (int i = 0; i < MAX_WINDOWS; i++) {
                if (!g_Windows[i].Used) { w = &g_Windows[i]; break; }
            }
            if (!w) return;
            memset(w, 0, sizeof(*w));
            w->Used = 1;
            w->Id = m->Win;
            w->Owner = m->Sender;
            w->Override = (m->Flags & 1) ? 1 : 0;
            w->FrameOf = (m->Flags & 2) ? (UINT32)m->Param3 : 0;
            w->X = m->X;
            w->Y = m->Y;
            w->W = m->W;
            w->H = m->H;
            w->Order = g_NextOrder++;
            str_copy(w->Title, m->Text, sizeof(w->Title));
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
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            w->Mapped = 1;
            w->Order = g_NextOrder++; /* newly mapped windows come to the front */
            if (g_FocusWin == 0 && !w->Override) focus_window(w->Id);
            return;
        }
        case XREQ_UNMAP: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            w->Mapped = 0;
            if (g_FocusWin == w->Id) focus_topmost();
            return;
        }
        case XREQ_MOVE: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            w->X = m->X;
            w->Y = m->Y;
            if (m->W > 0 && m->H > 0) {
                w->W = (UINT32)m->W;
                w->H = (UINT32)m->H;
            }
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
            }
            return;
        }
        case XREQ_DESTROY: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            if (!w->Override) {
                /* Tell the client program that its window is closed. */
                XMSG ev;
                memset(&ev, 0, sizeof(ev));
                ev.Type = XEV_CLOSE;
                ev.Win = w->Id;
                msg_send(w->Owner, &ev);
            }
            int was_focus = (g_FocusWin == w->Id);
            w->Used = 0;
            if (was_focus) focus_topmost();
            return;
        }
        case XREQ_CLEAR: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            w->CmdCount = 0;
            add_cmd(w, CMD_CLEAR, 0, 0, 0, 0, m->Color, NULL);
            return;
        }
        case XREQ_RESET: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            w->CmdCount = 0;
            return;
        }
        case XREQ_FILL: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            add_cmd(w, CMD_FILL, m->X, m->Y, m->W, m->H, m->Color, NULL);
            return;
        }
        case XREQ_TEXT: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            add_cmd(w, CMD_TEXT, m->X, m->Y, 0, 0, m->Color, m->Text);
            return;
        }
        case XREQ_CIRCLE: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            add_cmd(w, CMD_CIRCLE, m->X, m->Y, m->Param1, 0, m->Color, NULL);
            return;
        }
        case XREQ_RING: {
            XWINDOW *w = requested_window(m->Win);
            if (!w) return;
            add_cmd(w, CMD_RING, m->X, m->Y, m->Param1, m->Param2, m->Color, NULL);
            return;
        }
        case XREQ_FOCUS:
            focus_window(m->Win);
            return;
        default:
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

static void send_key(char ch) {
    if (g_FocusWin == 0) return;
    XWINDOW *w = find_window(g_FocusWin);
    if (!w || !w->Mapped) return;
    XMSG ev;
    memset(&ev, 0, sizeof(ev));
    ev.Type = XEV_KEY;
    ev.Win = w->Id;
    ev.Param1 = (INT32)(INT8)ch;
    msg_send(w->Owner, &ev);
}

static void handle_input(void) {
    INPUT_EVENT events[16];
    INT64 count = syscall3(SYS_POLL_INPUT, (UINT64)events, 16, 0);
    for (INT64 i = 0; i < count; i++) {
        if (events[i].Type == 0) {
            send_key((char)events[i].A);
            continue;
        }
        g_CursorX += events[i].A;
        g_CursorY += events[i].B;
        if (g_CursorX < 0) g_CursorX = 0;
        if (g_CursorY < 0) g_CursorY = 0;
        if (g_CursorX >= (INT32)g_Width) g_CursorX = (INT32)g_Width - 1;
        if (g_CursorY >= (INT32)g_Height) g_CursorY = (INT32)g_Height - 1;

        UINT32 buttons = events[i].Buttons & 1;
        if (buttons != g_Buttons) {
            g_Buttons = buttons;
            send_mouse_event(1, buttons ? 1 : 0);
            if (buttons) {
                /* Focus and raise the topmost normal window under the cursor. */
                XWINDOW *hit = NULL;
                for (int k = 0; k < MAX_WINDOWS; k++) {
                    XWINDOW *w = &g_Windows[k];
                    if (!w->Used || !w->Mapped || w->Override) continue;
                    if (g_CursorX >= w->X && g_CursorX < w->X + (INT32)w->W &&
                        g_CursorY >= w->Y && g_CursorY < w->Y + (INT32)w->H &&
                        (!hit || w->Order > hit->Order)) {
                        hit = w;
                    }
                }
                if (hit) focus_window(hit->Id);
            }
        } else if (buttons) {
            send_mouse_event(0, 1);
        }
        g_Dirty = 1;
    }
}

/* ----------------------------------------------------------------------------
 * Main
 * ------------------------------------------------------------------------- */

void user_main(const BOOT_INFO *info) {
    g_Front = (UINT32 *)(UINTN)info->FramebufferVirtual;
    g_Back = (UINT32 *)(UINTN)info->BackbufferBase;
    g_Width = info->Width;
    g_Height = info->Height;
    g_Pitch = info->Pitch;
    g_CursorX = (INT32)(g_Width / 2);
    g_CursorY = (INT32)(g_Height / 2);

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
