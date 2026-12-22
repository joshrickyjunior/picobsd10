/* /bin/sh - PatchworkOS Unix-like shell (FreeBSD 15 syscall ABI).
 *
 * Terminal I/O goes through xterm messages (extension calls). File and
 * process work uses FreeBSD syscalls. Programs are found in /bin or by
 * path, start with fork + execve, and are tracked as background jobs with
 * jobs / wait / kill. Built-ins cover the common file and system commands.
 */

#include "lib.h"

#define MAX_INPUT 160
#define MAX_ARGS 10
#define MAX_JOBS 16

static char   g_Input[MAX_INPUT];
static UINT32 g_InputLen;
static UINT32 g_Peer;

typedef struct {
    int    Used;
    UINT32 Pid;
    char   Name[24];
    int    Done;
    INT32  Status;
} JOB;

static JOB g_Jobs[MAX_JOBS];

/* ----------------------------------------------------------------------------
 * Terminal output
 * ------------------------------------------------------------------------- */

/* Returns 1 if the text was sent, 0 if the peer is gone. */
static int send_out(const char *text) {
    if (!text[0]) return 1;
    if (g_Peer == 0) return 0;
    tty_set_peer((int)g_Peer);
    return tty_write(text, strlen(text)) >= 0;
}

static int send_clear(void) {
    if (g_Peer == 0) return 0;
    tty_set_peer((int)g_Peer);
    return tty_clear() >= 0;
}

static int send_prompt(void) {
    char cwd[256];
    if (sys_getcwd(cwd, sizeof(cwd)) < 0) str_copy(cwd, "/", sizeof(cwd));
    char line[80];
    UINTN pos = append_str(line, 0, sizeof(line), "root@patchwork:");
    UINTN len = str_len(cwd);
    if (len > 42) {
        pos = append_str(line, pos, sizeof(line), "...");
        cwd[42] = 0;
        pos = append_str(line, pos, sizeof(line), cwd + len - 39);
    } else {
        pos = append_str(line, pos, sizeof(line), cwd);
    }
    pos = append_str(line, pos, sizeof(line), "$ ");
    return send_out(line);
}

static const char *err_text(INT64 err) {
    if (err >= 0) return "";
    INT64 e = -err;
    if (e == ENOENT) return "NO SUCH FILE OR DIRECTORY";
    if (e == EACCES) return "PERMISSION DENIED";
    if (e == EEXIST) return "FILE EXISTS";
    if (e == ENOTDIR) return "NOT A DIRECTORY";
    if (e == EISDIR) return "IS A DIRECTORY";
    if (e == ENOTEMPTY) return "DIRECTORY NOT EMPTY";
    if (e == EROFS) return "READ-ONLY FILE";
    if (e == ENOSPC) return "NO SPACE LEFT";
    if (e == EBADF) return "BAD FILE DESCRIPTOR";
    if (e == EMFILE) return "TOO MANY OPEN FILES";
    if (e == ECHILD) return "NO CHILD PROCESS";
    if (e == ESRCH) return "NO SUCH PROCESS";
    if (e == EAGAIN) return "TRY AGAIN";
    if (e == ENAMETOOLONG) return "NAME TOO LONG";
    if (e == EINVAL) return "INVALID ARGUMENT";
    if (e == EPIPE) return "BROKEN PIPE";
    return "ERROR";
}

static int send_error(const char *what, INT64 err) {
    char line[96];
    UINTN pos = 0;
    pos = append_str(line, pos, sizeof(line), what);
    pos = append_str(line, pos, sizeof(line), ": ");
    pos = append_str(line, pos, sizeof(line), err_text(err));
    pos = append_str(line, pos, sizeof(line), "\n");
    return send_out(line);
}

/* ----------------------------------------------------------------------------
 * Parsing
 * ------------------------------------------------------------------------- */

static int find_char_idx(const char *s, char c) {
    for (int i = 0; s[i]; i++) {
        if (s[i] == c) return i;
    }
    return -1;
}

