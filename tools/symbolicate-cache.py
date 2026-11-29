#!/usr/bin/env python3
"""Resolve a runtime address of the iOS dyld shared cache to an image and offset.

The kernel's SMP sampler (bsd/dev/sweet_sample.c) prints "SMP <proc> t<N> pc 0x... lr
0x... bt ..." plus "slide" and "mh" for the task. pc/lr/bt are *runtime* addresses; the
shared cache is mapped at (preferred address + shared-region slide), so subtracting the slide
gives the address the cache was built at - exactly what the cache's image list contains.

usage: symbolicate-cache.py --cache DIR [--slide HEX] ADDR [ADDR ...]
       --cache DIR  directory with dyld_shared_cache_arm64 plus its subcaches (the IPSW's
                    /System/Library/Caches/com.apple.dyld, mounted with apfs-fuse)
No disassembler needed: the image list (address -> path) and the per-subcache mapping
(address range -> file) are enough to name the library and the offset inside it.
"""
import argparse
import os
import struct
import sys

IMAGE_INFO_OFFSET_CANDIDATES = (0x270,)          # found by scanning; see the doc note
MAPPING_OFFSET_FIELD = 0x10                       # char magic[16] then mappingOffset/mappingCount


def read_header(path):
    with open(path, "rb") as f:
        head = f.read(0x220)
    if len(head) < 0x220 or not head.startswith(b"dyld_v1"):
        return None
    mapping_offset, mapping_count = struct.unpack_from("<II", head, MAPPING_OFFSET_FIELD)
    if not (0 < mapping_offset < len(head)) or not (0 < mapping_count < 64):
        return None
    addr, size, file_off, _maxp, _initp = struct.unpack_from("<QQQII", head, mapping_offset)
    return {"addr": addr, "size": size, "file_off": file_off}


def load_images(main_path):
    with open(main_path, "rb") as f:
        data = f.read()
    best = []
    for base in IMAGE_INFO_OFFSET_CANDIDATES:
        recs = []
        k = base
        while k + 32 <= len(data):
            addr, _mtime, _inode, path_off, _pad = struct.unpack_from("<QQQII", data, k)
            if not (0x180000000 <= addr < 0x8000000000) or addr % 8:
                break
            if not (0 < path_off < len(data)):
                break
            end = data.find(b"\0", path_off, min(len(data), path_off + 200))
            if end < 0 or not data[path_off:end].startswith(b"/"):
                break
            recs.append((addr, data[path_off:end].decode("utf-8", "replace")))
            k += 32
        if len(recs) > len(best):
            best = recs
    return best


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--cache", required=True)
    ap.add_argument("--slide", default="0", help="shared region slide from the SMP/CRASH line")
    ap.add_argument("addresses", nargs="+")
    args = ap.parse_args(argv[1:])

    images = load_images(os.path.join(args.cache, "dyld_shared_cache_arm64"))
    if not images:
        sys.stderr.write("no image list found in the main cache file\n")
        return 1

    maps = []
    for name in sorted(os.listdir(args.cache)):
        if not name.startswith("dyld_shared_cache_arm64") or name.endswith(".symbols"):
            continue
        h = read_header(os.path.join(args.cache, name))
        if h:
            maps.append((h["addr"], h["size"], h["file_off"], name))

    slide = int(args.slide, 0)
    for text in args.addresses:
        runtime = int(text, 0)
        preferred = runtime - slide
        image = max((i for i in images if i[0] <= preferred), key=lambda i: i[0], default=None)
        where = [m for m in maps if m[0] <= preferred < m[0] + m[1]]
        if image is None:
            print("%#x: outside the shared cache" % runtime)
            continue
        delta = preferred - image[0]
        if where:
            _a, _s, file_off, name = where[0]
            print("%#x -> %s + 0x%x   (preferred %#x, %s file offset 0x%x)"
                  % (runtime, image[1], delta, preferred, name, file_off + preferred - where[0][0]))
        else:
            print("%#x -> %s + 0x%x   (preferred %#x)" % (runtime, image[1], delta, preferred))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
