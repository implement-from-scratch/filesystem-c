#include "disk.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

int disk_read(fs_t *fs, uint32_t block, void *buf)
{
    if (block >= fs->sb.blocks && fs->sb.blocks != 0) {
        return -EIO;
    }
    ssize_t n = pread(fs->fd, buf, BLOCK_SIZE, (off_t)block * BLOCK_SIZE);
    return n == BLOCK_SIZE ? 0 : -EIO;
}

int disk_write(fs_t *fs, uint32_t block, const void *buf)
{
    if (block >= fs->sb.blocks && fs->sb.blocks != 0) {
        return -EIO;
    }
    ssize_t n = pwrite(fs->fd, buf, BLOCK_SIZE, (off_t)block * BLOCK_SIZE);
    return n == BLOCK_SIZE ? 0 : -EIO;
}

int sb_write(fs_t *fs)
{
    uint8_t block[BLOCK_SIZE];
    memset(block, 0, sizeof(block));
    memcpy(block, &fs->sb, sizeof(fs->sb));
    return disk_write(fs, 0, block);
}

#define BITS_PER_BLOCK (BLOCK_SIZE * 8)

int bitmap_get(fs_t *fs, uint32_t start, uint32_t n)
{
    uint8_t block[BLOCK_SIZE];
    int rc = disk_read(fs, start + n / BITS_PER_BLOCK, block);
    if (rc != 0) {
        return rc;
    }
    uint32_t bit = n % BITS_PER_BLOCK;
    return (block[bit / 8] >> (bit % 8)) & 1;
}

static int bitmap_set(fs_t *fs, uint32_t start, uint32_t n, bool value)
{
    uint8_t block[BLOCK_SIZE];
    uint32_t b = start + n / BITS_PER_BLOCK;
    int rc = disk_read(fs, b, block);
    if (rc != 0) {
        return rc;
    }
    uint32_t bit = n % BITS_PER_BLOCK;
    if (value) {
        block[bit / 8] |= (uint8_t)(1u << (bit % 8));
    } else {
        block[bit / 8] &= (uint8_t) ~(1u << (bit % 8));
    }
    return disk_write(fs, b, block);
}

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

int block_free(fs_t *fs, uint32_t block)
{
    if (block < fs->sb.data_start || block >= fs->sb.blocks) {
        return -EIO; /* a pointer into metadata: the image is damaged */
    }
    int rc = bitmap_set(fs, fs->sb.block_bitmap, block, false);
    if (rc != 0) {
        return rc;
    }
    fs->sb.free_blocks++;
    return sb_write(fs);
}

int64_t inode_number_alloc(fs_t *fs)
{
    if (fs->sb.free_inodes == 0) {
        return -ENOSPC;
    }
    int64_t ino = bitmap_alloc(fs, fs->sb.inode_bitmap, fs->sb.inodes);
    if (ino < 0) {
        return ino;
    }
    fs->sb.free_inodes--;
    int rc = sb_write(fs);
    return rc != 0 ? rc : ino;
}

int inode_number_free(fs_t *fs, uint32_t ino)
{
    int rc = bitmap_set(fs, fs->sb.inode_bitmap, ino, false);
    if (rc != 0) {
        return rc;
    }
    fs->sb.free_inodes++;
    return sb_write(fs);
}
