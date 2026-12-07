# File System in C

`minifs`, a file system built from scratch in the style of ext2. It stores files and directories in a disk image of 1 KiB blocks: a superblock, block and inode bitmaps, an inode table whose inodes map file blocks through direct, indirect, and double indirect pointers (with holes for sparse files), and directories of variable-length entries. It supports hard links, rename with the checks that keep the tree a tree, truncation, and a consistency checker in the manner of `e2fsck`. It is an educational implementation, not meant for production use.

```text
$ minifs disk.img mkfs 1024
$ echo "hello, world" | minifs disk.img write /hello.txt
$ minifs disk.img cat /hello.txt
hello, world
$ minifs disk.img fsck
clean
```

## Architecture Overview

```text
+-----------+   +------------------------------------------+   +-----------+
| main.c    |-->| fs.c   mkfs, open, paths, create, unlink, |   | fsck.c    |
| commands  |   |        rmdir, link, rename, read, write   |   | checks    |
+-----------+   +------------------------------------------+   | every     |
                      |                     |                  | invariant |
                      v                     v                  +-----------+
                +-----------+         +-----------+                 |
                | dir.c     |-------->| inode.c   |<----------------+
                | entries   |         | block map,|
                +-----------+         | data      |
                                      +-----------+
                                            |
                                            v
                                      +-----------+
                                      | disk.c    |  blocks, superblock, bitmaps
                                      +-----------+
```

- **`src/disk.c`**: reads and writes 1 KiB blocks of the image; the superblock; allocating and freeing blocks (zeroed when allocated) and inode numbers through the bitmaps.
- **`src/inode.c`**: 128-byte inodes; `inode_bmap` from file block to disk block through direct, indirect, and double indirect pointers; reading and writing with holes and partial blocks; truncating and freeing.
- **`src/dir.c`**: directory entries with record lengths: lookup, add (into free entries or split slack), remove (merged into the previous entry), checked against damage.
- **`src/fs.c`**: `mkfs`, opening, path resolution, and the operations by name, keeping link counts and `..` entries right.
- **`src/fsck.c`**: walks from the root and compares everything reachable with the bitmaps, link counts, and free counts.
- **`src/main.c`**: the `minifs` command.

## Memory Layout

On disk (the 1,024-block image above, 256 inodes):

```text
block 0        superblock: magic | blocks | inodes | where each area starts | free counts
block 1        block bitmap  (bit n = block n in use)
block 2        inode bitmap  (bit n = inode n in use; inode 0 always set)
blocks 3-34    inode table   (8 inodes of 128 bytes per block)
blocks 35-     data: file contents, directory blocks, index blocks

inode (128 bytes):
+------+-------+------+--------+------------+----------+-----------------+--------+
| type | links | size | blocks | direct[12] | indirect | double_indirect | unused |
| u16  | u16   | u32  | u32    | 12 x u32   | u32      | u32             | 60 B   |
+------+-------+------+--------+------------+----------+-----------------+--------+
  direct[i]        -> data block i
  indirect         -> [256 x u32] -> data blocks 12..267
  double_indirect  -> [256 x u32] -> 256 x [256 x u32] -> data blocks 268..65803
  0 anywhere: a hole, read as zeros

directory block (1,024 bytes), entries back to back, record lengths summing to 1,024:
+----------+---------+----------+------+--------+---------+-----
| ino u32  | rec_len | name_len | type | name   | padding | next entry ...
|          | u16     | u8       | u8   | 1-255  | to 4    |
+----------+---------+----------+------+--------+---------+-----
```

In memory, `fs_t` holds the file descriptor and a copy of the superblock; every other structure is read into a stack buffer of one block when needed and written back, with no cache.

## How it Works

1. **mkfs** sizes the areas, marks the metadata blocks and inode 0 used, and creates the root directory (inode 1, whose `..` is itself).
2. **Paths** are walked from the root, one directory lookup per component.
3. **Create** allocates an inode, gives a directory its `.` and `..`, adds the entry to the parent, and sets link counts.
4. **Write** maps each file block with `inode_bmap`, allocating data and index blocks on the way, and reads a block before changing part of it.
5. **Unlink** removes the entry and drops a link; the last link frees the blocks and the inode. **Rename** adds the new name before removing the old one, and refuses to move a directory below itself.
6. **fsck** marks everything reachable and compares it with the bitmaps and counts.

## Building and Testing

Requires a C11 compiler, `make`, and Python 3 for the integration tests.

```bash
make build                                 # ./minifs
./minifs disk.img mkfs 4096                # a 4 MiB image
echo hi | ./minifs disk.img write /a.txt
./minifs disk.img ls /
make test                                  # unit tests of the whole API
make integration-test                      # random operations against a model, then fsck
make check                                 # format-check, cppcheck, docs-check, unit and integration tests
make sanitize                              # everything under ASan and UBSan
make valgrind                              # everything under valgrind
make docker-check                          # check and sanitize inside the Dockerfile's image
```

Formatting uses clang-format 18.1.8 (`pipx install clang-format==18.1.8`), the version CI pins.

## Documentation

The guide in [docs/](docs/README.md) explains the code chapter by chapter:

1. [What a File System Is](docs/01_what_a_file_system_is.md)
2. [The Disk Layout](docs/02_the_disk_layout.md)
3. [Inodes and Block Maps](docs/03_inodes_and_block_maps.md)
4. [Reading and Writing](docs/04_reading_and_writing.md)
5. [Directories](docs/05_directories.md)
6. [Paths and Names](docs/06_paths_and_names.md)
7. [Rename](docs/07_rename.md)
8. [Checking Consistency](docs/08_checking_consistency.md)
9. [Testing](docs/09_testing.md)

## Limitations

No journal: an interrupted operation can leave damage that `fsck` reports but does not repair. No permissions, owners, timestamps, or symbolic links. Files up to 64 MiB, one block group, linear directory lookups, no cache, and one process at a time.

## License

MIT. See [LICENSE](LICENSE).
