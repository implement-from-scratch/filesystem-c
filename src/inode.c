#include "inode.h"

#include <errno.h>
#include <string.h>

/* Where inode ino lives: a block of the inode table and a slot in it. */
static int locate(fs_t *fs, uint32_t ino, uint32_t *block, uint32_t *slot)
{
    if (ino == 0 || ino >= fs->sb.inodes) {
        return -EIO;
    }
    *block = fs->sb.inode_table + ino / INODES_PER_BLOCK;
    *slot = ino % INODES_PER_BLOCK;
    return 0;
}

int inode_get(fs_t *fs, uint32_t ino, inode_t *out)
{
    uint8_t buf[BLOCK_SIZE];
    uint32_t block;
    uint32_t slot;
    int rc = locate(fs, ino, &block, &slot);
    if (rc == 0) {
        rc = disk_read(fs, block, buf);
    }
    if (rc == 0) {
        memcpy(out, buf + slot * sizeof(inode_t), sizeof(inode_t));
    }
    return rc;
}

int inode_put(fs_t *fs, uint32_t ino, const inode_t *in)
{
    uint8_t buf[BLOCK_SIZE];
    uint32_t block;
    uint32_t slot;
    int rc = locate(fs, ino, &block, &slot);
    if (rc == 0) {
        rc = disk_read(fs, block, buf);
    }
    if (rc == 0) {
        memcpy(buf + slot * sizeof(inode_t), in, sizeof(inode_t));
        rc = disk_write(fs, block, buf);
    }
    return rc;
}

int64_t inode_alloc(fs_t *fs, uint16_t type)
{
    int64_t ino = inode_number_alloc(fs);
    if (ino < 0) {
        return ino;
    }
    inode_t in;
    memset(&in, 0, sizeof(in));
    in.type = type;
    int rc = inode_put(fs, (uint32_t)ino, &in);
    return rc != 0 ? rc : ino;
}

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

ssize_t inode_read(fs_t *fs, const inode_t *in, uint32_t off, void *buf, size_t len)
{
    if (off >= in->size) {
        return 0;
    }
    if (len > in->size - off) {
        len = in->size - off;
    }
    inode_t copy = *in; /* bmap without alloc changes nothing, but takes a non-const inode */
    uint8_t block[BLOCK_SIZE];
    size_t done = 0;
    while (done < len) {
        uint32_t pos = off + (uint32_t)done;
        uint32_t within = pos % BLOCK_SIZE;
        size_t n = BLOCK_SIZE - within < len - done ? BLOCK_SIZE - within : len - done;
        int64_t b = inode_bmap(fs, &copy, pos / BLOCK_SIZE, false);
        if (b < 0) {
            return b;
        }
        if (b == 0) {
            memset((uint8_t *)buf + done, 0, n); /* a hole */
        } else {
            int rc = disk_read(fs, (uint32_t)b, block);
            if (rc != 0) {
                return rc;
            }
            memcpy((uint8_t *)buf + done, block + within, n);
        }
        done += n;
    }
    return (ssize_t)done;
}

ssize_t inode_write(fs_t *fs, uint32_t ino, inode_t *in, uint32_t off, const void *buf, size_t len)
{
    uint8_t block[BLOCK_SIZE];
    size_t done = 0;
    int rc = 0;
    while (done < len) {
        uint32_t pos = off + (uint32_t)done;
        uint32_t within = pos % BLOCK_SIZE;
        size_t n = BLOCK_SIZE - within < len - done ? BLOCK_SIZE - within : len - done;
        int64_t b = inode_bmap(fs, in, pos / BLOCK_SIZE, true);
        if (b < 0) {
            rc = (int)b;
            break;
        }
        /* A partial block keeps the bytes around the ones written. */
        if (n < BLOCK_SIZE && (rc = disk_read(fs, (uint32_t)b, block)) != 0) {
            break;
        }
        memcpy(block + within, (const uint8_t *)buf + done, n);
        if ((rc = disk_write(fs, (uint32_t)b, block)) != 0) {
            break;
        }
        done += n;
    }
    /* Whatever was written counts, even if the disk filled up part way. */
    if (done > 0 && off + done > in->size) {
        in->size = off + (uint32_t)done;
    }
    int put = inode_put(fs, ino, in);
    if (done == 0 && rc != 0) {
        return rc;
    }
    return put != 0 ? put : (ssize_t)done;
}

