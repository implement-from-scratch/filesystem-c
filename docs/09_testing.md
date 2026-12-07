# Chapter 09: Testing

A file system's bugs hide in combinations: a rename after a truncate after a directory grew to a second block. The tests therefore combine two approaches: targeted unit tests of each mechanism, and long random sequences compared with a model.

```bash
make test               # unit tests of the whole API
make integration-test   # random operations through minifs, against a model
make sanitize           # both under ASan and UBSan
make valgrind           # both under valgrind
```

## Unit tests

`tests/test_fs.c` builds a 2 MiB image and runs `fsck` after every step:

- data across direct, indirect, and double indirect blocks, read back byte for byte, with the exact block count (303 for 300 data blocks);
- a sparse file with a hole of 5 MB, reading zeros and using 3 blocks;
- partial writes, truncation that frees the index blocks, and truncation followed by growth reading zeros;
- path forms (`//a///b/./file`, `../`), every error a lookup or create can return, long names;
- directories growing to several blocks and reusing freed space;
- link counts of directories, hard links outliving their first name, `rmdir` of a non-empty directory;
- every rename case: across directories (with `..` checked), into itself, over a file, over an empty and a non-empty directory;
- filling the disk, a failed `mkdir` that leaves no trace, and every block returned after deleting;
- damage `fsck` must report.

## A model

`tests/integration.py` keeps a model of the file system in plain Python, a dictionary from path to contents and a set of directory paths, and sends 400 random operations to both the model and `minifs`: writes and appends of random sizes (up to 20 KB, so files cross into the indirect blocks), `mkdir`, `rm`, `rmdir`, and `truncate`, on random names in random directories. Many of them must fail: removing a file that does not exist, creating a file where a directory is, removing a directory that is not empty. The model decides whether each should succeed, and `minifs` must agree. Then every directory is listed and every file read back, and both must match the model exactly. From CI:

```text
ok:   400 random operations succeed or fail as the model says
ok:   the image matches the model (147 files, 50 directories)
ok:   fsck finds it clean
```

The sequence comes from a fixed random seed, so a failure can be reproduced exactly.

## Damage

The last test opens the image with Python, finds a file's inode in the inode bitmap, and clears its bit. `fsck` must exit with status 4 and report that a directory entry names a free inode.

## Where to go from here

- **Mount it.** With FUSE (Filesystem in Userspace), the kernel forwards file operations on a mount point to a program. A FUSE front end that calls `fs_lookup`, `fs_read`, `fs_write`, and the rest would let `ls`, `cp`, and editors use a `minifs` image directly.
- **A journal**, as in ext3: log the blocks of each operation before writing them in place, and replay the log on open.
- **Block groups**, as ext2 has: the disk divided into groups, each with its own bitmaps and inode table, so that a file's inode and data are close together.
- **Extents** instead of block maps, as in ext4.
- **Permissions and times**: owner, group, mode bits, and access, modification, and change times in the inode.
