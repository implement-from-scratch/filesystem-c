# filesystem-c Documentation

This guide builds `minifs`, a file system in the style of ext2 that lives in a disk image: a superblock, bitmaps, an inode table with direct, indirect, and double indirect block maps, variable-length directory entries, hard links, rename, and a consistency checker. Read the chapters in order; each one explains one part of the code and names the file it lives in.

## Part 1: On Disk

1. [What a File System Is](./01_what_a_file_system_is.md): inodes, directories, bitmaps, and the `minifs` command.
2. [The Disk Layout](./02_the_disk_layout.md): the superblock, `mkfs`, and allocating from bitmaps (`src/disk.c`, `src/fs.c`).
3. [Inodes and Block Maps](./03_inodes_and_block_maps.md): direct and index blocks, holes, the largest file (`src/inode.c`).
4. [Reading and Writing](./04_reading_and_writing.md): partial blocks, running out of space, truncating (`src/inode.c`).

## Part 2: The Namespace

5. [Directories](./05_directories.md): entries and record lengths, adding, removing, distrusting the disk (`src/dir.c`).
6. [Paths and Names](./06_paths_and_names.md): walking paths, link counts, creating, removing, hard links (`src/fs.c`).
7. [Rename](./07_rename.md): the rules, cycles, and the order of operations (`src/fs.c`).

## Part 3: Keeping It Consistent

8. [Checking Consistency](./08_checking_consistency.md): the invariants, how `fsck` finds every violation, and why journals replaced it (`src/fsck.c`).
9. [Testing](./09_testing.md): unit tests, random operations against a model, deliberate damage (`tests/`).
