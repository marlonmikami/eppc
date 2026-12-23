#!/usr/bin/env python3
"""The movie subtitles, locked to the game's own movies (docs/MOVIE_SUBTITLES.md).

    python tools/pack_subtitles.py build <text> <pack> <out.c> [--disc ISO|DATA folder]
        (CMake) when <text> is newer than <pack>: lock it into <pack> (needs the disc);
        then <pack> as a C file the runtime carries (no pack: an empty one)
    python tools/pack_subtitles.py lock <text> <pack> [--disc ISO|DATA folder]
    python tools/pack_subtitles.py unlock <pack> [--disc ...]     (print the text: a check)
    python tools/pack_subtitles.py --check <text>                 (print problems; exit 1 if any)

Each movie's lines are encrypted with a key made from the first 64 KB of that movie's
picture file (/movie/sNN/sNN.ipu in MOVIE.DAT): without the game the pack is noise, and the
pack can sit anywhere (owner, 2026-12-22). The key: SHA-256("EP subtitles 1" + those bytes);
the stream: SHA-256(key + block number, u32 LE) per 32 bytes, xored; a check: the first 8
bytes of SHA-256(key + "check"). Another disc's movies (the undub's, with subtitles drawn in)
give other keys: no lines there. The reader is runtime/src/movie.c.

Pack: "EPSB", u32 count; per movie: u8 number, u32 .ipu size, u32 length, 8 bytes check,
the encrypted lines ("<from> <to> <text>", one per line, comments left out).

The disc: --disc, else dist/data/DATA, else place_game_iso_here/Eternal Poison (USA).iso.
"""
import hashlib
import os
import re
import struct
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAX_ROW = 60        # characters: about what fits the picture's width
HEAD = 65536        # bytes of the .ipu the key is made from


