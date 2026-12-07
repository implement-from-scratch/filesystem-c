# Chapter 01: What a File System Is

A disk is an array of blocks, numbered from zero, all the same size. It knows nothing of files or names. A file system is the data structure, stored in those blocks, that turns them into a tree of named files and directories, and the code that keeps that structure correct while files are created, grown, shrunk, renamed, and deleted.

This guide builds `minifs`, a file system in the style of ext2, the Linux file system of the 1990s and the ancestor of today's ext4. Instead of a real disk it uses a file, a *disk image*, which the program reads and writes in 1 KiB blocks, exactly as a kernel would read a disk. From a CI run:

```text
$ minifs disk.img mkfs 1024
$ minifs disk.img mkdir /docs
$ echo "hello, world" | minifs disk.img write /docs/hello.txt
$ minifs disk.img ln /docs/hello.txt /hello
$ minifs disk.img ls /
d     1   3     1024 .
d     1   3     1024 ..
d     2   2     1024 docs
-     3   2       13 hello
$ minifs disk.img stat /hello
inode 3
type file
links 2
size 13
blocks 1
$ minifs disk.img df
blocks 1024 free 986
inodes 255 free 252
$ minifs disk.img fsck
clean
```

The columns of `ls` are the type, the *inode number*, the link count, the size, and the name. `/hello` and `/docs/hello.txt` have the same inode number: they are two names for one file, which is why its link count is 2.

## Three ideas

Almost every Unix file system rests on three ideas, and so does `minifs`:

1. **A file is an inode.** An inode is a small fixed-size record that describes a file: its type, its size, how many names it has, and which blocks hold its data. Inodes are numbered and stored in a table. A file has no name of its own.
2. **A directory is a file of names.** Its data is a list of entries, each a name and an inode number. Looking up `/docs/hello.txt` means reading the root directory, finding `docs` and its inode, reading that directory, and finding `hello.txt`.
3. **Free space is tracked by bitmaps.** One bit per block and one bit per inode say which are in use, so allocating means finding a zero bit.

## The code

| File | What it does |
|------|--------------|
| `src/disk.c` | Reads and writes blocks; the superblock; allocating blocks and inodes from the bitmaps |
| `src/inode.c` | Inodes, the map from file offsets to blocks, reading, writing, truncating |
| `src/dir.c` | Directory entries: looking up, adding, removing |
| `src/fs.c` | `mkfs`, opening, paths, and the operations by name: create, unlink, rmdir, link, rename |
| `src/fsck.c` | The consistency checker |
| `src/main.c` | The `minifs` command |

Each layer uses only the ones listed above it. Every function returns 0 or a count on success and a negative `errno` value on failure (`-ENOENT`, `-ENOSPC`, ...), as the kernel's file system code does, and `minifs` prints them with `strerror`:

```text
$ minifs disk.img rmdir /docs
minifs: /docs: Directory not empty
```

## What is left out

Permissions, owners, and timestamps are a few more fields in the inode and change nothing in the structure. More important is what happens when the machine stops in the middle of an operation: `minifs`, like ext2, has no journal, and relies on `fsck` to find the damage afterwards. [Checking Consistency](./08_checking_consistency.md) explains what that means, and how ext3 fixed it.