static UINT64 parse_u64(const char *s) {
    UINT64 v = 0;
    int any = 0;
    while (*s == ' ' || *s == '\t') s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (UINT64)(*s - '0');
        s++;
        any = 1;
    }
    return any ? v : 0;
}

/* Split a command line with quotes and simple operators. '>' and '&' are
 * separate tokens even without spaces. Returns argc, or -1 on overflow. */
static int tokenize(const char *input, char *storage, UINTN storage_size,
                    char *argv[], int max_args, int *background) {
    const char *p = input;
    UINTN pos = 0;
    int argc = 0;
    int bg = 0;

    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '&') {
            bg = 1;
            p++;
            continue;
        }
        if (argc >= max_args) return -1;
        if (pos + 3 >= storage_size) return -1;
        argv[argc++] = storage + pos;
        if (*p == '>') {
            storage[pos++] = '>';
            p++;
            if (*p == '>') {
                storage[pos++] = '>';
                p++;
            }
            storage[pos++] = 0;
            continue;
        }
        int has = 0;
        char quote = 0;
        while (*p) {
            char c = *p;
            if (quote) {
                if (c == quote) { quote = 0; p++; continue; }
                if (c == '\\' && quote == '"' && p[1]) { p++; c = *p; }
                if (pos + 2 >= storage_size) return -1;
                storage[pos++] = c;
                p++;
                has = 1;
                continue;
            }
            if (c == ' ' || c == '\t' || c == '>' || c == '&') break;
            if (c == '\'' || c == '"') { quote = c; p++; continue; }
            if (c == '\\' && p[1]) { p++; c = *p; }
            if (pos + 2 >= storage_size) return -1;
            storage[pos++] = c;
            p++;
            has = 1;
        }
        (void)has;
        storage[pos++] = 0;
        if (pos >= storage_size) return -1;
    }
    *background = bg;
    return argc;
}

static int parse_pid_arg(const char *s, UINT32 *out) {
    if (!s || !s[0]) return 0;
    UINT64 v = parse_u64(s);
    if (v == 0 || v > MAX_PROCESSES) return 0;
    *out = (UINT32)v;
    return 1;
}

/* ----------------------------------------------------------------------------
 * Jobs and program launching
 * ------------------------------------------------------------------------- */

static JOB *job_find(UINT32 pid) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].Used && g_Jobs[i].Pid == pid) return &g_Jobs[i];
    }
    return NULL;
}

static JOB *job_add(UINT32 pid, const char *name) {
    JOB *slot = NULL;
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!g_Jobs[i].Used) { slot = &g_Jobs[i]; break; }
    }
    if (!slot) {
        for (int i = 0; i < MAX_JOBS; i++) {
            if (g_Jobs[i].Done) { slot = &g_Jobs[i]; break; }
        }
    }
    if (!slot) return NULL;
    memset(slot, 0, sizeof(*slot));
    slot->Used = 1;
    slot->Pid = pid;
    str_copy(slot->Name, name, sizeof(slot->Name));
    return slot;
}

static void job_remove(JOB *j) {
    if (j) memset(j, 0, sizeof(*j));
}

static int have_jobs(void) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].Used) return 1;
    }
    return 0;
}

static void reap_jobs(void) {
    if (!have_jobs()) return;
    for (;;) {
        INT32 status = 0;
        INT64 pid = sys_wait4(-1, &status, FBSD_WNOHANG, NULL);
        if (pid <= 0) break;
        JOB *j = job_find((UINT32)pid);
        if (j) {
            j->Done = 1;
            j->Status = status;
        }
    }
}

/* Find a program file in /bin by case-insensitive name. */
static int find_in_bin_ci(const char *name, char *out, UINTN max) {
    INT64 fd = sys_open("/bin", FBSD_O_RDONLY | FBSD_O_DIRECTORY, 0);
    if (fd < 0) return (int)fd;
    int result = -ENOENT;
    for (;;) {
        UINT8 buf[512];
        INT64 base = 0;
        INT64 n = sys_getdirentries((int)fd, buf, sizeof(buf), &base);
        if (n < 0) { result = (int)n; break; }
        if (n == 0) break;
        INT64 off = 0;
        while (off + 24 <= n) {
            FBSD_DIRENT *d = (FBSD_DIRENT *)(buf + off);
            if (d->d_reclen < 24 || off + d->d_reclen > n) break;
            if (str_equal_ci(d->d_name, name)) {
                UINTN pos = append_str(out, 0, max, "/bin/");
                append_str(out, pos, max, d->d_name);
                result = 0;
                sys_close((int)fd);
                return result;
            }
            off += d->d_reclen;
        }
    }
    sys_close((int)fd);
    return result;
}

