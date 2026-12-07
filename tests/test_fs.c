/* Unit tests for the file system: data, holes, index blocks, directories,
 * names, space accounting, and fsck, with a full check after each step. */
#include "check.h"
#include "fs.h"
#include "fsck.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char g_path[] = "/tmp/minifs-test-XXXXXX";
static fs_t g_fs;

static void check_clean(void)
{
    int problems = fsck(&g_fs, stderr);
    CHECK(problems == 0);
}

static uint32_t create(const char *path, uint16_t type)
{
    uint32_t ino;
    int rc = fs_create(&g_fs, path, type, &ino);
    if (rc != 0) {
        fprintf(stderr, "creating %s: %s\n", path, strerror(-rc));
    }
    CHECK(rc == 0);
    return ino;
}

static void test_mkfs(void)
{
    int fd = mkstemp(g_path);
    CHECK(fd >= 0);
    close(fd);
    CHECK(fs_mkfs(g_path, 2048, 256) == 0);
    CHECK(fs_open(&g_fs, g_path) == 0);
    uint32_t root;
    CHECK(fs_lookup(&g_fs, "/", &root) == 0 && root == ROOT_INO);
    inode_t in;
    CHECK(inode_get(&g_fs, ROOT_INO, &in) == 0 && in.type == TYPE_DIR && in.links == 2);
    check_clean();
}

static void test_data_and_holes(void)
{
    uint32_t f = create("/data", TYPE_FILE);
    /* Every byte different, across direct, indirect, and double indirect
     * blocks (block 268 and on are behind the double index). */
    static uint8_t buf[300 * BLOCK_SIZE];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)(i * 7 + i / 1024);
    }
    CHECK(fs_write(&g_fs, f, 0, buf, sizeof(buf)) == (ssize_t)sizeof(buf));
    static uint8_t got[300 * BLOCK_SIZE];
    CHECK(fs_read(&g_fs, f, 0, got, sizeof(got)) == (ssize_t)sizeof(got));
    CHECK(memcmp(buf, got, sizeof(buf)) == 0);
    inode_t in;
    CHECK(inode_get(&g_fs, f, &in) == 0);
    CHECK(in.indirect != 0 && in.double_indirect != 0);
    CHECK(in.blocks == 300 + 1 + 2); /* data, the index, the double index and one below */
    check_clean();

    /* A write far past the end leaves a hole that reads as zeros and uses
     * no blocks. */
    uint32_t s = create("/sparse", TYPE_FILE);
    uint32_t before = g_fs.sb.free_blocks;
    CHECK(fs_write(&g_fs, s, 5000000, "end", 3) == 3);
    CHECK(inode_get(&g_fs, s, &in) == 0 && in.size == 5000003);
    CHECK(before - g_fs.sb.free_blocks == in.blocks && in.blocks == 3); /* data + 2 index */
    char hole[100];
    memset(hole, 'x', sizeof(hole));
    CHECK(fs_read(&g_fs, s, 4000000, hole, sizeof(hole)) == 100);
    for (int i = 0; i < 100; i++) {
        CHECK(hole[i] == 0);
    }

    /* Partial writes keep the bytes around them. */
    CHECK(fs_write(&g_fs, f, 1000, "HELLO", 5) == 5);
    CHECK(fs_read(&g_fs, f, 995, got, 15) == 15);
    CHECK(memcmp(got, buf + 995, 5) == 0 && memcmp(got + 5, "HELLO", 5) == 0);
    CHECK(memcmp(got + 10, buf + 1005, 5) == 0);

    /* Truncating frees blocks, and the cut part reads as zeros if the file
     * grows again. */
    CHECK(fs_truncate(&g_fs, f, 1500) == 0);
    CHECK(inode_get(&g_fs, f, &in) == 0 && in.blocks == 2 && in.indirect == 0);
    CHECK(in.double_indirect == 0);
    CHECK(fs_truncate(&g_fs, f, 3000) == 0);
    CHECK(fs_read(&g_fs, f, 1400, got, 200) == 200);
    CHECK(memcmp(got, buf + 1400, 100) == 0);
    for (int i = 100; i < 200; i++) {
        CHECK(got[i] == 0);
    }
    CHECK(fs_write(&g_fs, f, (uint32_t)MAX_FILE_BLOCKS * BLOCK_SIZE, "x", 1) == -EFBIG);
    check_clean();
}

