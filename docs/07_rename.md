# Chapter 07: Rename

`rename` looks like the simplest operation and is the hardest to get right. It must handle files and directories, a target that already exists, and moves between directories, and it must never break the tree.

## The rules

```c
int fs_rename(fs_t *fs, const char *from, const char *to)
{
    uint32_t odir;
    uint32_t ndir;
    const char *oname;
    const char *nname;
    size_t olen;
    size_t nlen;
    uint32_t ino;
    int rc = parent_of(fs, from, &odir, &oname, &olen);
    if (rc == 0) {
        rc = dir_lookup(fs, odir, oname, olen, &ino);
    }
    if (rc == 0) {
        rc = parent_of(fs, to, &ndir, &nname, &nlen);
    }
    if (rc != 0) {
        return rc;
    }
    if (is_dot(oname, olen) || is_dot(nname, nlen)) {
        return -EINVAL;
    }
    int type = inode_type(fs, ino);
    if (type < 0) {
        return type;
    }
    /* A directory cannot move into itself or below itself: it would cut
     * itself off from the root. */
    if (type == TYPE_DIR && (rc = is_ancestor(fs, ino, ndir)) != 0) {
        return rc < 0 ? rc : -EINVAL;
    }
    /* Whatever has the new name is replaced, if it is the same kind. */
    uint32_t target;
    rc = dir_lookup(fs, ndir, nname, nlen, &target);
    if (rc == 0) {
        if (target == ino) {
            return 0; /* two names of one file: nothing to do */
        }
        int ttype = inode_type(fs, target);
        if (ttype < 0) {
            return ttype;
        }
        if (type == TYPE_DIR && ttype != TYPE_DIR) {
            return -ENOTDIR;
        }
        if (type != TYPE_DIR && ttype == TYPE_DIR) {
            return -EISDIR;
        }
        rc = ttype == TYPE_DIR ? remove_dir(fs, ndir, nname, nlen, target)
                               : dir_remove(fs, ndir, nname, nlen);
        if (rc == 0 && ttype != TYPE_DIR) {
            rc = drop_link(fs, target);
        }
    } else if (rc == -ENOENT) {
        rc = 0;
    }
    /* The new name first, then the old one goes: if the program stopped
     * in between, the file would have two names rather than none. */
    if (rc == 0) {
        rc = dir_add(fs, ndir, nname, nlen, ino, (uint8_t)type);
    }
    if (rc == 0) {
        rc = dir_remove(fs, odir, oname, olen);
    }
    /* A directory that changed parents must point its ".." at the new one,
     * and the link counts of the two parents change with it. */
    if (rc == 0 && type == TYPE_DIR && odir != ndir) {
        rc = dir_remove(fs, ino, "..", 2);
        if (rc == 0) {
            rc = dir_add(fs, ino, "..", 2, ndir, TYPE_DIR);
        }
        if (rc == 0) {
            rc = add_links(fs, odir, -1);
        }
        if (rc == 0) {
            rc = add_links(fs, ndir, 1);
        }
    }
    return rc;
}
```

In order:

1. Neither name may be `.` or `..`.
2. A directory may not move into itself or anything below it. `mv /a /a/b/c` would detach `/a` from the root: nothing could reach it any more, and its `..` chain would be a loop. `is_ancestor` walks up from the destination through `..` entries; if it meets the directory being moved before it reaches the root, the move is refused with `EINVAL`.
3. If the new name exists, it is replaced, but only by the same kind of thing: a file by a file, a directory by a directory, and that directory must be empty. Renaming one name of a file onto another name of the same file does nothing.
4. The new entry is added, then the old one removed.
5. A directory that moved to another parent gets its `..` changed, and the two parents' link counts change by one each.

## Order of operations

Step 4 adds before it removes. If the program stopped in between, the file would have two names but a link count of one, which `fsck` reports, and nothing would be lost. In the opposite order, a stop in between would leave the file with no name at all: still allocated, unreachable, its data effectively gone.

This kind of reasoning, about what state each intermediate step leaves on disk, is the whole problem of crash consistency. Ext2 was designed so that most single interruptions leave damage `fsck` can find and repair, and [the next chapter](./08_checking_consistency.md) is about finding it.

## Atomicity

POSIX promises more than `minifs` delivers: `rename` must be atomic, so that another program looking at the new name sees either the old file or the new one, never nothing. Programs rely on it to replace a file safely: write the new contents to a temporary file, then rename it over the old one. A kernel file system keeps that promise with locks against other processes, and with a journal against crashes.
