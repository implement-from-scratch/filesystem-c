#ifndef INODE_H
#define INODE_H

#include "disk.h"

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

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

#define NDIRECT 12
#define PTRS_PER_BLOCK (BLOCK_SIZE / 4)
#define MAX_FILE_BLOCKS (NDIRECT + PTRS_PER_BLOCK + PTRS_PER_BLOCK * PTRS_PER_BLOCK)

#define TYPE_FILE 1
#define TYPE_DIR 2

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

_Static_assert(sizeof(inode_t) == 128, "an inode is 128 bytes on disk");

#define INODES_PER_BLOCK (BLOCK_SIZE / (int)sizeof(inode_t))

int inode_get(fs_t *fs, uint32_t ino, inode_t *out);
int inode_put(fs_t *fs, uint32_t ino, const inode_t *in);

/* A new inode of the given type with no links. Returns its number, or
 * -ENOSPC. */
int64_t inode_alloc(fs_t *fs, uint16_t type);

/* Frees an inode and all its blocks. */
int inode_free(fs_t *fs, uint32_t ino);

/* The disk block holding block n of the file, allocating it (and any
 * index blocks on the way) if alloc is set. Returns 0 for a hole when not
 * allocating, -EFBIG past the largest file, or another negative errno. */
int64_t inode_bmap(fs_t *fs, inode_t *in, uint32_t n, bool alloc);

/* Reads or writes file data; the inode is updated (and written) by write.
 * Return the number of bytes transferred, or a negative errno. */
ssize_t inode_read(fs_t *fs, const inode_t *in, uint32_t off, void *buf, size_t len);
ssize_t inode_write(fs_t *fs, uint32_t ino, inode_t *in, uint32_t off, const void *buf, size_t len);

/* Sets the size, freeing blocks past the end. */
int inode_truncate(fs_t *fs, uint32_t ino, inode_t *in, uint32_t size);

#endif /* INODE_H */
