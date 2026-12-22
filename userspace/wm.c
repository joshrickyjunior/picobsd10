/* /bin/wm - PatchworkOS window manager (X11 client).
 *
 * Connects to /bin/X, draws a title bar and frame around every new window
 * with its own override windows, draws the taskbar with a working START
 * menu and one button per window, focuses and raises windows that are
 * clicked, moves windows when the title bar is dragged, and gives every
 * window minimize, maximize and close buttons in the title bar.
 */

#include "lib.h"

#define MAX_FRAMES 10
#define TITLE_HEIGHT 24
#define TASKBAR_HEIGHT 32
#define TASKBAR_WIN 1001
#define START_X 4
#define START_W 76
#define BUTTON_X 90
#define BUTTON_W 114
#define CTL_SIZE 18
#define CTL_Y 3

#define MENU_WIN 3000
#define MENU_X 4
#define MENU_W 170
#define MENU_ITEM_COUNT 2
#define MENU_ITEM_H 28
#define MENU_H (MENU_ITEM_COUNT * MENU_ITEM_H + 8)

static const char *const g_MenuNames[MENU_ITEM_COUNT] = { "XTERM", "GEARS" };
static const char *const g_MenuPaths[MENU_ITEM_COUNT] = { "bin/xterm", "bin/gears" };

typedef struct {
    int    Used;
    int    Minimized;
    int    Maximized;
    UINT32 ClientWin;
    UINT32 FrameWin;
    UINT32 Z; /* wm's own click order: larger Z is in front */
    INT32  CX, CY;
    UINT32 CW, CH;
    /* Geometry saved before maximize. */
    INT32  RX, RY;
    UINT32 RW, RH;
    char   Title[48];
} FRAME;

static FRAME g_Frames[MAX_FRAMES];
static UINT32 g_NextFrameWin = 2000;
static UINT32 g_ScreenW;
static UINT32 g_ScreenH;
static UINT32 g_ActiveWin;
static UINT32 g_ZCounter;
static UINT32 g_DragWin;
static INT32  g_DragOffX;
static INT32  g_DragOffY;
static int    g_MenuOpen;

static INT32 menu_y(void) { return (INT32)g_ScreenH - TASKBAR_HEIGHT - MENU_H; }

static void xreq(XMSG *m) {
    msg_send(X_PID, m);
}

static void send_simple(UINT32 type, UINT32 win) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = type;
    m.Win = win;
    xreq(&m);
}

static void send_focus(UINT32 win) {
    send_simple(XREQ_FOCUS, win);
}

static void focus_client(FRAME *f) {
    f->Z = ++g_ZCounter;
    send_focus(f->ClientWin);
}

static void send_configure(UINT32 win, INT32 x, INT32 y, INT32 w, INT32 h) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_MOVE;
    m.Win = win;
    m.X = x;
    m.Y = y;
    m.W = w;
    m.H = h;
    xreq(&m);
}

/* client = 0 for taskbar/menu override windows, else the client window this
 * frame belongs to (Flags bit1 marks a frame window). */
static void send_create(UINT32 win, INT32 x, INT32 y, INT32 w, INT32 h, const char *title,
                        UINT32 client) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CREATE;
    m.Win = win;
    m.Flags = client ? 3 : 1; /* bit0 override, bit1 frame */
    m.Param3 = (INT32)client;
    m.X = x;
    m.Y = y;
    m.W = w;
    m.H = h;
    str_copy(m.Text, title, X_TEXT_MAX);
    xreq(&m);
}

static void send_fill(UINT32 win, INT32 x, INT32 y, INT32 w, INT32 h, UINT32 color) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_FILL;
    m.Win = win;
    m.X = x;
    m.Y = y;
    m.W = w;
    m.H = h;
    m.Color = color;
    xreq(&m);
}

static void send_text(UINT32 win, INT32 x, INT32 y, UINT32 color, const char *text) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_TEXT;
    m.Win = win;
    m.X = x;
    m.Y = y;
    m.Color = color;
    str_copy(m.Text, text, X_TEXT_MAX);
    xreq(&m);
}

static void send_clear(UINT32 win, UINT32 color) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CLEAR;
    m.Win = win;
    m.Color = color;
    xreq(&m);
}

static void button_rect(int index, INT32 *x, INT32 *w) {
    *x = BUTTON_X + index * BUTTON_W;
    *w = BUTTON_W - 4;
}

/* Title bar control buttons: 0 = minimize, 1 = maximize, 2 = close. */
static INT32 control_x(int which, INT32 frame_w) {
    return frame_w - 22 - (2 - which) * (CTL_SIZE + 2);
}