/* Returns 0 on success, or a negative errno (usually -ENOENT/-EACCES). */
static int resolve_program(const char *name, char *out, UINTN max) {
    if (!name || !name[0]) return -ENOENT;
    if (find_char_idx(name, '/') >= 0) {
        FBSD_STAT st;
        INT64 r = sys_stat(name, &st);
        if (r < 0) {
            char lower[160];
            str_copy(lower, name, sizeof(lower));
            for (UINTN i = 0; lower[i]; i++) lower[i] = char_lower(lower[i]);
            if (!str_equal(lower, name)) r = sys_stat(lower, &st);
            if (r >= 0) {
                str_copy(out, lower, max);
            } else {
                return (int)r;
            }
        } else {
            str_copy(out, name, max);
        }
        if ((st.st_mode & FBSD_S_IFMT) != FBSD_S_IFREG) return -EACCES;
        if ((st.st_mode & 0111) == 0) return -EACCES;
        return 0;
    }
    char path[160];
    UINTN pos = append_str(path, 0, sizeof(path), "/bin/");
    append_str(path, pos, sizeof(path), name);
    FBSD_STAT st;
    INT64 r = sys_stat(path, &st);
    if (r >= 0) {
        if ((st.st_mode & FBSD_S_IFMT) != FBSD_S_IFREG) return -EACCES;
        if ((st.st_mode & 0111) == 0) return -EACCES;
        str_copy(out, path, max);
        return 0;
    }
    r = find_in_bin_ci(name, out, max);
    if (r < 0) return r;
    if (sys_stat(out, &st) < 0) return -ENOENT;
    if ((st.st_mode & FBSD_S_IFMT) != FBSD_S_IFREG) return -EACCES;
    if ((st.st_mode & 0111) == 0) return -EACCES;
    return 0;
}

static const char *block_reason_for(const char *path) {
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/') base = p + 1;
    }
    if (str_equal_ci(base, "X")) return "X SERVER IS ALREADY RUNNING\n";
    if (str_equal_ci(base, "wm")) return "WINDOW MANAGER IS ALREADY RUNNING\n";
    if (str_equal_ci(base, "sh")) return "USE XTERM TO START A NEW SHELL\n";
    return NULL;
}

static void print_started(const char *name, UINT32 pid) {
    char line[96];
    UINTN pos = 0;
    pos = append_str(line, pos, sizeof(line), "STARTED ");
    pos = append_str(line, pos, sizeof(line), name);
    pos = append_str(line, pos, sizeof(line), " PID ");
    pos = append_u64(line, pos, sizeof(line), (UINT64)pid);
    append_str(line, pos, sizeof(line), "\n");
    send_out(line);
}

/* Launch a program in the background and track it as a job. */
static int launch_program(char *argv[], int argc, const char *name) {
    if (argc <= 0) return send_out("USAGE: START PROGRAM [ARGS]\n");
    char path[160];
    int r = resolve_program(argv[0], path, sizeof(path));
    if (r < 0) {
        if (r == -ENOENT) {
            return send_out("UNKNOWN COMMAND - TYPE HELP OR APPS\n");
        }
        return send_error("START", r);
    }
    const char *blocked = block_reason_for(path);
    if (blocked) return send_out(blocked);

    const char *label = name;
    if (!label || !label[0]) {
        label = path;
        for (const char *p = path; *p; p++) {
            if (*p == '/') label = p + 1;
        }
    }

    char tty_env[40];
    snprintf(tty_env, sizeof(tty_env), "PATCHWORK_TTY=%u", (unsigned int)g_Peer);
    int pid = fork();
    if (pid == 0) {
        argv[0] = path;
        char *const envp[] = { "PATH=/bin", "HOME=/", "USER=root", "TERM=xterm", tty_env, NULL };
        (void)execve(path, argv, envp);
        exit(127);
    }
    if (pid < 0) return send_error("START", pid);
    job_add((UINT32)pid, label);
    print_started(label, (UINT32)pid);
    return 1;
}

