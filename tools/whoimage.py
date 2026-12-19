#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Names the cache image a guest address lies in, from a log package.

The package carries the cache's image table (cache-images.bin: the address of each
image, its inode and the offset of its path in the paths blob) and the paths
themselves (cache-paths.bin). The image table's entries are in the order the
cache's own image list is, so the index of an image is its place in the table.

    whoimage.py PACKAGE [ADDRESS ...]

The addresses may be given in hex with or without a 0x; without any, every image
of the table is named.
"""
import struct
import sys


def load(package):
    images = open(package + '/cache-images.bin', 'rb').read()
    paths = open(package + '/cache-paths.bin', 'rb').read()
    entries = []
    for i in range(len(images) // 32):
        addr, mtime, ino, path_off, pad = struct.unpack_from('<QQQII', images, i * 32)
        entries.append((addr, path_off))
    return entries, paths


def bases(package, entries):
    """The cache's base and the paths blob's own offset in it, from the log."""
    import re
    log = open(package + '/ikernel.log', 'rb').read().decode('utf-8', 'replace')
    m = re.search(r'cache-paths\.bin: (\d+) bytes at (0x[0-9a-f]+)', log)
    base = int(re.search(r'files are mapped, base (0x[0-9a-f]+)', log).group(1), 16)
    return base, int(m.group(2), 16) - base


def name(entries, paths, lo, addr):
    best = None
    for a, path_off in entries:
        if a <= addr and (best is None or a > best[0]):
            best = (a, path_off)
    if not best:
        return '(not in the cache)'
    a, path_off = best
    off = path_off - lo
    end = paths.find(b'\x00', off)
    return '%s + 0x%x' % (paths[off:end].decode('utf-8', 'replace'), addr - a)


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    package = argv[1].rstrip('/')
    entries, paths = load(package)
    base, lo = bases(package, entries)
    print('cache base', hex(base), 'paths at', hex(lo), 'images', len(entries))
    for arg in argv[2:]:
        addr = int(arg, 16)
        print(hex(addr), '->', name(entries, paths, lo, addr))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
