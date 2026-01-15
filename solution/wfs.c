#include <asm-generic/errno-base.h>
#include <asm-generic/errno.h>
#include <stddef.h>
#define FUSE_USE_VERSION 30
#include "wfs.h"
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <fuse.h>
#include <libgen.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* --------------------------------------------------------------------------
 * CS537 P6 Filesystem Project Starter
 *
 * You will implement the mini WFS filesystem in FOUR STAGES:
 *  1. FILE IT UP           : Basic filesystem (superblock, inode alloc, data
 * blocks, create files/directories, read/write, readdir, unlink).
 *  2. Show me the Big Picture : statfs reporting global filesystem statistics.
 *  3. Tick Tok Tick Tok    : Correct atime/mtime/ctime handling on operations.
 *  4. Colour Colour ...    : Extended attribute user.color and colored ls
 * output.
 *
 * This file provides the skeleton you must complete. Every TODO marker
 * corresponds to required functionality. Keep code modular; do not
 * monolithically grow one function. You are encouraged to add helper functions
 * and files as needed.
 * --------------------------------------------------------------------------
 */

/* --------------------------- Globals / Mount ------------------------------ */
void* mregion; // mapped disk image
int wfs_error; // last error to return through FUSE

/* ------ libc ------- */

void
unix_error(char* msg, int err)
{
    fprintf(stderr, "%s: %s\n", msg, strerror(err));
    exit(1);
}

void*
Malloc(size_t size)
{
    void* ptr = malloc(size);
    if (!ptr) {
        unix_error("Malloc", errno);
    }
    return ptr;
}

void*
Calloc(size_t count, size_t size)
{
    void* ptr = calloc(count, size);
    if (!ptr) {
        unix_error("Malloc", errno);
    }
    return ptr;
}

void*
Realloc(void* oldptr, size_t newsize)
{
    void* newptr = realloc(oldptr, newsize);
    if (!newptr) {
        unix_error("realloc", errno);
    }
    return newptr;
}

struct color_entry
{
    const char* name;
    uint8_t code;
};
static const struct color_entry color_table[] = {
    { "none", WFS_COLOR_NONE },     { "red", WFS_COLOR_RED },
    { "green", WFS_COLOR_GREEN },   { "blue", WFS_COLOR_BLUE },
    { "yellow", WFS_COLOR_YELLOW }, { "magenta", WFS_COLOR_MAGENTA },
    { "cyan", WFS_COLOR_CYAN },     { "white", WFS_COLOR_WHITE },
    { "black", WFS_COLOR_BLACK },   { "orange", WFS_COLOR_ORANGE },
    { "purple", WFS_COLOR_PURPLE }, { "gray", WFS_COLOR_GRAY },
};

int
parse_color_name(const char* s, uint8_t* out_code)
{
    if (!s || !out_code)
        return 0;
    char buf[32];
    size_t n = 0;
    while (s[n] && n + 1 < sizeof(buf)) {
        buf[n] = (char)tolower((unsigned char)s[n]);
        n++;
    }
    buf[n] = '\0';
    for (size_t i = 0; i < sizeof(color_table) / sizeof(color_table[0]); i++) {
        if (strcmp(buf, color_table[i].name) == 0) {
            *out_code = color_table[i].code;
            return 1;
        }
    }
    return 0;
}

static inline struct wfs_sb*
get_super(void)
{
    return (struct wfs_sb*)mregion;
}

/* Return the color name decorated with ANSI escape codes so terminals
 * show the name itself in that color. Note: this means any consumer
 * of the xattr will receive the escape sequences. If you want raw
 * names for scripting, keep a separate helper returning undecorated
 * names. */
typedef struct
{
    const char* ansi;
    const char* name;
} wfs_color_info;

static inline const wfs_color_info*
wfs_color_from_code(uint8_t code)
{
    static const wfs_color_info table[] = {
        [WFS_COLOR_NONE] = { "", "none" },
        [WFS_COLOR_RED] = { "\033[31m", "red" },
        [WFS_COLOR_GREEN] = { "\033[32m", "green" },
        [WFS_COLOR_BLUE] = { "\033[34m", "blue" },
        [WFS_COLOR_YELLOW] = { "\033[33m", "yellow" },
        [WFS_COLOR_MAGENTA] = { "\033[35m", "magenta" },
        [WFS_COLOR_CYAN] = { "\033[36m", "cyan" },
        [WFS_COLOR_WHITE] = { "\033[37m", "white" },
        [WFS_COLOR_BLACK] = { "\033[30m", "black" },
        [WFS_COLOR_ORANGE] = { "\033[38;5;208m", "orange" },
        [WFS_COLOR_PURPLE] = { "\033[35m", "purple" },
        [WFS_COLOR_GRAY] = { "\033[90m", "gray" },
    };
    if (code < WFS_COLOR_MAX)
        return &table[code];
    return &table[WFS_COLOR_NONE];
}