static int is_foreground_program(const char *name) {
    const char *base = name;
    for (const char *p = name; *p; p++) {
        if (*p == '/') base = p + 1;
    }
    return str_equal_ci(base, "ps") || str_equal_ci(base, "top");
}

/* Run a terminal program in the foreground: xterm sends keys to it and
 * accepts its output until it exits. */
static int launch_foreground(char *argv[], int argc) {
    if (argc <= 0) return send_out("USAGE: PROGRAM [ARGS]\n");
    char path[160];
    int r = resolve_program(argv[0], path, sizeof(path));
    if (r < 0) {
        if (r == -ENOENT) return send_out("UNKNOWN COMMAND - TYPE HELP OR APPS\n");
        return send_error("RUN", r);
    }
    const char *blocked = block_reason_for(path);
    if (blocked) return send_out(blocked);

    char tty_env[40];
    snprintf(tty_env, sizeof(tty_env), "PATCHWORK_TTY=%u", (unsigned int)g_Peer);
    int pid = fork();
    if (pid == 0) {
        argv[0] = path;
        char *const envp[] = { "PATH=/bin", "HOME=/", "USER=root", "TERM=xterm", tty_env, NULL };
        (void)execve(path, argv, envp);
        exit(127);
    }
    if (pid < 0) return send_error("RUN", pid);

    XMSG m;
    memset(&m, 0, sizeof(m));
    m.Type = XSH_FG;
    m.Param1 = (INT32)pid;
    if (msg_post(g_Peer, &m) != 0) return 0;

    INT32 status = 0;
    INT64 w = wait4(pid, &status, 0, NULL);

    memset(&m, 0, sizeof(m));
    m.Type = XSH_FG;
    m.Param1 = 0;
    msg_send(g_Peer, &m);
    if (w < 0) return send_error("WAIT", w);
    return 1;
}

/* ----------------------------------------------------------------------------
 * Built-in implementation
 * ------------------------------------------------------------------------- */

static void pwd_short(char *out, UINTN max) {
    if (sys_getcwd(out, max) < 0) str_copy(out, "/", max);
}

static int cmd_ls(int argc, char *argv[]) {
    char path[160];
    if (argc < 1) str_copy(path, ".", sizeof(path));
    else str_copy(path, argv[0], sizeof(path));
    INT64 fd = sys_open(path, FBSD_O_RDONLY | FBSD_O_DIRECTORY, 0);
    if (fd < 0) return send_error("LS", fd);
    char line[72];
    UINTN pos = 0;
    line[0] = 0;
    for (;;) {
        UINT8 buf[1024];
        INT64 base = 0;
        INT64 n = sys_getdirentries((int)fd, buf, sizeof(buf), &base);
        if (n < 0) {
            sys_close((int)fd);
            return send_error("LS", n);
        }
        if (n == 0) break;
        INT64 off = 0;
        while (off + 24 <= n) {
            FBSD_DIRENT *d = (FBSD_DIRENT *)(buf + off);
            if (d->d_reclen < 24 || off + d->d_reclen > n) break;
            if (!(d->d_name[0] == '.' && (d->d_name[1] == 0 ||
                  (d->d_name[1] == '.' && d->d_name[2] == 0)))) {
                const char *name = d->d_name;
                for (int i = 0; name[i]; i++) {
                    char c = name[i];
                    if (c >= 'a' && c <= 'z') c = char_upper(c);
                    if (pos + 4 >= sizeof(line)) {
                        pos = append_str(line, pos, sizeof(line), "\n");
                        if (!send_out(line)) { sys_close((int)fd); return 0; }
                        pos = 0;
                        line[0] = 0;
                    }
                    line[pos++] = c;
                    line[pos] = 0;
                }
                pos = append_str(line, pos, sizeof(line), "  ");
            }
            off += d->d_reclen;
        }
    }
    sys_close((int)fd);
    if (pos > 0) {
        append_str(line, pos, sizeof(line), "\n");
        return send_out(line);
    }
    return send_out("\n");
}

