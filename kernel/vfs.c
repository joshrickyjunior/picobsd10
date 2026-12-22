/* PatchworkOS kernel VFS.
 *
 * An in-memory Unix filesystem with directories, regular files and character
 * devices. The ramdisk (tar archive with the kernel and /bin programs) is
 * imported into /bin at boot. New files are stored in a kernel memory pool.
 */

#include "vfs.h"

#ifndef NULL
#define NULL ((void *)0)
#endif

extern void kernel_serial_write(const UINT8 *buf, UINT64 len);

/* ----------------------------------------------------------------------------
 * Node table, memory pool and pipes
 * ------------------------------------------------------------------------- */

static VNODE g_Nodes[VFS_MAX_NODES];
static UINT8 g_Pool[640 * 1024];
static UINT64 g_PoolUsed;
static UINT32 g_NodeSeq = 1;

typedef struct {
    int    Used;
    UINT8  Data[VFS_PIPE_SIZE];
    UINT32 Head;
    UINT32 Tail;
    UINT32 Count;
    int    Readers;
    int    Writers;
} VPIPE;

static VPIPE g_Pipes[VFS_MAX_PIPES];

static void copy_bytes(UINT8 *dst, const UINT8 *src, UINT64 count) {
    for (UINT64 i = 0; i < count; i++) dst[i] = src[i];
}

static void zero_bytes(UINT8 *dst, UINT64 count) {
    for (UINT64 i = 0; i < count; i++) dst[i] = 0;
}

static int str_len_limited(const char *s, int limit) {
    int n = 0;
    while (s[n]) {
        if (n >= limit) return -1;
        n++;
    }
    return n;
}

static int str_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int name_eq(const char *a, const char *b, int b_len) {
    int i = 0;
    while (i < b_len && a[i] && a[i] == b[i]) i++;
    return i == b_len && a[i] == 0;
}

