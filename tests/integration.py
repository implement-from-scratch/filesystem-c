"""Integration tests for minifs.

Random operations go both to a file system image, through the minifs
command, and to a model: a Python dictionary of paths. After each phase
the image must hold exactly what the model says, and fsck must find it
clean.

Usage: python3 tests/integration.py ./minifs [wrapper...]
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile

APP = sys.argv[1]
WRAPPER = sys.argv[2:]
failures = []
work = tempfile.mkdtemp(prefix="minifs-test-")
IMG = os.path.join(work, "disk.img")


def check(name, ok, detail=""):
    print(("ok:   " if ok else "FAIL: ") + name + ("" if ok else f"\n{detail}"))
    if not ok:
        failures.append(name)


def fs(*args, data=b""):
    p = subprocess.run(WRAPPER + [APP, IMG, *args], input=data, capture_output=True, timeout=120)
    return p.returncode, p.stdout, p.stderr.decode()


def listing(path):
    rc, out, err = fs("ls", path)
    entries = {}
    for line in out.decode().splitlines():
        kind, ino, links, size, name = line.split(None, 4)
        entries[name] = (kind, int(ino), int(links), int(size))
    return entries


def fsck_clean():
    rc, out, _ = fs("fsck")
    return rc == 0 and out == b"clean\n", out.decode()


rc, _, err = fs("mkfs", "4096")
check("mkfs makes a clean file system", rc == 0 and fsck_clean()[0], err)

# ---- 1. random operations against a model ----------------------------------
rng = random.Random(1)
files = {}          # path -> bytes
dirs = {"/"}        # paths of directories
names = [f"n{i}" for i in range(12)]


def random_parent():
    return rng.choice(sorted(dirs))


def join(d, n):
    return (d.rstrip("/") + "/" + n) if d != "/" else "/" + n


def children(d):
    prefix = d.rstrip("/") + "/"
    return [p for p in list(files) + list(dirs) if p != d and p.startswith(prefix)]


mismatches = []
for step in range(400):
    op = rng.random()
    path = join(random_parent(), rng.choice(names))
    if op < 0.35:
        data = bytes(rng.randrange(256) for _ in range(rng.choice([0, 10, 1000, 5000, 20000])))
        rc, _, err = fs("write", path, data=data)
        expect_ok = path not in dirs
        if expect_ok:
            files[path] = data
    elif op < 0.45:
        data = os.urandom(rng.randrange(1, 3000))
        rc, _, err = fs("append", path, data=data)
        expect_ok = path not in dirs
        if expect_ok:
            files[path] = files.get(path, b"") + data
    elif op < 0.60:
        rc, _, err = fs("mkdir", path)
        expect_ok = path not in dirs and path not in files
        if expect_ok:
            dirs.add(path)
    elif op < 0.75:
        rc, _, err = fs("rm", path)
        expect_ok = path in files
        if expect_ok:
            del files[path]
    elif op < 0.85:
        rc, _, err = fs("rmdir", path)
        expect_ok = path in dirs and not children(path)
        if expect_ok:
            dirs.discard(path)
    else:
        size = rng.choice([0, 100, 1024, 4000, 30000])
        rc, _, err = fs("truncate", path, str(size))
        expect_ok = path not in dirs
        if expect_ok:
            old = files.get(path, b"")
            files[path] = old[:size] + b"\0" * max(0, size - len(old))
    if (rc == 0) != expect_ok:
        mismatches.append(f"step {step}: {op:.2f} {path}: rc {rc} {err.strip()}")
check("400 random operations succeed or fail as the model says", not mismatches,
      "\n".join(mismatches[:10]))


def compare():
    bad = []
    for d in sorted(dirs):
        want = sorted(p.rsplit("/", 1)[1] for p in children(d) if p.rsplit("/", 1)[0] == d.rstrip("/"))
        got = sorted(n for n in listing(d) if n not in (".", ".."))
        if want != got:
            bad.append(f"{d}: {got} != {want}")
    for p, data in sorted(files.items()):
        rc, out, _ = fs("cat", p)
        if rc != 0 or out != data:
            bad.append(f"{p}: {len(out)} bytes, want {len(data)}")
    return bad


bad = compare()
check(f"the image matches the model ({len(files)} files, {len(dirs)} directories)", not bad,
      "\n".join(bad[:10]))
ok, report = fsck_clean()
check("fsck finds it clean", ok, report)

# ---- 2. renames and links ---------------------------------------------------
fs("mkdir", "/r")
fs("mkdir", "/r/inner")
fs("write", "/r/inner/f", data=b"moved with its directory")
rc1, _, _ = fs("mv", "/r/inner", "/inner-moved")
rc2, out, _ = fs("cat", "/inner-moved/f")
rc3, _, err3 = fs("mv", "/r", "/r/sub")
check("a directory moves with its contents; not into itself",
      rc1 == 0 and out == b"moved with its directory" and rc3 == 1 and "Invalid argument" in err3,
      err3)
fs("write", "/linked", data=b"one inode, two names")
fs("ln", "/linked", "/r/also")
fs("rm", "/linked")
rc, out, _ = fs("cat", "/r/also")
stat = dict(line.split(" ", 1) for line in fs("stat", "/r/also")[1].decode().splitlines())
check("a hard link keeps the data after the first name goes",
      out == b"one inode, two names" and stat["links"] == "1", str(stat))
ok, report = fsck_clean()
check("fsck is clean after renames and links", ok, report)

# ---- 3. big and sparse files ------------------------------------------------
big = os.urandom(400 * 1024)
fs("write", "/big", data=big)
rc, out, _ = fs("cat", "/big")
stat = dict(line.split(" ", 1) for line in fs("stat", "/big")[1].decode().splitlines())
check("a 400 KiB file uses direct, indirect, and double indirect blocks",
      out == big and stat["blocks"] == str(400 + 1 + 2), str(stat))
before = fs("df")[1]
fs("writeat", "/sparse", "3000000", data=b"far away")
rc, out, _ = fs("cat", "/sparse")
stat = dict(line.split(" ", 1) for line in fs("stat", "/sparse")[1].decode().splitlines())
check("a sparse file reads zeros in its hole and uses 3 blocks",
      len(out) == 3000008 and out[:3000000] == b"\0" * 3000000 and out[3000000:] == b"far away" and
      stat["blocks"] == "3", str(stat))
fs("rm", "/big")
fs("rm", "/sparse")
ok, report = fsck_clean()
check("fsck is clean after big files come and go", ok, report)

# ---- 4. running out of space, and getting it all back -----------------------
before = fs("df")[1]
rc, _, err = fs("write", "/huge", data=b"x" * (8 * 1024 * 1024))
full = fs("df")[1]
fs("rm", "/huge")
after = fs("df")[1]
check("a write larger than the disk fails with ENOSPC", rc == 1 and "No space left" in err, err)
check("deleting the file gives every block back", before == after and b"free 0" in full,
      (before + full + after).decode())
ok, report = fsck_clean()
check("fsck is clean after the disk filled up", ok, report)

# ---- 5. fsck notices damage -------------------------------------------------
fs("write", "/victim", data=b"some data")
ino = int(dict(line.split(" ", 1) for line in fs("stat", "/victim")[1].decode().splitlines())["inode"])
with open(IMG, "r+b") as f:
    sb = f.read(36)
    inode_bitmap = int.from_bytes(sb[16:20], "little")
    f.seek(inode_bitmap * 1024 + ino // 8)
    byte = f.read(1)[0]
    f.seek(inode_bitmap * 1024 + ino // 8)
    f.write(bytes([byte & ~(1 << (ino % 8))]))  # mark the file's inode free
rc, out, _ = fs("fsck")
check("fsck reports an inode marked free but in use", rc == 4 and b"names free inode" in out,
      out.decode())

# Samples for the guide.
shutil.copy(IMG, IMG + ".bak")
fs("mkfs", "1024")
fs("mkdir", "/docs")
fs("write", "/docs/hello.txt", data=b"hello, world\n")
fs("ln", "/docs/hello.txt", "/hello")
print("---- minifs disk.img ls / ; ls /docs ; stat /hello ; df ; fsck ----")
for args in (("ls", "/"), ("ls", "/docs"), ("stat", "/hello"), ("df",), ("fsck",)):
    print(fs(*args)[1].decode(), end="")
print("---- end of samples ----")

shutil.rmtree(work)
if failures:
    print(f"{len(failures)} integration test(s) failed.")
    sys.exit(1)
print("All integration tests passed.")