static int cmd_cat(int argc, char *argv[]) {
    if (argc < 1) return send_out("USAGE: CAT FILE...\n");
    for (int a = 0; a < argc; a++) {
        INT64 fd = sys_open(argv[a], FBSD_O_RDONLY, 0);
        if (fd < 0) {
            if (!send_error("CAT", fd)) return 0;
            continue;
        }
        char buf[128];
        for (;;) {
            INT64 n = sys_read((int)fd, buf, sizeof(buf) - 1);
            if (n < 0) {
                sys_close((int)fd);
                if (!send_error("CAT", n)) return 0;
                break;
            }
            if (n == 0) break;
            buf[n] = 0;
            if (!send_out(buf)) { sys_close((int)fd); return 0; }
        }
        sys_close((int)fd);
    }
    return 1;
}

static int cmd_stat(int argc, char *argv[]) {
    if (argc < 1) return send_out("USAGE: STAT FILE\n");
    FBSD_STAT st;
    INT64 r = sys_stat(argv[0], &st);
    if (r < 0) return send_error("STAT", r);
    char line[128];
    UINTN pos = 0;
    UINT32 type = st.st_mode & FBSD_S_IFMT;
    pos = append_str(line, pos, sizeof(line),
                     type == FBSD_S_IFDIR ? "DIR  " :
                     type == FBSD_S_IFCHR ? "CHR  " :
                     type == FBSD_S_IFIFO ? "FIFO " : "REG  ");
    pos = append_str(line, pos, sizeof(line), "MODE=");
    pos = append_u64(line, pos, sizeof(line), st.st_mode & 07777);
    pos = append_str(line, pos, sizeof(line), " SIZE=");
    pos = append_u64(line, pos, sizeof(line), (UINT64)st.st_size);
    pos = append_str(line, pos, sizeof(line), " INO=");
    pos = append_u64(line, pos, sizeof(line), st.st_ino);
    pos = append_str(line, pos, sizeof(line), " LINKS=");
    pos = append_u64(line, pos, sizeof(line), st.st_nlink);
    pos = append_str(line, pos, sizeof(line), "\n");
    return send_out(line);
}

static int cmd_echo(int argc, char *argv[]) {
    int redir = -1;
    int append = 0;
    for (int i = 1; i < argc; i++) {
        if (str_equal(argv[i], ">") || str_equal(argv[i], ">>")) {
            redir = i;
            append = str_equal(argv[i], ">>");
            break;
        }
    }
    char text[MAX_INPUT];
    UINTN len = 0;
    int last = redir < 0 ? argc : redir;
    for (int i = 1; i < last; i++) {
        if (i > 1) len = append_char(text, len, sizeof(text), ' ');
        len = append_str(text, len, sizeof(text), argv[i]);
    }
    if (redir < 0) {
        if (!send_out(text)) return 0;
        return send_out("\n");
    }
    if (redir + 1 >= argc) return send_out("USAGE: ECHO TEXT > FILE\n");
    int flags = FBSD_O_WRONLY | FBSD_O_CREAT;
    if (append) flags |= FBSD_O_APPEND;
    else flags |= FBSD_O_TRUNC;
    INT64 fd = sys_open(argv[redir + 1], flags, 0644);
    if (fd < 0) return send_error("ECHO", fd);
    if (len > 0) (void)sys_write((int)fd, text, len);
    (void)sys_write((int)fd, "\n", 1);
    sys_close((int)fd);
    return 1;
}

