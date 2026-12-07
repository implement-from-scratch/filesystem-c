/* minifs: works on a file system image, one command per run.
 *
 *   minifs disk.img mkfs 4096          (4 MiB, 1 KiB blocks)
 *   echo hello | minifs disk.img write /hello.txt
 *   minifs disk.img ls /
 */
#include "fs.h"
#include "fsck.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *g_image;

static void usage(void)
{
    fprintf(stderr,
            "Usage: minifs IMAGE COMMAND [ARGS]\n"
            "  mkfs BLOCKS [INODES]    create an empty file system of BLOCKS 1 KiB blocks\n"
            "  ls [PATH]               list a directory: type, inode, links, size, name\n"
            "  cat PATH                print a file\n"
            "  write PATH              replace (or create) a file with standard input\n"
            "  append PATH             add standard input to the end of a file\n"
            "  writeat PATH OFFSET     write standard input at OFFSET (holes read as zeros)\n"
            "  truncate PATH SIZE      cut or extend a file\n"
            "  mkdir PATH | rmdir PATH | rm PATH | ln OLD NEW | mv OLD NEW\n"
            "  stat PATH               an inode's fields\n"
            "  df                      free blocks and inodes\n"
            "  fsck                    check the file system's consistency\n");
}

static int fail(const char *what, int err)
{
    fprintf(stderr, "minifs: %s: %s\n", what, strerror(-err));
    return 1;
}

static int parse_u32(const char *s, uint32_t *out)
{
    char *end;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v > UINT32_MAX || s[0] == '-') {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/* Copies standard input into the file at off. */
static int copy_stdin(fs_t *fs, uint32_t ino, uint32_t off, const char *path)
{
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
        ssize_t w = fs_write(fs, ino, off, buf, n);
        if (w < 0) {
            return fail(path, (int)w);
        }
        if ((size_t)w < n) {
            return fail(path, -ENOSPC);
        }
        off += (uint32_t)w;
    }
    return 0;
}

/* The file at path, created if missing. */
static int open_file(fs_t *fs, const char *path, uint32_t *ino)
{
    int rc = fs_lookup(fs, path, ino);
    if (rc == -ENOENT) {
        rc = fs_create(fs, path, TYPE_FILE, ino);
    }
    return rc;
}

static int print_entry(void *ctx, const char *name, size_t len, uint32_t ino, uint8_t type)
{
    fs_t *fs = ctx;
    inode_t in;
    if (inode_get(fs, ino, &in) != 0) {
        return -EIO;
    }
    printf("%c %5u %3u %8u %.*s\n",
           type == TYPE_DIR ? 'd' : '-',
           ino,
           in.links,
           in.size,
           (int)len,
           name);
    return 0;
}

static int run(fs_t *fs, const char *cmd, int argc, char **argv)
{
    uint32_t ino;
    int rc;
    if (strcmp(cmd, "ls") == 0) {
        const char *path = argc > 0 ? argv[0] : "/";
        if ((rc = fs_lookup(fs, path, &ino)) == 0) {
            rc = dir_iterate(fs, ino, print_entry, fs);
        }
        return rc < 0 ? fail(path, rc) : 0;
    }
    if (strcmp(cmd, "df") == 0) {
        printf("blocks %u free %u\ninodes %u free %u\n",
               fs->sb.blocks,
               fs->sb.free_blocks,
               fs->sb.inodes - 1,
               fs->sb.free_inodes);
        return 0;
    }
    if (strcmp(cmd, "fsck") == 0) {
        rc = fsck(fs, stdout);
        if (rc < 0) {
            return fail("fsck", rc);
        }
        printf(rc == 0 ? "clean\n" : "%d problem(s)\n", rc);
        return rc == 0 ? 0 : 4;
    }
    if (argc < 1) {
        usage();
        return 2;
    }
    const char *path = argv[0];
    if (strcmp(cmd, "cat") == 0) {
        if ((rc = fs_lookup(fs, path, &ino)) != 0) {
            return fail(path, rc);
        }
        char buf[8192];
        uint32_t off = 0;
        ssize_t n;
        while ((n = fs_read(fs, ino, off, buf, sizeof(buf))) > 0) {
            fwrite(buf, 1, (size_t)n, stdout);
            off += (uint32_t)n;
        }
        return n < 0 ? fail(path, (int)n) : 0;
    }
    if (strcmp(cmd, "write") == 0 || strcmp(cmd, "append") == 0) {
        if ((rc = open_file(fs, path, &ino)) != 0) {
            return fail(path, rc);
        }
        inode_t in;
        if ((rc = inode_get(fs, ino, &in)) != 0) {
            return fail(path, rc);
        }
        uint32_t off = in.size;
        if (cmd[0] == 'w') {
            if ((rc = fs_truncate(fs, ino, 0)) != 0) {
                return fail(path, rc);
            }
            off = 0;
        }
        return copy_stdin(fs, ino, off, path);
    }
    if (strcmp(cmd, "writeat") == 0 || strcmp(cmd, "truncate") == 0) {
        uint32_t n;
        if (argc < 2 || parse_u32(argv[1], &n) != 0) {
            usage();
            return 2;
        }
        if ((rc = open_file(fs, path, &ino)) != 0) {
            return fail(path, rc);
        }
        if (cmd[0] == 't') {
            rc = fs_truncate(fs, ino, n);
            return rc != 0 ? fail(path, rc) : 0;
        }
        return copy_stdin(fs, ino, n, path);
    }
    if (strcmp(cmd, "mkdir") == 0) {
        rc = fs_create(fs, path, TYPE_DIR, NULL);
    } else if (strcmp(cmd, "rmdir") == 0) {
        rc = fs_rmdir(fs, path);
    } else if (strcmp(cmd, "rm") == 0) {
        rc = fs_unlink(fs, path);
    } else if (strcmp(cmd, "ln") == 0 || strcmp(cmd, "mv") == 0) {
        if (argc < 2) {
            usage();
            return 2;
        }
        rc = cmd[0] == 'l' ? fs_link(fs, path, argv[1]) : fs_rename(fs, path, argv[1]);
    } else if (strcmp(cmd, "stat") == 0) {
        inode_t in;
        if ((rc = fs_lookup(fs, path, &ino)) == 0 && (rc = inode_get(fs, ino, &in)) == 0) {
            printf("inode %u\ntype %s\nlinks %u\nsize %u\nblocks %u\n",
                   ino,
                   in.type == TYPE_DIR ? "directory" : "file",
                   in.links,
                   in.size,
                   in.blocks);
        }
    } else {
        usage();
        return 2;
    }
    return rc != 0 ? fail(path, rc) : 0;
}

int main(int argc, char *argv[])
{
    if (argc < 3) {
        usage();
        return 2;
    }
    g_image = argv[1];
    const char *cmd = argv[2];
    if (strcmp(cmd, "mkfs") == 0) {
        uint32_t blocks;
        uint32_t inodes = 0;
        if (argc < 4 || parse_u32(argv[3], &blocks) != 0 ||
            (argc > 4 && parse_u32(argv[4], &inodes) != 0)) {
            usage();
            return 2;
        }
        if (inodes == 0) {
            inodes = blocks / 4; /* one inode per 4 KiB of space */
        }
        int rc = fs_mkfs(g_image, blocks, inodes);
        return rc != 0 ? fail(g_image, rc) : 0;
    }
    fs_t fs;
    int rc = fs_open(&fs, g_image);
    if (rc != 0) {
        return fail(g_image, rc == -EINVAL ? -EINVAL : rc);
    }
    rc = run(&fs, cmd, argc - 3, argv + 3);
    fs_close(&fs);
    return rc;
}
