/* /bin/top - PatchworkOS process monitor using the tiny libc.
 *
 * Refreshes the process list from SYS_PATCHWORK_PROC_LIST. CPU% is the share
 * of syscalls made since the previous sample. Press Q (or ESC/Ctrl-C) to quit.
 */

#include "libc.h"

typedef struct {
    int    Valid;
    UINT32 Pid;
    UINT64 Syscalls;
} PREV_ENTRY;

static PREV_ENTRY g_Prev[MAX_PROCESSES];

static const char *state_name(UINT32 state) {
    if (state == PROC_STATE_WAITING) return "WAIT";
    if (state == PROC_STATE_ZOMBIE) return "ZOMBIE";
    return "RUN";
}

void user_main(const BOOT_INFO *info) {
    (void)info;
    int first = 1;

    for (;;) {
        PROC_INFO procs[MAX_PROCESSES];
        int n = proc_list(procs, MAX_PROCESSES);
        if (n < 0) {
            printf("TOP: ERROR %d\n", n);
            exit(1);
        }

        UINT64 delta[MAX_PROCESSES];
        UINT64 total = 0;
        for (int i = 0; i < n; i++) {
            delta[i] = 0;
            if (!first) {
                for (int j = 0; j < MAX_PROCESSES; j++) {
                    if (g_Prev[j].Valid && g_Prev[j].Pid == procs[i].Pid &&
                        procs[i].Syscalls >= g_Prev[j].Syscalls) {
                        delta[i] = procs[i].Syscalls - g_Prev[j].Syscalls;
                        break;
                    }
                }
                total += delta[i];
            }
        }

        tty_clear();
        printf("TOP - PATCHWORKOS (Q TO QUIT)\n");
        printf("PID PPID STATE CPU%% SYSCALLS MEM NAME\n");
        for (int i = 0; i < n; i++) {
            UINT32 cpu = 0;
            if (!first && total > 0) {
                cpu = (UINT32)((delta[i] * 100) / total);
            }
            printf("%3u %4u %-6s %3u%% %8llu %4lluK %s\n",
                   (unsigned int)procs[i].Pid,
                   (unsigned int)procs[i].PPid,
                   state_name(procs[i].State),
                   (unsigned int)cpu,
                   (unsigned long long)procs[i].Syscalls,
                   (unsigned long long)(procs[i].MemBytes / 1024),
                   procs[i].Name);
        }

        for (int j = 0; j < MAX_PROCESSES; j++) g_Prev[j].Valid = 0;
        for (int i = 0; i < n && i < MAX_PROCESSES; i++) {
            g_Prev[i].Valid = 1;
            g_Prev[i].Pid = procs[i].Pid;
            g_Prev[i].Syscalls = procs[i].Syscalls;
        }
        first = 0;

        for (int spin = 0; spin < 20000; spin++) {
            int c = tty_getchar_nb();
            if (c == 'q' || c == 'Q' || c == 3 || c == 27) exit(0);
            sched_yield();
        }
    }
}