static void draw_taskbar(void) {
    send_clear(TASKBAR_WIN, 0x00C0C0C0);
    send_fill(TASKBAR_WIN, START_X, 4, START_W, 24, g_MenuOpen ? 0x00808080 : 0x00A0A0A0);
    send_text(TASKBAR_WIN, 14, 8, 0x00000000, "START");
    for (int i = 0; i < MAX_FRAMES; i++) {
        FRAME *f = &g_Frames[i];
        if (!f->Used) continue;
        INT32 bx, bw;
        button_rect(i, &bx, &bw);
        UINT32 color = f->Minimized ? 0x00606060 : 0x00808080;
        if (f->ClientWin == g_ActiveWin) color = 0x004060A0;
        send_fill(TASKBAR_WIN, bx, 4, bw, 24, color);
        char text[13];
        str_copy(text, f->Title, sizeof(text));
        send_text(TASKBAR_WIN, bx + 6, 8, 0x00FFFFFF, text);
    }
}

static void draw_menu(void) {
    send_clear(MENU_WIN, 0x00E0E0E0);
    for (int i = 0; i < MENU_ITEM_COUNT; i++) {
        send_fill(MENU_WIN, 4, 4 + i * MENU_ITEM_H, MENU_W - 8, MENU_ITEM_H - 2, 0x00B0B0B0);
        send_text(MENU_WIN, 14, 9 + i * MENU_ITEM_H, 0x00000000, g_MenuNames[i]);
    }
}

static void open_menu(void) {
    g_MenuOpen = 1;
    draw_menu();
    send_simple(XREQ_MAP, MENU_WIN);
    draw_taskbar();
}

static void close_menu(void) {
    if (!g_MenuOpen) return;
    g_MenuOpen = 0;
    send_simple(XREQ_UNMAP, MENU_WIN);
    draw_taskbar();
}

static void draw_frame(FRAME *f) {
    INT32 fw = (INT32)f->CW + 4;
    INT32 fh = (INT32)f->CH + TITLE_HEIGHT + 2;
    send_simple(XREQ_RESET, f->FrameWin);
    /* Title bar: blue for the active window, dark grey for others. */
    UINT32 title_color = (f->ClientWin == g_ActiveWin) ? 0x00000080 : 0x00404040;
    send_fill(f->FrameWin, 0, 0, fw, TITLE_HEIGHT, title_color);
    /* Left, right and bottom border. */
    send_fill(f->FrameWin, 0, TITLE_HEIGHT, 2, fh - TITLE_HEIGHT, 0x00C0C0C0);
    send_fill(f->FrameWin, fw - 2, TITLE_HEIGHT, 2, fh - TITLE_HEIGHT, 0x00C0C0C0);
    send_fill(f->FrameWin, 0, fh - 2, fw, 2, 0x00C0C0C0);

    /* Title text, cut so it does not run under the buttons. */
    INT32 max_chars = (fw - 70) / 8;
    char title[48];
    if (max_chars < 0) max_chars = 0;
    if ((UINTN)max_chars + 1 > sizeof(title)) max_chars = (INT32)sizeof(title) - 1;
    str_copy(title, f->Title, (UINTN)max_chars + 1);
    send_text(f->FrameWin, 8, 5, 0x00FFFFFF, title);

    /* Minimize ("-"), maximize ("+") and close ("X") buttons. */
    static const char *const labels[3] = { "-", "+", "X" };
    for (int b = 0; b < 3; b++) {
        INT32 bx = control_x(b, fw);
        send_fill(f->FrameWin, bx, CTL_Y, CTL_SIZE, CTL_SIZE, 0x00C0C0C0);
        send_text(f->FrameWin, bx + 5, CTL_Y + 2, 0x00000000, labels[b]);
    }
}

static FRAME *find_frame_by_client(UINT32 client_win) {
    for (int i = 0; i < MAX_FRAMES; i++) {
        if (g_Frames[i].Used && g_Frames[i].ClientWin == client_win) return &g_Frames[i];
    }
    return NULL;
}

static void minimize_frame(FRAME *f) {
    send_simple(XREQ_UNMAP, f->ClientWin);
    send_simple(XREQ_UNMAP, f->FrameWin);
    f->Minimized = 1;
    if (g_DragWin == f->ClientWin) g_DragWin = 0;
    draw_taskbar();
}

