#!/usr/bin/env python3
"""Write the first icon group of a 32-bit Windows executable as an .ico file.

    peicon.py <exe> <out.ico>
"""
import struct
import sys

RT_ICON, RT_GROUP_ICON = 3, 14


def sections(pe, nt):
    count = struct.unpack_from("<H", pe, nt + 6)[0]
    opt_size = struct.unpack_from("<H", pe, nt + 20)[0]
    first = nt + 24 + opt_size
    for i in range(count):
        s = first + i * 40
        vsize, vaddr, rsize, raddr = struct.unpack_from("<IIII", pe, s + 8)
        yield vaddr, max(vsize, rsize), raddr


def rva_to_offset(pe, nt, rva):
    for vaddr, size, raddr in sections(pe, nt):
        if vaddr <= rva < vaddr + size:
            return rva - vaddr + raddr
    raise SystemExit("RVA 0x%x is not in a section" % rva)


def directory(pe, base, offset):
    """Entries (id, offset, is_dir) of a resource directory at base+offset."""
    named, ids = struct.unpack_from("<HH", pe, base + offset + 12)
    for i in range(named + ids):
        name, target = struct.unpack_from("<II", pe, base + offset + 16 + i * 8)
        yield (None if name & 0x80000000 else name), target & 0x7FFFFFFF, bool(target & 0x80000000)


def leaf(pe, base, offset):
    """Follow the first entry down to a data entry; return (rva, size)."""
    while True:
        entries = list(directory(pe, base, offset))
        if not entries:
            return None
        _, offset, is_dir = entries[0]
        if not is_dir:
            rva, size = struct.unpack_from("<II", pe, base + offset)
            return rva, size


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    with open(argv[1], "rb") as f:
        pe = f.read()
    nt = struct.unpack_from("<I", pe, 0x3C)[0]
    if pe[nt:nt + 4] != b"PE\0\0":
        raise SystemExit("%s: not a PE file" % argv[1])
    magic = struct.unpack_from("<H", pe, nt + 24)[0]
    dirs = nt + 24 + (96 if magic == 0x10B else 112)
    res_rva = struct.unpack_from("<I", pe, dirs + 2 * 8)[0]
    if not res_rva:
        raise SystemExit("%s: no resources" % argv[1])
    base = rva_to_offset(pe, nt, res_rva)
    types = {tid: off for tid, off, is_dir in directory(pe, base, 0) if is_dir}
    if RT_GROUP_ICON not in types or RT_ICON not in types:
        raise SystemExit("%s: no icon" % argv[1])
    icons = {}
    for iid, off, is_dir in directory(pe, base, types[RT_ICON]):
        found = leaf(pe, base, off) if is_dir else None
        if iid is not None and found:
            icons[iid] = found
    group = leaf(pe, base, types[RT_GROUP_ICON])
    g = pe[rva_to_offset(pe, nt, group[0]):][:group[1]]
    count = struct.unpack_from("<H", g, 4)[0]
    images = []
    for i in range(count):
        w, h, colors, _, planes, bits, size, iid = struct.unpack_from("<BBBBHHIH", g, 6 + i * 14)
        if iid in icons:
            rva, length = icons[iid]
            images.append(((w, h, colors, planes, bits), pe[rva_to_offset(pe, nt, rva):][:length]))
    if not images:
        raise SystemExit("%s: icon group has no images" % argv[1])
    out = bytearray(struct.pack("<HHH", 0, 1, len(images)))
    offset = 6 + 16 * len(images)
    for (w, h, colors, planes, bits), data in images:
        out += struct.pack("<BBBBHHII", w, h, colors, 0, planes, bits, len(data), offset)
        offset += len(data)
    for _, data in images:
        out += data
    with open(argv[2], "wb") as f:
        f.write(out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
