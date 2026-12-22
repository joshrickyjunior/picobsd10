/* /bin/sh - minimal PatchworkOS shell.
 *
 * Input comes from its xterm window (XSH_INPUT, Sender = xterm pid). The
 * shell answers in text messages and can start programs from /bin:
 * "gears" and "xterm" call the kernel spawn syscall.
 */

#include "lib.h"

static char g_Input[X_TEXT_MAX];
static UINT32 g_InputLen;
static UINT32 g_Peer;

/* Returns 1 if the message was sent, 0 if the peer is gone. */
static int send_msg(XMSG *m) {
    if (g_Peer == 0) return 0;
    return msg_post(g_Peer, m) == 0;
}

static int send_out(const char *text) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XSH_OUTPUT;
    str_copy(m.Text, text, X_TEXT_MAX);
    return send_msg(&m);
}

static int send_clear(void) {
    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XSH_CLEAR;
    return send_msg(&m);
}

static int send_prompt(void) { return send_out("$ "); }

static int starts_with_ci(const char *text, const char *prefix) {
    while (*prefix) {
        if (char_upper(*text) != char_upper(*prefix)) return 0;
        text++;
        prefix++;
    }
    return 1;
}

static int run_program(const char *path, const char *name) {
    INT64 pid = sys_spawn(path);
    if (pid > 0) {
        send_out("STARTED ");
        send_out(name);
        return send_out("\n");
    }
    send_out("CANNOT START ");
    send_out(name);
    return send_out("\n");
}

static int run_command(const char *input) {
    while (*input == ' ') input++;
    if (*input == 0) return send_prompt();
    if (str_equal_ci(input, "help")) {
        return send_out("COMMANDS: HELP CLEAR LS ABOUT ECHO GEARS XTERM\n");
    }
    if (str_equal_ci(input, "clear")) {
        if (!send_clear()) return 0;
    } else if (str_equal_ci(input, "about")) {
        if (!send_out("PATCHWORKOS: /BIN/X /BIN/WM /BIN/XTERM /BIN/SH /BIN/GEARS\n")) return 0;
    } else if (str_equal_ci(input, "ls")) {
        if (!send_out("BIN: X WM XTERM SH GEARS\n")) return 0;
    } else if (str_equal_ci(input, "gears") || str_equal_ci(input, "bin/gears")) {
        if (!run_program("bin/gears", "GEARS")) return 0;
    } else if (str_equal_ci(input, "xterm") || str_equal_ci(input, "bin/xterm")) {
        if (!run_program("bin/xterm", "XTERM")) return 0;
    } else if (starts_with_ci(input, "echo ")) {
        if (!send_out(input + 5)) return 0;
        if (!send_out("\n")) return 0;
    } else {
        if (!send_out("UNKNOWN COMMAND - TYPE HELP\n")) return 0;
    }
    return send_prompt();
}

/* Returns 0 when the peer (xterm) is gone. */
static int handle_char(char ch) {
    if (ch == '\b') {
        if (g_InputLen > 0) {
            g_InputLen--;
            g_Input[g_InputLen] = 0;
            return send_out("\b \b");
        }
        return 1;
    }
    if (ch == '\r' || ch == '\n') {
        if (!send_out("\n")) return 0;
        g_Input[g_InputLen] = 0;
        int ok = run_command(g_Input);
        g_InputLen = 0;
        g_Input[0] = 0;
        return ok;
    }
    if (ch >= 32 && ch < 127 && g_InputLen < X_TEXT_MAX - 2) {
        g_Input[g_InputLen++] = ch;
        g_Input[g_InputLen] = 0;
        char echo[2];
        echo[0] = ch;
        echo[1] = 0;
        return send_out(echo);
    }
    return 1;
}

void user_main(const BOOT_INFO *info) {
    (void)info;
    g_InputLen = 0;
    g_Input[0] = 0;
    g_Peer = 0;

    for (;;) {
        XMSG msg;
        while (msg_recv(&msg) > 0) {
            if (msg.Type == XSH_INIT) {
                g_Peer = msg.Sender;
                if (!send_out("PATCHWORKOS /BIN/SH - TYPE HELP\n")) sys_exit(0);
                if (!send_prompt()) sys_exit(0);
            } else if (msg.Type == XSH_EXIT) {
                sys_exit(0);
            } else if (msg.Type == XSH_INPUT) {
                if (!handle_char((char)msg.Param1)) sys_exit(0);
            }
        }
        sys_yield();
    }
}
