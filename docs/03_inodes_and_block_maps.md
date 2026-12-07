# Chapter 03: Inodes and Block Maps

An inode is 128 bytes, eight to a block of the inode table. Inode `n` is in block `inode_table + n / 8`, at slot `n % 8`:

```c
typedef struct {
    uint16_t type;   /* TYPE_FILE or TYPE_DIR; 0 for a free inode */
    uint16_t links;  /* directory entries that name this inode */
    uint32_t size;   /* bytes */
    uint32_t blocks; /* blocks allocated: data and index blocks */
    uint32_t direct[NDIRECT];
    uint32_t indirect;
    uint32_t double_indirect;
    uint8_t unused[60];
} inode_t;
```

## Finding a file's blocks

A file's data is in blocks anywhere on the disk, and the inode must say which, in order. Listing them all in the inode would make the inode as large as the largest file allows. Ext2's answer, used here, is a tree that is shallow for small files and deeper for large ones:

```c
/*
 * An inode describes one file or directory: its type, how many directory
 * entries name it, its size, and where its blocks are. The first 12 data
 * blocks are listed in the inode itself; after that, an index block holds
 * 256 more pointers, and a double index block points at 256 index blocks:
 *
 *   inode                  index block          data blocks
 *   +------------------+
 *   | direct[0..11]  --+--------------------->  blocks 0-11     (12 KiB)
 *   | indirect       --+--> [256 pointers] -->  blocks 12-267   (256 KiB)
 *   | double_indirect--+--> [256 pointers]
 *   +------------------+       |  ...
 *                              +--> [256 pointers] --> blocks 268-65803 (64 MiB)
 *
 * A pointer of 0 means the block was never written: it reads as zeros
 * (a "hole"), so a file can be larger than the space it uses.
 */
```

Most files are small, and for them the first 12 pointers suffice: reading any block takes no extra reads. A file up to 268 KiB needs one index block; larger ones a double index block and up to 256 index blocks below it. Three extra blocks out of 400 is the overhead for the 400 KiB file in the integration test.

`inode_bmap` turns a block number within the file into a block number on the disk, walking down the levels:

```c
int64_t inode_bmap(fs_t *fs, inode_t *in, uint32_t n, bool alloc)
{
    if (n < NDIRECT) {
        if (in->direct[n] == 0 && alloc) {
            int64_t b = block_alloc(fs);
            if (b < 0) {
                return b;
            }
            in->direct[n] = (uint32_t)b;
            in->blocks++;
        }
        return in->direct[n];
    }
    n -= NDIRECT;
    if (n < PTRS_PER_BLOCK) {
        return index_entry(fs, in, &in->indirect, n, alloc);
    }
    n -= PTRS_PER_BLOCK;
    if (n >= PTRS_PER_BLOCK * PTRS_PER_BLOCK) {
        return -EFBIG;
    }
    /* Two levels: the double index block's entry is an index block. */
    int64_t mid = index_entry(fs, in, &in->double_indirect, n / PTRS_PER_BLOCK, alloc);
    if (mid <= 0) {
        return mid;
    }
    uint32_t mid_slot = (uint32_t)mid;
    return index_entry(fs, in, &mid_slot, n % PTRS_PER_BLOCK, alloc);
}
```

With `alloc` set, every missing block on the way is created: the index blocks first, then the data block. Each level is handled by the same helper, which reads an index block and returns one of its entries:

```c
/*
 * Entry i of the index block that *slot points to. If *slot is 0 the index
 * block does not exist yet; with alloc set it is created (and *slot set,
 * so the caller must save whatever holds *slot). The same goes for the
 * entry itself.
 */
static int64_t index_entry(fs_t *fs, inode_t *in, uint32_t *slot, uint32_t i, bool alloc)
{
    if (*slot == 0) {
        if (!alloc) {
            return 0;
        }
        int64_t b = block_alloc(fs);
        if (b < 0) {
            return b;
        }
        *slot = (uint32_t)b;
        in->blocks++;
    }
    uint32_t ptrs[PTRS_PER_BLOCK];
    int rc = disk_read(fs, *slot, ptrs);
    if (rc != 0) {
        return rc;
    }
    if (ptrs[i] == 0 && alloc) {
        int64_t b = block_alloc(fs);
        if (b < 0) {
            return b;
        }
        ptrs[i] = (uint32_t)b;
        in->blocks++;
        rc = disk_write(fs, *slot, ptrs);
        if (rc != 0) {
            return rc;
        }
    }
    return ptrs[i];
}
```

The `blocks` field counts every block the inode owns, index blocks included, so `stat` shows 403 for the 400 KiB file and `fsck` can compare the count with what it finds.

## Holes

A pointer of 0 means "never written". Reading such a block returns zeros without touching the disk, and writing to it allocates it then. So a program can write one byte at offset 3,000,000 and get a file of 3,000,008 bytes that uses three blocks (the data block, a double index block, and an index block). From CI:

```text
ok:   a sparse file reads zeros in its hole and uses 3 blocks
```

Such *sparse* files are common: virtual machine disk images, database files, core dumps. `ls -s` and `du` show how many blocks a file really uses, which for a sparse file is less than its size suggests.

## The largest file

12 + 256 + 256 x 256 = 65,804 blocks, about 64 MiB. Ext2 adds a triple index, for 16 GiB files with 1 KiB blocks. Beyond the limit, `inode_bmap` returns `-EFBIG`, which `write` reports as "File too large".

Ext4 replaced the block map with *extents*: a list of runs, "blocks 1000 to 1999 of the file are disk blocks 50,000 to 50,999". A large file written in one go then needs a handful of extents instead of thousands of pointers, though a fragmented one still needs many.
