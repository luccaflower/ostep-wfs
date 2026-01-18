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

#define MAX(x, y) ((x) > (y) ? (x) : (y))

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

size_t
Fread(void* buf, size_t size, size_t n, FILE* fd)
{
    size_t read = fread(buf, size, n, fd);
    if (!read && !feof(fd)) {
        unix_error("fread", errno);
    }
    return read;
}

FILE*
Fopen(const char* file, const char* mode)
{
    FILE* fd = fopen(file, mode);
    if (!fd) {
        unix_error("fopen", errno);
    }
    return fd;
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
    size_t i = 0;
    while (*in && i < out_len) {
        if (*in == '\033') {
            in += 5;
        } else {
            *out++ = *in++;
            i++;
        }
    }
    if (i < out_len) {
        *out = '\0';
    } else {
        *(out - 1) = '\0';
    }
}

int
get_inode_from_path(const char* path, struct wfs_inode** inode)
{
    char* stripped = Malloc(strlen(path) + 1);
    strip_ansi_codes(path, stripped, strlen(path) + 1);
    char *head, *tail;
    tail = stripped + 1;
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
    free(stripped);
    return 0;
}

static int
bit_occupied(uint32_t position, uint32_t* bitmap)
{
    uint32_t pos_i = position / (sizeof(*bitmap) * 8);
    uint32_t pos_off = position % (sizeof(*bitmap) * 8);
    uint32_t bit = 1 << pos_off;
    return (bitmap[pos_i] & bit) != 0;
}

void
free_bitmap(uint32_t position, uint32_t* bitmap)
{
    uint32_t pos_i = position / (sizeof(*bitmap) * 8);
    uint32_t pos_off = position % (sizeof(*bitmap) * 8);
    uint32_t bit = 1 << pos_off;
    assert(bitmap[pos_i] & bit);
    bitmap[pos_i] = bitmap[pos_i] & ~bit;
}

struct wfs_inode*
retrieve_inode(int inum)
{
    struct wfs_sb* sb = get_super();
    struct wfs_inode* inodes =
      (struct wfs_inode*)((char*)mregion + sb->i_blocks_ptr);
    uint32_t* bitmap = (uint32_t*)((char*)mregion + sb->i_bitmap_ptr);
    assert(bit_occupied(inum, bitmap));
    return &inodes[inum];
}

static size_t
available_bits(uint32_t* bitmap, size_t len)
{
    size_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        uint32_t bm_region = bitmap[i];
        if (bm_region == 0xFFFFFFFF) {
            continue;
        }
        for (uint32_t k = 0; k < 32; k++) {
            if (!((bm_region >> k) & 1)) {
                sum++;
            }
        }
    }
    return sum;
}

static size_t
available_inodes(void)
{
    struct wfs_sb* sb = get_super();
    uint32_t* bitmap = (uint32_t*)((char*)mregion + sb->i_bitmap_ptr);
    return available_bits(bitmap, sb->num_inodes / (sizeof(*bitmap) * 8));
}

static size_t
available_blocks(void)
{
    struct wfs_sb* sb = get_super();
    uint32_t* bitmap = (uint32_t*)((char*)mregion + sb->d_bitmap_ptr);
    return available_bits(bitmap, sb->num_data_blocks / (sizeof(*bitmap) * 8));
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
    printf("allocating inode %zd\n", num);
    assert(bit_occupied(num, bitmap));
    return node;
}

off_t
allocate_data_block(void)
{
    struct wfs_sb* super = get_super();
    uint32_t* bitmap = (uint32_t*)((char*)mregion + super->d_bitmap_ptr);
    ssize_t num =
      allocate_block(bitmap, super->num_data_blocks / (sizeof(*bitmap) * 8));
    if (num < 0) {
        wfs_error = -ENOSPC;
        return 0;
    }
    printf("DEBUG: allocating data block %zd\n", num);
    return super->d_blocks_ptr + (BLOCK_SIZE * num);
}