// Helper: strip ANSI color sequences from names (useful when colorizing ls
// output)
void
strip_ansi_codes(const char* in, char* out, size_t out_len)
{
    /*TODO*/
}

int
get_inode_from_path(char* path, struct wfs_inode** inode)
{
    char *head, *tail;
    tail = path + 1;
    struct wfs_sb* super = get_super();
    struct wfs_inode* root =
      (struct wfs_inode*)((char*)mregion + super->i_blocks_ptr);
    struct wfs_inode* current = root;
    while ((head = strsep(&tail, "/")) && strcmp(head, "")) {
        char found = 0;
        for (size_t i = 0; i < N_BLOCKS; i++) {
            off_t offset = current->blocks[i];
            if (!offset) {
                break;
            }
            assert(offset >= super->d_blocks_ptr);
            struct wfs_dentry* dirs =
              (struct wfs_dentry*)((char*)mregion + offset);
            for (size_t j = 0; j < DIR_PER_BLOCK; j++) {
                if (!strcmp(dirs[j].name, head)) {
                    current = &root[dirs[j].num];
                    found = 1;
                    break;
                }
            }
            if (found) {
                break;
            }
        }
        if (!found) {
            return -ENOENT;
        }
    }
    *inode = current;
    return 0;
}
void
free_bitmap(uint32_t position, uint32_t* bitmap)
{
    /*TODO: Clear the bit at 'position' in the bitmap */
}

struct wfs_inode*
retrieve_inode(int inum)
{
    /* TODO:
     * Also validate 'inum' via the inode bitmap before
     * returning. */
    struct wfs_sb* sb = get_super();
    struct wfs_inode* inodes =
      (struct wfs_inode*)((char*)mregion + sb->i_blocks_ptr);
    return &inodes[inum];
}

ssize_t
allocate_block(uint32_t* bitmap, size_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        uint32_t bm_region = bitmap[i];
        if (bm_region == 0xFFFFFFFF) {
            continue;
        }
        for (uint32_t k = 0; k < 32; k++) {
            if (!((bm_region >> k) & 0x1)) { // it is free
                // allocate
                bitmap[i] = bitmap[i] | (0x1 << k);
                return 32 * i + k;
                // return block_region + (BLOCK_SIZE * (32*i + k));
            }
        }
    }
    return -1; // no free blocks found
}

struct wfs_inode*
allocate_inode(void)
{
    /* TODO: Allocate an inode slot by marking the inode bitmap and return a
     * pointer to the inode block within the mapped image (or NULL on failure).
     */
    printf("allocating data block\n");
    struct wfs_sb* super = get_super();
    uint32_t* bitmap = (uint32_t*)((char*)mregion + super->i_bitmap_ptr);
    ssize_t num =
      allocate_block(bitmap, super->num_inodes / (sizeof(*bitmap) * 8));
    if (num < 0) {
        wfs_error = -ENOSPC;
        return NULL;
    }
    struct wfs_inode* root =
      (struct wfs_inode*)((char*)mregion + super->i_blocks_ptr);
    struct wfs_inode* node = &root[num];
    node->num = num;
    return node;
}

off_t
allocate_data_block(void)
{
    printf("allocating data block\n");
    struct wfs_sb* super = get_super();
    uint32_t* bitmap = (uint32_t*)((char*)mregion + super->d_bitmap_ptr);
    ssize_t num =
      allocate_block(bitmap, super->num_data_blocks / (sizeof(*bitmap) * 8));
    if (num < 0) {
        wfs_error = -ENOSPC;
        return 0;
    }
    return super->d_blocks_ptr + (BLOCK_SIZE * num);
}

void
free_inode(struct wfs_inode* inode)
{
    (void)inode;
    /* TODO: Clear the inode bitmap entry and zero the inode block. */
}

void
free_block(off_t blk_offset)
{
    (void)blk_offset;
    /* TODO: Mark the data block free in the data bitmap and zero it. */
}

/* Return pointer to file offset; alloc if requested. Supports direct + single
 * indirect. */