static int cmd_cp(int argc, char *argv[]) {
    if (argc < 2) return send_out("USAGE: CP SOURCE DEST\n");
    INT64 in = sys_open(argv[0], FBSD_O_RDONLY, 0);
    if (in < 0) return send_error("CP", in);
    INT64 out = sys_open(argv[1], FBSD_O_WRONLY | FBSD_O_CREAT | FBSD_O_TRUNC, 0644);
    if (out < 0) {
        sys_close((int)in);
        return send_error("CP", out);
    }
    char buf[512];
    for (;;) {
        INT64 n = sys_read((int)in, buf, sizeof(buf));
        if (n < 0) {
            sys_close((int)in);
            sys_close((int)out);
            return send_error("CP", n);
        }
        if (n == 0) break;
        INT64 off = 0;
        while (off < n) {
            INT64 w = sys_write((int)out, buf + off, (UINTN)(n - off));
            if (w < 0) {
                sys_close((int)in);
                sys_close((int)out);
                return send_error("CP", w);
            }
            off += w;
        }
    }
    sys_close((int)in);
    sys_close((int)out);
    return 1;
}

static int cmd_apps(void) {
    INT64 fd = sys_open("/bin", FBSD_O_RDONLY | FBSD_O_DIRECTORY, 0);
    if (fd < 0) return send_error("APPS", fd);
    if (!send_out("PROGRAMS IN /BIN:\n")) { sys_close((int)fd); return 0; }
    for (;;) {
        UINT8 buf[512];
        INT64 base = 0;
        INT64 n = sys_getdirentries((int)fd, buf, sizeof(buf), &base);
        if (n < 0) { sys_close((int)fd); return send_error("APPS", n); }
        if (n == 0) break;
        INT64 off = 0;
        while (off + 24 <= n) {
            FBSD_DIRENT *d = (FBSD_DIRENT *)(buf + off);
            if (d->d_reclen < 24 || off + d->d_reclen > n) break;
            if (d->d_name[0] != '.') {
                char line[64];
                UINTN pos = append_str(line, 0, sizeof(line), "  ");
                pos = append_str(line, pos, sizeof(line), d->d_name);
                append_str(line, pos, sizeof(line), "\n");
                if (!send_out(line)) { sys_close((int)fd); return 0; }
            }
            off += d->d_reclen;
        }
    }
    sys_close((int)fd);
    return send_out("START NAME [ARGS...] OR TYPE A NAME TO RUN\n");
}

static int cmd_jobs(void) {
    int any = 0;
    for (int i = 0; i < MAX_JOBS; i++) {
        JOB *j = &g_Jobs[i];
        if (!j->Used) continue;
        any = 1;
        char line[96];
        UINTN pos = 0;
        pos = append_str(line, pos, sizeof(line), "PID ");
        pos = append_u64(line, pos, sizeof(line), j->Pid);
        pos = append_str(line, pos, sizeof(line), " ");
        pos = append_str(line, pos, sizeof(line), j->Done ? "DONE" : "RUNNING");
        pos = append_str(line, pos, sizeof(line), " ");
        pos = append_str(line, pos, sizeof(line), j->Name);
        if (j->Done) {
            pos = append_str(line, pos, sizeof(line), " EXIT ");
            pos = append_u64(line, pos, sizeof(line), (UINT64)((j->Status >> 8) & 0xff));
        }
        append_str(line, pos, sizeof(line), "\n");
        if (!send_out(line)) return 0;
    }
    if (!any) return send_out("NO JOBS\n");
    return 1;
}

static void report_job_status(UINT32 pid, INT32 status) {
    char line[80];
    UINTN pos = 0;
    pos = append_str(line, pos, sizeof(line), "PID ");
    pos = append_u64(line, pos, sizeof(line), pid);
    pos = append_str(line, pos, sizeof(line), " EXIT ");
    pos = append_u64(line, pos, sizeof(line), (UINT64)((status >> 8) & 0xff));
    append_str(line, pos, sizeof(line), "\n");
    send_out(line);
}

