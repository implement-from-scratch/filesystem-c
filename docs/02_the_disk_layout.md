# Chapter 02: The Disk Layout

Before a file system can be used, `mkfs` divides the disk into areas, each holding one kind of thing, and writes down where they are:

```c
/*
 * The disk is a file (an "image") divided into 1 KiB blocks:
 *
 *   block 0            superblock: the sizes and where everything is
 *   block_bitmap ...   one bit per block: 1 = in use
 *   inode_bitmap ...   one bit per inode: 1 = in use
 *   inode_table ...    the inodes, 8 per block (128 bytes each)
 *   data_start ...     file contents, directory entries, index blocks
 *
 * On-disk structures are written as they are laid out in memory, so the
 * format is little-endian, as on x86-64 and arm64.
 */
```

## The superblock

Block 0 holds the *superblock*, the description of everything else:

```c
typedef struct {
    uint32_t magic;
    uint32_t blocks;       /* in the image */
    uint32_t inodes;       /* inode 0 is never used: 0 means "no inode" */
    uint32_t block_bitmap; /* first block of each area */
    uint32_t inode_bitmap;
    uint32_t inode_table;
    uint32_t data_start;
    uint32_t free_blocks;
    uint32_t free_inodes;
} superblock_t;
```

`fs_open` reads it first and checks that it makes sense: the magic number identifies a `minifs` image, and the image's size must match the block count. A file that fails the checks is refused rather than misread.

## Sizing the areas

`mkfs` computes the areas from the number of blocks and inodes:

```c
    sb->magic = FS_MAGIC;
    sb->blocks = blocks;
    sb->inodes = inodes;
    sb->block_bitmap = 1;
    sb->inode_bitmap = sb->block_bitmap + div_up(blocks, BLOCK_SIZE * 8);
    sb->inode_table = sb->inode_bitmap + div_up(inodes, BLOCK_SIZE * 8);
    sb->data_start = sb->inode_table + inodes / INODES_PER_BLOCK;
```

For the 1,024-block image in chapter 1, with the default of one inode per four blocks:

```text
block 0        superblock
block 1        block bitmap   (1,024 bits; one block holds 8,192)
block 2        inode bitmap   (256 bits)
blocks 3-34    inode table    (256 inodes x 128 bytes = 32 blocks)
blocks 35-1023 data           (989 blocks)
```

The number of inodes is fixed when the file system is made. A disk full of tiny files can run out of inodes while it still has free blocks, which is why `df` reports both, and why `mkfs.ext4` has options to choose the ratio.

## Bitmaps

A bitmap has one bit per block (or inode): 1 for in use, 0 for free. Allocating is a search for a zero bit:

```c
/* Finds the first clear bit among the first count bits of a bitmap, sets
 * it, and returns its number. A whole byte of ones is skipped at once. */
static int64_t bitmap_alloc(fs_t *fs, uint32_t start, uint32_t count)
{
    uint8_t block[BLOCK_SIZE];
    for (uint32_t base = 0; base < count; base += BITS_PER_BLOCK) {
        uint32_t b = start + base / BITS_PER_BLOCK;
        int rc = disk_read(fs, b, block);
        if (rc != 0) {
            return rc;
        }
        for (uint32_t byte = 0; byte < BLOCK_SIZE; byte++) {
            if (block[byte] == 0xff) {
                continue;
            }
            for (int bit = 0; bit < 8; bit++) {
                uint32_t n = base + byte * 8 + (uint32_t)bit;
                if (n >= count) {
                    return -ENOSPC;
                }
                if (!(block[byte] & (1u << bit))) {
                    block[byte] |= (uint8_t)(1u << bit);
                    rc = disk_write(fs, b, block);
                    return rc != 0 ? rc : (int64_t)n;
                }
            }
        }
    }
    return -ENOSPC;
}
```

A byte of all ones has no free bit, so whole bytes are skipped at once. A real file system goes further: ext4 remembers where it last allocated, and tries to place a file's blocks next to each other, because reading neighboring blocks is much faster on a spinning disk and still helps on an SSD.

`block_alloc` adds two duties to finding the bit: it keeps the superblock's free count in step, and it fills the new block with zeros:

```c
int64_t block_alloc(fs_t *fs)
{
    if (fs->sb.free_blocks == 0) {
        return -ENOSPC;
    }
    int64_t b = bitmap_alloc(fs, fs->sb.block_bitmap, fs->sb.blocks);
    if (b < 0) {
        return b;
    }
    /* A new block starts as zeros: a fresh index block must hold no
     * pointers, and a file must not show a deleted file's old data. */
    uint8_t zero[BLOCK_SIZE];
    memset(zero, 0, sizeof(zero));
    int rc = disk_write(fs, (uint32_t)b, zero);
    if (rc != 0) {
        return rc;
    }
    fs->sb.free_blocks--;
    rc = sb_write(fs);
    return rc != 0 ? rc : b;
}
```

The zeros matter twice. A new index block (chapter 3) must contain no pointers, or the file would appear to own whatever blocks the garbage points at. And a new data block must not show the next file what the previous one stored there: a file system that hands out unzeroed blocks leaks data between users.

## A bug the tests caught

`mkfs` first marked the metadata blocks as used by allocating them with `block_alloc`, one after another, from block 0 up. The unit test failed at once. The second block allocated is block 1, the block bitmap itself, and `block_alloc` zeroes every block it hands out, so it erased the bits it had just set. Now `mkfs` writes the bitmap directly:

```c
    /* Mark the metadata blocks in use. (Not through block_alloc, which
     * zeroes each block it hands out: one of them is the bitmap itself.) */
    uint8_t bits[BLOCK_SIZE];
    for (uint32_t bb = 0; rc == 0 && sb->block_bitmap + bb < sb->inode_bitmap; bb++) {
        memset(bits, 0, sizeof(bits));
        for (uint32_t n = bb * BLOCK_SIZE * 8; n < sb->data_start && n < (bb + 1) * BLOCK_SIZE * 8;
             n++) {
            uint32_t bit = n % (BLOCK_SIZE * 8);
            bits[bit / 8] |= (uint8_t)(1u << (bit % 8));
        }
        rc = disk_write(&fs, sb->block_bitmap + bb, bits);
    }
    sb->free_blocks = blocks - sb->data_start;
```

Inode 0 is marked used as well, so that 0 can mean "no inode" in a directory entry, and inode 1 becomes the root directory, whose `..` entry names itself.