static void name_copy(char *dst, const char *src, int len) {
    int i = 0;
    while (i < len && i < VFS_NAME_MAX - 1 && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static UINT8 *pool_alloc(UINT64 size) {
    size = (size + 7) & ~7ULL;
    if (size == 0) size = 8;
    if (g_PoolUsed + size > sizeof(g_Pool)) return NULL;
    UINT8 *p = &g_Pool[g_PoolUsed];
    g_PoolUsed += size;
    return p;
}

static void node_reset(int index) {
    VNODE *n = &g_Nodes[index];
    zero_bytes((UINT8 *)n, sizeof(*n));
    n->Parent = -1;
    n->FirstChild = -1;
    n->NextSibling = -1;
}

static void node_link(int parent, int child) {
    g_Nodes[child].Parent = parent;
    g_Nodes[child].NextSibling = -1;
    if (parent < 0 || parent >= VFS_MAX_NODES) return;
    VNODE *p = &g_Nodes[parent];
    if (p->FirstChild < 0) {
        p->FirstChild = child;
        return;
    }
    int cur = p->FirstChild;
    while (g_Nodes[cur].NextSibling >= 0) cur = g_Nodes[cur].NextSibling;
    g_Nodes[cur].NextSibling = child;
}

static void node_unlink(int child) {
    int parent = g_Nodes[child].Parent;
    if (parent < 0 || parent >= VFS_MAX_NODES) return;
    VNODE *p = &g_Nodes[parent];
    int *link = &p->FirstChild;
    while (*link >= 0) {
        if (*link == child) {
            *link = g_Nodes[child].NextSibling;
            break;
        }
        link = &g_Nodes[*link].NextSibling;
    }
    g_Nodes[child].Parent = -1;
    g_Nodes[child].NextSibling = -1;
}

static int node_alloc(int type, UINT32 mode, int parent, const char *name, int len) {
    if (len <= 0 || len >= VFS_NAME_MAX) return -ENAMETOOLONG;
    int index = -1;
    for (int i = 1; i < VFS_MAX_NODES; i++) {
        if (!g_Nodes[i].Used) { index = i; break; }
    }
    if (index < 0) return -ENOSPC;
    node_reset(index);
    VNODE *n = &g_Nodes[index];
    n->Used = 1;
    n->Type = type;
    n->Mode = mode;
    n->Parent = parent;
    n->FirstChild = -1;
    n->NextSibling = -1;
    n->OwnData = 1;
    n->Writable = 1;
    n->Size = 0;
    n->Cap = 0;
    n->Data = NULL;
    name_copy(n->Name, name, len);
    node_link(parent, index);
    return index;
}

static int find_child(int dir, const char *name, int len) {
    if (dir < 0 || dir >= VFS_MAX_NODES) return -ENOENT;
    if (g_Nodes[dir].Type != VNODE_DIR) return -ENOTDIR;
    for (int c = g_Nodes[dir].FirstChild; c >= 0; c = g_Nodes[c].NextSibling) {
        if (g_Nodes[c].Used && name_eq(g_Nodes[c].Name, name, len)) return c;
    }
    return -ENOENT;
}

/* ----------------------------------------------------------------------------
 * Path lookup
 * ------------------------------------------------------------------------- */

/* Resolve a path to a node. Returns node index or -errno. */
int vfs_lookup(int start, const char *path) {
    if (!path || !path[0]) return -ENOENT;
    int len = str_len_limited(path, 255);
    if (len < 0) return -ENAMETOOLONG;
    int cur = (path[0] == '/') ? 0 : start;
    if (cur < 0 || cur >= VFS_MAX_NODES || !g_Nodes[cur].Used) return -ENOENT;
    if (g_Nodes[cur].Type != VNODE_DIR) return -ENOTDIR;

    int i = 0;
    while (i < len) {
        while (i < len && path[i] == '/') i++;
        if (i >= len) break;
        int comp_start = i;
        while (i < len && path[i] != '/') i++;
        int comp_len = i - comp_start;
        if (comp_len == 1 && path[comp_start] == '.') {
            continue;
        }
        if (comp_len == 2 && path[comp_start] == '.' && path[comp_start + 1] == '.') {
            if (cur != 0) {
                cur = g_Nodes[cur].Parent;
                if (cur < 0) cur = 0;
            }
            continue;
        }
        if (g_Nodes[cur].Type != VNODE_DIR) return -ENOTDIR;
        int next = find_child(cur, path + comp_start, comp_len);
        if (next < 0) return next;
        cur = next;
    }
    if (len > 1 && path[len - 1] == '/' && g_Nodes[cur].Type != VNODE_DIR) {
        return -ENOTDIR;
    }
    return cur;
}

/* Split path into the parent directory and the final name. */
static int split_parent(int start, const char *path, int *parent_out, char *name_out) {
    if (!path || !path[0]) return -ENOENT;
    int len = str_len_limited(path, 255);
    if (len < 0) return -ENAMETOOLONG;
    while (len > 1 && path[len - 1] == '/') len--;
    int slash = -1;
    for (int i = len - 1; i >= 0; i--) {
        if (path[i] == '/') { slash = i; break; }
    }
    int name_start = slash + 1;
    int name_len = len - name_start;
    if (name_len <= 0) return -EBUSY; /* "/" itself */
    if (name_len >= VFS_NAME_MAX) return -ENAMETOOLONG;
    if ((name_len == 1 && path[name_start] == '.') ||
        (name_len == 2 && path[name_start] == '.' && path[name_start + 1] == '.')) {
        return -EINVAL;
    }
    int parent;
    if (slash < 0) {
        parent = start;
    } else if (slash == 0) {
        parent = 0;
    } else {
        char parent_path[256];
        for (int i = 0; i < slash; i++) parent_path[i] = path[i];
        parent_path[slash] = 0;
        parent = vfs_lookup(start, parent_path);
        if (parent < 0) return parent;
    }
    if (parent < 0 || parent >= VFS_MAX_NODES || !g_Nodes[parent].Used) return -ENOENT;
    if (g_Nodes[parent].Type != VNODE_DIR) return -ENOTDIR;
    name_copy(name_out, path + name_start, name_len);
    *parent_out = parent;
    return 0;
}

/* ----------------------------------------------------------------------------
 * Node helpers
 * ------------------------------------------------------------------------- */

static int make_dir(int parent, const char *name, UINT32 mode, int writable) {
    int n = node_alloc(VNODE_DIR, FBSD_S_IFDIR | mode, parent, name,
                       str_len_limited(name, 31));
    if (n < 0) return n;
    g_Nodes[n].Writable = writable;
    return n;
}

static int make_static_file(int parent, const char *name, const UINT8 *data, UINT64 size) {
    int n = node_alloc(VNODE_REG, FBSD_S_IFREG | 0444, parent, name,
                       str_len_limited(name, 31));
    if (n < 0) return n;
    VNODE *node = &g_Nodes[n];
    node->Data = data;
    node->Size = (INT64)size;
    node->Cap = (INT64)size;
    node->OwnData = 0;
    node->Writable = 0;
    return n;
}

static int make_chr(int parent, const char *name, UINT32 mode, UINT32 dev) {
    int n = node_alloc(VNODE_CHR, FBSD_S_IFCHR | mode, parent, name,
                       str_len_limited(name, 31));
    if (n < 0) return n;
    VNODE *node = &g_Nodes[n];
    node->Dev = dev;
    node->OwnData = 0;
    node->Writable = 1;
    return n;
}

static const char g_EtcMotd[] =
    "Welcome to PatchworkOS.\n"
    "A small Unix-like system with a FreeBSD 15 syscall ABI.\n";
static const char g_EtcOsRelease[] =
    "NAME=PatchworkOS\n"
    "VERSION=1.0\n"
    "ID=patchwork\n"
    "LIBC=none\n";
static const char g_EtcPasswd[] =
    "root:x:0:0:root:/root:/bin/sh\n"
    "user:x:1000:1000:user:/home/user:/bin/sh\n";
static const char g_EtcGroup[] =
    "wheel:x:0:root\n"
    "user:x:1000:\n";
static const char g_EtcHostname[] = "patchwork\n";

static int ensure_dir_path(const char *path) {
    int cur = 0;
    const char *p = path;
    while (*p == '/') p++;
    while (*p) {
        const char *start = p;
        while (*p && *p != '/') p++;
        int len = (int)(p - start);
        if (len > 0) {
            int child = find_child(cur, start, len);
            if (child == -ENOENT) {
                int idx = node_alloc(VNODE_DIR, FBSD_S_IFDIR | 0755, cur, start, len);
                if (idx < 0) return idx;
                child = idx;
            } else if (child < 0) {
                return child;
            }
            cur = child;
        }
        while (*p == '/') p++;
    }
    return cur;
}

static void vfs_import_ramdisk(const UINT8 *ramdisk, UINT64 ramdisk_size) {
    if (!ramdisk || ramdisk_size < 17) return;
    const UINT8 *tail = ramdisk + (ramdisk_size - 17);
    UINT64 count = 0;
    for (UINTN i = 0; i < 8; i++) count |= (UINT64)tail[i] << (i * 8);
    UINT64 table_size = count * sizeof(RAMDISK_ENTRY) + 17;
    if (count == 0 || table_size > ramdisk_size) return;
    const RAMDISK_ENTRY *entries =
        (const RAMDISK_ENTRY *)(ramdisk + (ramdisk_size - table_size));
    for (UINT64 i = 0; i < count; i++) {
        if (entries[i].Magic != TAR_MAGIC) continue;
        const char *name = entries[i].Name;
        if (str_eq(name, "KERNEL.ELF")) continue;
        if (entries[i].Offset > ramdisk_size ||
            entries[i].Size > ramdisk_size - entries[i].Offset) continue;
        /* Create parent directories for the entry. */
        char path[64];
        int plen = 0;
        while (name[plen] && plen < 63) { path[plen] = name[plen]; plen++; }
        path[plen] = 0;
        int slash = -1;
        for (int k = plen - 1; k >= 0; k--) {
            if (path[k] == '/') { slash = k; break; }
        }
        int parent = 0;
        const char *leaf = path;
        if (slash > 0) {
            path[slash] = 0;
            parent = ensure_dir_path(path);
            if (parent < 0) continue;
            leaf = path + slash + 1;
        }
        int node = make_static_file(parent, leaf, ramdisk + entries[i].Offset, entries[i].Size);
        if (node >= 0) {
            g_Nodes[node].Mode = FBSD_S_IFREG | 0555;
            g_Nodes[node].FirstChild = -1;
        }
    }
}

void vfs_init(const UINT8 *ramdisk, UINT64 ramdisk_size) {
    zero_bytes((UINT8 *)g_Nodes, sizeof(g_Nodes));
    zero_bytes((UINT8 *)g_Pipes, sizeof(g_Pipes));
    zero_bytes(g_Pool, sizeof(g_Pool));
    g_PoolUsed = 0;
    g_NodeSeq = 1;

    node_reset(0);
    g_Nodes[0].Used = 1;
    g_Nodes[0].Type = VNODE_DIR;
    g_Nodes[0].Mode = FBSD_S_IFDIR | 0755;
    g_Nodes[0].Parent = 0;
    g_Nodes[0].FirstChild = -1;
    g_Nodes[0].NextSibling = -1;
    g_Nodes[0].Writable = 1;
    g_Nodes[0].OwnData = 0;
    g_Nodes[0].Name[0] = '/';
    g_Nodes[0].Name[1] = 0;

    int bin = make_dir(0, "bin", 0555, 0);
    int dev = make_dir(0, "dev", 0755, 1);
    int etc = make_dir(0, "etc", 0755, 1);
    make_dir(0, "tmp", 01777, 1);
    int home = make_dir(0, "home", 0755, 1);
    make_dir(0, "root", 0700, 1);
    make_dir(home, "user", 0755, 1);
    (void)bin;

    make_chr(dev, "null", 0666, VDEV_NULL);
    make_chr(dev, "zero", 0666, VDEV_ZERO);
    make_chr(dev, "console", 0666, VDEV_CONSOLE);
    make_chr(dev, "tty", 0666, VDEV_CONSOLE);
    make_chr(dev, "random", 0666, VDEV_RANDOM);

    make_static_file(etc, "motd", (const UINT8 *)g_EtcMotd, sizeof(g_EtcMotd) - 1);
    make_static_file(etc, "os-release", (const UINT8 *)g_EtcOsRelease, sizeof(g_EtcOsRelease) - 1);
    make_static_file(etc, "passwd", (const UINT8 *)g_EtcPasswd, sizeof(g_EtcPasswd) - 1);
    make_static_file(etc, "group", (const UINT8 *)g_EtcGroup, sizeof(g_EtcGroup) - 1);
    make_static_file(etc, "hostname", (const UINT8 *)g_EtcHostname, sizeof(g_EtcHostname) - 1);

    vfs_import_ramdisk(ramdisk, ramdisk_size);
}

int vfs_root(void) { return 0; }
int vfs_node_is_dir(int node) {
    return node >= 0 && node < VFS_MAX_NODES && g_Nodes[node].Used &&
           g_Nodes[node].Type == VNODE_DIR;
}

/* ----------------------------------------------------------------------------
 * File descriptors
 * ------------------------------------------------------------------------- */

static int fd_alloc(VFILE *fds, int minfd) {
    for (int i = minfd; i < VFS_MAX_FDS; i++) {
        if (!fds[i].Used) return i;
    }
    return -EMFILE;
}

static int file_readable(const VFILE *f) {
    if (f->Type == VFD_PIPE) return f->PipeEnd == 0;
    return (f->Flags & FBSD_O_ACCMODE) != FBSD_O_WRONLY;
}

static int file_writable(const VFILE *f) {
    if (f->Type == VFD_PIPE) return f->PipeEnd == 1;
    return (f->Flags & FBSD_O_ACCMODE) != FBSD_O_RDONLY;
}

static int ensure_cap(VNODE *n, INT64 need) {
    if (need <= n->Cap) return 0;
    INT64 newcap = n->Cap > 0 ? n->Cap : 256;
    while (newcap < need) {
        if (newcap > 256 * 1024) return -ENOSPC;
        newcap *= 2;
    }
    if (newcap > 512 * 1024) return -ENOSPC;
    UINT8 *mem = pool_alloc((UINT64)newcap);
    if (!mem) return -ENOSPC;
    if (n->Data && n->Size > 0) {
        INT64 copy = n->Size < newcap ? n->Size : newcap;
        copy_bytes(mem, n->Data, (UINT64)copy);
    }
    n->Data = mem;
    n->Cap = newcap;
    n->OwnData = 1;
    return 0;
}

int vfs_open(VFILE *fds, int start, const char *path, int flags, int mode, UINT32 umask) {
    int node = vfs_lookup(start, path);
    if (node == -ENOENT && (flags & FBSD_O_CREAT)) {
        int parent;
        char name[VFS_NAME_MAX];
        int r = split_parent(start, path, &parent, name);
        if (r < 0) return r;
        int existing = find_child(parent, name, str_len_limited(name, 31));
        if (existing >= 0) {
            if (flags & FBSD_O_EXCL) return -EEXIST;
            node = existing;
        } else {
            UINT32 fmode = FBSD_S_IFREG | (((UINT32)mode & 0777) & ~umask);
            node = node_alloc(VNODE_REG, fmode, parent, name, str_len_limited(name, 31));
            if (node < 0) return node;
            g_Nodes[node].Writable = 1;
            g_Nodes[node].OwnData = 1;
            g_Nodes[node].Size = 0;
            g_Nodes[node].Data = NULL;
        }
    }
    if (node < 0) return node;
    if ((flags & FBSD_O_DIRECTORY) && g_Nodes[node].Type != VNODE_DIR) return -ENOTDIR;
    int writing = ((flags & FBSD_O_ACCMODE) != FBSD_O_RDONLY) || (flags & FBSD_O_TRUNC);
    if (g_Nodes[node].Type == VNODE_DIR) {
        if (flags & FBSD_O_ACCMODE) return -EISDIR;
    } else if (g_Nodes[node].Type == VNODE_REG && writing) {
        if (!g_Nodes[node].Writable) return -EROFS;
        if (flags & FBSD_O_TRUNC) g_Nodes[node].Size = 0;
    }
    int fd = fd_alloc(fds, 0);
    if (fd < 0) return fd;
    zero_bytes((UINT8 *)&fds[fd], sizeof(VFILE));
    fds[fd].Used = 1;
    fds[fd].Type = VFD_NODE;
    fds[fd].Node = node;
    fds[fd].Offset = (flags & FBSD_O_APPEND) ? g_Nodes[node].Size : 0;
    fds[fd].Flags = (UINT32)flags;
    fds[fd].FdFlags = (flags & FBSD_O_CLOEXEC) ? FBSD_FD_CLOEXEC : 0;
    return fd;
}

INT64 vfs_read(VFILE *fds, int fd, UINT8 *buf, UINT64 len) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (!file_readable(f)) return -EBADF;
    if (f->Type == VFD_PIPE) {
        VPIPE *p = &g_Pipes[f->PipeId];
        if (f->PipeEnd != 0) return -EBADF;
        if (p->Count == 0) return p->Writers > 0 ? -EAGAIN : 0;
        UINT64 n = len < p->Count ? len : p->Count;
        for (UINT64 i = 0; i < n; i++) {
            buf[i] = p->Data[p->Head];
            p->Head = (p->Head + 1) & (VFS_PIPE_SIZE - 1);
        }
        p->Count -= (UINT32)n;
        return (INT64)n;
    }
    VNODE *n = &g_Nodes[f->Node];
    if (n->Type == VNODE_DIR) return -EISDIR;
    if (n->Type == VNODE_CHR) {
        if (n->Dev == VDEV_ZERO || n->Dev == VDEV_RANDOM) {
            for (UINT64 i = 0; i < len; i++) buf[i] = 0;
            if (n->Dev == VDEV_RANDOM) {
                UINT32 x = (UINT32)g_PoolUsed ^ 0x9E3779B9U;
                for (UINT64 i = 0; i < len; i++) {
                    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                    buf[i] = (UINT8)x;
                }
            }
            return (INT64)len;
        }
        return 0; /* /dev/null, /dev/console input not queued here */
    }
    if (f->Offset >= n->Size) return 0;
    UINT64 avail = (UINT64)(n->Size - f->Offset);
    UINT64 count = len < avail ? len : avail;
    if (n->Data) copy_bytes(buf, n->Data + f->Offset, count);
    else zero_bytes(buf, count);
    f->Offset += (INT64)count;
    return (INT64)count;
}

INT64 vfs_write(VFILE *fds, int fd, const UINT8 *buf, UINT64 len) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (!file_writable(f)) return -EBADF;
    if (f->Type == VFD_PIPE) {
        VPIPE *p = &g_Pipes[f->PipeId];
        if (f->PipeEnd != 1) return -EBADF;
        if (p->Readers == 0) return -EPIPE;
        UINT32 space = VFS_PIPE_SIZE - p->Count;
        if (space == 0) return -EAGAIN;
        UINT64 n = len < space ? len : space;
        for (UINT64 i = 0; i < n; i++) {
            p->Data[p->Tail] = buf[i];
            p->Tail = (p->Tail + 1) & (VFS_PIPE_SIZE - 1);
        }
        p->Count += (UINT32)n;
        return (INT64)n;
    }
    VNODE *n = &g_Nodes[f->Node];
    if (n->Type == VNODE_DIR) return -EISDIR;
    if (n->Type == VNODE_CHR) {
        if (n->Dev == VDEV_CONSOLE) {
            kernel_serial_write(buf, len);
            return (INT64)len;
        }
        return (INT64)len; /* null, zero, random discard writes */
    }
    if (!n->Writable) return -EROFS;
    if (f->Flags & FBSD_O_APPEND) f->Offset = n->Size;
    if (f->Offset < 0) return -EINVAL;
    if (len > 0 && (UINT64)f->Offset + len > 0x7FFFFFFFULL) return -EFBIG;
    INT64 end = f->Offset + (INT64)len;
    int r = ensure_cap(n, end);
    if (r < 0) return r;
    if (len > 0) copy_bytes((UINT8 *)n->Data + f->Offset, buf, len);
    f->Offset = end;
    if (end > n->Size) n->Size = end;
    return (INT64)len;
}