void
free_inode(struct wfs_inode* inode)
{
    printf("DEBUG: freeing inode %d\n", inode->num);
    size_t total_blocks = (inode->size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    if (total_blocks <= N_BLOCKS) {
        for (size_t i = 0; i < N_BLOCKS; i++) {
            off_t offset = inode->blocks[i];
            if (!offset) {
                continue;
            }
            free_block(inode->blocks[i]);
        }
    } else {
        for (size_t i = 0; i < N_BLOCKS; i++) {
            off_t i_offset = inode->blocks[i];
            if (!i_offset) {
                break;
            }
            off_t* d_blocks = (off_t*)((char*)mregion + i_offset);
            for (size_t j = 0; j < N_BLOCKS_IND; j++) {
                off_t d_offset = d_blocks[j];
                if (!d_offset) {
                    break;
                }
                free_block(d_offset);
            }
            free_block(i_offset);
        }
    }
    struct wfs_sb* sb = get_super();
    uint32_t* i_bitmap = (uint32_t*)((char*)mregion + sb->i_bitmap_ptr);
    free_bitmap(inode->num, i_bitmap);
    memset(inode, 0, sizeof(*inode));
}

void
free_block(off_t blk_offset)
{
    struct wfs_sb* sb = get_super();
    char* block = (char*)mregion + blk_offset;
    memset(block, 0, BLOCK_SIZE);
    assert((blk_offset - sb->d_blocks_ptr) % BLOCK_SIZE == 0);
    uint32_t block_num = (blk_offset - sb->d_blocks_ptr) / BLOCK_SIZE;
    uint32_t* d_bitmap = (uint32_t*)((char*)mregion + sb->d_bitmap_ptr);
    free_bitmap(block_num, d_bitmap);
}

static int
make_indirect(struct wfs_inode* inode)
{
    off_t indirect_offset = allocate_data_block();
    if (!indirect_offset) {
        return wfs_error;
    }
    char* indirect_block = (char*)mregion + indirect_offset;
    memcpy(indirect_block, inode->blocks, N_BLOCKS * sizeof(*inode->blocks));
    memset(inode->blocks, 0, N_BLOCKS * sizeof(*inode->blocks));
    inode->blocks[0] = indirect_offset;
    return 0;
}

static char*
data_offset_direct(struct wfs_inode* inode,
                   size_t block_i,
                   size_t block_offset,
                   int alloc)
{
    off_t data_offset = inode->blocks[block_i];
    if (!data_offset && alloc) {
        data_offset = allocate_data_block();
        if (!data_offset) {
            return NULL;
        }
        inode->blocks[block_i] = data_offset;
    }
    assert(data_offset);
    return (char*)mregion + data_offset + block_offset;
}

static char*
data_offset_indirect(struct wfs_inode* inode,
                     size_t block_i,
                     size_t block_offset,
                     int alloc)
{
    size_t iblock_num = block_i / N_BLOCKS_IND;
    size_t iblock_i = block_i % N_BLOCKS_IND;
    off_t iblock_offset = inode->blocks[iblock_num];
    if (!iblock_offset && alloc) {
        assert(iblock_i == 0);
        iblock_offset = allocate_data_block();
        if (!iblock_offset) {
            wfs_error = -ENOSPC;
            return NULL;
        }
        inode->blocks[iblock_num] = iblock_offset;
    }
    assert(iblock_offset);
    off_t* dblocks = (off_t*)((char*)mregion + iblock_offset);
    off_t dblock = dblocks[iblock_i];
    if (!dblock && alloc) {
        dblock = allocate_data_block();
        if (!dblock) {
            wfs_error = -ENOSPC;
            return NULL;
        }
        dblocks[iblock_i] = dblock;
    }
    assert(dblock);
    return (char*)mregion + dblock;
}

/* Return pointer to file offset; alloc if requested. Supports direct + single
 * indirect. */
char*
data_offset(struct wfs_inode* inode, off_t offset, int alloc)
{
    // round up
    size_t total_blocks = (inode->size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    size_t block_i = offset / BLOCK_SIZE;
    size_t block_offset = offset % BLOCK_SIZE;
    // invariants:
    //  - cannot read starting from beyond the end of the file
    //  - new allocations must always be at the end of the current file
    //    i.e if file is X blocks long, you can't allocate to block X + y, where
    //    y > 1
    if (block_i >= total_blocks && !alloc) {
        // reading, starting from beyond the end of the file.
        wfs_error = -ESPIPE;
        return NULL;
    } else if (block_i > total_blocks) {
        // writing to block X + y, where X is the last block, and y > 1
        wfs_error = -ESPIPE;
        return NULL;
    }

    if (total_blocks + alloc <= N_BLOCKS) {
        return data_offset_direct(inode, block_i, block_offset, alloc);
    } else if (total_blocks == N_BLOCKS && alloc) {
        assert(total_blocks == N_BLOCKS);
        int err = make_indirect(inode);
        if (err) {
            wfs_error = err;
            return NULL;
        }
        return data_offset_indirect(inode, block_i, block_offset, alloc);

    } else {
        return data_offset_indirect(inode, block_i, block_offset, alloc);
    }
}

void
fillin_inode(struct wfs_inode* inode, mode_t mode)
{
    inode->mode = mode;
    inode->uid = getuid();
    inode->gid = getgid();
    inode->size = 0;
    inode->nlinks = 1;
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    inode->ctime = ts;
    inode->atime = ts;
    inode->mtime = ts;
    inode->color = WFS_COLOR_NONE;
    memset(inode->blocks, 0, sizeof(inode->blocks));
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
    int found = 0;
    for (size_t i = 0; i < N_BLOCKS; i++) {
        off_t offset = dir->blocks[i];
        if (!offset) {
            continue;
        }
        struct wfs_dentry* dentries =
          (struct wfs_dentry*)((char*)mregion + offset);
        for (size_t j = 0; j < DIR_PER_BLOCK; j++) {
            if (dentries[j].num == inum) {
                printf("DEBUG: removing dentry %s->%d\n",
                       dentries[j].name,
                       dentries[j].num);
                struct wfs_inode* inode = retrieve_inode(inum);
                assert(inode->nlinks);
                inode->nlinks--;
                memset(&dentries[j], 0, sizeof(*dentries));
                found = 1;
                break;
            }
        }
        if (found) {
            break;
        }
    }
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
    st->st_ctim = inode->ctime;
    st->st_atim = inode->atime;
    st->st_mtim = inode->mtime;
}

/* --------------------------- FUSE Operations ------------------------------ */
int
wfs_getattr(const char* path, struct stat* st)
{
    printf("wfs_getattr: %s\n", path);
    struct wfs_inode* inode;
    int err = get_inode_from_path(path, &inode);
    if (err) {
        printf("wfs_getattr: %s\n", strerror(-err));
        return err;
    }
    mapattr(inode, st);
    return 0;
}

static char*
prefix_from(const char* path, const char** name_out)
{
    if (!strcmp(path, "/")) {
        return strdup(path);
    }
    char* name = strrchr(path, '/') + 1;
    ptrdiff_t prefix_len = name - path;
    assert(prefix_len > 0);
    char* prefix = Malloc(prefix_len + 1);
    memcpy(prefix, path, prefix_len);
    prefix[prefix_len] = '\0';
    if (name_out) {
        *name_out = name;
    }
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

    char* name_cpy = strdup(name);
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
    struct wfs_inode* inode;
    int err = get_inode_from_path(path, &inode);
    if (err) {
        printf("wfs_read: %s\n", strerror(-err));
        return err;
    }
    size_t read = 0;
    size_t max_read = len < inode->size ? len : inode->size;
    while (read < max_read) {
        char* data = data_offset(inode, read + off, 0);
        if (!data) {
            printf(
              "WARN: no block, yet size implies more data to read [inode=%d]\n",
              inode->num);
            return read;
        }
        size_t to_read =
          BLOCK_SIZE < max_read - read ? BLOCK_SIZE : max_read - read;
        printf("DEBUG wfs_read: copying %zu bytes into output buffer\n",
               to_read);
        printf("DEBUG wfs_read: reading block: %s\n", data);
        memcpy(&buf[read], data, to_read);
        read += to_read;
    }
    timespec_get(&inode->atime, TIME_UTC);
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
    int get_inode_err = get_inode_from_path(path, &inode);
    if (get_inode_err) {
        return get_inode_err;
    }

    size_t written = 0;
    while (written < len) {
        char* data = data_offset(inode, written + off, 1);
        if (!data) {
            return wfs_error;
        }
        size_t to_write =
          len - written > BLOCK_SIZE ? BLOCK_SIZE : len - written;
        memcpy(data, &buf[written], to_write);
        written += to_write;
        inode->size = MAX(off + written, inode->size);
    }
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    inode->ctime = ts;
    inode->mtime = ts;
    return written;
}
int
wfs_readdir(const char* path,
            void* buf,
            fuse_fill_dir_t filler,
            off_t off,
            struct fuse_file_info* fi)
{
    (void)fi; /* TODO */
    printf("wfs_readdir: %s\n", path);
    struct wfs_inode* node;
    pid_t proc = fuse_get_context()->pid;
    printf("DEBUG: calling pid=%d\n", proc);
    char command_path[256] = { 0 };
    snprintf(command_path, 256, "/proc/%d/comm", proc);
    FILE* fd = Fopen(command_path, "r");
    char command_name[256] = { 0 };
    size_t read = fread(command_name, 1, 256, fd);
    printf("DEBUG: read %zu bytes from %s\n", read, command_path);
    command_name[255] = '\0'; // safety
    int color_coded = 0;
    printf("DEBUG: command name=%s\n", command_name);
    if (!strcmp("ls\n", command_name)) {
        printf("DEBUG: set color coded\n");
        color_coded = 1;
    }

    int err = get_inode_from_path(path, &node);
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
            if (!dirs[j].num) {
                continue;
            }
            struct wfs_inode* inode = &root[dirs[j].num];
            struct stat st;
            memset(&st, 0, sizeof(st));
            mapattr(inode, &st);
            char name_out[MAX_NAME + 9] = { 0 };
            if (color_coded) {
                printf("DEBUG: color coded\n");
                const wfs_color_info* info = wfs_color_from_code(inode->color);
                snprintf(name_out,
                         MAX_NAME + 9,
                         "%s%s%s",
                         info->ansi,
                         dirs[j].name,
                         inode->color ? "\033[0m" : "");
                printf("DEBUG: name output: %s\n", name_out);
            } else {
                printf("DEBUG: not color coded\n");
                strncpy(name_out, dirs[j].name, MAX_NAME);
                printf("DEBUG: name output: %s\n", name_out);
            }
            int fill_err = filler(buf, name_out, &st, 0);
            if (fill_err) {
                return -ENOMEM;
            }
        }
    }
    return 0;
}

