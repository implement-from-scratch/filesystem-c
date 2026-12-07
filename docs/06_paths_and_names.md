# Chapter 06: Paths and Names

## Walking a path

To find `/docs/hello.txt`, start at the root inode, look up `docs` in it, then `hello.txt` in that. Each step must be a directory, or the walk fails with `ENOTDIR`:

```c
static int
walk_path(fs_t *fs, const char *path, bool parent, uint32_t *ino, const char **name, size_t *len)
{
    if (path[0] != '/') {
        return -EINVAL;
    }
    uint32_t cur = ROOT_INO;
    const char *comp;
    size_t clen;
    const char *p = path;
    if (!next_component(&p, &comp, &clen)) {
        if (parent) {
            return -EINVAL; /* "/" has no parent entry to create or remove */
        }
        *ino = cur;
        return 0;
    }
    for (;;) {
        if (clen > NAME_MAX_LEN) {
            return -ENAMETOOLONG;
        }
        const char *rest = p;
        const char *next;
        size_t nlen;
        bool last = !next_component(&rest, &next, &nlen);
        if (last && parent) {
            *ino = cur;
            *name = comp;
            *len = clen;
            return 0;
        }
        int type = inode_type(fs, cur);
        if (type < 0) {
            return type;
        }
        if (type != TYPE_DIR) {
            return -ENOTDIR;
        }
        int rc = dir_lookup(fs, cur, comp, clen, &cur);
        if (rc != 0) {
            return rc;
        }
        if (last) {
            *ino = cur;
            return 0;
        }
        comp = next;
        clen = nlen;
        p = rest;
    }
}
```

Creating or removing a name needs the directory that holds (or will hold) it, not the thing itself, so the walk can stop one step early and return the last component's name. `.` and `..` need no special code at all: they are real entries in every directory, so `/docs/../docs/./hello.txt` works by following them like any other name.

Empty components are skipped, as in the kernel, so `//docs///hello.txt` is the same path. Names over 255 bytes are refused with `ENAMETOOLONG`.

## Creating

A new file is a new inode and an entry for it in its parent. A new directory needs more: its own `.` and `..` entries, and the link counts that go with them:

```c
    /* A directory starts with "." (itself) and ".." (its parent); both are
     * links: to it, and to the parent. */
    bool parent_linked = false;
    if (type == TYPE_DIR) {
        rc = dir_add(fs, (uint32_t)ino, ".", 1, (uint32_t)ino, TYPE_DIR);
        if (rc == 0) {
            rc = dir_add(fs, (uint32_t)ino, "..", 2, dir, TYPE_DIR);
        }
        if (rc == 0) {
            rc = add_links(fs, (uint32_t)ino, 1);
        }
        if (rc == 0 && (rc = add_links(fs, dir, 1)) == 0) {
            parent_linked = true;
```

A link count counts the directory entries that name an inode. A file's count is its number of names. A directory's count is 2 plus its number of subdirectories: its entry in its parent, its own `.`, and the `..` of each child. That is why in chapter 1 the root's count was 3 with one subdirectory, and why `rmdir` lowers the parent's count.

If the disk fills up part way through creating a directory (the inode allocated, but no block for its entries), `fs_create` undoes what it did, so that a failed operation leaves no trace. The unit test fills the disk, tries to create a directory, and checks that `fsck` still finds the file system clean.

## Removing

`unlink` removes a name. The inode loses one link, and only when the last link goes are its blocks and the inode itself freed:

```c
static int drop_link(fs_t *fs, uint32_t ino)
{
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    if (rc != 0) {
        return rc;
    }
    if (in.links <= 1) {
        return inode_free(fs, ino);
    }
    in.links--;
    return inode_put(fs, ino, &in);
}
```

A real kernel adds one more condition: the file must also not be open. A program can keep reading a file after its last name is gone, and the space is freed only when it closes it. `minifs` has no open files, since each command runs and exits.

`rmdir` removes only empty directories, ones holding nothing but `.` and `..`. Removing a full one would need a recursive walk and would orphan everything below if it were interrupted, so like the kernel, `minifs` leaves that to the program (`rm -r`).

## Hard links

`ln` adds another name for an existing file: a new entry with the same inode number, and one more link:

```c
    /* Hard links to directories would let the tree contain cycles. */
    int type = inode_type(fs, ino);
    if (type != TYPE_FILE) {
        return type < 0 ? type : -EPERM;
    }
    uint32_t dir;
    const char *name;
    size_t len;
    if ((rc = parent_of(fs, path, &dir, &name, &len)) != 0) {
        return rc;
    }
    if (is_dot(name, len)) {
        return -EEXIST;
    }
    rc = dir_add(fs, dir, name, len, ino, TYPE_FILE);
    return rc != 0 ? rc : add_links(fs, ino, 1);
```

Directories cannot be hard linked. With a second name, a directory could be its own descendant, `..` would be ambiguous, and a program walking the tree could loop forever. Symbolic links, which are files containing a path, have no such problem, because programs know not to follow them blindly; `minifs` does not implement them.
