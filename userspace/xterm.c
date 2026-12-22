/* /bin/xterm - PatchworkOS X11 terminal emulator.
 *
 * Creates a window on /bin/X, starts its own /bin/sh, renders the shell's
 * character stream and forwards keyboard events to the shell.
 */

#include "lib.h"

static UINT32 g_Win;
static UINT32 g_ShellPid;

#define TERM_ROWS 18
#define TERM_COLS 76
#define WIN_W (TERM_COLS * 8 + 16)
#define WIN_H (TERM_ROWS * 16 + 12)

static char   g_Lines[TERM_ROWS][TERM_COLS + 1];
static UINT32 g_Row;
static UINT32 g_Col;

static void xreq(XMSG *m) {
    m->Win = g_Win;
    msg_send(X_PID, m);
}

static void send_clear_screen_cmd(void) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CLEAR;
    m.Color = 0x000F1015;
    xreq(&m);
}

static void send_text_cmd(INT32 x, INT32 y, const char *text) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_TEXT;
    m.X = x;
    m.Y = y;
    m.Color = 0x00E0E0E0;
    str_copy(m.Text, text, X_TEXT_MAX);
    xreq(&m);
}

static void clear_line(UINT32 row) {
    for (UINT32 i = 0; i <= TERM_COLS; i++) g_Lines[row][i] = 0;
}

static void term_newline(void) {
    g_Col = 0;
    if (g_Row < TERM_ROWS - 1) {
        g_Row++;
        clear_line(g_Row);
        return;
    }
    for (UINT32 r = 1; r < TERM_ROWS; r++) {
        for (UINT32 c = 0; c <= TERM_COLS; c++) g_Lines[r - 1][c] = g_Lines[r][c];
    }
    clear_line(TERM_ROWS - 1);
}

static void term_feed(char ch) {
    if (ch == '\n') {
        term_newline();
        return;
    }
    if (ch == '\r') {
        g_Col = 0;
        return;
    }
    if (ch == '\b') {
        if (g_Col > 0) g_Col--;
        return;
    }
    if (ch < 32 || ch > 126) return;
    if (g_Col >= TERM_COLS) term_newline();
    g_Lines[g_Row][g_Col] = ch;
    g_Col++;
    g_Lines[g_Row][g_Col] = 0;
}

static void redraw(void) {
    send_clear_screen_cmd();
    for (UINT32 r = 0; r < TERM_ROWS; r++) {
        if (g_Lines[r][0] == 0) continue;
        send_text_cmd(8, 6 + (INT32)r * 16, g_Lines[r]);
    }
}

static void term_clear_all(void) {
    for (UINT32 r = 0; r < TERM_ROWS; r++) clear_line(r);
    g_Row = 0;
    g_Col = 0;
}

static void start_shell(void) {
    INT64 pid = sys_spawn("bin/sh");
    if (pid <= 0) {
        const char *msg = "CANNOT START /BIN/SH";
        for (UINT32 i = 0; msg[i]; i++) term_feed(msg[i]);
        redraw();
        return;
    }
    g_ShellPid = (UINT32)pid;
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XSH_INIT;
    msg_send(g_ShellPid, &m);
}

static void handle_message(XMSG *m) {
    if (m->Type == XSH_OUTPUT) {
        if (m->Sender != g_ShellPid) return;
        for (UINT32 i = 0; m->Text[i]; i++) term_feed(m->Text[i]);
        redraw();
        return;
    }
    if (m->Type == XSH_CLEAR) {
        if (m->Sender != g_ShellPid) return;
        term_clear_all();
        redraw();
        return;
    }
    if (m->Type == XEV_KEY) {
        if (g_ShellPid == 0) return;
        XMSG out;
        memset(&out, 0, sizeof(out));
        out.Type = XSH_INPUT;
        out.Param1 = m->Param1;
        msg_send(g_ShellPid, &out);
        return;
    }
    if (m->Type == XEV_CLOSE) {
        if (g_ShellPid != 0) {
            XMSG out;
            memset(&out, 0, sizeof(out));
            out.Type = XSH_EXIT;
            msg_send(g_ShellPid, &out);
        }
        sys_exit(0);
    }
}

void user_main(const BOOT_INFO *info) {
    (void)info;
    g_Win = sys_getpid();
    g_ShellPid = 0;
    term_clear_all();

    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XREQ_CREATE;
    m.Win = g_Win;
    m.X = 24 + (INT32)(g_Win % 6) * 30;
    m.Y = 34 + (INT32)(g_Win % 4) * 26;
    m.W = WIN_W;
    m.H = WIN_H;
    str_copy(m.Text, "XTERM", X_TEXT_MAX);
    xreq(&m);

    memset(&m, 0, sizeof(m));
    m.Type = XREQ_MAP;
    xreq(&m);

    redraw();
    start_shell();

    for (;;) {
        XMSG msg;
        while (msg_recv(&msg) > 0) handle_message(&msg);
        sys_yield();
    }
}
