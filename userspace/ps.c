/* /bin/ps - list PatchworkOS processes using the tiny libc. */

#include "libc.h"

static const char *state_name(UINT32 state) {
    if (state == PROC_STATE_WAITING) return "WAIT";
    if (state == PROC_STATE_ZOMBIE) return "ZOMBIE";
    return "RUN";
}

void user_main(const BOOT_INFO *info) {
    (void)info;
    PROC_INFO procs[MAX_PROCESSES];
    int n = proc_list(procs, MAX_PROCESSES);
    if (n < 0) {
        printf("PS: ERROR %d\n", n);
        exit(1);
    }
    printf("PID PPID STATE  SYSCALLS    MEM NAME\n");
    for (int i = 0; i < n; i++) {
        printf("%3u %4u %-6s %9llu %4lluK %s\n",
               (unsigned int)procs[i].Pid,
               (unsigned int)procs[i].PPid,
               state_name(procs[i].State),
               (unsigned long long)procs[i].Syscalls,
               (unsigned long long)(procs[i].MemBytes / 1024),
               procs[i].Name);
    }
    exit(0);
}