static void pipe_release(int pipe_id, int end) {
    if (pipe_id < 0 || pipe_id >= VFS_MAX_PIPES) return;
    VPIPE *p = &g_Pipes[pipe_id];
    if (end == 0) {
        if (p->Readers > 0) p->Readers--;
    } else {
        if (p->Writers > 0) p->Writers--;
    }
    if (p->Readers == 0 && p->Writers == 0) p->Used = 0;
}

static void fd_close_internal(VFILE *f) {
    if (!f->Used) return;
    if (f->Type == VFD_PIPE) pipe_release(f->PipeId, f->PipeEnd);
    zero_bytes((UINT8 *)f, sizeof(*f));
}

INT64 vfs_close(VFILE *fds, int fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    fd_close_internal(&fds[fd]);
    return 0;
}

INT64 vfs_lseek(VFILE *fds, int fd, INT64 offset, int whence) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (f->Type != VFD_NODE) return -ESPIPE;
    VNODE *n = &g_Nodes[f->Node];
    if (n->Type != VNODE_REG) return -ESPIPE;
    INT64 base = 0;
    if (whence == 0) base = 0;
    else if (whence == 1) base = f->Offset;
    else if (whence == 2) base = n->Size;
    else return -EINVAL;
    INT64 newpos = base + offset;
    if (newpos < 0) return -EINVAL;
    f->Offset = newpos;
    return newpos;
}

