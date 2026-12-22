/* PatchworkOS kernel VFS: in-memory filesystem, devices and file descriptors. */

#ifndef PATCHWORK_KERNEL_VFS_H
#define PATCHWORK_KERNEL_VFS_H

#include "../include/bootinfo.h"
#include "../include/fbsd.h"

#define VFS_MAX_NODES 160
#define VFS_NAME_MAX  32
#define VFS_MAX_FDS   16
#define VFS_MAX_PIPES 16
#define VFS_PIPE_SIZE 2048

enum {
    VNODE_FREE = 0,
    VNODE_DIR,
    VNODE_REG,
    VNODE_CHR
};

enum {
    VDEV_CONSOLE = 1,
    VDEV_NULL,
    VDEV_ZERO,
    VDEV_RANDOM
};

enum {
    VFD_FREE = 0,
    VFD_NODE,
    VFD_PIPE
};

typedef struct {
    int    Used;
    int    Type;
    UINT32 Mode;
    UINT32 Uid;
    UINT32 Gid;
    INT64  Size;
    INT64  Cap;
    const UINT8 *Data;
    int    OwnData;
    int    Writable;
    int    Parent;
    int    FirstChild;
    int    NextSibling;
    UINT32 Dev;
    char   Name[VFS_NAME_MAX];
} VNODE;

typedef struct {
    int    Used;
    int    Type;
    int    Node;
    INT64  Offset;
    UINT32 Flags;
    int    FdFlags;
    int    PipeId;
    int    PipeEnd; /* 0 = read end, 1 = write end */
} VFILE;

void vfs_init(const UINT8 *ramdisk, UINT64 ramdisk_size);
int  vfs_root(void);
int  vfs_node_is_dir(int node);
int  vfs_path_from_fd_node(int node);

/* Path operations. "start" is the directory node where relative paths begin. */
int  vfs_lookup(int start, const char *path);
int  vfs_open(VFILE *fds, int start, const char *path, int flags, int mode, UINT32 umask);
INT64 vfs_read(VFILE *fds, int fd, UINT8 *buf, UINT64 len);
INT64 vfs_write(VFILE *fds, int fd, const UINT8 *buf, UINT64 len);
INT64 vfs_close(VFILE *fds, int fd);
INT64 vfs_lseek(VFILE *fds, int fd, INT64 offset, int whence);
INT64 vfs_pread(VFILE *fds, int fd, UINT8 *buf, UINT64 len, INT64 offset);
INT64 vfs_pwrite(VFILE *fds, int fd, const UINT8 *buf, UINT64 len, INT64 offset);
int  vfs_fstat(VFILE *fds, int fd, FBSD_STAT *st);
int  vfs_stat_node(int node, FBSD_STAT *st);
int  vfs_fstatat_node(int start, const char *path, FBSD_STAT *st);
int  vfs_mkdir(VFILE *fds, int start, const char *path, int mode, UINT32 umask);
int  vfs_rmdir(VFILE *fds, int start, const char *path);
int  vfs_unlink(VFILE *fds, int start, const char *path);
int  vfs_rename(VFILE *fds, int start, const char *oldpath, int newstart, const char *newpath);
int  vfs_chdir_node(int start, const char *path, int *out_node);
int  vfs_getcwd_node(int cwd, char *buf, UINT64 size);
int  vfs_chmod_node(int start, const char *path, int mode);
int  vfs_fchmod(VFILE *fds, int fd, int mode);
int  vfs_truncate_node(int start, const char *path, INT64 size);
int  vfs_ftruncate(VFILE *fds, int fd, INT64 size);
INT64 vfs_getdirentries(VFILE *fds, int fd, UINT8 *buf, UINT64 nbytes, INT64 *basep);
int  vfs_dup(VFILE *fds, int fd, int minfd);
int  vfs_dup2(VFILE *fds, int oldfd, int newfd);
void vfs_fork_fds(VFILE *dst, VFILE *src);
int  vfs_pipe(VFILE *fds, int fds_out[2], int flags);
int  vfs_open_console(VFILE *fds);
int  vfs_lookup_path(int start, const char *path, const UINT8 **data, UINT64 *size, int *writable);

/* Kernel helpers for device nodes. */
INT64 vfs_console_write(const UINT8 *buf, UINT64 len);

#endif
