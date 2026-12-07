#ifndef DISK_H
#define DISK_H

#include <stdbool.h>
#include <stdint.h>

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

#define BLOCK_SIZE 1024
#define FS_MAGIC 0x53465849u /* "IXFS" read as little-endian bytes */
#define ROOT_INO 1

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

typedef struct {
    int fd;
    superblock_t sb;
} fs_t;

/* Reads or writes one whole block. Return 0, or -EIO. */
int disk_read(fs_t *fs, uint32_t block, void *buf);
int disk_write(fs_t *fs, uint32_t block, const void *buf);
int sb_write(fs_t *fs);

/* Allocates a block (zeroed on disk) or an inode number. Return it, or
 * -ENOSPC when none is left (or -EIO). */
int64_t block_alloc(fs_t *fs);
int64_t inode_number_alloc(fs_t *fs);
int block_free(fs_t *fs, uint32_t block);
int inode_number_free(fs_t *fs, uint32_t ino);

/* Whether bit n of the bitmap starting at block start is set. */
int bitmap_get(fs_t *fs, uint32_t start, uint32_t n);

#endif /* DISK_H */
