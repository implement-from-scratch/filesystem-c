# Chapter 04: Reading and Writing

## Reading

Reading copies bytes block by block. A read that starts in the middle of a block, or ends in one, copies only the part asked for:

```c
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
```

The read stops at the file's size, even if the last block has room for more: the bytes after the end are not part of the file.

## Writing

Writing is reading's mirror image, with two differences. Blocks are allocated as needed (`inode_bmap` with `alloc` set). And a write that covers only part of a block must first read the block, change the bytes in question, and write the whole block back, because the disk can only write whole blocks:

```c
        /* A partial block keeps the bytes around the ones written. */
        if (n < BLOCK_SIZE && (rc = disk_read(fs, (uint32_t)b, block)) != 0) {
            break;
        }
        memcpy(block + within, (const uint8_t *)buf + done, n);
        if ((rc = disk_write(fs, (uint32_t)b, block)) != 0) {
            break;
        }
        done += n;
```

This *read-modify-write* is why small writes in the middle of large files are slow on any file system, and why databases choose their page size to match the file system's block size.

When the disk fills up part way through, the bytes already written stay written, and the call reports how many there were, as `write(2)` does:

```c
    /* Whatever was written counts, even if the disk filled up part way. */
    if (done > 0 && off + done > in->size) {
        in->size = off + (uint32_t)done;
    }
    int put = inode_put(fs, ino, in);
    if (done == 0 && rc != 0) {
        return rc;
    }
    return put != 0 ? put : (ssize_t)done;
```

`minifs write` then reports the failure; the integration test writes 8 MiB to a 4 MiB disk and checks for "No space left on device".

## Truncating

`truncate` sets a file's size, which can mean freeing blocks. Every block at or past the new end goes, then any index block left with nothing below it:

```c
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
```

One subtle detail remains. When a file shrinks to a size in the middle of a block, that block stays, with the old data after the new end still in it. If the file later grows again (by truncating it larger, or writing past the end), those bytes would reappear, and they must read as zeros. So truncate clears them:

```c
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
```

The unit test checks exactly this: it truncates a file to 1,500 bytes, extends it to 3,000, and expects zeros from byte 1,500 on.

Deleting a file is truncating it to zero, then freeing its inode:

```c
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
```
