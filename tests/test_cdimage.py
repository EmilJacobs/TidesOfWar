#!/usr/bin/env python3
"""Tests of tools/cdimage.py on small synthetic images (no game files needed).

    python3 tests/test_cdimage.py

A tiny ISO 9660 file system with mixed-case names (as on the Tides of War CDs)
is wrapped as a .cue/.bin and as an Alcohol .mds/.mdf with audio tracks. The
MDS writer here follows the fields cdimage.py reads; real images were checked
by hand (see README.md).
"""
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
CDIMAGE = os.path.join(HERE, "..", "tools", "cdimage.py")
S = 2048


def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def dir_record(name, lba, size, is_dir):
    n = name if isinstance(name, bytes) else name.encode()
    length = 33 + len(n) + (1 - len(n) % 2)
    rec = bytes([length, 0]) + both32(lba) + both32(size) + bytes(7) + bytes([2 if is_dir else 0, 0, 0])
    rec += both16(1) + bytes([len(n)]) + n
    return rec + bytes(length - len(rec))


def make_iso(label, files):
    """files: {"Dir/Name.ext": bytes}; one directory level is enough here."""
    dirs = sorted({p.split("/")[0] for p in files if "/" in p})
    root_lba, lba = 18, 19
    dir_lba = {}
    for d in dirs:
        dir_lba[d] = lba
        lba += 1
    file_lba = {}
    for p in sorted(files):
        file_lba[p] = lba
        lba += max(1, (len(files[p]) + S - 1) // S)
    total = lba

    def directory(self_lba, parent_lba, entries):
        block = dir_record(b"\x00", self_lba, S, True) + dir_record(b"\x01", parent_lba, S, True)
        for name, (elba, size, is_dir) in sorted(entries.items()):
            block += dir_record(name if is_dir else name + ";1", elba, size, is_dir)
        assert len(block) <= S
        return block + bytes(S - len(block))

    root_entries = {d: (dir_lba[d], S, True) for d in dirs}
    for p in files:
        if "/" not in p:
            root_entries[p] = (file_lba[p], len(files[p]), False)
    img = bytearray(total * S)
    pvd = bytearray(S)
    pvd[0:6] = b"\x01CD001"
    pvd[6] = 1
    pvd[40:72] = label.encode().ljust(32)
    pvd[80:88] = both32(total)
    pvd[156:156 + 34] = dir_record(b"\x00", root_lba, S, True)
    img[16 * S:17 * S] = pvd
    img[17 * S:17 * S + 7] = b"\xffCD001\x01"
    img[root_lba * S:(root_lba + 1) * S] = directory(root_lba, root_lba, root_entries)
    for d in dirs:
        entries = {p.split("/", 1)[1]: (file_lba[p], len(files[p]), False)
                   for p in files if p.startswith(d + "/")}
        img[dir_lba[d] * S:(dir_lba[d] + 1) * S] = directory(dir_lba[d], root_lba, entries)
    for p, data in files.items():
        img[file_lba[p] * S:file_lba[p] * S + len(data)] = data
    return bytes(img)


def raw_mode1(iso, extra=0):
    """2048-byte sectors as raw 2352 (+extra subchannel) mode 1 sectors."""
    out = bytearray()
    for i in range(len(iso) // S):
        out += b"\x00" + b"\xff" * 10 + b"\x00" + bytes([0, 2, 0, 1])
        out += iso[i * S:(i + 1) * S] + bytes(288 + extra)
    return bytes(out)


def audio(frames, value, extra=0):
    sector = struct.pack("<h", value) * (2352 // 2)
    return (sector + bytes(extra)) * frames


FILES = {
    "TOW.exe": b"MZ" + bytes(5000),
    "Menu.exe": b"MZmenu",
    "BaggX_1/intro.avi": bytes(range(256)) * 20,
    "setup/DATA.TAG": b"tag",
}


def run(image, out):
    subprocess.run([sys.executable, "-I", CDIMAGE, image, out], check=True, stdout=subprocess.DEVNULL)


def info(out):
    with open(os.path.join(out, "info")) as f:
        return dict(line.strip().split("=", 1) for line in f)


def write_file(path, data):
    with open(path, "wb") as f:
        f.write(data)


class CdImageTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        self.iso = make_iso("TOW_ANGLISH", FILES)

    def tearDown(self):
        self.tmp.cleanup()

    def check_files(self, out):
        for p, data in FILES.items():
            with open(os.path.join(out, "files", *p.split("/")), "rb") as f:
                self.assertEqual(f.read(), data, p)

    def check_wav(self, path, frames, value):
        with wave.open(path) as w:
            self.assertEqual((w.getnchannels(), w.getsampwidth(), w.getframerate()), (2, 2, 44100))
            self.assertEqual(w.getnframes(), frames * 588)
            first = struct.unpack("<h", w.readframes(1)[:2])[0]
            self.assertEqual(first, value)

    def test_iso(self):
        image = os.path.join(self.dir, "cd.iso")
        write_file(image, self.iso)
        out = os.path.join(self.dir, "out")
        run(image, out)
        self.check_files(out)
        self.assertEqual(info(out)["label"], "TOW_ANGLISH")
        self.assertEqual(info(out)["tracks"], "1")

    def test_cue_single_bin(self):
        data = raw_mode1(self.iso)
        data_frames = len(self.iso) // S
        bin_data = data + audio(100, 1000) + audio(50, -2000)
        write_file(os.path.join(self.dir, "Disc One.bin"), bin_data)
        cue = os.path.join(self.dir, "disc.cue")

        def msf(f):
            return "%02d:%02d:%02d" % (f // 4500, f // 75 % 60, f % 75)

        write_file(cue, (
            'FILE "Disc One.bin" BINARY\n'
            "  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n"
            "  TRACK 02 AUDIO\n    INDEX 00 %s\n    INDEX 01 %s\n"
            "  TRACK 03 AUDIO\n    INDEX 01 %s\n"
            % (msf(data_frames - 2), msf(data_frames), msf(data_frames + 100))).encode())
        out = os.path.join(self.dir, "out")
        run(cue, out)
        self.check_files(out)
        self.check_wav(os.path.join(out, "track02.wav"), 100, 1000)
        self.check_wav(os.path.join(out, "track03.wav"), 50, -2000)
        self.assertEqual(info(out), {"label": "TOW_ANGLISH", "data_frames": str(data_frames), "tracks": "3"})

    def test_mds(self):
        extra = 96  # subchannel, as in the Tides of War images (2448-byte sectors)
        data = raw_mode1(self.iso, extra)
        data_frames = len(self.iso) // S
        a1, a2 = audio(30, 7, extra), audio(20, -7, extra)
        write_file(os.path.join(self.dir, "TOW_ANGLISH.mdf"), data + a1 + a2)
        tracks = [(0xAA, 1, 0), (0xA9, 2, len(data)), (0xA9, 3, len(data) + len(a1))]
        session_offset, block_offset = 0x58, 0x58 + 24
        blocks = [(0x00, 0xA0, 0), (0x00, 0xA1, 0), (0x00, 0xA2, 0)] + tracks
        mds = bytearray(block_offset + 80 * len(blocks))
        mds[0:16] = b"MEDIA DESCRIPTOR"
        struct.pack_into("<I", mds, 0x50, session_offset)
        mds[session_offset + 10] = len(blocks)
        struct.pack_into("<I", mds, session_offset + 20, block_offset)
        for i, (mode, point, offset) in enumerate(blocks):
            b = block_offset + 80 * i
            mds[b], mds[b + 4] = mode, point
            if point < 0xA0:
                struct.pack_into("<H", mds, b + 0x10, 2352 + extra)
                struct.pack_into("<Q", mds, b + 0x28, offset)
        image = os.path.join(self.dir, "TOW_ANGLISH.mds")
        write_file(image, mds)
        out = os.path.join(self.dir, "out")
        run(image, out)
        self.check_files(out)
        self.check_wav(os.path.join(out, "track02.wav"), 30, 7)
        self.check_wav(os.path.join(out, "track03.wav"), 20, -7)
        self.assertEqual(info(out)["data_frames"], str(data_frames))

    def test_unsafe_name_refused(self):
        iso = bytearray(make_iso("TOW_ANGLISH", {"ab": b"x"}))
        pos = iso.index(b"ab;1", 18 * S)
        iso[pos:pos + 2] = b".."
        image = os.path.join(self.dir, "bad.iso")
        write_file(image, iso)
        r = subprocess.run([sys.executable, "-I", CDIMAGE, image, os.path.join(self.dir, "out")],
                           capture_output=True, text=True)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("unsafe file name", r.stderr)


if __name__ == "__main__":
    unittest.main()
