#!/usr/bin/env python3
"""ktfs.py - build, inspect, edit and check KTFS v2 disk images.

The on-disk format is described in src/sys/ktfs.h; this tool follows the same
rules as the kernel driver (src/sys/ktfs.c) so images it writes mount in LUMON OS
and images the OS modified can be checked here.

Commands:
  mkfs  -o IMG [--size 16M] [--inodes 256] [SRC[:DEST] ...]
                                  build a fresh image, copying host files in
  ls    [-l] IMG [PATH]           list a directory
  cat   IMG PATH                  print a file
  get   IMG PATH OUT              copy a file out of the image
  add   IMG SRC [DEST]            copy a host file into the image (replaces DEST)
  rm    IMG PATH                  delete a file or symlink
  mkdir IMG PATH                  create a directory (and missing parents)
  check IMG                       check the image for consistency (fsck)

DEST is a path inside the image. It defaults to /<basename of SRC>; a DEST
ending in "/" means "inside this directory". Missing directories are created.
"""

import argparse
import struct
import sys
import time

BLKSZ = 512
INOSZ = 64
DENSZ = 64
NAME_MAX = DENSZ - 2 - 1  # 61 characters plus the null terminator
PATH_MAX = 256
SYMLINK_MAX_DEPTH = 8
MAGIC = 0x3246544B  # "KTF2"
VERSION = 2
NDIRECT = 7
NDINDIRECT = 2
PTRS = BLKSZ // 4  # pointers per indirect block
ROOT = 1

FLAG_IN_USE = 1 << 0
FLAG_DIR = 1 << 1
FLAG_SYMLINK = 1 << 2

SB_FMT = "<IIIIIH"
INODE_FMT = "<IIHHII7IIIII"
DENT_FMT = "<H62s"
assert struct.calcsize(INODE_FMT) == INOSZ
assert struct.calcsize(DENT_FMT) == DENSZ


class KtfsError(Exception):
    pass


class Inode:
    """In-memory copy of one 64-byte inode."""

    def __init__(self, raw=None):
        if raw is None:
            raw = bytes(INOSZ)
        f = struct.unpack(INODE_FMT, raw)
        self.size, self.flags, self.nlink, self.reserved, self.ctime, self.mtime = f[:6]
        self.block = list(f[6:6 + NDIRECT])
        self.indirect = f[6 + NDIRECT]
        self.dindirect = list(f[7 + NDIRECT:7 + NDIRECT + NDINDIRECT])
        self.tindirect = f[7 + NDIRECT + NDINDIRECT]

    def pack(self):
        return struct.pack(INODE_FMT, self.size, self.flags, self.nlink, self.reserved,
                           self.ctime, self.mtime, *self.block, self.indirect,
                           *self.dindirect, self.tindirect)

    @property
    def is_dir(self):
        return bool(self.flags & FLAG_DIR)

    @property
    def is_symlink(self):
        return bool(self.flags & FLAG_SYMLINK)

    @property
    def in_use(self):
        return bool(self.flags & FLAG_IN_USE)

    def trees(self):
        """(field name, index, depth) of every indirect tree root."""
        yield ("indirect", None, 1)
        for i in range(NDINDIRECT):
            yield ("dindirect", i, 2)
        yield ("tindirect", None, 3)

    def get_root(self, field, i):
        return getattr(self, field) if i is None else getattr(self, field)[i]

    def set_root(self, field, i, value):
        if i is None:
            setattr(self, field, value)
        else:
            getattr(self, field)[i] = value


def tree_span(depth):
    """Number of data blocks one tree of the given depth can address."""
    return PTRS ** depth