static void test_directories(void)
{
    create("/a", TYPE_DIR);
    create("/a/b", TYPE_DIR);
    uint32_t f = create("/a/b/file", TYPE_FILE);
    uint32_t ino;
    CHECK(fs_lookup(&g_fs, "/a/b/file", &ino) == 0 && ino == f);
    CHECK(fs_lookup(&g_fs, "//a///b/./file", &ino) == 0 && ino == f);
    CHECK(fs_lookup(&g_fs, "/a/b/../b/file", &ino) == 0 && ino == f);
    CHECK(fs_lookup(&g_fs, "/a/missing", &ino) == -ENOENT);
    CHECK(fs_lookup(&g_fs, "/a/b/file/x", &ino) == -ENOTDIR);
    CHECK(fs_create(&g_fs, "/a/b", TYPE_DIR, NULL) == -EEXIST);
    CHECK(fs_create(&g_fs, "/nope/x", TYPE_FILE, NULL) == -ENOENT);
    char longname[300] = "/";
    memset(longname + 1, 'n', 256);
    CHECK(fs_create(&g_fs, longname, TYPE_FILE, NULL) == -ENAMETOOLONG);

    /* Link counts: a directory has its entry, its ".", and each child's "..". */
    inode_t in;
    uint32_t a;
    CHECK(fs_lookup(&g_fs, "/a", &a) == 0 && inode_get(&g_fs, a, &in) == 0 && in.links == 3);

    /* Enough entries to need more than one directory block. */
    char path[64];
    for (int i = 0; i < 100; i++) {
        snprintf(path, sizeof(path), "/a/entry-with-a-longish-name-%03d", i);
        create(path, TYPE_FILE);
    }
    CHECK(inode_get(&g_fs, a, &in) == 0 && in.size > BLOCK_SIZE);
    for (int i = 0; i < 100; i += 2) {
        snprintf(path, sizeof(path), "/a/entry-with-a-longish-name-%03d", i);
        CHECK(fs_unlink(&g_fs, path) == 0);
    }
    CHECK(fs_lookup(&g_fs, "/a/entry-with-a-longish-name-051", &ino) == 0);
    CHECK(fs_lookup(&g_fs, "/a/entry-with-a-longish-name-050", &ino) == -ENOENT);
    /* Freed space in a block is reused. */
    uint32_t size_before = in.size;
    create("/a/new", TYPE_FILE);
    CHECK(inode_get(&g_fs, a, &in) == 0 && in.size == size_before);
    check_clean();

    CHECK(fs_rmdir(&g_fs, "/a") == -ENOTEMPTY);
    CHECK(fs_rmdir(&g_fs, "/a/b/file") == -ENOTDIR);
    CHECK(fs_unlink(&g_fs, "/a/b") == -EISDIR);
    CHECK(fs_rmdir(&g_fs, "/") == -EINVAL);
    CHECK(fs_unlink(&g_fs, "/a/b/file") == 0);
    CHECK(fs_rmdir(&g_fs, "/a/b") == 0);
    CHECK(inode_get(&g_fs, a, &in) == 0 && in.links == 2);
    check_clean();
}

