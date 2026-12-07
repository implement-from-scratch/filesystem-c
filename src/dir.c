#include "dir.h"

#include "inode.h"

#include <errno.h>
#include <string.h>

#define HEADER ((uint16_t)sizeof(dirent_header_t))

/* The space an entry with a name of len bytes needs, rounded up to 4. */
static uint16_t entry_size(size_t len)
{
    return (uint16_t)((HEADER + len + 3) & ~(size_t)3);
}

static dirent_header_t header_at(const uint8_t *block, uint32_t off)
{
    dirent_header_t h;
    memcpy(&h, block + off, sizeof(h));
    return h;
}

static void put_header(uint8_t *block, uint32_t off, const dirent_header_t *h)
{
    memcpy(block + off, h, sizeof(*h));
}

/* Whether the entry at off is sane: within the block, aligned, long enough
 * for its name. A damaged image must give an error, not a crash. */
static bool entry_ok(const dirent_header_t *h, uint32_t off)
{
    return h->rec_len >= HEADER && h->rec_len % 4 == 0 && off + h->rec_len <= BLOCK_SIZE &&
           entry_size(h->name_len) <= h->rec_len;
}

/*
 * Walks every entry of every block. visit gets the block (which it may
 * change, then return 1 to have it written back), the entry's offset, and
 * the previous entry's offset (or -1). It returns 0 to go on, 1 to write
 * the block and stop, or a negative errno to stop.
 */
typedef int (*visit_fn)(void *ctx, uint8_t *block, uint32_t off, int64_t prev);

static int walk(fs_t *fs, uint32_t dir, visit_fn visit, void *ctx)
{
    inode_t in;
    int rc = inode_get(fs, dir, &in);
    if (rc != 0) {
        return rc;
    }
    if (in.type != TYPE_DIR) {
        return -ENOTDIR;
    }
    uint8_t block[BLOCK_SIZE];
    for (uint32_t n = 0; n < in.size / BLOCK_SIZE; n++) {
        int64_t b = inode_bmap(fs, &in, n, false);
        if (b <= 0) {
            return b < 0 ? (int)b : -EIO;
        }
        if ((rc = disk_read(fs, (uint32_t)b, block)) != 0) {
            return rc;
        }
        int64_t prev = -1;
        for (uint32_t off = 0; off < BLOCK_SIZE;) {
            dirent_header_t h = header_at(block, off);
            if (!entry_ok(&h, off)) {
                return -EIO;
            }
            rc = visit(ctx, block, off, prev);
            if (rc == 1) {
                return disk_write(fs, (uint32_t)b, block);
            }
            if (rc != 0) {
                return rc;
            }
            prev = off;
            off += h.rec_len;
        }
    }
    return 0;
}

typedef struct {
    const char *name;
    size_t len;
    uint32_t ino; /* found, or to add */
    uint8_t type;
    bool done;
    dir_fn fn;
    void *fn_ctx;
} op_t;

static bool name_is(const uint8_t *block, uint32_t off, const dirent_header_t *h, const op_t *op)
{
    return h->ino != 0 && h->name_len == op->len &&
           memcmp(block + off + HEADER, op->name, op->len) == 0;
}

static int visit_lookup(void *ctx, uint8_t *block, uint32_t off, int64_t prev)
{
    (void)prev;
    op_t *op = ctx;
    dirent_header_t h = header_at(block, off);
    if (name_is(block, off, &h, op)) {
        op->ino = h.ino;
        op->done = true;
        return 2; /* stop, nothing to write */
    }
    return 0;
}

int dir_lookup(fs_t *fs, uint32_t dir, const char *name, size_t len, uint32_t *ino)
{
    op_t op = {.name = name, .len = len};
    int rc = walk(fs, dir, visit_lookup, &op);
    if (rc < 0) {
        return rc;
    }
    if (!op.done) {
        return -ENOENT;
    }
    *ino = op.ino;
    return 0;
}

/* Puts the new entry in the first gap big enough: a free entry, or the
 * slack at the end of a used one, which is split off. */
