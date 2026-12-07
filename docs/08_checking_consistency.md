# Chapter 08: Checking Consistency

Each operation in `minifs` changes several blocks: creating a file writes the inode bitmap, the inode, the parent directory's block, and the superblock. If the machine loses power between two of those writes, the disk holds a state no operation ever meant to create. Before journaling, every Unix file system dealt with this the same way: after an unclean shutdown, a program checked the whole structure and repaired what it found. For ext2 that program is `e2fsck`. `minifs fsck` performs the same checks, and reports instead of repairing.

## The invariants

A consistent file system satisfies all of these at once:

- Every inode reachable from the root is marked used in the inode bitmap, and every inode marked used is reachable.
- Every block an inode points to (data or index) is marked used, no block is pointed to twice, and every block marked used is either metadata or pointed to.
- An inode's link count equals the number of directory entries that name it.
- Each directory's `.` names itself, and its `..` names its parent. No directory is reachable by two paths.
- No inode has blocks past its end, and its block count matches the blocks it points to.
- The superblock's free counts match the bitmaps.

## How the check works

`fsck` reads every directory, breadth first from the root, counting the entries that name each inode and marking every block of every inode it reaches:

```c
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
```

A file reached through a second hard link is counted again (its link count must match) but its blocks are marked only once. A directory reached twice is a problem in itself.

When the walk is done, two sweeps compare what was found with what the bitmaps and inodes claim:

```c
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
```

## What each problem means

Most problems are the trace of an interrupted operation, and each has a standard repair:

| Problem | Likely cause | e2fsck's repair |
|---------|--------------|-----------------|
| block marked in use, nothing points to it | stopped while freeing a file's blocks | mark it free |
| block in use, marked free | stopped while allocating | mark it used |
| inode allocated, not in any directory | stopped between allocating an inode and adding its entry | put it in `lost+found` |
| link count differs from entries | stopped between changing an entry and the count | set the count |
| superblock free counts wrong | almost any interruption | recount |
| block used twice | real corruption | copy the block for each owner |

The integration test damages an image on purpose, marking a file's inode free in the bitmap, and checks that `fsck` notices; the unit test also clears a block's bit and corrupts a link count.

## Why journaling replaced this

`fsck` reads every inode and every directory, so its time grows with the size of the disk. On the disks of the 2000s that meant many minutes, sometimes hours, after every crash, before the machine could boot. Ext3 added a *journal*: before changing the file system, it writes the blocks of the change to a log, and only then to their places. After a crash, it replays or discards the last few log entries, which takes seconds whatever the disk size. It is the same idea as the rollback journal of [btree-store-c](https://github.com/implement-from-scratch/btree-store-c), turned around: btree-store-c saves the old pages, ext3 writes the new ones first. `fsck` still exists, for corruption that no journal prevents: bad hardware, and bugs.
