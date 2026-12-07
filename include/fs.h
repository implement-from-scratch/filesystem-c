#ifndef FS_H
#define FS_H

#include "dir.h"
#include "disk.h"
#include "inode.h"

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/*
 * The file system's operations, by path. Paths are absolute ("/a/b");
 * empty components are ignored, and "." and ".." are ordinary directory
 * entries. Every function returns 0 (or a count) on success and a
 * negative errno on failure, as the kernel's do: -ENOENT, -EEXIST,
 * -ENOTDIR, -EISDIR, -ENOTEMPTY, -ENOSPC, -ENAMETOOLONG, -EINVAL, -EFBIG.
 */

/* Creates an empty file system in path, blocks blocks long. */
int fs_mkfs(const char *path, uint32_t blocks, uint32_t inodes);

int fs_open(fs_t *fs, const char *path);
void fs_close(fs_t *fs);

int fs_lookup(fs_t *fs, const char *path, uint32_t *ino);

/* Creates a file or directory (type TYPE_FILE or TYPE_DIR). */
int fs_create(fs_t *fs, const char *path, uint16_t type, uint32_t *ino);

int fs_unlink(fs_t *fs, const char *path); /* a file name; the file goes with its last name */
int fs_rmdir(fs_t *fs, const char *path);  /* an empty directory */
int fs_link(fs_t *fs, const char *existing, const char *path);
int fs_rename(fs_t *fs, const char *from, const char *to);

ssize_t fs_read(fs_t *fs, uint32_t ino, uint32_t off, void *buf, size_t len);
ssize_t fs_write(fs_t *fs, uint32_t ino, uint32_t off, const void *buf, size_t len);
int fs_truncate(fs_t *fs, uint32_t ino, uint32_t size);

#endif /* FS_H */