static int visit_add(void *ctx, uint8_t *block, uint32_t off, int64_t prev)
{
    (void)prev;
    op_t *op = ctx;
    dirent_header_t h = header_at(block, off);
    uint16_t need = entry_size(op->len);
    uint16_t used = h.ino != 0 ? entry_size(h.name_len) : 0;
    if (h.rec_len - used < need) {
        return 0;
    }
    uint32_t at = off;
    uint16_t rec_len = h.rec_len;
    if (h.ino != 0) {
        h.rec_len = used; /* the old entry keeps what it needs */
        put_header(block, off, &h);
        at = off + used;
        rec_len = (uint16_t)(rec_len - used);
    }
    dirent_header_t e = {
        .ino = op->ino, .rec_len = rec_len, .name_len = (uint8_t)op->len, .type = op->type};
    put_header(block, at, &e);
    memcpy(block + at + HEADER, op->name, op->len);
    op->done = true;
    return 1;
}

int dir_add(fs_t *fs, uint32_t dir, const char *name, size_t len, uint32_t ino, uint8_t type)
{
    if (len == 0 || len > NAME_MAX_LEN) {
        return len == 0 ? -ENOENT : -ENAMETOOLONG;
    }
    uint32_t existing;
    int rc = dir_lookup(fs, dir, name, len, &existing);
    if (rc == 0) {
        return -EEXIST;
    }
    if (rc != -ENOENT) {
        return rc;
    }
    op_t op = {.name = name, .len = len, .ino = ino, .type = type};
    rc = walk(fs, dir, visit_add, &op);
    if (rc < 0 || op.done) {
        return rc < 0 ? rc : 0;
    }
    /* No room: append a block holding just this entry. */
    uint8_t block[BLOCK_SIZE];
    memset(block, 0, sizeof(block));
    dirent_header_t e = {.ino = ino, .rec_len = BLOCK_SIZE, .name_len = (uint8_t)len, .type = type};
    put_header(block, 0, &e);
    memcpy(block + HEADER, name, len);
    inode_t in;
    if ((rc = inode_get(fs, dir, &in)) != 0) {
        return rc;
    }
    ssize_t n = inode_write(fs, dir, &in, in.size, block, BLOCK_SIZE);
    if (n < 0) {
        return (int)n;
    }
    return n == BLOCK_SIZE ? 0 : -ENOSPC;
}

static int visit_remove(void *ctx, uint8_t *block, uint32_t off, int64_t prev)
{
    op_t *op = ctx;
    dirent_header_t h = header_at(block, off);
    if (!name_is(block, off, &h, op)) {
        return 0;
    }
    if (prev < 0) {
        h.ino = 0; /* the first entry of a block: just mark it free */
        put_header(block, off, &h);
    } else {
        dirent_header_t p = header_at(block, (uint32_t)prev);
        p.rec_len = (uint16_t)(p.rec_len + h.rec_len); /* the previous entry absorbs it */
        put_header(block, (uint32_t)prev, &p);
    }
    op->done = true;
    return 1;
}

int dir_remove(fs_t *fs, uint32_t dir, const char *name, size_t len)
{
    op_t op = {.name = name, .len = len};
    int rc = walk(fs, dir, visit_remove, &op);
    if (rc < 0) {
        return rc;
    }
    return op.done ? 0 : -ENOENT;
}

static int visit_iterate(void *ctx, uint8_t *block, uint32_t off, int64_t prev)
{
    (void)prev;
    op_t *op = ctx;
    dirent_header_t h = header_at(block, off);
    if (h.ino == 0) {
        return 0;
    }
    int rc = op->fn(op->fn_ctx, (const char *)block + off + HEADER, h.name_len, h.ino, h.type);
    return rc == 1 ? 2 : rc; /* 1 would mean "write the block" to walk */
}

int dir_iterate(fs_t *fs, uint32_t dir, dir_fn fn, void *ctx)
{
    op_t op = {.fn = fn, .fn_ctx = ctx};
    return walk(fs, dir, visit_iterate, &op);
}

static int count_entry(void *ctx, const char *name, size_t len, uint32_t ino, uint8_t type)
{
    (void)ino;
    (void)type;
    bool dot = (len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.');
    if (!dot) {
        *(int *)ctx = 1;
        return 2; /* found one: stop */
    }
    return 0;
}

int dir_has_entries(fs_t *fs, uint32_t dir)
{
    int found = 0;
    int rc = dir_iterate(fs, dir, count_entry, &found);
    return rc < 0 ? rc : found;
}