# ---- the disc ----
def iso_file(iso, path):
    """(byte offset, size) of a file in an ISO 9660 image"""
    def rd(lsn, n):
        iso.seek(lsn * 2048)
        return iso.read(n)
    pvd = rd(16, 2048)
    lsn, size = struct.unpack_from("<I", pvd, 156 + 2)[0], struct.unpack_from("<I", pvd, 156 + 10)[0]
    for part in path.strip("/").split("/"):
        d, p, found = rd(lsn, size), 0, None
        while p < len(d):
            n = d[p]
            if n == 0:
                p = (p // 2048 + 1) * 2048
                continue
            name = d[p + 33:p + 33 + d[p + 32]].decode("latin-1").split(";")[0]
            if name.upper() == part.upper():
                found = struct.unpack_from("<I", d, p + 2)[0], struct.unpack_from("<I", d, p + 10)[0]
                break
            p += n
        if not found:
            raise FileNotFoundError(path)
        lsn, size = found
    return lsn * 2048, size


class Disc:
    def __init__(self, where=None):
        cands = [where] if where else [os.path.join(REPO, "dist", "data", "DATA"),
                                       os.path.join(REPO, "place_game_iso_here", "Eternal Poison (USA).iso")]
        for c in cands:
            if c and os.path.isdir(c) and os.path.isfile(os.path.join(c, "MOVIE.HED")):
                self.hed = open(os.path.join(c, "MOVIE.HED"), "rb").read()
                self.dat, self.base = open(os.path.join(c, "MOVIE.DAT"), "rb"), 0
                break
            if c and os.path.isfile(c) and c.lower().endswith(".iso"):
                iso = open(c, "rb")
                off, size = iso_file(iso, "/DATA/MOVIE.HED")
                iso.seek(off)
                self.hed = iso.read(size)
                self.dat, self.base = iso, iso_file(iso, "/DATA/MOVIE.DAT")[0]
                break
        else:
            raise SystemExit("pack_subtitles: no disc (give --disc <the ISO or its DATA folder>)")
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import dat_extract
        recs = {k: (off, size) for k, _, off, size, _ in dat_extract.read_index(self.hed)}
        self.files = {p: recs[k] for k, p in dat_extract.read_paths(self.hed, "MOVIE").items() if k in recs}

    def ipu_head(self, movie):
        off, size = self.files[f"/movie/s{movie:02d}/s{movie:02d}.ipu"]
        self.dat.seek(self.base + off)
        return self.dat.read(min(HEAD, size)), size


# ---- the lock ----
def key_of(head):
    return hashlib.sha256(b"EP subtitles 1" + head).digest()


def crypt(key, data):
    out = bytearray(data)
    for b in range(0, len(out), 32):
        s = hashlib.sha256(key + struct.pack("<I", b // 32)).digest()
        for i in range(min(32, len(out) - b)):
            out[b + i] ^= s[i]
    return bytes(out)


def check_of(key):
    return hashlib.sha256(key + b"check").digest()[:8]


def sections(text):
    """{movie: (ipu size, lines)} without comments and empty lines"""
    out, cur = {}, None
    for l in text.lstrip("\ufeff").splitlines():
        l = l.strip()
        if not l or l.startswith("#"):
            continue
        m = re.fullmatch(r"\[s(\d\d) (\d+)\]", l)
        if m:
            cur = int(m[1])
            out[cur] = (int(m[2]), [])
        elif cur is not None:
            out[cur][1].append(l)
    return out


def lock(text, disc):
    secs = sections(text)
    p = bytearray(b"EPSB" + struct.pack("<I", len(secs)))
    for movie, (size, lines) in sorted(secs.items()):
        head, real = disc.ipu_head(movie)
        if real != size:
            raise SystemExit(f"pack_subtitles: s{movie:02d}.ipu is {real} bytes on this disc, the text says {size} "
                             "(not the US disc?)")
        key = key_of(head)
        body = crypt(key, "".join(l + "\n" for l in lines).encode("utf-8"))
        p += struct.pack("<BII", movie, size, len(body)) + check_of(key) + body
    return bytes(p)


def unlock(pack, disc):
    assert pack[:4] == b"EPSB"
    n, pos, out = struct.unpack_from("<I", pack, 4)[0], 8, []
    for _ in range(n):
        movie, size, length = struct.unpack_from("<BII", pack, pos)
        check, body = pack[pos + 9:pos + 17], pack[pos + 17:pos + 17 + length]
        pos += 17 + length
        key = key_of(disc.ipu_head(movie)[0])
        if check_of(key) != check:
            raise SystemExit(f"pack_subtitles: s{movie:02d} does not unlock with this disc")
        out.append(f"[s{movie:02d} {size}]\n" + crypt(key, body).decode("utf-8"))
    return "".join(out)


# ---- the text's mistakes ----
def check(text):
    bad, movie, end = [], None, 0
    for n, l in enumerate(text.lstrip("\ufeff").splitlines(), 1):
        l = l.strip()
        if not l or l.startswith("#"):
            continue
        if re.fullmatch(r"\[s\d\d \d+\]", l):
            movie, end = l, 0
            continue
        m = re.fullmatch(r"(\d+\.?\d*) +(\d+\.?\d*) +(.+)", l)
        if not m:
            bad.append(f"line {n}: not '<from> <to> <text>' or '[sNN <size>]': {l}")
            continue
        a, b, rows = float(m[1]), float(m[2]), m[3].split("|")
        if not movie:
            bad.append(f"line {n}: before any [sNN <size>]")
        if b <= a or a < end:
            bad.append(f"line {n}: times out of order")
        if len(rows) > 2 or max(map(len, rows)) > MAX_ROW:
            bad.append(f"line {n}: more than 2 rows of {MAX_ROW} characters")
        end = b
    return bad


def as_c(pack):
    c = "/* generated by tools/pack_subtitles.py: the movie subtitles, locked to the disc's movies */\n"
    c += "extern const unsigned char g_subtitle_pack[];\nextern const unsigned g_subtitle_pack_size;\n"
    c += f"const unsigned g_subtitle_pack_size = {len(pack)};\n"
    c += "const unsigned char g_subtitle_pack[] = {" + ",".join(map(str, pack or b"\0")) + "};\n"
    return c.encode("ascii")


def write(path, data):
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


def read_text(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def main(argv):
    disc_at = None
    if "--disc" in argv:
        i = argv.index("--disc")
        disc_at = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    cmd = argv[0]
    if cmd == "--check":
        bad = check(read_text(argv[1]))
        print("\n".join(bad) or "ok")
        return 1 if bad else 0
    if cmd == "lock":
        write(argv[2], lock(read_text(argv[1]), Disc(disc_at)))
        return 0
    if cmd == "unlock":
        sys.stdout.buffer.write(unlock(open(argv[1], "rb").read(), Disc(disc_at)).encode("utf-8"))
        return 0
    if cmd == "build":
        text, pack, out = argv[1:4]
        if os.path.isfile(text) and (not os.path.isfile(pack) or os.path.getmtime(text) > os.path.getmtime(pack)):
            write(pack, lock(read_text(text), Disc(disc_at)))
            print(f"pack_subtitles: {text} locked into {pack}")
        write(out, as_c(open(pack, "rb").read() if os.path.isfile(pack) else b""))
        return 0
    raise SystemExit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
