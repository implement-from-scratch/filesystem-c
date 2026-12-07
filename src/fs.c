#include "fs.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#define MAX_FILE_SIZE ((uint64_t)MAX_FILE_BLOCKS * BLOCK_SIZE)

/* ---- creating and opening ------------------------------------------------- */

static uint32_t div_up(uint32_t a, uint32_t b)
{
    return (a + b - 1) / b;
}

int fs_mkfs(const char *path, uint32_t blocks, uint32_t inodes)
{
    if (blocks < 64 || inodes < 16 || inodes > blocks) {
        return -EINVAL;
    }
    inodes = div_up(inodes, INODES_PER_BLOCK) * INODES_PER_BLOCK; /* fill the last table block */
    fs_t fs = {.fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644)};
    if (fs.fd < 0) {
        return -errno;
    }
    superblock_t *sb = &fs.sb;
    sb->magic = FS_MAGIC;
    sb->blocks = blocks;
    sb->inodes = inodes;
    sb->block_bitmap = 1;
    sb->inode_bitmap = sb->block_bitmap + div_up(blocks, BLOCK_SIZE * 8);
    sb->inode_table = sb->inode_bitmap + div_up(inodes, BLOCK_SIZE * 8);
    sb->data_start = sb->inode_table + inodes / INODES_PER_BLOCK;
    int rc = sb->data_start + 8 > blocks ? -EINVAL : 0;
    /* Size the file, all zeros: every bitmap bit clear, every inode free. */
    if (rc == 0 && ftruncate(fs.fd, (off_t)blocks * BLOCK_SIZE) != 0) {
        rc = -errno;
    }
    /* Mark the metadata blocks in use. (Not through block_alloc, which
     * zeroes each block it hands out: one of them is the bitmap itself.) */
    uint8_t bits[BLOCK_SIZE];
    for (uint32_t bb = 0; rc == 0 && sb->block_bitmap + bb < sb->inode_bitmap; bb++) {
        memset(bits, 0, sizeof(bits));
        for (uint32_t n = bb * BLOCK_SIZE * 8; n < sb->data_start && n < (bb + 1) * BLOCK_SIZE * 8;
             n++) {
            uint32_t bit = n % (BLOCK_SIZE * 8);
            bits[bit / 8] |= (uint8_t)(1u << (bit % 8));
        }
        rc = disk_write(&fs, sb->block_bitmap + bb, bits);
    }
    sb->free_blocks = blocks - sb->data_start;
    sb->free_inodes = inodes;
    if (rc == 0) {
        rc = inode_number_alloc(&fs) == 0 ? 0 : -EIO; /* inode 0 means "none" */
    }
    /* The root directory, whose ".." is itself. */
    int64_t root = rc == 0 ? inode_alloc(&fs, TYPE_DIR) : rc;
    if (root != ROOT_INO) {
        rc = root < 0 ? (int)root : -EIO;
    }
    if (rc == 0) {
        rc = dir_add(&fs, ROOT_INO, ".", 1, ROOT_INO, TYPE_DIR);
    }
    if (rc == 0) {
        rc = dir_add(&fs, ROOT_INO, "..", 2, ROOT_INO, TYPE_DIR);
    }
    inode_t in;
    if (rc == 0 && (rc = inode_get(&fs, ROOT_INO, &in)) == 0) {
        in.links = 2;
        rc = inode_put(&fs, ROOT_INO, &in);
    }
    if (rc == 0 && fsync(fs.fd) != 0) {
        rc = -errno;
    }
    close(fs.fd);
    return rc;
}

int fs_open(fs_t *fs, const char *path)
{
    memset(fs, 0, sizeof(*fs));
    fs->fd = open(path, O_RDWR);
    if (fs->fd < 0) {
        return -errno;
    }
    uint8_t block[BLOCK_SIZE];
    int rc = disk_read(fs, 0, block);
    if (rc == 0) {
        memcpy(&fs->sb, block, sizeof(fs->sb));
        off_t size = lseek(fs->fd, 0, SEEK_END);
        const superblock_t *sb = &fs->sb;
        if (sb->magic != FS_MAGIC || size != (off_t)sb->blocks * BLOCK_SIZE ||
            sb->data_start >= sb->blocks || sb->inodes < 2) {
            rc = -EINVAL; /* not one of ours, or damaged beyond use */
        }
    }
    if (rc != 0) {
        close(fs->fd);
    }
    return rc;
}

void fs_close(fs_t *fs)
{
    fsync(fs->fd);
    close(fs->fd);
}

/* ---- paths ---------------------------------------------------------------- */

/* The next component of *path: sets *name and *len and advances *path.
 * Returns 0 at the end of the path. */
static int next_component(const char **path, const char **name, size_t *len)
{
    const char *p = *path;
    while (*p == '/') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }
    *name = p;
    while (*p != '\0' && *p != '/') {
        p++;
    }
    *len = (size_t)(p - *name);
    *path = p;
    return 1;
}

static int inode_type(fs_t *fs, uint32_t ino)
{
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    return rc != 0 ? rc : in.type;
}

/*
 * Walks path from the root. With parent set, stops before the last
 * component and returns the directory that would contain it, with *name
 * and *len set to the last component.
 */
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

int fs_lookup(fs_t *fs, const char *path, uint32_t *ino)
{
    return walk_path(fs, path, false, ino, NULL, NULL);
}

