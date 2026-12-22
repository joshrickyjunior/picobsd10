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