/* Frees entries start.. of the index block *slot; with start 0 the index
 * block itself goes too, and *slot becomes 0. */
static int free_index(fs_t *fs, inode_t *in, uint32_t *slot, uint32_t start)
{
    if (*slot == 0 || start >= PTRS_PER_BLOCK) {
        return 0;
    }
    uint32_t ptrs[PTRS_PER_BLOCK];
    int rc = disk_read(fs, *slot, ptrs);
    for (uint32_t i = start; rc == 0 && i < PTRS_PER_BLOCK; i++) {
        if (ptrs[i] != 0) {
            rc = block_free(fs, ptrs[i]);
            ptrs[i] = 0;
            in->blocks--;
        }
    }
    if (rc != 0) {
        return rc;
    }
    if (start == 0) {
        rc = block_free(fs, *slot);
        *slot = 0;
        in->blocks--;
        return rc;
    }
    return disk_write(fs, *slot, ptrs);
}

int inode_truncate(fs_t *fs, uint32_t ino, inode_t *in, uint32_t size)
{
    uint32_t keep = (uint32_t)(((uint64_t)size + BLOCK_SIZE - 1) / BLOCK_SIZE);
    int rc = 0;
    for (uint32_t i = keep; rc == 0 && i < NDIRECT; i++) {
        if (in->direct[i] != 0) {
            rc = block_free(fs, in->direct[i]);
            in->direct[i] = 0;
            in->blocks--;
        }
    }
    if (rc == 0) {
        rc = free_index(fs, in, &in->indirect, keep > NDIRECT ? keep - NDIRECT : 0);
    }
    uint32_t base = NDIRECT + PTRS_PER_BLOCK; /* the first block behind the double index */
    uint32_t start = keep > base ? keep - base : 0;
    if (rc == 0 && in->double_indirect != 0) {
        uint32_t mids[PTRS_PER_BLOCK];
        rc = disk_read(fs, in->double_indirect, mids);
        for (uint32_t j = 0; rc == 0 && j < PTRS_PER_BLOCK; j++) {
            uint32_t first = j * PTRS_PER_BLOCK; /* the first block behind mids[j] */
            if (mids[j] != 0 && start < first + PTRS_PER_BLOCK) {
                rc = free_index(fs, in, &mids[j], start > first ? start - first : 0);
            }
        }
        if (rc == 0 && start == 0) {
            rc = block_free(fs, in->double_indirect);
            in->double_indirect = 0;
            in->blocks--;
        } else if (rc == 0) {
            rc = disk_write(fs, in->double_indirect, mids);
        }
    }
    /* The rest of the last block must read as zeros if the file grows
     * again later, so clear what lies past the new end. */
    if (rc == 0 && size % BLOCK_SIZE != 0 && size < in->size) {
        int64_t b = inode_bmap(fs, in, size / BLOCK_SIZE, false);
        uint8_t block[BLOCK_SIZE];
        if (b > 0 && (rc = disk_read(fs, (uint32_t)b, block)) == 0) {
            memset(block + size % BLOCK_SIZE, 0, BLOCK_SIZE - size % BLOCK_SIZE);
            rc = disk_write(fs, (uint32_t)b, block);
        } else if (b < 0) {
            rc = (int)b;
        }
    }
    in->size = size;
    int put = inode_put(fs, ino, in);
    return rc != 0 ? rc : put;
}

int inode_free(fs_t *fs, uint32_t ino)
{
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    if (rc == 0) {
        rc = inode_truncate(fs, ino, &in, 0);
    }
    if (rc == 0) {
        memset(&in, 0, sizeof(in));
        rc = inode_put(fs, ino, &in);
    }
    if (rc == 0) {
        rc = inode_number_free(fs, ino);
    }
    return rc;
}
