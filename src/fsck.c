#include "fsck.h"

#include "dir.h"
#include "inode.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    fs_t *fs;
    FILE *out;
    int problems;
    uint8_t *block_used; /* per block: reached by the walk */
    uint32_t *refs;      /* per inode: directory entries naming it */
    uint8_t *seen;       /* per inode: its blocks were already counted */
    uint32_t *queue;     /* directories still to read, with their parents */
    uint32_t *queue_parent;
    uint32_t queue_len;
    uint32_t current_dir;
    uint32_t current_parent;
} check_t;

__attribute__((format(printf, 2, 3))) static void problem(check_t *ck, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(ck->out, fmt, ap);
    va_end(ap);
    fputc('\n', ck->out);
    ck->problems++;
}

/* Marks one block of inode ino as reached. */
static void use_block(check_t *ck, uint32_t ino, uint32_t b, uint32_t *count)
{
    const superblock_t *sb = &ck->fs->sb;
    if (b < sb->data_start || b >= sb->blocks) {
        problem(ck, "inode %u points to block %u, outside the data area", ino, b);
        return;
    }
    if (ck->block_used[b]) {
        problem(ck, "block %u is used twice (again by inode %u)", b, ino);
    }
    ck->block_used[b] = 1;
    (*count)++;
}

/* Marks an index block and the blocks it lists; first is the file block
 * number of its first entry, so blocks past the file's end are caught.
 * levels is 1 for an index block, 2 for a double index block. */
static int use_index(check_t *ck,
                     uint32_t ino,
                     uint32_t b,
                     int levels,
                     uint32_t first,
                     uint32_t limit,
                     uint32_t *count)
{
    use_block(ck, ino, b, count);
    if (b < ck->fs->sb.data_start || b >= ck->fs->sb.blocks) {
        return 0;
    }
    uint32_t ptrs[PTRS_PER_BLOCK];
    int rc = disk_read(ck->fs, b, ptrs);
    if (rc != 0) {
        return rc;
    }
    uint32_t span = levels == 2 ? PTRS_PER_BLOCK : 1;
    for (uint32_t i = 0; i < PTRS_PER_BLOCK; i++) {
        if (ptrs[i] == 0) {
            continue;
        }
        uint32_t n = first + i * span;
        if (n >= limit) {
            problem(ck, "inode %u has blocks past its end (file block %u)", ino, n);
        }
        if (levels == 2) {
            rc = use_index(ck, ino, ptrs[i], 1, n, limit, count);
            if (rc != 0) {
                return rc;
            }
        } else {
            use_block(ck, ino, ptrs[i], count);
        }
    }
    return 0;
}