static bool is_dot(const char *name, size_t len)
{
    return (len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.');
}

/* The parent directory of path, and the last name in it. */
static int parent_of(fs_t *fs, const char *path, uint32_t *dir, const char **name, size_t *len)
{
    int rc = walk_path(fs, path, true, dir, name, len);
    if (rc != 0) {
        return rc;
    }
    int type = inode_type(fs, *dir);
    if (type < 0) {
        return type;
    }
    return type == TYPE_DIR ? 0 : -ENOTDIR;
}

static int add_links(fs_t *fs, uint32_t ino, int delta)
{
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    if (rc == 0) {
        in.links = (uint16_t)(in.links + delta);
        rc = inode_put(fs, ino, &in);
    }
    return rc;
}

/* ---- creating and removing names -------------------------------------------- */

int fs_create(fs_t *fs, const char *path, uint16_t type, uint32_t *out)
{
    uint32_t dir;
    const char *name;
    size_t len;
    int rc = parent_of(fs, path, &dir, &name, &len);
    if (rc != 0) {
        return rc;
    }
    if (is_dot(name, len)) {
        return -EEXIST;
    }
    uint32_t existing;
    if ((rc = dir_lookup(fs, dir, name, len, &existing)) != -ENOENT) {
        return rc == 0 ? -EEXIST : rc;
    }
    rc = 0; /* not found is what we wanted */
    int64_t ino = inode_alloc(fs, type);
    if (ino < 0) {
        return (int)ino;
    }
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
        }
    }
    if (rc == 0) {
        rc = dir_add(fs, dir, name, len, (uint32_t)ino, (uint8_t)type);
    }
    if (rc == 0) {
        rc = add_links(fs, (uint32_t)ino, 1);
    }
    if (rc != 0) {
        /* Out of space part way: give back what was taken. */
        if (parent_linked) {
            add_links(fs, dir, -1);
        }
        inode_free(fs, (uint32_t)ino);
        return rc;
    }
    if (out) {
        *out = (uint32_t)ino;
    }
    return 0;
}

/* Drops one link; the inode and its blocks are freed with the last. */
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

int fs_unlink(fs_t *fs, const char *path)
{
    uint32_t dir;
    const char *name;
    size_t len;
    uint32_t ino;
    int rc = parent_of(fs, path, &dir, &name, &len);
    if (rc == 0) {
        rc = dir_lookup(fs, dir, name, len, &ino);
    }
    if (rc != 0) {
        return rc;
    }
    int type = inode_type(fs, ino);
    if (type != TYPE_FILE) {
        return type < 0 ? type : -EISDIR;
    }
    rc = dir_remove(fs, dir, name, len);
    return rc != 0 ? rc : drop_link(fs, ino);
}

/* Removes the empty directory ino, named name in dir. */
static int remove_dir(fs_t *fs, uint32_t dir, const char *name, size_t len, uint32_t ino)
{
    int rc = dir_has_entries(fs, ino);
    if (rc != 0) {
        return rc < 0 ? rc : -ENOTEMPTY;
    }
    rc = dir_remove(fs, dir, name, len);
    if (rc == 0) {
        rc = add_links(fs, dir, -1); /* its ".." pointed at dir */
    }
    return rc != 0 ? rc : inode_free(fs, ino);
}

int fs_rmdir(fs_t *fs, const char *path)
{
    uint32_t dir;
    const char *name;
    size_t len;
    uint32_t ino;
    int rc = parent_of(fs, path, &dir, &name, &len);
    if (rc != 0) {
        return rc;
    }
    if (is_dot(name, len)) {
        return -EINVAL;
    }
    if ((rc = dir_lookup(fs, dir, name, len, &ino)) != 0) {
        return rc;
    }
    int type = inode_type(fs, ino);
    if (type != TYPE_DIR) {
        return type < 0 ? type : -ENOTDIR;
    }
    return remove_dir(fs, dir, name, len, ino);
}

int fs_link(fs_t *fs, const char *existing, const char *path)
{
    uint32_t ino;
    int rc = fs_lookup(fs, existing, &ino);
    if (rc != 0) {
        return rc;
    }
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
}

/* Whether directory ino is dir or one of its ancestors: walks up from dir
 * through "..", which ends at the root (whose ".." is itself). */
static int is_ancestor(fs_t *fs, uint32_t ino, uint32_t dir)
{
    for (int depth = 0; depth < 4096; depth++) {
        if (dir == ino) {
            return 1;
        }
        if (dir == ROOT_INO) {
            return 0;
        }
        int rc = dir_lookup(fs, dir, "..", 2, &dir);
        if (rc != 0) {
            return rc;
        }
    }
    return -EIO; /* a ".." loop: the image is damaged */
}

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

/* ---- file data -------------------------------------------------------------- */

ssize_t fs_read(fs_t *fs, uint32_t ino, uint32_t off, void *buf, size_t len)
{
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    if (rc != 0) {
        return rc;
    }
    if (in.type != TYPE_FILE) {
        return in.type == TYPE_DIR ? -EISDIR : -EIO;
    }
    return inode_read(fs, &in, off, buf, len);
}

ssize_t fs_write(fs_t *fs, uint32_t ino, uint32_t off, const void *buf, size_t len)
{
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    if (rc != 0) {
        return rc;
    }
    if (in.type != TYPE_FILE) {
        return in.type == TYPE_DIR ? -EISDIR : -EIO;
    }
    if ((uint64_t)off + len > MAX_FILE_SIZE) {
        return -EFBIG;
    }
    return inode_write(fs, ino, &in, off, buf, len);
}

int fs_truncate(fs_t *fs, uint32_t ino, uint32_t size)
{
    inode_t in;
    int rc = inode_get(fs, ino, &in);
    if (rc != 0) {
        return rc;
    }
    if (in.type != TYPE_FILE) {
        return in.type == TYPE_DIR ? -EISDIR : -EIO;
    }
    if (size > MAX_FILE_SIZE) {
        return -EFBIG;
    }
    return inode_truncate(fs, ino, &in, size);
}