static int
do_unlink(struct wfs_inode* d_inode, const char* name)
{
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
            if (dir_entries[j].num && !strcmp(name, dir_entries[j].name)) {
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
    assert(f_inode->nlinks);
    remove_dentry(d_inode, f_inode->num);
    if (!f_inode->nlinks) {
        free_inode(f_inode);
    }
    return 0;
}

int
wfs_unlink(const char* path)
{
    printf("wfs_unlink: %s\n", path);
    const char* name = path;
    char* prefix = prefix_from(path, &name);
    struct wfs_inode* d_inode;
    int err = get_inode_from_path(prefix, &d_inode);
    free(prefix);
    if (err) {
        return err;
    }
    return do_unlink(d_inode, name);
}
int
wfs_rmdir(const char* path)
{
    /* TODO */
    printf("wfs_rmdir: %s\n", path);
    struct wfs_inode* d_inode;
    int err = get_inode_from_path(path, &d_inode);
    if (err) {
        return err;
    }
    if (!(d_inode->mode & S_IFDIR)) {
        return -ENOTDIR;
    }
    for (size_t i = 0; i < N_BLOCKS; i++) {
        off_t offset = d_inode->blocks[i];
        if (!offset) {
            continue;
        }
        struct wfs_dentry* dentries =
          (struct wfs_dentry*)((char*)mregion + offset);
        for (size_t j = 0; j < DIR_PER_BLOCK; j++) {
            if (!dentries[j].num) {
                continue;
            }
            struct wfs_inode* inode = retrieve_inode(dentries[j].num);
            assert(inode->nlinks);
            inode->nlinks--;
            if (!inode->nlinks) {
                free_inode(inode);
            }
        }
    }
    const char* name;
    char* prefix = prefix_from(path, &name);
    struct wfs_inode* parent_inode;
    err = get_inode_from_path(prefix, &parent_inode);
    free(prefix);
    if (err) {
        return err;
    }
    remove_dentry(parent_inode, d_inode->num);
    free_inode(d_inode);
    return 0;
}

int
wfs_statfs(const char* path, struct statvfs* st)
{
    printf("wfs_statfs: %s\n", path);
    struct wfs_sb* sb = get_super();
    st->f_bsize = BLOCK_SIZE;
    st->f_frsize = BLOCK_SIZE;
    st->f_blocks = sb->num_data_blocks;
    st->f_bfree = available_blocks();
    st->f_files = sb->num_inodes;
    st->f_ffree = available_inodes();

    return 0;
}

/* TODO PART 4: xattr user.color + colored names when process name == "ls" */
int
wfs_setxattr(const char* path,
             const char* name,
             const char* value,
             size_t size,
             int flags)
{
    (void)flags;
    char value_cpy[32] = { 0 };
    strncpy(value_cpy, value, size);
    printf("wfs_setxattr: %s, %s=%s\n", path, name, value_cpy);
    if (!strcmp("user.color", name)) {
        uint8_t code;
        int success = parse_color_name(value_cpy, &code);
        if (!success) {
            return -EINVAL;
        }
        struct wfs_inode* inode;
        int err = get_inode_from_path(path, &inode);
        if (err) {
            return err;
        }
        printf("DEBUG: [inode=%d color=%d size=%zu]\n", inode->num, code, size);
        inode->color = code;
        timespec_get(&inode->ctime, TIME_UTC);

        return 0;
    } else {
        return -ENOTSUP;
    }
}
int
wfs_getxattr(const char* path, const char* name, char* value, size_t size)
{
    printf("wfs_getxattr: %s, %s\n", path, name);
    if (!strcmp("user.color", name)) {
        struct wfs_inode* inode;
        int err = get_inode_from_path(path, &inode);
        if (err) {
            return err;
        }
        const wfs_color_info* info = wfs_color_from_code(inode->color);
        printf("DEBUG: [inode=%d colorcode=%d colorname=%s size=%zu]\n",
               inode->num,
               inode->color,
               info->name,
               size);
        size_t to_copy = strlen(info->name) + 1;
        if (to_copy > size) {
            errno = ERANGE;
            return -1;
        }
        strcpy(value, info->name);
        printf("DEBUG: output value=%s\n", value);
        return to_copy;
    } else {
        return -ENOTSUP;
    }
}
int
wfs_removexattr(const char* path, const char* name)
{
    printf("wfs_removexatrr: %s, %s\n", path, name);
    if (!strcmp(name, "user.color")) {
        struct wfs_inode* inode;
        int err = get_inode_from_path(path, &inode);
        if (err) {
            return err;
        }
        inode->color = WFS_COLOR_NONE;
        timespec_get(&inode->ctime, TIME_UTC);
        return 0;
    } else {
        return -ENOTSUP;
    }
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