char*
data_offset(struct wfs_inode* inode, off_t offset, int alloc)
{
    (void)inode;
    (void)offset;
    (void)alloc;
    /*
    - Translate a file byte offset into a location within the on-disk storage.
    - Support the inode’s addressing model (direct blocks plus a single level of
    indirection).
    - Enforce capacity limits and report errors appropriately.
    - Optionally provision storage for missing pieces when requested.
    - Return a pointer into the mapped image at the resolved location within a
    block.
    */
    wfs_error = -ENOSPC;
    return NULL;
}

void
fillin_inode(struct wfs_inode* inode, mode_t mode)
{
    inode->mode = mode;
    inode->uid = getuid();
    inode->gid = getgid();
    inode->size = 0;
    inode->nlinks = 1;
    memset(inode->blocks, 0, sizeof(inode->blocks));
    /* TODO PART 3: Initialize time fields to now. */
    /* TODO PART 4: Initialize color = none. */
}

int
add_dentry(struct wfs_inode* parent, int num, char* name)
{
    int block_i = parent->size / DIR_PER_BLOCK;
    int block_offset = parent->size % DIR_PER_BLOCK;
    int offset = parent->blocks[block_i];

    if (!offset) {
        offset = allocate_data_block();
        if (!offset) {
            return wfs_error;
        }
        parent->blocks[block_i] = offset;
    }

    struct wfs_dentry* dirs = (struct wfs_dentry*)((char*)mregion + offset);
    struct wfs_dentry* my_dir = &dirs[block_offset];
    my_dir->num = num;
    strncpy(my_dir->name, name, MAX_NAME);
    my_dir->name[MAX_NAME - 1] = '\0';
    parent->size++;
    return 0;
}

int
remove_dentry(struct wfs_inode* dir, int inum)
{
    /*TODO: Use inode 0 as a "deleted" inode.
    So any directory entry could be marked as 0 to indicate it is deleted.
    Removed dentries can result in "holes" in the dentry list, thus it is
    important to use the first available slot in add_dentry() */
    return 0;
}

void
mapattr(struct wfs_inode* inode, struct stat* st)
{
    st->st_ino = inode->num;      /* Inode number */
    st->st_mode = inode->mode;    /* File type and mode */
    st->st_uid = inode->uid;      /* User ID of owner */
    st->st_gid = inode->gid;      /* Group ID of owner */
    st->st_nlink = inode->nlinks; /* Number of links */
    st->st_size = inode->size;
}

/* --------------------------- FUSE Operations ------------------------------ */
int
wfs_getattr(const char* path, struct stat* st)
{
    printf("wfs_getattr: %s\n", path);
    struct wfs_inode* inode;
    char* path_cpy = Malloc(strlen(path) + 1);
    strcpy(path_cpy, path);
    int err = get_inode_from_path(path_cpy, &inode);
    free(path_cpy);
    if (err) {
        printf("wfs_getattr: %s\n", strerror(-err));
        return err;
    }
    mapattr(inode, st);
    return 0;
}

static char*
prefix_from(const char* path, const char** name)
{
    *name = strrchr(path, '/') + 1;
    ptrdiff_t prefix_len = *name - path;
    assert(prefix_len > 0);
    char* prefix = Malloc(prefix_len + 1);
    memcpy(prefix, path, prefix_len);
    prefix[prefix_len] = '\0';
    return prefix;
}

static int
create_inode(struct wfs_inode* parent,
             const char* name,
             mode_t mode,
             struct wfs_inode** inode)
{
    struct wfs_inode* new_node = allocate_inode();
    if (!new_node) {
        return wfs_error;
    }
    fillin_inode(new_node, mode);

    char* name_cpy = Malloc(strlen(name) + 1);
    strcpy(name_cpy, name);
    name_cpy[strlen(name)] = '\0';
    int add_dentry_err = add_dentry(parent, new_node->num, name_cpy);
    if (add_dentry_err) {
        printf("wfs_mknod: %s, %s\n", name_cpy, strerror(-add_dentry_err));
        free(name_cpy);
        return add_dentry_err;
    }
    free(name_cpy);
    if (inode) {
        *inode = new_node;
    }
    return 0;
}