class Image:
    """A KTFS v2 image held in memory."""

    def __init__(self, data):
        self.data = bytearray(data)
        if len(self.data) < BLKSZ:
            raise KtfsError("image is smaller than one block")
        (self.magic, self.version, self.block_count, self.bitmap_blocks,
         self.inode_blocks, self.root) = struct.unpack_from(SB_FMT, self.data, 0)
        if self.magic != MAGIC or self.version != VERSION:
            raise KtfsError("not a KTFS v2 image (magic %#x, version %d)" % (self.magic, self.version))
        if self.block_count * BLKSZ > len(self.data):
            raise KtfsError("superblock says %d blocks but the file holds %d"
                            % (self.block_count, len(self.data) // BLKSZ))
        self.first_data = 1 + self.bitmap_blocks + self.inode_blocks
        self.ninodes = min(self.inode_blocks * (BLKSZ // INOSZ), 0xFFFF)
        self.now = int(time.time())

    # --- blocks and bitmap ---------------------------------------------------

    def read_block(self, n):
        return bytes(self.data[n * BLKSZ:(n + 1) * BLKSZ])

    def write_block(self, n, buf):
        assert len(buf) == BLKSZ
        self.data[n * BLKSZ:(n + 1) * BLKSZ] = buf

    def bit(self, n):
        byte = BLKSZ + n // 8
        return (self.data[byte] >> (n % 8)) & 1

    def set_bit(self, n, used):
        byte = BLKSZ + n // 8
        if used:
            self.data[byte] |= 1 << (n % 8)
        else:
            self.data[byte] &= ~(1 << (n % 8)) & 0xFF

    def alloc_block(self):
        """Allocate a zeroed block; same first-fit order as the kernel."""
        for n in range(self.first_data + 1, self.block_count):
            if not self.bit(n):
                self.set_bit(n, 1)
                self.write_block(n, bytes(BLKSZ))
                return n
        raise KtfsError("disk full: no free data blocks")

    def free_block(self, n):
        self.set_bit(n, 0)

    def rel_to_abs(self, rel):
        return self.first_data + rel if rel else 0

    def abs_to_rel(self, n):
        return n - self.first_data if n else 0

    def read_ptrs(self, n):
        return list(struct.unpack("<%dI" % PTRS, self.read_block(n)))

    def write_ptrs(self, n, ptrs):
        self.write_block(n, struct.pack("<%dI" % PTRS, *ptrs))

    # --- inodes --------------------------------------------------------------

    def inode_pos(self, inum):
        if not 0 <= inum < self.ninodes:
            raise KtfsError("inode %d out of range" % inum)
        return (1 + self.bitmap_blocks) * BLKSZ + inum * INOSZ

    def read_inode(self, inum):
        pos = self.inode_pos(inum)
        return Inode(bytes(self.data[pos:pos + INOSZ]))

    def write_inode(self, inum, ino):
        pos = self.inode_pos(inum)
        self.data[pos:pos + INOSZ] = ino.pack()

    def alloc_inode(self, flags):
        for inum in range(ROOT + 1, self.ninodes):
            if not self.read_inode(inum).in_use:
                ino = Inode()
                ino.flags = FLAG_IN_USE | flags
                ino.nlink = 1
                ino.ctime = ino.mtime = self.now
                self.write_inode(inum, ino)
                return inum, ino
        raise KtfsError("no free inodes (rebuild with a larger --inodes)")

    # --- block mapping (mirrors ktfs_get/set_data_block_num) -----------------

    def locate(self, ino, idx):
        """Return ("direct", i) or (field, i, depth, index-in-tree) for file block idx."""
        if idx < NDIRECT:
            return ("direct", idx)
        idx -= NDIRECT
        for field, i, depth in ino.trees():
            if idx < tree_span(depth):
                return (field, i, depth, idx)
            idx -= tree_span(depth)
        raise KtfsError("file block %d is beyond the largest KTFS file" % (idx,))

    def get_block(self, ino, idx):
        loc = self.locate(ino, idx)
        if loc[0] == "direct":
            return self.rel_to_abs(ino.block[loc[1]])
        field, i, depth, idx = loc
        rel = ino.get_root(field, i)
        span = tree_span(depth - 1)
        for _ in range(depth):
            if rel == 0:
                return 0
            rel = self.read_ptrs(self.rel_to_abs(rel))[idx // span]
            idx %= span
            span //= PTRS
        return self.rel_to_abs(rel)

    def set_block(self, ino, idx, abs_block):
        """Point file block idx at abs_block, allocating indirect blocks as needed."""
        new_rel = self.abs_to_rel(abs_block)
        loc = self.locate(ino, idx)
        if loc[0] == "direct":
            ino.block[loc[1]] = new_rel
            return
        field, i, depth, idx = loc
        rel = ino.get_root(field, i)
        if rel == 0:
            rel = self.abs_to_rel(self.alloc_block())
            ino.set_root(field, i, rel)
        span = tree_span(depth - 1)
        for level in range(depth, 0, -1):
            n = self.rel_to_abs(rel)
            ptrs = self.read_ptrs(n)
            slot = idx // span
            if level == 1:
                ptrs[slot] = new_rel
                self.write_ptrs(n, ptrs)
                return
            if ptrs[slot] == 0:
                ptrs[slot] = self.abs_to_rel(self.alloc_block())
                self.write_ptrs(n, ptrs)
            rel = ptrs[slot]
            idx %= span
            span //= PTRS

    def tree_blocks(self, rel, depth):
        """Yield (abs block, is_indirect) for every block in a pointer tree."""
        if rel == 0:
            return
        n = self.rel_to_abs(rel)
        if depth > 0:
            for p in self.read_ptrs(n):
                yield from self.tree_blocks(p, depth - 1)
        yield (n, depth > 0)

    def inode_blocks_used(self, ino):
        for rel in ino.block:
            yield from self.tree_blocks(rel, 0)
        for field, i, depth in ino.trees():
            yield from self.tree_blocks(ino.get_root(field, i), depth)

    def free_inode(self, inum, ino):
        for n, _ in list(self.inode_blocks_used(ino)):
            self.free_block(n)
        self.write_inode(inum, Inode())

    # --- file data -----------------------------------------------------------

    def read_data(self, ino):
        out = bytearray()
        for idx in range((ino.size + BLKSZ - 1) // BLKSZ):
            n = self.get_block(ino, idx)
            if n == 0:
                break  # hole: the kernel stops reading here too
            out += self.read_block(n)
        return bytes(out[:ino.size])

    def extend(self, ino, new_size):
        """Grow ino to new_size bytes, allocating zeroed blocks (ktfs_inode_extend)."""
        if new_size > 0xFFFFFFFF:
            raise KtfsError("file too large for KTFS")
        first = (ino.size + BLKSZ - 1) // BLKSZ
        last = (new_size - 1) // BLKSZ if new_size else -1
        for idx in range(first, last + 1):
            if self.get_block(ino, idx) == 0:
                self.set_block(ino, idx, self.alloc_block())
        ino.size = new_size
        ino.mtime = self.now

    def write_at(self, ino, pos, buf):
        end = pos + len(buf)
        assert end <= ino.size
        while pos < end:
            idx, off = divmod(pos, BLKSZ)
            n = self.get_block(ino, idx)
            chunk = min(BLKSZ - off, end - pos)
            block = bytearray(self.read_block(n))
            block[off:off + chunk] = buf[:chunk]
            self.write_block(n, bytes(block))
            buf = buf[chunk:]
            pos += chunk

    # --- directories ---------------------------------------------------------

    def dir_entries(self, dinum):
        """List of (name, inode, byte offset) for a directory."""
        ino = self.read_inode(dinum)
        if not ino.is_dir:
            raise KtfsError("inode %d is not a directory" % dinum)
        data = self.read_data(ino)
        out = []
        for off in range(0, len(data) - len(data) % DENSZ, DENSZ):
            inum, raw = struct.unpack_from(DENT_FMT, data, off)
            if inum != 0:
                out.append((raw.split(b"\0", 1)[0].decode("utf-8", "replace"), inum, off))
        return out

    def dir_find(self, dinum, name):
        for ename, inum, _ in self.dir_entries(dinum):
            if ename == name:
                return inum
        return None

    def dir_add(self, dinum, name, inum):
        check_name(name, allow_dots=True)
        d = self.read_inode(dinum)
        off = d.size
        self.extend(d, off + DENSZ)
        self.write_at(d, off, struct.pack(DENT_FMT, inum, name.encode()))
        self.write_inode(dinum, d)

    def dir_remove(self, dinum, name):
        d = self.read_inode(dinum)
        data = self.read_data(d)
        found = next((off for ename, _, off in self.dir_entries(dinum) if ename == name), None)
        if found is None:
            raise KtfsError("%s: no such entry" % name)
        last = d.size - DENSZ
        if found != last:
            self.write_at(d, found, data[last:last + DENSZ])
        if last % BLKSZ == 0:
            idx = last // BLKSZ
            n = self.get_block(d, idx)
            if n:
                self.set_block(d, idx, 0)
                self.free_block(n)
        d.size = last
        d.mtime = self.now
        self.write_inode(dinum, d)

    # --- paths ---------------------------------------------------------------

    def lookup(self, path, follow_last=True):
        """Walk a path from the root like ktfs_lookup; return the inode number."""
        cur = ROOT
        parts = [p for p in path.split("/") if p]
        followed = 0
        while parts:
            name = parts.pop(0)
            if len(name) > NAME_MAX:
                raise KtfsError("%s: name too long" % name)
            nxt = self.dir_find(cur, name)
            if nxt is None:
                raise KtfsError("%s: no such file or directory" % path)
            ino = self.read_inode(nxt)
            if ino.is_symlink and (parts or follow_last):
                followed += 1
                if followed > SYMLINK_MAX_DEPTH:
                    raise KtfsError("%s: too many levels of symbolic links" % path)
                target = self.read_data(ino).decode("utf-8", "replace")
                if target.startswith("/"):
                    cur = ROOT
                parts = [p for p in target.split("/") if p] + parts
                continue
            if parts and not ino.is_dir:
                raise KtfsError("%s: not a directory" % path)
            cur = nxt
        return cur

    def lookup_parent(self, path):
        path = path.rstrip("/")
        parent, _, name = path.rpartition("/")
        check_name(name)
        pinum = self.lookup(parent or "/")
        if not self.read_inode(pinum).is_dir:
            raise KtfsError("%s: not a directory" % (parent or "/"))
        return pinum, name

    # --- operations ----------------------------------------------------------

    def mkdir(self, path, parents=True):
        cur = ROOT
        built = ""
        for name in [p for p in path.split("/") if p]:
            built += "/" + name
            nxt = self.dir_find(cur, name)
            if nxt is None:
                if not parents and built != "/" + path.strip("/"):
                    raise KtfsError("%s: no such directory" % built)
                nxt, ino = self.alloc_inode(FLAG_DIR)
                ino.nlink = 2
                self.write_inode(nxt, ino)
                self.dir_add(nxt, ".", nxt)
                self.dir_add(nxt, "..", cur)
                self.dir_add(cur, name, nxt)
                parent = self.read_inode(cur)
                parent.nlink += 1
                self.write_inode(cur, parent)
            elif not self.read_inode(nxt).is_dir:
                raise KtfsError("%s: exists and is not a directory" % built)
            cur = nxt
        return cur

    def add_file(self, path, data):
        pinum, name = self.lookup_parent(path)
        old = self.dir_find(pinum, name)
        if old is not None:
            if self.read_inode(old).is_dir:
                raise KtfsError("%s: is a directory" % path)
            self.remove(path)
        inum, ino = self.alloc_inode(0)
        self.extend(ino, len(data))
        self.write_at(ino, 0, data)
        self.write_inode(inum, ino)
        self.dir_add(pinum, name, inum)
        return inum

    def remove(self, path):
        pinum, name = self.lookup_parent(path)
        inum = self.dir_find(pinum, name)
        if inum is None:
            raise KtfsError("%s: no such file" % path)
        ino = self.read_inode(inum)
        if ino.is_dir:
            raise KtfsError("%s: is a directory" % path)
        self.dir_remove(pinum, name)
        if ino.nlink > 1:
            ino.nlink -= 1
            self.write_inode(inum, ino)
        else:
            self.free_inode(inum, ino)


def check_name(name, allow_dots=False):
    if name == "" or (name in (".", "..") and not allow_dots):
        raise KtfsError("%r is not a valid file name" % name)
    if "/" in name or "\0" in name:
        raise KtfsError("%r: names cannot contain '/' or NUL" % name)
    if len(name.encode()) > NAME_MAX:
        raise KtfsError("%s: name longer than %d characters" % (name, NAME_MAX))


def mkfs(size, ninodes):
    block_count = size // BLKSZ
    bitmap_blocks = (block_count + BLKSZ * 8 - 1) // (BLKSZ * 8)
    inode_blocks = (min(ninodes, 0xFFFF) * INOSZ + BLKSZ - 1) // BLKSZ
    first_data = 1 + bitmap_blocks + inode_blocks
    if first_data + 2 >= block_count:
        raise KtfsError("image too small for %d inodes" % ninodes)

    data = bytearray(block_count * BLKSZ)
    struct.pack_into(SB_FMT, data, 0, MAGIC, VERSION, block_count, bitmap_blocks, inode_blocks, ROOT)
    img = Image(data)
    # metadata and reserved data block 0 are used; so is everything past the end
    for n in range(first_data + 1):
        img.set_bit(n, 1)
    for n in range(block_count, bitmap_blocks * BLKSZ * 8):
        img.set_bit(n, 1)

    root = Inode()
    root.flags = FLAG_IN_USE | FLAG_DIR
    root.nlink = 2
    root.ctime = root.mtime = img.now
    img.write_inode(ROOT, root)
    img.dir_add(ROOT, ".", ROOT)
    img.dir_add(ROOT, "..", ROOT)
    return img


def check(img):
    """Return a list of problems found in the image (empty when clean)."""
    problems = []
    refs = {}          # inode -> number of directory entries naming it
    owner = {}         # block -> inode that uses it
    counts = {"files": 0, "dirs": 0, "symlinks": 0}

    def claim(n, inum):
        if not img.first_data < n < img.block_count:
            problems.append("inode %d points at block %d outside the data area" % (inum, n))
            return
        if n in owner:
            problems.append("block %d is used by inode %d and inode %d" % (n, owner[n], inum))
        owner[n] = inum
        if not img.bit(n):
            problems.append("block %d (inode %d) is in use but free in the bitmap" % (n, inum))

    seen_dirs = set()
    queue = [(ROOT, ROOT, "/")]
    visited = set()
    while queue:
        dinum, parent, path = queue.pop(0)
        if dinum in seen_dirs:
            problems.append("directory %s (inode %d) is reachable twice" % (path, dinum))
            continue
        seen_dirs.add(dinum)
        try:
            entries = img.dir_entries(dinum)
        except KtfsError as e:
            problems.append("%s: %s" % (path, e))
            continue
        d = img.read_inode(dinum)
        if d.size % DENSZ:
            problems.append("%s: size %d is not a multiple of %d" % (path, d.size, DENSZ))
        if len(entries) < 2 or entries[0][:2] != (".", dinum) or entries[1][:2] != ("..", parent):
            problems.append("%s: first entries must be '.' -> %d and '..' -> %d" % (path, dinum, parent))
        names = set()
        for name, inum, _ in entries:
            if name in names:
                problems.append("%s: duplicate name %r" % (path, name))
            names.add(name)
            refs[inum] = refs.get(inum, 0) + 1
            if name in (".", ".."):
                continue
            child = img.read_inode(inum)
            full = path.rstrip("/") + "/" + name
            if not child.in_use:
                problems.append("%s names inode %d, which is not in use" % (full, inum))
                continue
            if child.is_dir:
                queue.append((inum, dinum, full))
            elif inum not in visited:
                visited.add(inum)
                counts["symlinks" if child.is_symlink else "files"] += 1
                if child.is_symlink and child.size >= PATH_MAX:
                    problems.append("%s: symlink target longer than %d bytes" % (full, PATH_MAX - 1))
        counts["dirs"] += 1

    for inum in range(img.ninodes):
        ino = img.read_inode(inum)
        if inum == 0:
            if ino.in_use:
                problems.append("reserved inode 0 is marked in use")
            continue
        if not ino.in_use:
            if inum in refs:
                problems.append("inode %d is named by a directory but not in use" % inum)
            continue
        if inum not in refs:
            problems.append("inode %d is in use but no directory names it (leaked)" % inum)
            continue
        if ino.nlink != refs[inum]:
            problems.append("inode %d has nlink %d but %d directory entries name it"
                            % (inum, ino.nlink, refs[inum]))
        try:
            for n, _ in img.inode_blocks_used(ino):
                claim(n, inum)
            if ino.is_dir or ino.is_symlink:
                for idx in range((ino.size + BLKSZ - 1) // BLKSZ):
                    if img.get_block(ino, idx) == 0:
                        problems.append("inode %d has a hole at block %d" % (inum, idx))
                        break
        except KtfsError as e:
            problems.append("inode %d: %s" % (inum, e))

    used_bits = 0
    for n in range(img.block_count):
        if img.bit(n):
            used_bits += 1
            if n > img.first_data and n not in owner:
                problems.append("block %d is marked used but nothing uses it (leaked)" % n)
    for n in range(img.first_data + 1):
        if not img.bit(n):
            problems.append("metadata block %d is marked free" % n)

    counts["used"] = used_bits
    return problems, counts


def fmt_time(t):
    return time.strftime("%Y-%m-%d %H:%M", time.localtime(t)) if t else "-"


def cmd_ls(img, path, long_format):
    inum = img.lookup(path)
    ino = img.read_inode(inum)
    entries = img.dir_entries(inum) if ino.is_dir else [(path.rstrip("/").rpartition("/")[2], inum, 0)]
    for name, child_num, _ in entries:
        child = img.read_inode(child_num)
        if not long_format:
            print(name + ("/" if child.is_dir and name not in (".", "..") else ""))
            continue
        kind = "d" if child.is_dir else "l" if child.is_symlink else "-"
        extra = ""
        if child.is_symlink:
            extra = " -> " + img.read_data(child).decode("utf-8", "replace")
        print("%s %3d %9d %s %5d %s%s" % (kind, child.nlink, child.size, fmt_time(child.mtime),
                                          child_num, name, extra))


def parse_size(text):
    units = {"K": 1024, "M": 1024 ** 2, "G": 1024 ** 3}
    text = text.strip().upper().rstrip("B")
    if text and text[-1] in units:
        return int(float(text[:-1]) * units[text[-1]])
    return int(text)


def split_spec(spec):
    """SRC[:DEST] -> (src, dest path in the image)."""
    src, sep, dest = spec.partition(":")
    base = src.rstrip("/").rpartition("/")[2]
    if not sep or not dest:
        dest = "/" + base
    elif dest.endswith("/"):
        dest = dest + base
    if not dest.startswith("/"):
        dest = "/" + dest
    return src, dest


def ensure_parent(img, dest):
    parent = dest.rstrip("/").rpartition("/")[0]
    if parent:
        img.mkdir(parent)


def load(path):
    with open(path, "rb") as f:
        return Image(f.read())


def save(img, path):
    with open(path, "wb") as f:
        f.write(img.data)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Build, inspect and check KTFS v2 disk images.")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("mkfs", help="build a fresh image")
    p.add_argument("-o", "--output", required=True)
    p.add_argument("--size", default="16M", help="image size (default 16M)")
    p.add_argument("--inodes", type=int, default=256, help="number of inodes (default 256)")
    p.add_argument("files", nargs="*", metavar="SRC[:DEST]")

    p = sub.add_parser("ls", help="list a directory")
    p.add_argument("-l", action="store_true", help="long format")
    p.add_argument("image")
    p.add_argument("path", nargs="?", default="/")

    for name, helptext in (("cat", "print a file"), ("rm", "delete a file or symlink"),
                           ("mkdir", "create a directory")):
        p = sub.add_parser(name, help=helptext)
        p.add_argument("image")
        p.add_argument("path")

    p = sub.add_parser("get", help="copy a file out of the image")
    p.add_argument("image")
    p.add_argument("path")
    p.add_argument("out")

    p = sub.add_parser("add", help="copy a host file into the image")
    p.add_argument("image")
    p.add_argument("src")
    p.add_argument("dest", nargs="?")

    p = sub.add_parser("check", help="check the image for consistency")
    p.add_argument("image")

    args = ap.parse_args(argv)
    try:
        if args.cmd == "mkfs":
            img = mkfs(parse_size(args.size), args.inodes)
            for spec in args.files:
                src, dest = split_spec(spec)
                with open(src, "rb") as f:
                    data = f.read()
                ensure_parent(img, dest)
                img.add_file(dest, data)
            save(img, args.output)
            print("%s: %d blocks, %d inodes, %d file(s)" % (args.output, img.block_count,
                                                            img.ninodes, len(args.files)))
        elif args.cmd == "ls":
            cmd_ls(load(args.image), args.path, args.l)
        elif args.cmd in ("cat", "get"):
            img = load(args.image)
            ino = img.read_inode(img.lookup(args.path))
            if ino.is_dir:
                raise KtfsError("%s: is a directory" % args.path)
            data = img.read_data(ino)
            if args.cmd == "cat":
                sys.stdout.buffer.write(data)
            else:
                with open(args.out, "wb") as f:
                    f.write(data)
        elif args.cmd == "add":
            img = load(args.image)
            src, dest = split_spec(args.src + (":" + args.dest if args.dest else ""))
            with open(src, "rb") as f:
                data = f.read()
            ensure_parent(img, dest)
            img.add_file(dest, data)
            save(img, args.image)
        elif args.cmd == "rm":
            img = load(args.image)
            img.remove(args.path)
            save(img, args.image)
        elif args.cmd == "mkdir":
            img = load(args.image)
            img.mkdir(args.path)
            save(img, args.image)
        elif args.cmd == "check":
            img = load(args.image)
            problems, counts = check(img)
            for msg in problems:
                print("ktfs check: " + msg)
            print("%s: %d dirs, %d files, %d symlinks, %d/%d blocks used, %s"
                  % (args.image, counts["dirs"], counts["files"], counts["symlinks"], counts["used"],
                     img.block_count, "clean" if not problems else "%d problem(s)" % len(problems)))
            return 1 if problems else 0
    except (KtfsError, OSError) as e:
        print("ktfs: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