static void test_links_and_renames(void)
{
    uint32_t f = create("/original", TYPE_FILE);
    CHECK(fs_write(&g_fs, f, 0, "shared", 6) == 6);
    CHECK(fs_link(&g_fs, "/original", "/a/second") == 0);
    CHECK(fs_link(&g_fs, "/a", "/dirlink") == -EPERM);
    inode_t in;
    CHECK(inode_get(&g_fs, f, &in) == 0 && in.links == 2);
    CHECK(fs_unlink(&g_fs, "/original") == 0);
    uint32_t ino;
    char got[6];
    CHECK(fs_lookup(&g_fs, "/a/second", &ino) == 0 && ino == f);
    CHECK(fs_read(&g_fs, ino, 0, got, 6) == 6 && memcmp(got, "shared", 6) == 0);
    check_clean();

    /* Moving a directory updates its ".." and both parents' links. */
    create("/x", TYPE_DIR);
    create("/x/y", TYPE_DIR);
    create("/x/y/z", TYPE_FILE);
    CHECK(fs_rename(&g_fs, "/x/y", "/a/y") == 0);
    CHECK(fs_lookup(&g_fs, "/a/y/z", &ino) == 0);
    CHECK(fs_lookup(&g_fs, "/a/y/..", &ino) == 0 && fs_lookup(&g_fs, "/a", &f) == 0 && ino == f);
    check_clean();
    /* Not into itself. */
    CHECK(fs_rename(&g_fs, "/a", "/a/y/inside") == -EINVAL);
    /* Over an existing file; over an empty directory; not over a full one. */
    create("/p", TYPE_FILE);
    create("/q", TYPE_FILE);
    CHECK(fs_rename(&g_fs, "/p", "/q") == 0);
    CHECK(fs_lookup(&g_fs, "/p", &ino) == -ENOENT);
    create("/empty", TYPE_DIR);
    CHECK(fs_rename(&g_fs, "/x", "/empty") == 0);
    CHECK(fs_rename(&g_fs, "/q", "/a") == -EISDIR);
    CHECK(fs_rename(&g_fs, "/empty", "/a") == -ENOTEMPTY);
    check_clean();
}

static void test_space(void)
{
    /* Fill the disk, then delete everything: every block comes back. */
    uint32_t f = create("/big", TYPE_FILE);
    static uint8_t chunk[64 * BLOCK_SIZE];
    memset(chunk, 'z', sizeof(chunk));
    uint32_t off = 0;
    ssize_t n;
    while ((n = fs_write(&g_fs, f, off, chunk, sizeof(chunk))) == (ssize_t)sizeof(chunk)) {
        off += (uint32_t)n;
    }
    CHECK(g_fs.sb.free_blocks == 0);
    CHECK(fs_create(&g_fs, "/one-more-dir", TYPE_DIR, NULL) == -ENOSPC);
    check_clean(); /* a failed create gave back what it took */
    CHECK(fs_unlink(&g_fs, "/big") == 0);
    check_clean();
}

static void test_fsck_finds_damage(void)
{
    /* Clear the bitmap bit of a block a file uses. */
    uint32_t f = create("/victim", TYPE_FILE);
    CHECK(fs_write(&g_fs, f, 0, "data", 4) == 4);
    inode_t in;
    CHECK(inode_get(&g_fs, f, &in) == 0);
    uint8_t bitmap[BLOCK_SIZE];
    uint32_t b = in.direct[0];
    CHECK(disk_read(&g_fs, g_fs.sb.block_bitmap + b / (BLOCK_SIZE * 8), bitmap) == 0);
    bitmap[(b % (BLOCK_SIZE * 8)) / 8] &= (uint8_t) ~(1u << (b % 8));
    CHECK(disk_write(&g_fs, g_fs.sb.block_bitmap + b / (BLOCK_SIZE * 8), bitmap) == 0);
    FILE *devnull = fopen("/dev/null", "w");
    CHECK(fsck(&g_fs, devnull) >= 2); /* the block, and the free count */
    /* Wrong link count. */
    in.links = 5;
    CHECK(inode_put(&g_fs, f, &in) == 0);
    CHECK(fsck(&g_fs, devnull) >= 3);
    fclose(devnull);
}

int main(void)
{
    test_mkfs();
    test_data_and_holes();
    test_directories();
    test_links_and_renames();
    test_space();
    test_fsck_finds_damage();
    fs_close(&g_fs);
    unlink(g_path);
    printf("file system tests passed\n");
    return 0;
}