int
wfs_mknod(const char* path, mode_t mode, dev_t dev)
{
    (void)dev; /* TODO */
    printf("wfs_mknod: %s\n", path);
    const char* name;
    char* prefix = prefix_from(path, &name);
    struct wfs_inode* parent;
    int get_inode_err = get_inode_from_path(prefix, &parent);
    if (get_inode_err) {
        printf("wfs_mknod: %s, %s\n", prefix, strerror(-get_inode_err));
        free(prefix);
        return get_inode_err;
    }
    free(prefix);
    return create_inode(parent, name, mode, NULL);
}
int
wfs_mkdir(const char* path, mode_t mode)
{
    /* TODO */
    printf("wfs_mkdir: %s\n", path);
    const char* name;
    char* prefix = prefix_from(path, &name);
    struct wfs_inode* parent;
    int get_inode_err = get_inode_from_path(prefix, &parent);
    if (get_inode_err) {
        printf("wfs_mknod: %s, %s\n", prefix, strerror(-get_inode_err));
        free(prefix);
        return get_inode_err;
    }
    free(prefix);
    struct wfs_inode* new_node;
    int create_inode_err =
      create_inode(parent, name, mode | S_IFDIR, &new_node);
    if (create_inode_err) {
        return create_inode_err;
    }
    new_node->size++;
    parent->nlinks++;
    return 0;
}
int
wfs_read(const char* path,
         char* buf,
         size_t len,
         off_t off,
         struct fuse_file_info* fi)
{
    (void)fi;
    printf("wfs_read: %s\n", path);
    char* path_cpy = Malloc(strlen(path) + 1);
    strcpy(path_cpy, path);
    struct wfs_inode* inode;
    int err = get_inode_from_path(path_cpy, &inode);
    free(path_cpy);
    if (err) {
        printf("wfs_read: %s\n", strerror(-err));
        return err;
    }
    // TODO: offset
    size_t read = 0;
    size_t max_read = len < inode->size ? len : inode->size;
    size_t block_i = 0;
    while (read < max_read && block_i < N_BLOCKS) {
        off_t data_offset = inode->blocks[block_i];
        if (!data_offset) {
            printf(
              "WARN: no block, yet size implies more data to read [inode=%d]\n",
              inode->num);
            return read;
        }
        char* data = (char*)mregion + data_offset;
        size_t to_read =
          BLOCK_SIZE < max_read - read ? BLOCK_SIZE : max_read - read;
        printf("read: copying %zu bytes into output buffer\n", to_read);
        memcpy(&buf[read], data, to_read);
        read += to_read;
        block_i++;
    }
    return read;
}
int
wfs_write(const char* path,
          const char* buf,
          size_t len,
          off_t off,
          struct fuse_file_info* fi)
{
    (void)fi;
    printf("wfs_write: %s\n", path);
    struct wfs_inode* inode;
    char* path_cpy = Malloc(strlen(path) + 1);
    strcpy(path_cpy, path);
    int get_inode_err = get_inode_from_path(path_cpy, &inode);
    if (get_inode_err) {
        return get_inode_err;
    }
    size_t block_i = inode->size / BLOCK_SIZE;
    size_t offset = inode->size % BLOCK_SIZE;
    // TODO: indirect blocks
    // TODO: offset
    size_t written = 0;
    printf(
      "write [len=%zu block_i=%zu block_offset=%zu]\n", len, block_i, offset);
    while (written < len) {
        if (block_i >= N_BLOCKS) {
            return -ENOSPC;
        }
        off_t block_num = inode->blocks[block_i];
        if (!block_num) {
            block_num = allocate_data_block();
            inode->blocks[block_i] = block_num;
        }
        char* data = (char*)mregion + block_num + offset;
        size_t to_write = len - written > (BLOCK_SIZE - offset)
                            ? (BLOCK_SIZE - offset)
                            : len - written;
        memcpy(data, &buf[written], to_write);
        offset = 0;
        written += to_write;
        inode->size += to_write;
        block_i++;
    }
    return written;
}
int
wfs_readdir(const char* path,
            void* buf,
            fuse_fill_dir_t filler,
            off_t off,
            struct fuse_file_info* fi)
{
    (void)off;
    (void)fi; /* TODO */
    printf("wfs_readdir: %s\n", path);
    char* path_cpy = Malloc(strlen(path) + 1);
    strcpy(path_cpy, path);
    struct wfs_inode* node;
    int err = get_inode_from_path(path_cpy, &node);
    if (err) {
        return err;
    }
    struct wfs_sb* super = get_super();
    struct wfs_inode* root =
      (struct wfs_inode*)((char*)mregion + super->i_blocks_ptr);
    for (size_t i = 0; i < N_BLOCKS; i++) {
        off_t offset = node->blocks[i];
        if (!offset) {
            continue;
        }
        struct wfs_dentry* dirs = (struct wfs_dentry*)((char*)mregion + offset);
        for (size_t j = 0; j < DIR_PER_BLOCK; j++) {
            if (!dirs[j].num && !*dirs->name) {
                continue;
            }
            struct wfs_inode* inode = &root[dirs[j].num];
            struct stat st;
            memset(&st, 0, sizeof(st));
            mapattr(inode, &st);
            int fill_err = filler(buf, dirs[j].name, &st, 0);
            if (fill_err) {
                return -ENOMEM;
            }
        }
    }
    return 0;
}
int
wfs_unlink(const char* path)
{
    /* TODO */
    printf("wfs_unlink: %s\n", path);
    const char* name = path;
    char* prefix = prefix_from(path, &name);
    struct wfs_inode* d_inode;
    int err = get_inode_from_path(prefix, &d_inode);
    if (err) {
        return err;
    }
    int found = 0;
    struct wfs_inode* f_inode;
    for (size_t i = 0; i < N_BLOCKS; i++) {
        off_t dentry_offset = d_inode->blocks[i];
        if (!dentry_offset) {
            continue;
        }
        struct wfs_dentry* dir_entries =
          (struct wfs_dentry*)((char*)mregion + dentry_offset);
        for (size_t j = 0; j < DIR_PER_BLOCK; j++) {
            if (!strcmp(name, dir_entries[j].name)) {
                f_inode = retrieve_inode(dir_entries[j].num);
                found = 1;
                break;
            }
        }
        if (found) {
            break;
        }
    }
    if (!found) {
        return -ENOENT;
    }
    assert(f_inode->nlinks > 0);
    remove_dentry(d_inode, f_inode->num);
    f_inode->nlinks--;
    if (!f_inode->nlinks) {
        for (size_t i = 0; i < N_BLOCKS; i++) {
            off_t block = f_inode->blocks[i];
            if (block) {
                free_block(block);
            }
        }
        free_inode(f_inode);
    }
    return 0;
}
int
wfs_rmdir(const char* path)
{
    /* TODO */
    printf("wfs_rmdir: %s\n", path);
    return -ENOSYS;
}