INT64 vfs_pread(VFILE *fds, int fd, UINT8 *buf, UINT64 len, INT64 offset) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (f->Type != VFD_NODE || offset < 0) return -EINVAL;
    if (g_Nodes[f->Node].Type != VNODE_REG) return -ESPIPE;
    INT64 saved = f->Offset;
    f->Offset = offset;
    INT64 r = vfs_read(fds, fd, buf, len);
    f->Offset = saved;
    return r;
}

INT64 vfs_pwrite(VFILE *fds, int fd, const UINT8 *buf, UINT64 len, INT64 offset) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (f->Type != VFD_NODE || offset < 0) return -EINVAL;
    if (g_Nodes[f->Node].Type != VNODE_REG) return -ESPIPE;
    INT64 saved = f->Offset;
    UINT32 savedflags = f->Flags;
    f->Flags &= ~FBSD_O_APPEND;
    f->Offset = offset;
    INT64 r = vfs_write(fds, fd, buf, len);
    f->Offset = saved;
    f->Flags = savedflags;
    return r;
}

/* ----------------------------------------------------------------------------
 * stat, directories, mutation
 * ------------------------------------------------------------------------- */

static void fill_stat_node(int node, FBSD_STAT *st) {
    zero_bytes((UINT8 *)st, sizeof(*st));
    VNODE *n = &g_Nodes[node];
    st->st_dev = 1;
    st->st_ino = (UINT64)(node + 1);
    st->st_nlink = (n->Type == VNODE_DIR) ? 2 : 1;
    st->st_mode = n->Mode;
    st->st_uid = n->Uid;
    st->st_gid = n->Gid;
    st->st_rdev = (n->Type == VNODE_CHR) ? n->Dev : 0;
    st->st_size = (n->Type == VNODE_REG) ? n->Size : 0;
    st->st_blocks = (st->st_size + 511) / 512;
    st->st_blksize = 4096;
    st->st_gen = 1;
    st->st_filerev = (UINT64)(n->Size + 1);
}

