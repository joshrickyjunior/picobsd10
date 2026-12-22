/* /bin/xterm - PatchworkOS X11 terminal emulator (libX11 + libc).
 *
 * Creates a window on /bin/X, starts its own /bin/sh, renders the shell's
 * character stream and forwards keyboard events to the foreground program
 * (shell or a foreground child such as /bin/top or /bin/ps).
 */

#include "lib.h"
#include "libX11.h"

static Display *g_Dpy;
static GC       g_Gc;
static Window   g_Win;
static UINT32   g_Pid;
static UINT32   g_ShellPid;
static UINT32   g_FgPid;

#define TERM_ROWS 18
#define TERM_COLS 76
#define WIN_W (TERM_COLS * 8 + 16)
#define WIN_H (TERM_ROWS * 16 + 12)

static char   g_Lines[TERM_ROWS][TERM_COLS + 1];
static UINT32 g_Row;
static UINT32 g_Col;

static void send_clear_screen_cmd(void) {
    XClearWindow(g_Dpy, g_Win);
}

static void send_text_cmd(INT32 x, INT32 y, const char *text) {
    XSetForeground(g_Dpy, g_Gc, 0x00E0E0E0);
    XDrawString(g_Dpy, g_Win, g_Gc, x, y, text, -1);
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
    char tty_env[40];
    snprintf(tty_env, sizeof(tty_env), "PATCHWORK_TTY=%u", (unsigned int)g_Pid);
    char *const envp[] = {
        "PATH=/bin", "TERM=xterm", "HOME=/", "USER=root", tty_env, NULL
    };
    int pid = fork();
    if (pid == 0) {
        char *const argv[] = { "/bin/sh", NULL };
        (void)execve("/bin/sh", argv, envp);
        exit(127);
    }
    if (pid < 0) {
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
        UINT32 owner = g_FgPid ? g_FgPid : g_ShellPid;
        if (m->Sender != owner) return;
        for (UINT32 i = 0; m->Text[i]; i++) term_feed(m->Text[i]);
        redraw();
        return;
    }
    if (m->Type == XSH_CLEAR) {
        UINT32 owner = g_FgPid ? g_FgPid : g_ShellPid;
        if (m->Sender != owner) return;
        term_clear_all();
        redraw();
        return;
    }
    if (m->Type == XSH_FG) {
        if (m->Sender != g_ShellPid) return;
        g_FgPid = (UINT32)(m->Param1 > 0 ? m->Param1 : 0);
        return;
    }
    if (m->Type == XEV_KEY) {
        if (m->Param3 == 0) return; /* ignore key release */
        UINT32 target = g_FgPid ? g_FgPid : g_ShellPid;
        if (target == 0) return;
        XMSG out;
        memset(&out, 0, sizeof(out));
        out.Type = XSH_INPUT;
        out.Param1 = m->Param1;
        msg_send(target, &out);
        return;
    }
    if (m->Type == XEV_CLOSE) {
        if (g_FgPid != 0) {
            (void)kill((int)g_FgPid, 15);
        }
        if (g_ShellPid != 0) {
            XMSG out;
            memset(&out, 0, sizeof(out));
            out.Type = XSH_EXIT;
            msg_send(g_ShellPid, &out);
        }
        exit(0);
    }
}

void user_main(const BOOT_INFO *info) {
    (void)info;
    g_Dpy = XOpenDisplay(NULL);
    if (!g_Dpy) exit(1);
    g_Gc = XCreateGC(g_Dpy, 0, 0, NULL);
    if (!g_Gc) exit(1);
    g_Pid = (UINT32)getpid();
    g_ShellPid = 0;
    g_FgPid = 0;
    term_clear_all();

    g_Win = XCreateSimpleWindow(g_Dpy, 0,
                                24 + (INT32)(g_Pid % 6) * 30,
                                34 + (INT32)(g_Pid % 4) * 26,
                                WIN_W, WIN_H, 0, 0, 0x000F1015);
    XStoreName(g_Dpy, g_Win, "XTERM");
    XMapWindow(g_Dpy, g_Win);

    redraw();
    start_shell();

    for (;;) {
        XEvent ev;
        while (XNextEvent(g_Dpy, &ev)) handle_message(&ev.raw);
        INT32 status = 0;
        while (wait4(-1, &status, FBSD_WNOHANG, NULL) > 0) {}
        sched_yield();
    }
}