static void restore_frame(FRAME *f) {
    send_simple(XREQ_MAP, f->ClientWin);
    send_simple(XREQ_MAP, f->FrameWin);
    f->Minimized = 0;
    draw_taskbar();
    focus_client(f);
}

static void close_frame(FRAME *f) {
    send_simple(XREQ_DESTROY, f->ClientWin);
    send_simple(XREQ_DESTROY, f->FrameWin);
    if (g_DragWin == f->ClientWin) g_DragWin = 0;
    /* Remove the entry and pack the list so taskbar buttons have no gaps. */
    int index = (int)(f - g_Frames);
    for (int i = index; i < MAX_FRAMES - 1; i++) g_Frames[i] = g_Frames[i + 1];
    memset(&g_Frames[MAX_FRAMES - 1], 0, sizeof(g_Frames[MAX_FRAMES - 1]));
    draw_taskbar();
}

static void toggle_maximize(FRAME *f) {
    if (!f->Maximized) {
        f->RX = f->CX;
        f->RY = f->CY;
        f->RW = f->CW;
        f->RH = f->CH;
        f->Maximized = 1;
        INT32 w = (INT32)g_ScreenW - 4;
        INT32 h = (INT32)g_ScreenH - TASKBAR_HEIGHT - TITLE_HEIGHT - 4;
        send_configure(f->ClientWin, 2, TITLE_HEIGHT + 2, w, h);
    } else {
        f->Maximized = 0;
        send_configure(f->ClientWin, f->RX, f->RY, (INT32)f->RW, (INT32)f->RH);
    }
    if (g_DragWin == f->ClientWin) g_DragWin = 0;
}

static void handle_mouse(XMSG *m) {
    if (m->Param2 == 1 && m->Param3 == 1) {
        /* Button press: taskbar strip first. */
        INT32 bar_y = (INT32)g_ScreenH - TASKBAR_HEIGHT;
        if (m->Y >= bar_y) {
            if (m->X >= START_X && m->X < START_X + START_W &&
                m->Y >= bar_y + 4 && m->Y < bar_y + 28) {
                if (g_MenuOpen) close_menu();
                else open_menu();
                return;
            }
            for (int i = 0; i < MAX_FRAMES; i++) {
                FRAME *f = &g_Frames[i];
                if (!f->Used) continue;
                INT32 bx, bw;
                button_rect(i, &bx, &bw);
                if (m->X >= bx && m->X < bx + bw && m->Y >= bar_y + 2 && m->Y < bar_y + 30) {
                    close_menu();
                    if (f->Minimized) restore_frame(f);
                    else focus_client(f);
                    return;
                }
            }
            close_menu();
            return;
        }
        /* Start menu is open: use it or dismiss it. */
        if (g_MenuOpen) {
            INT32 my = menu_y();
            if (m->X >= MENU_X && m->X < MENU_X + MENU_W && m->Y >= my && m->Y < my + MENU_H) {
                for (int i = 0; i < MENU_ITEM_COUNT; i++) {
                    if (m->Y >= my + 4 + i * MENU_ITEM_H &&
                        m->Y < my + 4 + i * MENU_ITEM_H + MENU_ITEM_H - 2) {
                        (void)sys_spawn(g_MenuPaths[i]);
                    }
                }
            }
            close_menu();
            return;
        }
        /* Frame or title bar: focus the window. */
        FRAME *hit = NULL;
        for (int i = 0; i < MAX_FRAMES; i++) {
            FRAME *f = &g_Frames[i];
            if (!f->Used || f->Minimized) continue;
            if (m->X >= f->CX - 2 && m->X < f->CX + (INT32)f->CW + 2 &&
                m->Y >= f->CY - TITLE_HEIGHT && m->Y < f->CY + (INT32)f->CH + 2) {
                if (!hit || f->Z > hit->Z) hit = f;
            }
        }
        if (!hit) return;
        if (m->Y < hit->CY) {
            /* Title bar: control buttons, otherwise focus and start a drag. */
            INT32 fw = (INT32)hit->CW + 4;
            INT32 fx = hit->CX - 2;
            INT32 fy = hit->CY - TITLE_HEIGHT;
            for (int b = 0; b < 3; b++) {
                INT32 bx = fx + control_x(b, fw);
                if (m->X >= bx && m->X < bx + CTL_SIZE &&
                    m->Y >= fy + CTL_Y && m->Y < fy + CTL_Y + CTL_SIZE) {
                    if (b == 0) {
                        minimize_frame(hit);
                    } else if (b == 1) {
                        focus_client(hit);
                        toggle_maximize(hit);
                    } else {
                        close_frame(hit);
                    }
                    return;
                }
            }
        }
        focus_client(hit);
        if (m->Y < hit->CY && !hit->Maximized) {
            g_DragWin = hit->ClientWin;
            g_DragOffX = m->X - hit->CX;
            g_DragOffY = m->Y - hit->CY;
        }
        return;
    }
    if (m->Param2 == 1) {
        g_DragWin = 0;
        return;
    }
    if (g_DragWin == 0) return;
    FRAME *f = find_frame_by_client(g_DragWin);
    if (!f) { g_DragWin = 0; return; }
    INT32 nx = m->X - g_DragOffX;
    INT32 ny = m->Y - g_DragOffY;
    INT32 max_x = (INT32)g_ScreenW - (INT32)f->CW - 4;
    INT32 max_y = (INT32)g_ScreenH - TASKBAR_HEIGHT - (INT32)f->CH - 4;
    if (nx < 2) nx = 2;
    if (ny < 2 + TITLE_HEIGHT) ny = 2 + TITLE_HEIGHT;
    if (nx > max_x) nx = max_x;
    if (ny > max_y) ny = max_y;
    if (nx != f->CX || ny != f->CY) {
        send_configure(f->ClientWin, nx, ny, (INT32)f->CW, (INT32)f->CH);
    }
}