int vfs_stat_node(int node, FBSD_STAT *st) {
    if (node < 0 || node >= VFS_MAX_NODES || !g_Nodes[node].Used) return -ENOENT;
    fill_stat_node(node, st);
    return 0;
}

int vfs_fstat(VFILE *fds, int fd, FBSD_STAT *st) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (f->Type == VFD_PIPE) {
        zero_bytes((UINT8 *)st, sizeof(*st));
        st->st_dev = 1;
        st->st_ino = (UINT64)(1000 + f->PipeId);
        st->st_nlink = 1;
        st->st_mode = FBSD_S_IFIFO | 0600;
        st->st_blksize = 4096;
        st->st_size = (INT64)g_Pipes[f->PipeId].Count;
        return 0;
    }
    return vfs_stat_node(f->Node, st);
}

int vfs_fstatat_node(int start, const char *path, FBSD_STAT *st) {
    int node = vfs_lookup(start, path);
    if (node < 0) return node;
    return vfs_stat_node(node, st);
}

int vfs_mkdir(VFILE *fds, int start, const char *path, int mode, UINT32 umask) {
    (void)fds;
    int parent;
    char name[VFS_NAME_MAX];
    int r = split_parent(start, path, &parent, name);
    if (r < 0) return r;
    int existing = find_child(parent, name, str_len_limited(name, 31));
    if (existing >= 0) return -EEXIST;
    if (existing != -ENOENT) return existing;
    UINT32 m = FBSD_S_IFDIR | (((UINT32)mode & 0777) & ~umask);
    int n = node_alloc(VNODE_DIR, m, parent, name, str_len_limited(name, 31));
    return n < 0 ? n : 0;
}