/* Marks all blocks of an inode and checks its block count. */
static int use_inode_blocks(check_t *ck, uint32_t ino, const inode_t *in)
{
    uint32_t limit = (in->size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    uint32_t count = 0;
    for (uint32_t i = 0; i < NDIRECT; i++) {
        if (in->direct[i] != 0) {
            if (i >= limit) {
                problem(ck, "inode %u has blocks past its end (file block %u)", ino, i);
            }
            use_block(ck, ino, in->direct[i], &count);
        }
    }
    int rc = 0;
    if (in->indirect != 0) {
        rc = use_index(ck, ino, in->indirect, 1, NDIRECT, limit, &count);
    }
    if (rc == 0 && in->double_indirect != 0) {
        rc = use_index(ck, ino, in->double_indirect, 2, NDIRECT + PTRS_PER_BLOCK, limit, &count);
    }
    if (rc == 0 && count != in->blocks) {
        problem(ck, "inode %u says it has %u blocks, but points to %u", ino, in->blocks, count);
    }
    return rc;
}

static int check_entry(void *ctx, const char *name, size_t len, uint32_t ino, uint8_t type)
{
    check_t *ck = ctx;
    fs_t *fs = ck->fs;
    uint32_t dir = ck->current_dir;
    if (ino >= fs->sb.inodes) {
        problem(ck,
                "directory %u: entry '%.*s' names inode %u, which does not exist",
                dir,
                (int)len,
                name,
                ino);
        return 0;
    }
    ck->refs[ino]++;
    if (len == 1 && name[0] == '.') {
        if (ino != dir) {
            problem(ck, "directory %u: '.' names %u", dir, ino);
        }
        return 0;
    }
    if (len == 2 && name[0] == '.' && name[1] == '.') {
        if (ino != ck->current_parent) {
            problem(
                ck, "directory %u: '..' names %u, not its parent %u", dir, ino, ck->current_parent);
        }
        return 0;
    }
    int allocated = bitmap_get(fs, fs->sb.inode_bitmap, ino);
    if (allocated < 0) {
        return allocated;
    }
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    if (rc != 0) {
        return rc;
    }
    if (!allocated || in.type == 0) {
        problem(ck, "directory %u: entry '%.*s' names free inode %u", dir, (int)len, name, ino);
        return 0;
    }
    if (in.type != type) {
        problem(ck,
                "directory %u: entry '%.*s' has type %u, inode %u has type %u",
                dir,
                (int)len,
                name,
                type,
                ino,
                in.type);
    }
    if (ck->seen[ino]) {
        if (in.type == TYPE_DIR) {
            problem(ck, "directory %u is reachable twice", ino);
        }
        return 0; /* another link to a file already counted */
    }
    ck->seen[ino] = 1;
    if (in.type == TYPE_DIR) {
        ck->queue[ck->queue_len] = ino;
        ck->queue_parent[ck->queue_len] = dir;
        ck->queue_len++;
    }
    return use_inode_blocks(ck, ino, &in);
}

static int run(check_t *ck)
{
    fs_t *fs = ck->fs;
    const superblock_t *sb = &fs->sb;
    for (uint32_t b = 0; b < sb->data_start; b++) {
        ck->block_used[b] = 1; /* superblock, bitmaps, inode table */
    }
    /* Read every directory once, breadth first, starting at the root. */
    inode_t root;
    int rc = inode_get(fs, ROOT_INO, &root);
    if (rc != 0) {
        return rc;
    }
    if (root.type != TYPE_DIR) {
        problem(ck, "the root inode is not a directory");
        return 0;
    }
    ck->seen[ROOT_INO] = 1;
    if ((rc = use_inode_blocks(ck, ROOT_INO, &root)) != 0) {
        return rc;
    }
    ck->queue[0] = ROOT_INO;
    ck->queue_parent[0] = ROOT_INO; /* the root's ".." is itself */
    ck->queue_len = 1;
    for (uint32_t i = 0; i < ck->queue_len; i++) {
        ck->current_dir = ck->queue[i];
        ck->current_parent = ck->queue_parent[i];
        rc = dir_iterate(fs, ck->current_dir, check_entry, ck);
        if (rc == -EIO) {
            problem(ck, "directory %u: damaged entries", ck->current_dir);
        } else if (rc < 0) {
            return rc;
        }
    }

    /* Every inode: reachable exactly when it is allocated, and with as many
     * links as entries name it. */
    uint32_t free_inodes = 0;
    for (uint32_t ino = 1; ino < sb->inodes; ino++) {
        int allocated = bitmap_get(fs, sb->inode_bitmap, ino);
        if (allocated < 0) {
            return allocated;
        }
        free_inodes += allocated ? 0 : 1;
        if (allocated && !ck->seen[ino]) {
            problem(ck, "inode %u is allocated but not in any directory", ino);
        }
        if (!ck->seen[ino]) {
            continue;
        }
        inode_t in;
        if ((rc = inode_get(fs, ino, &in)) != 0) {
            return rc;
        }
        if (in.links != ck->refs[ino]) {
            problem(ck,
                    "inode %u has link count %u, but %u entries name it",
                    ino,
                    in.links,
                    ck->refs[ino]);
        }
    }
    /* Every block: in use exactly when the bitmap says so. */
    uint32_t free_blocks = 0;
    for (uint32_t b = 0; b < sb->blocks; b++) {
        int marked = bitmap_get(fs, sb->block_bitmap, b);
        if (marked < 0) {
            return marked;
        }
        free_blocks += marked ? 0 : 1;
        if (marked && !ck->block_used[b]) {
            problem(ck, "block %u is marked in use, but nothing points to it", b);
        } else if (!marked && ck->block_used[b]) {
            problem(ck, "block %u is in use, but marked free", b);
        }
    }
    if (free_blocks != sb->free_blocks) {
        problem(ck, "superblock says %u free blocks, bitmap has %u", sb->free_blocks, free_blocks);
    }
    if (free_inodes != sb->free_inodes) {
        problem(ck, "superblock says %u free inodes, bitmap has %u", sb->free_inodes, free_inodes);
    }
    return 0;
}

int fsck(fs_t *fs, FILE *out)
{
    check_t ck = {.fs = fs, .out = out};
    ck.block_used = calloc(fs->sb.blocks, 1);
    ck.refs = calloc(fs->sb.inodes, sizeof(uint32_t));
    ck.seen = calloc(fs->sb.inodes, 1);
    ck.queue = calloc(fs->sb.inodes, sizeof(uint32_t));
    ck.queue_parent = calloc(fs->sb.inodes, sizeof(uint32_t));
    int rc = -ENOMEM;
    if (ck.block_used && ck.refs && ck.seen && ck.queue && ck.queue_parent) {
        rc = run(&ck);
    }
    free(ck.block_used);
    free(ck.refs);
    free(ck.seen);
    free(ck.queue);
    free(ck.queue_parent);
    return rc < 0 ? rc : ck.problems;
}