static void handle_message(XMSG *m) {
    if (m->Type == XEV_WINDOW) {
        if (find_frame_by_client(m->Win)) return;
        FRAME *f = NULL;
        for (int i = 0; i < MAX_FRAMES; i++) {
            if (!g_Frames[i].Used) { f = &g_Frames[i]; break; }
        }
        if (!f) {
            /* No frame slot left: close the new window so its program exits. */
            send_simple(XREQ_DESTROY, m->Win);
            return;
        }
        memset(f, 0, sizeof(*f));
        f->Used = 1;
        f->ClientWin = m->Win;
        f->FrameWin = g_NextFrameWin++;
        f->Z = ++g_ZCounter;
        f->CX = m->X;
        f->CY = m->Y;
        f->CW = (UINT32)m->W;
        f->CH = (UINT32)m->H;
        str_copy(f->Title, m->Text, sizeof(f->Title));
        send_create(f->FrameWin, f->CX - 2, f->CY - TITLE_HEIGHT,
                    (INT32)f->CW + 4, (INT32)f->CH + TITLE_HEIGHT + 2, "FRAME", f->ClientWin);
        send_simple(XREQ_MAP, f->FrameWin);
        draw_frame(f);
        draw_taskbar();
        focus_client(f); /* new windows open in front and take focus */
        return;
    }
    if (m->Type == XEV_FOCUS) {
        UINT32 old = g_ActiveWin;
        g_ActiveWin = m->Win;
        if (old == g_ActiveWin) return;
        for (int i = 0; i < MAX_FRAMES; i++) {
            FRAME *f = &g_Frames[i];
            if (f->Used && (f->ClientWin == old || f->ClientWin == g_ActiveWin)) draw_frame(f);
        }
        draw_taskbar();
        return;
    }
    if (m->Type == XEV_CONFIGURE) {
        FRAME *f = find_frame_by_client(m->Win);
        if (!f) return;
        int resize = (f->CW != (UINT32)m->W || f->CH != (UINT32)m->H);
        f->CX = m->X;
        f->CY = m->Y;
        f->CW = (UINT32)m->W;
        f->CH = (UINT32)m->H;
        send_configure(f->FrameWin, f->CX - 2, f->CY - TITLE_HEIGHT,
                       (INT32)f->CW + 4, (INT32)f->CH + TITLE_HEIGHT + 2);
        if (resize) draw_frame(f);
        return;
    }
    if (m->Type == XEV_MOUSE) {
        handle_mouse(m);
        return;
    }
}

static void create_taskbar(void) {
    send_create(TASKBAR_WIN, 0, (INT32)g_ScreenH - TASKBAR_HEIGHT, (INT32)g_ScreenW,
                TASKBAR_HEIGHT, "TASKBAR", 0);
    send_create(MENU_WIN, MENU_X, menu_y(), MENU_W, MENU_H, "MENU", 0);
    draw_menu();
    send_simple(XREQ_MAP, TASKBAR_WIN);
    draw_taskbar();
}

void user_main(const BOOT_INFO *info) {
    g_ScreenW = info->Width;
    g_ScreenH = info->Height;

    create_taskbar();

    for (;;) {
        XMSG msg;
        while (msg_recv(&msg) > 0) handle_message(&msg);
        sys_yield();
    }
}