int vfs_unlink(VFILE *fds, int start, const char *path) {
    (void)fds;
    int parent;
    char name[VFS_NAME_MAX];
    int r = split_parent(start, path, &parent, name);
    if (r < 0) return r;
    int node = find_child(parent, name, str_len_limited(name, 31));
    if (node < 0) return node;
    if (g_Nodes[node].Type == VNODE_DIR) return -EISDIR;
    if (!g_Nodes[node].Writable) return -EROFS;
    node_unlink(node);
    g_Nodes[node].Used = 0;
    return 0;
}

int vfs_rmdir(VFILE *fds, int start, const char *path) {
    (void)fds;
    int parent;
    char name[VFS_NAME_MAX];
    int r = split_parent(start, path, &parent, name);
    if (r < 0) return r;
    int node = find_child(parent, name, str_len_limited(name, 31));
    if (node < 0) return node;
    if (g_Nodes[node].Type != VNODE_DIR) return -ENOTDIR;
    if (g_Nodes[node].FirstChild >= 0) return -ENOTEMPTY;
    if (!g_Nodes[node].Writable) return -EROFS;
    node_unlink(node);
    g_Nodes[node].Used = 0;
    return 0;
}

int vfs_rename(VFILE *fds, int start, const char *oldpath, int newstart, const char *newpath) {
    (void)fds;
    int oldparent;
    char oldname[VFS_NAME_MAX];
    int r = split_parent(start, oldpath, &oldparent, oldname);
    if (r < 0) return r;
    int node = find_child(oldparent, oldname, str_len_limited(oldname, 31));
    if (node < 0) return node;
    if (!g_Nodes[node].Writable) return -EROFS;
    int newparent;
    char newname[VFS_NAME_MAX];
    r = split_parent(newstart, newpath, &newparent, newname);
    if (r < 0) return r;
    int existing = find_child(newparent, newname, str_len_limited(newname, 31));
    if (existing >= 0) {
        if (existing == node) return 0;
        if (g_Nodes[existing].Type == VNODE_DIR) return -EISDIR;
        if (!g_Nodes[existing].Writable) return -EROFS;
        node_unlink(existing);
        g_Nodes[existing].Used = 0;
    } else if (existing != -ENOENT) {
        return existing;
    }
    node_unlink(node);
    name_copy(g_Nodes[node].Name, newname, str_len_limited(newname, 31));
    node_link(newparent, node);
    return 0;
}

int vfs_chdir_node(int start, const char *path, int *out_node) {
    int node = vfs_lookup(start, path);
    if (node < 0) return node;
    if (g_Nodes[node].Type != VNODE_DIR) return -ENOTDIR;
    *out_node = node;
    return 0;
}