static int cmd_wait(int argc, char *argv[]) {
    if (argc >= 1) {
        UINT32 pid;
        if (!parse_pid_arg(argv[0], &pid)) return send_out("USAGE: WAIT [PID]\n");
        INT32 status = 0;
        INT64 r = sys_wait4((INT32)pid, &status, 0, NULL);
        if (r < 0) return send_error("WAIT", r);
        JOB *j = job_find((UINT32)r);
        job_remove(j);
        report_job_status((UINT32)r, status);
        return 1;
    }
    for (int i = 0; i < MAX_JOBS; i++) {
        JOB *j = &g_Jobs[i];
        if (j->Used && j->Done) {
            UINT32 pid = j->Pid;
            INT32 st = j->Status;
            job_remove(j);
            report_job_status(pid, st);
            return 1;
        }
    }
    if (!have_jobs()) return send_out("NO JOBS\n");
    INT32 status = 0;
    INT64 r = sys_wait4(-1, &status, 0, NULL);
    if (r < 0) return send_error("WAIT", r);
    JOB *j = job_find((UINT32)r);
    job_remove(j);
    report_job_status((UINT32)r, status);
    return 1;
}

static int cmd_kill(int argc, char *argv[]) {
    if (argc < 1) return send_out("USAGE: KILL PID [SIGNAL]\n");
    UINT32 pid;
    if (!parse_pid_arg(argv[0], &pid)) return send_out("USAGE: KILL PID [SIGNAL]\n");
    INT32 sig = 15;
    if (argc >= 2) sig = (INT32)parse_u64(argv[1]);
    if (sig == 0) sig = 15;
    INT64 r = sys_kill((INT32)pid, sig);
    if (r < 0) return send_error("KILL", r);
    JOB *j = job_find(pid);
    if (j) j->Done = 1;
    char line[64];
    UINTN pos = append_str(line, 0, sizeof(line), "KILLED PID ");
    pos = append_u64(line, pos, sizeof(line), pid);
    append_str(line, pos, sizeof(line), "\n");
    return send_out(line);
}

