#!/usr/bin/env python3
"""Extract a Tides of War CD image into a directory Wine can use as a CD.

    cdimage.py <image> <outdir>

<image> is one of:
  - an Alcohol 120% image (.mds with its .mdf next to it),
  - a CUE sheet (.cue with its .bin file(s)),
  - a plain ISO 9660 image (.iso; data only, so no CD music).

<outdir> receives:
  - files/        the ISO 9660 file system of the data track (names as stored),
  - trackNN.wav   each audio track (44.1 kHz, 16-bit stereo),
  - info          key=value lines: label (volume id), data_frames (frames
                  before the first audio track), tracks (number of tracks).

Only plain ISO 9660 (no Joliet or Rock Ridge) is read, as on the Tides of War
CDs; bsdtar stumbles over their lower-case ISO 9660 names.
"""
import os
import struct
import sys
import wave

SECTOR = 2048
RAW = 2352


class Track:
    def __init__(self, number, kind, path, offset, sector_size, sectors, data_offset=0):
        self.number = number      # 1-based
        self.kind = kind          # "data" or "audio"
        self.path = path          # file holding the track
        self.offset = offset      # byte offset of the track's first sector in path
        self.sector_size = sector_size
        self.sectors = sectors    # number of sectors
        self.data_offset = data_offset  # offset of the 2048 user bytes in a data sector

    def __repr__(self):
        return "Track(%d, %s, %s+%d, %d x %d)" % (
            self.number, self.kind, os.path.basename(self.path), self.offset,
            self.sectors, self.sector_size)


# ---- image formats ----

def read_mds(mds_path):
    """Tracks of an Alcohol 120% .mds/.mdf pair (one session)."""
    with open(mds_path, "rb") as f:
        d = f.read()
    if d[:16] != b"MEDIA DESCRIPTOR":
        raise SystemExit("%s: not an MDS file" % mds_path)
    mdf = os.path.splitext(mds_path)[0] + ".mdf"
    if not os.path.exists(mdf):
        for name in os.listdir(os.path.dirname(mds_path) or "."):
            if name.lower() == os.path.basename(mdf).lower():
                mdf = os.path.join(os.path.dirname(mds_path), name)
    if not os.path.exists(mdf):
        raise SystemExit("%s: no .mdf file next to it" % mds_path)
    session = struct.unpack_from("<I", d, 0x50)[0]
    blocks = d[session + 10]
    block_offset = struct.unpack_from("<I", d, session + 20)[0]
    found = []
    for i in range(blocks):
        b = block_offset + i * 80
        mode, point = d[b], d[b + 4]
        if point == 0 or point >= 0xA0:
            continue
        sector_size = struct.unpack_from("<H", d, b + 0x10)[0]
        file_offset = struct.unpack_from("<Q", d, b + 0x28)[0]
        found.append((point, mode, sector_size, file_offset))
    size = os.path.getsize(mdf)
    tracks = []
    for i, (point, mode, sector_size, offset) in enumerate(found):
        end = found[i + 1][3] if i + 1 < len(found) else size
        sectors = (end - offset) // sector_size
        if mode == 0xA9:
            tracks.append(Track(point, "audio", mdf, offset, sector_size, sectors))
        elif mode == 0xAA:  # mode 1
            tracks.append(Track(point, "data", mdf, offset, sector_size, sectors,
                                16 if sector_size >= RAW else 0))
        elif mode == 0xAB:  # mode 2 form 1 (XA)
            tracks.append(Track(point, "data", mdf, offset, sector_size, sectors,
                                24 if sector_size >= RAW else 8))
        else:
            raise SystemExit("%s: track %d has unknown mode 0x%02x" % (mds_path, point, mode))
    return tracks


def msf_frames(text):
    m, s, f = (int(x) for x in text.split(":"))
    return (m * 60 + s) * 75 + f


def read_cue(cue_path):
    """Tracks of a CUE sheet with BINARY files (one or one per track)."""
    base = os.path.dirname(cue_path)
    entries = []  # [file, number, type, index01 frame]
    current_file = None
    with open(cue_path, encoding="latin-1") as f:
        lines = f.read().splitlines()
    for raw_line in lines:
        line = raw_line.strip()
        if not line:
            continue
        word = line.split()[0].upper()
        if word == "FILE":
            name = line[4:].strip()
            if name.startswith('"'):
                name = name[1:name.index('"', 1)]
            else:
                name = name.split()[0]
            path = os.path.join(base, name)
            if not os.path.exists(path):
                for candidate in os.listdir(base or "."):
                    if candidate.lower() == name.lower():
                        path = os.path.join(base, candidate)
            current_file = path
        elif word == "TRACK":
            _, number, kind = line.split()[:3]
            entries.append([current_file, int(number), kind.upper(), None])
        elif word == "INDEX" and entries:
            _, index, position = line.split()[:3]
            if int(index) == 1:
                entries[-1][3] = msf_frames(position)
    tracks = []
    for i, (path, number, kind, start) in enumerate(entries):
        if start is None:
            raise SystemExit("%s: track %d has no INDEX 01" % (cue_path, number))
        if kind == "AUDIO":
            sector_size, data_offset, typ = RAW, 0, "audio"
        elif kind == "MODE1/2352":
            sector_size, data_offset, typ = RAW, 16, "data"
        elif kind == "MODE1/2048":
            sector_size, data_offset, typ = SECTOR, 0, "data"
        elif kind == "MODE2/2352":
            sector_size, data_offset, typ = RAW, 24, "data"
        else:
            raise SystemExit("%s: track %d has unsupported type %s" % (cue_path, number, kind))
        if i + 1 < len(entries) and entries[i + 1][0] == path:
            end_frame = entries[i + 1][3]
            sectors = end_frame - start
        else:
            sectors = os.path.getsize(path) // sector_size - start
        tracks.append(Track(number, typ, path, start * sector_size, sector_size, sectors, data_offset))
    return tracks