int vfs_getcwd_node(int cwd, char *buf, UINT64 size) {
    if (size < 2 || cwd < 0 || cwd >= VFS_MAX_NODES || !g_Nodes[cwd].Used) return -EINVAL;
    int stack[32];
    int depth = 0;
    int cur = cwd;
    while (cur != 0 && depth < 32) {
        stack[depth++] = cur;
        cur = g_Nodes[cur].Parent;
        if (cur < 0) cur = 0;
    }
    UINT64 pos = 0;
    if (depth == 0) {
        buf[pos++] = '/';
        buf[pos] = 0;
        return 0;
    }
    for (int i = depth - 1; i >= 0; i--) {
        const char *name = g_Nodes[stack[i]].Name;
        if (pos + 1 >= size) return -EINVAL;
        buf[pos++] = '/';
        for (int k = 0; name[k]; k++) {
            if (pos + 1 >= size) return -EINVAL;
            buf[pos++] = name[k];
        }
    }
    buf[pos] = 0;
    return 0;
}

int vfs_chmod_node(int start, const char *path, int mode) {
    int node = vfs_lookup(start, path);
    if (node < 0) return node;
    if (!g_Nodes[node].Writable) return -EROFS;
    g_Nodes[node].Mode = (g_Nodes[node].Mode & FBSD_S_IFMT) | ((UINT32)mode & 07777);
    return 0;
}

int vfs_fchmod(VFILE *fds, int fd, int mode) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (f->Type != VFD_NODE) return -EBADF;
    if (!g_Nodes[f->Node].Writable) return -EROFS;
    g_Nodes[f->Node].Mode =
        (g_Nodes[f->Node].Mode & FBSD_S_IFMT) | ((UINT32)mode & 07777);
    return 0;
}

int vfs_truncate_node(int start, const char *path, INT64 size) {
    if (size < 0) return -EINVAL;
    int node = vfs_lookup(start, path);
    if (node < 0) return node;
    if (g_Nodes[node].Type == VNODE_DIR) return -EISDIR;
    if (g_Nodes[node].Type != VNODE_REG) return -EINVAL;
    if (!g_Nodes[node].Writable) return -EROFS;
    int r = ensure_cap(&g_Nodes[node], size);
    if (r < 0) return r;
    if (size > g_Nodes[node].Size && g_Nodes[node].Data) {
        zero_bytes((UINT8 *)g_Nodes[node].Data + g_Nodes[node].Size,
                   (UINT64)(size - g_Nodes[node].Size));
    }
    g_Nodes[node].Size = size;
    return 0;
}

int vfs_ftruncate(VFILE *fds, int fd, INT64 size) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (f->Type != VFD_NODE) return -EINVAL;
    VNODE *n = &g_Nodes[f->Node];
    if (n->Type == VNODE_DIR) return -EISDIR;
    if (!n->Writable) return -EROFS;
    if (size < 0) return -EINVAL;
    int r = ensure_cap(n, size);
    if (r < 0) return r;
    if (size > n->Size && n->Data) {
        zero_bytes((UINT8 *)n->Data + n->Size, (UINT64)(size - n->Size));
    }
    n->Size = size;
    return 0;
}

static int dirent_name_at(int dir, UINT32 index, int *ino_out, int *type_out,
                          const char **name_out) {
    if (index == 0) {
        *ino_out = dir;
        *type_out = FBSD_DT_DIR;
        *name_out = ".";
        return 1;
    }
    if (index == 1) {
        int parent = g_Nodes[dir].Parent;
        if (parent < 0) parent = 0;
        *ino_out = parent;
        *type_out = FBSD_DT_DIR;
        *name_out = "..";
        return 1;
    }
    UINT32 seen = 2;
    for (int c = g_Nodes[dir].FirstChild; c >= 0; c = g_Nodes[c].NextSibling) {
        if (!g_Nodes[c].Used) continue;
        if (seen == index) {
            *ino_out = c;
            if (g_Nodes[c].Type == VNODE_DIR) *type_out = FBSD_DT_DIR;
            else if (g_Nodes[c].Type == VNODE_CHR) *type_out = FBSD_DT_CHR;
            else *type_out = FBSD_DT_REG;
            *name_out = g_Nodes[c].Name;
            return 1;
        }
        seen++;
    }
    return 0;
}

INT64 vfs_getdirentries(VFILE *fds, int fd, UINT8 *buf, UINT64 nbytes, INT64 *basep) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    VFILE *f = &fds[fd];
    if (f->Type != VFD_NODE) return -EINVAL;
    VNODE *n = &g_Nodes[f->Node];
    if (n->Type != VNODE_DIR) return -ENOTDIR;
    UINT64 pos = 0;
    UINT32 index = (UINT32)f->Offset;
    for (;;) {
        int ino, type;
        const char *name;
        if (!dirent_name_at(f->Node, index, &ino, &type, &name)) break;
        int namlen = str_len_limited(name, 255);
        if (namlen < 0) namlen = 255;
        UINT16 reclen = (UINT16)((24 + namlen + 1 + 7) & ~7);
        if (pos + reclen > nbytes) break;
        if (pos + reclen > 4096) break;
        FBSD_DIRENT *d = (FBSD_DIRENT *)(buf + pos);
        zero_bytes((UINT8 *)d, reclen);
        d->d_fileno = (UINT64)(ino + 1);
        d->d_off = (INT64)(index + 1);
        d->d_reclen = reclen;
        d->d_type = (UINT8)type;
        d->d_namlen = (UINT16)namlen;
        for (int k = 0; k < namlen; k++) d->d_name[k] = name[k];
        d->d_name[namlen] = 0;
        pos += reclen;
        index++;
    }
    f->Offset = index;
    if (basep) *basep = (INT64)index;
    return (INT64)pos;
}

