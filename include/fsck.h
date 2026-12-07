#ifndef FSCK_H
#define FSCK_H

#include "disk.h"

#include <stdio.h>

/*
 * Checks a file system's consistency, as e2fsck does for ext2, without
 * changing it. Starting at the root, it finds every directory, file, and
 * block that is reachable, and compares what it found with the bitmaps,
 * the link counts, and the superblock's free counts. Each problem is
 * printed to out. Returns the number of problems (0: consistent), or a
 * negative errno if the check itself could not run.
 */
int fsck(fs_t *fs, FILE *out);

#endif /* FSCK_H */