def read_iso(iso_path):
    sectors = os.path.getsize(iso_path) // SECTOR
    return [Track(1, "data", iso_path, 0, SECTOR, sectors)]


def read_image(path):
    ext = os.path.splitext(path)[1].lower()
    if ext == ".mds":
        return read_mds(path)
    if ext == ".cue":
        return read_cue(path)
    if ext == ".iso":
        return read_iso(path)
    raise SystemExit("%s: unknown image type (want .mds, .cue or .iso)" % path)


# ---- ISO 9660 ----

class DataTrack:
    """Random access to the 2048-byte user data of a data track."""

    def __init__(self, track):
        self.t = track
        self.f = open(track.path, "rb")

    def read(self, lba, length):
        out = bytearray()
        while length > 0:
            self.f.seek(self.t.offset + lba * self.t.sector_size + self.t.data_offset)
            chunk = self.f.read(min(SECTOR, length))
            if len(chunk) < min(SECTOR, length):
                raise SystemExit("%s: short read at sector %d" % (self.t.path, lba))
            out += chunk
            length -= len(chunk)
            lba += 1
        return bytes(out)


def iso_label(data):
    pvd = data.read(16, SECTOR)
    if pvd[1:6] != b"CD001":
        raise SystemExit("data track has no ISO 9660 file system")
    return pvd[40:72].decode("latin-1").strip()


def iso_extract(data, out):
    pvd = data.read(16, SECTOR)
    root = pvd[156:156 + 34]
    count = 0

    def walk(lba, size, path, depth):
        nonlocal count
        if depth > 32:
            raise SystemExit("ISO 9660: directories nested too deep")
        block = data.read(lba, size)
        pos = 0
        while pos < len(block):
            length = block[pos]
            if length == 0:
                pos = (pos // SECTOR + 1) * SECTOR
                continue
            rec = block[pos:pos + length]
            pos += length
            entry_lba, entry_size = struct.unpack_from("<I", rec, 2)[0], struct.unpack_from("<I", rec, 10)[0]
            flags, name_len = rec[25], rec[32]
            name = rec[33:33 + name_len]
            if name in (b"\x00", b"\x01"):
                continue
            name = name.decode("latin-1").split(";")[0]
            if name.endswith(".") and not flags & 2:
                name = name[:-1]
            if not name or name in (".", "..") or "/" in name or "\\" in name:
                raise SystemExit("ISO 9660: unsafe file name %r" % name)
            target = os.path.join(path, name)
            if flags & 2:
                os.makedirs(target, exist_ok=True)
                walk(entry_lba, entry_size, target, depth + 1)
            else:
                with open(target, "wb") as o:
                    left, sector = entry_size, entry_lba
                    while left:
                        n = min(left, 64 * SECTOR)
                        o.write(data.read(sector, n))
                        sector += (n + SECTOR - 1) // SECTOR
                        left -= n
                count += 1

    os.makedirs(out, exist_ok=True)
    walk(struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0], out, 0)
    return count


def write_wav(track, path):
    with open(track.path, "rb") as f, wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(44100)
        f.seek(track.offset)
        for _ in range(track.sectors):
            sector = f.read(track.sector_size)
            if len(sector) < RAW:
                break
            w.writeframesraw(sector[:RAW])


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    image, out = argv[1], argv[2]
    tracks = read_image(image)
    data_tracks = [t for t in tracks if t.kind == "data"]
    if not data_tracks or data_tracks[0].number != 1:
        raise SystemExit("%s: track 1 is not a data track" % image)
    data = DataTrack(data_tracks[0])
    label = iso_label(data)
    os.makedirs(out, exist_ok=True)
    files = iso_extract(data, os.path.join(out, "files"))
    audio = 0
    for t in tracks:
        if t.kind == "audio":
            write_wav(t, os.path.join(out, "track%02d.wav" % t.number))
            audio += 1
    data_frames = data_tracks[0].sectors
    with open(os.path.join(out, "info"), "w") as f:
        f.write("label=%s\ndata_frames=%d\ntracks=%d\n" % (label, data_frames, len(tracks)))
    print("%s: %s, %d files, %d audio tracks" % (image, label, files, audio))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