int vfs_dup(VFILE *fds, int fd, int minfd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !fds[fd].Used) return -EBADF;
    if (minfd < 0) minfd = 0;
    if (minfd >= VFS_MAX_FDS) return -EINVAL;
    int newfd = fd_alloc(fds, minfd);
    if (newfd < 0) return newfd;
    fds[newfd] = fds[fd];
    fds[newfd].FdFlags = 0;
    if (fds[newfd].Type == VFD_PIPE) {
        VPIPE *p = &g_Pipes[fds[newfd].PipeId];
        if (fds[newfd].PipeEnd == 0) p->Readers++;
        else p->Writers++;
    }
    return newfd;
}

void vfs_fork_fds(VFILE *dst, VFILE *src) {
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        dst[i] = src[i];
        if (dst[i].Used && dst[i].Type == VFD_PIPE) {
            VPIPE *p = &g_Pipes[dst[i].PipeId];
            if (dst[i].PipeEnd == 0) p->Readers++;
            else p->Writers++;
        }
    }
}

int vfs_dup2(VFILE *fds, int oldfd, int newfd) {
    if (oldfd < 0 || oldfd >= VFS_MAX_FDS || !fds[oldfd].Used) return -EBADF;
    if (newfd < 0 || newfd >= VFS_MAX_FDS) return -EBADF;
    if (oldfd == newfd) return newfd;
    if (fds[newfd].Used) fd_close_internal(&fds[newfd]);
    fds[newfd] = fds[oldfd];
    fds[newfd].FdFlags = 0;
    if (fds[newfd].Type == VFD_PIPE) {
        VPIPE *p = &g_Pipes[fds[newfd].PipeId];
        if (fds[newfd].PipeEnd == 0) p->Readers++;
        else p->Writers++;
    }
    return newfd;
}

int vfs_pipe(VFILE *fds, int fds_out[2], int flags) {
    int pid = -1;
    for (int i = 0; i < VFS_MAX_PIPES; i++) {
        if (!g_Pipes[i].Used) { pid = i; break; }
    }
    if (pid < 0) return -ENFILE;
    int rfd = fd_alloc(fds, 0);
    if (rfd < 0) return rfd;
    int wfd = fd_alloc(fds, 0);
    if (wfd < 0) {
        zero_bytes((UINT8 *)&fds[rfd], sizeof(VFILE));
        return wfd;
    }
    zero_bytes((UINT8 *)&g_Pipes[pid], sizeof(VPIPE));
    g_Pipes[pid].Used = 1;
    g_Pipes[pid].Readers = 1;
    g_Pipes[pid].Writers = 1;
    for (int k = 0; k < 2; k++) {
        int fd = k == 0 ? rfd : wfd;
        zero_bytes((UINT8 *)&fds[fd], sizeof(VFILE));
        fds[fd].Used = 1;
        fds[fd].Type = VFD_PIPE;
        fds[fd].Node = -1;
        fds[fd].PipeId = pid;
        fds[fd].PipeEnd = k;
        fds[fd].Flags = (UINT32)(flags & FBSD_O_NONBLOCK);
        fds[fd].FdFlags = (flags & FBSD_O_CLOEXEC) ? FBSD_FD_CLOEXEC : 0;
    }
    fds_out[0] = rfd;
    fds_out[1] = wfd;
    return 0;
}

/* Device open helper for the kernel: open /dev/console for stdio. */
int vfs_open_console(VFILE *fds);
int vfs_open_console(VFILE *fds) {
    return vfs_open(fds, 0, "/dev/console", FBSD_O_RDWR, 0, 0);
}

/* Node lookup helper used by execve to load a program from the VFS. */
int vfs_lookup_path(int start, const char *path, const UINT8 **data, UINT64 *size, int *writable);
int vfs_lookup_path(int start, const char *path, const UINT8 **data, UINT64 *size, int *writable) {
    int node = vfs_lookup(start, path);
    if (node < 0) return node;
    if (g_Nodes[node].Type != VNODE_REG) return -EACCES;
    if (data) *data = g_Nodes[node].Data;
    if (size) *size = g_Nodes[node].Data ? (UINT64)g_Nodes[node].Size : 0;
    if (writable) *writable = g_Nodes[node].Writable;
    return node;
}

int vfs_path_from_fd_node(int node) {
    return node;
}

INT64 vfs_console_write(const UINT8 *buf, UINT64 len) {
    kernel_serial_write(buf, len);
    return (INT64)len;
}