static int run_command(const char *input) {
    char storage[MAX_INPUT * 3];
    char *argv[MAX_ARGS];
    int background = 0;
    int argc = tokenize(input, storage, sizeof(storage), argv, MAX_ARGS, &background);
    if (argc < 0) return send_out("COMMAND LINE TOO LONG\n");
    if (argc == 0) return send_prompt();

    const char *cmd = argv[0];
    int argn = argc - 1;
    char **args = argv + 1;

    if (str_equal_ci(cmd, "help")) {
        if (!send_out("BUILTINS: HELP CLEAR ABOUT UNAME LS CAT STAT ECHO CD PWD MKDIR RMDIR RM TOUCH MV CP\n")) return 0;
        if (!send_out("PROCESS: APPS START RUN JOBS WAIT KILL PS TOP\n")) return 0;
        if (!send_out("EXTERNAL: TYPE A /BIN PROGRAM NAME OR /BIN/PATH - ARGS AND & SUPPORTED\n")) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "clear")) {
        if (!send_clear()) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "about")) {
        if (!send_out("PATCHWORKOS - UNIX-LIKE KERNEL, VFS, FREEBSD 15 SYSCALL ABI\n")) return 0;
        if (!send_out("PROGRAMS: /BIN/X /BIN/WM /BIN/XTERM /BIN/SH /BIN/GEARS /BIN/PS /BIN/TOP\n")) return 0;
        if (!send_out("LIBS: TINY LIBC AND TINY LIBX11 FOR CLIENT PROGRAMS\n")) return 0;
        if (!send_out("SHELL: QUOTING, REDIRECTION, BACKGROUND JOBS, GENERIC /BIN LAUNCHER\n")) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "uname")) {
        if (!send_out("PATCHWORKOS 1.0 FREEBSD15-X86_64 VFS\n")) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "ls")) {
        if (!cmd_ls(argn, args)) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "cat")) {
        if (!cmd_cat(argn, args)) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "stat")) {
        if (!cmd_stat(argn, args)) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "echo")) {
        if (!cmd_echo(argc, argv)) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "cp")) {
        if (!cmd_cp(argn, args)) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "cd")) {
        char path[160];
        if (argn < 1) str_copy(path, "/", sizeof(path));
        else str_copy(path, args[0], sizeof(path));
        INT64 r = sys_chdir(path);
        if (r < 0) { if (!send_error("CD", r)) return 0; }
        return send_prompt();
    }
    if (str_equal_ci(cmd, "pwd")) {
        char cwd[256];
        pwd_short(cwd, sizeof(cwd));
        if (!send_out(cwd)) return 0;
        if (!send_out("\n")) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "mkdir")) {
        if (argn < 1) { if (!send_out("USAGE: MKDIR DIR\n")) return 0; return send_prompt(); }
        INT64 r = sys_mkdir(args[0], 0755);
        if (r < 0) { if (!send_error("MKDIR", r)) return 0; }
        return send_prompt();
    }
    if (str_equal_ci(cmd, "rmdir")) {
        if (argn < 1) { if (!send_out("USAGE: RMDIR DIR\n")) return 0; return send_prompt(); }
        INT64 r = sys_rmdir(args[0]);
        if (r < 0) { if (!send_error("RMDIR", r)) return 0; }
        return send_prompt();
    }
    if (str_equal_ci(cmd, "rm") || str_equal_ci(cmd, "unlink")) {
        if (argn < 1) { if (!send_out("USAGE: RM FILE\n")) return 0; return send_prompt(); }
        INT64 r = sys_unlink(args[0]);
        if (r < 0) { if (!send_error("RM", r)) return 0; }
        return send_prompt();
    }
    if (str_equal_ci(cmd, "touch")) {
        if (argn < 1) { if (!send_out("USAGE: TOUCH FILE\n")) return 0; return send_prompt(); }
        INT64 fd = sys_open(args[0], FBSD_O_WRONLY | FBSD_O_CREAT, 0644);
        if (fd < 0) { if (!send_error("TOUCH", fd)) return 0; }
        else sys_close((int)fd);
        return send_prompt();
    }
    if (str_equal_ci(cmd, "mv")) {
        if (argn < 2) { if (!send_out("USAGE: MV OLD NEW\n")) return 0; return send_prompt(); }
        INT64 r = sys_rename(args[0], args[1]);
        if (r < 0) { if (!send_error("MV", r)) return 0; }
        return send_prompt();
    }
    if (str_equal_ci(cmd, "apps") || str_equal_ci(cmd, "bin")) {
        if (!cmd_apps()) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "start") || str_equal_ci(cmd, "run") || str_equal_ci(cmd, "launch")) {
        if (argn < 1) { if (!send_out("USAGE: START PROGRAM [ARGS...]\n")) return 0; return send_prompt(); }
        if (!launch_program(args, argn, NULL)) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "jobs")) {
        if (!cmd_jobs()) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "wait")) {
        if (!cmd_wait(argn, args)) return 0;
        return send_prompt();
    }
    if (str_equal_ci(cmd, "kill")) {
        if (!cmd_kill(argn, args)) return 0;
        return send_prompt();
    }

    /* ps and top use the xterm terminal in the foreground. */
    if (is_foreground_program(cmd)) {
        if (!launch_foreground(argv, argc)) return 0;
        return send_prompt();
    }

    /* Any other command is a program name or path. */
    (void)background;
    if (!launch_program(argv, argc, NULL)) return 0;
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
    if (ch >= 32 && ch < 127 && g_InputLen < MAX_INPUT - 2) {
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
    memset(g_Jobs, 0, sizeof(g_Jobs));

    for (;;) {
        XMSG msg;
        while (msg_recv(&msg) > 0) {
            if (msg.Type == XSH_INIT) {
                g_Peer = msg.Sender;
                tty_set_peer((int)g_Peer);
                if (!send_out("PATCHWORKOS /BIN/SH (FREEBSD 15 ABI)\n")) sys_exit(0);
                if (!send_out("VFS READY - TYPE HELP OR APPS\n")) sys_exit(0);
                if (!send_prompt()) sys_exit(0);
            } else if (msg.Type == XSH_EXIT) {
                sys_exit(0);
            } else if (msg.Type == XSH_INPUT) {
                if (!handle_char((char)msg.Param1)) sys_exit(0);
            }
        }
        reap_jobs();
        sys_yield();
    }
}
