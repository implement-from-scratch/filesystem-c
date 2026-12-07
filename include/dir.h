#ifndef DIR_H
#define DIR_H

#include "disk.h"

#include <stddef.h>
#include <stdint.h>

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

#define NAME_MAX_LEN 255

typedef struct {
    uint32_t ino;
    uint16_t rec_len;
    uint8_t name_len;
    uint8_t type;
} dirent_header_t;

/* Finds name in directory dir. Returns 0 and sets *ino, or -ENOENT. */
int dir_lookup(fs_t *fs, uint32_t dir, const char *name, size_t len, uint32_t *ino);

/* Adds an entry; -EEXIST if the name is taken, -ENAMETOOLONG, -ENOSPC. */
int dir_add(fs_t *fs, uint32_t dir, const char *name, size_t len, uint32_t ino, uint8_t type);

/* Removes the entry for name; -ENOENT if there is none. */
int dir_remove(fs_t *fs, uint32_t dir, const char *name, size_t len);

/* Whether dir holds anything but "." and "..": 1, 0, or a negative errno. */
int dir_has_entries(fs_t *fs, uint32_t dir);

/* Calls fn for every entry, in order. Stops at the first non-zero return
 * value and returns it. Damaged entries make it return -EIO. */
typedef int (*dir_fn)(void *ctx, const char *name, size_t len, uint32_t ino, uint8_t type);
int dir_iterate(fs_t *fs, uint32_t dir, dir_fn fn, void *ctx);

#endif /* DIR_H */
