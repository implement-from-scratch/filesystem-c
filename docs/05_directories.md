# Chapter 05: Directories

A directory is a file whose contents are entries, each a name and an inode number. It uses the same inode, the same block map, and the same allocation as any file; only the code that reads it knows what the bytes mean.

```c
/*
 * A directory is a file whose blocks hold entries. Each entry names one
 * inode; its record length says where the next entry starts, and may be
 * longer than the entry needs, leaving room for another one:
 *
 *   one block (1024 bytes):
 *   +-------+----+---+----+------+-------+----+---+----+------+----------
 *   | ino 5 | 12 | 1 | D  | "."  | ino 1 | 12 | 2 | D  | ".." | ino 9 ...
 *   +-------+----+---+----+------+-------+----+---+----+------+----------
 *     u32    u16  u8  u8   name    rec_len name_len type
 *
 * An entry never crosses a block boundary, and the record lengths of a
 * block add up to exactly BLOCK_SIZE. A removed entry's space is given to
 * the entry before it; the first entry of a block is instead marked free
 * with inode 0.
 */
```

The record length is what makes the format flexible. Names have any length up to 255 bytes, so entries have different sizes, and the record length tells the reader where the next one starts. An entry's record may also be longer than the entry: the extra space is free, waiting for a new name.

## Walking the entries

Every directory operation walks the entries in the same way, so the walk is written once and given a *visitor* function for each operation:

```c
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
```

The walk trusts nothing it reads. A damaged or hostile image could hold a record length of 0 (the walk would never advance) or one that runs past the block (the reader would read past its buffer). Each entry is checked first:

```c
/* Whether the entry at off is sane: within the block, aligned, long enough
 * for its name. A damaged image must give an error, not a crash. */
static bool entry_ok(const dirent_header_t *h, uint32_t off)
{
    return h->rec_len >= HEADER && h->rec_len % 4 == 0 && off + h->rec_len <= BLOCK_SIZE &&
           entry_size(h->name_len) <= h->rec_len;
}
```

A failed check becomes `-EIO`, which `fsck` reports as damaged entries and every other command as an I/O error. Mounting a crafted image is a classic way to attack an operating system kernel, which is why Linux has a long history of bugs found by fuzzing exactly this kind of parsing code.

## Adding an entry

A new entry goes into the first gap big enough. A gap is either a free entry (inode 0) or the slack at the end of an entry whose record is longer than it needs, which is split in two:

```c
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
```

When no block has room, `dir_add` appends a block holding only the new entry, with a record length of the whole block. A directory never shrinks: like ext2, `minifs` leaves the blocks of a directory that once held many entries in place, half empty, until the directory is removed.

## Removing an entry

Removing an entry does not move anything. Its space is added to the previous entry's record, so the reader simply skips over it; the first entry of a block, which has no previous entry, is marked free with inode 0 instead:

```c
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
```

The unit test adds 100 entries with long names (four blocks' worth), removes every other one, and then adds a new entry: the directory's size does not change, because the new entry fits in space a removal left.

## Lookups are linear

Finding a name reads the directory's blocks from the start until it finds the name. For a directory of a few hundred entries that is a few blocks, and fast. For a directory of a million files it is hopeless, which is why ext3 added an optional hashed index ("htree") above the linear blocks, and ext4 enables it by default.