/* TODO PART 2: statfs implementation */
int
wfs_statfs(const char* path, struct statvfs* st)
{
    (void)path; /* TODO */
    printf("wfs_statfs: %s\n", path);
    return -ENOSYS;
}

/* TODO PART 3: ensure time updates in read/write/readdir/add/remove operations
Atime: successful read of file data or directory list;
Mtime/Ctime: upon content/metadata change */

/* TODO PART 4: xattr user.color + colored names when process name == "ls" */
int
wfs_setxattr(const char* path,
             const char* name,
             const char* value,
             size_t size,
             int flags)
{
    (void)path;
    (void)name;
    (void)value;
    (void)size;
    (void)flags;
    return -ENOSYS;
}
int
wfs_getxattr(const char* path, const char* name, char* value, size_t size)
{
    (void)path;
    (void)name;
    (void)value;
    (void)size;
    return -ENOSYS;
}
int
wfs_removexattr(const char* path, const char* name)
{
    (void)path;
    (void)name;
    return -ENOSYS;
}

static struct fuse_operations wfs_ops = {
    .getattr = wfs_getattr,
    .mknod = wfs_mknod,
    .mkdir = wfs_mkdir,
    .read = wfs_read,
    .write = wfs_write,
    .readdir = wfs_readdir,
    .unlink = wfs_unlink,
    .rmdir = wfs_rmdir,
    .statfs = wfs_statfs,
    .setxattr = wfs_setxattr,
    .getxattr = wfs_getxattr,
    .removexattr = wfs_removexattr,
};

/* ------------------------------ Mount Entry ------------------------------- */
int
main(int argc, char* argv[])
{
    int fuse_stat;
    struct stat sb;
    int fd;
    char* diskimage = strdup(argv[1]);

    // shift args down by one for fuse
    for (int i = 2; i < argc; i++) {
        argv[i - 1] = argv[i];
    }
    argc -= 1;

    // open the file
    if ((fd = open(diskimage, O_RDWR, 0666)) < 0) {
        perror("open failed main\n");
        return 1;
    }

    // stat so we know how large the mmap needs to be
    if (fstat(fd, &sb) < 0) {
        perror("stat");
        return 1;
    }

    // setup mmap
    mregion = mmap(NULL, sb.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mregion == NULL) {
        printf("error mmaping file\n");
        return 1;
    }

    assert(retrieve_inode(0) != NULL);
    fuse_stat = fuse_main(argc, argv, &wfs_ops, NULL);

    munmap(mregion, sb.st_size);
    close(fd);
    return fuse_stat;
}
