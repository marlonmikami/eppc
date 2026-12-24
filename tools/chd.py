#!/usr/bin/env python3
"""Read the data sectors of a CHD disc image (MAME's compressed format, made by chdman).

    from chd import open_disc
    disc = open_disc("game.chd")        # also takes a plain .iso
    data = disc.read(lsn, count)        # count 2048-byte sectors from sector lsn
    disc.sectors                        # the disc's size in sectors

    python tools/chd.py <image.chd>     # what the image holds (header, tracks, codecs used)

CHD version 5 only (chdman 0.145 and later), without a parent. Both kinds chdman makes:
  createdvd: 2048-byte sectors; codecs lzma, zlib, huff, flac, zstd (huff and flac: not
             read here; chdman's defaults for a DVD are lzma, zlib, huff, flac, and a hunk
             uses the one that came out smallest, so an image may still need them)
  createcd:  2352-byte frames + 96 bytes of subcode; codecs cdlz, cdzl, cdfl, cdzs (a data
             disc still gets a cdfl hunk now and then: this image of EP has one, in its
             directory sectors; a small FLAC decoder below reads it). A MODE1 (2048) track keeps its data at the start of each frame;
             MODE1_RAW / MODE2_RAW frames keep the 16-byte header first.
Python's lzma and zlib modules do the decompression; this file walks the format. Format:
MAME's src/lib/util/chd.cpp, as libchdr (BSD) reads it. A hunk that needs a missing codec
raises an error naming it (the image can be remade with the codecs this reads:
chdman createdvd -c lzma,zlib).
"""
import lzma
import os
import struct
import sys
import zlib

SECTOR = 2048
CD_FRAME = 2448           # 2352 sector + 96 subcode
CD_DATA = 2352
CD_SUB = 96

# map entry kinds (chd.h)
TYPE0, TYPE1, TYPE2, TYPE3 = 0, 1, 2, 3
NONE, SELF, PARENT = 4, 5, 6
RLE_SMALL, RLE_LARGE = 7, 8
SELF_0, SELF_1, PARENT_SELF, PARENT_0, PARENT_1 = 9, 10, 11, 12, 13


class ChdError(Exception):
    pass


class Bits:
    """MSB-first bit reader (zeros past the end, as MAME's)"""

    def __init__(self, data):
        self.d = bytes(data) + bytes(8)
        self.n = len(data) * 8
        self.pos = 0

    def read(self, k):
        if k == 0:
            return 0
        pos = self.pos
        self.pos = pos + k
        if pos >= self.n:
            return 0
        b0 = pos >> 3
        b1 = (pos + k + 7) >> 3
        v = int.from_bytes(self.d[b0:b1], "big")
        return (v >> ((b1 << 3) - pos - k)) & ((1 << k) - 1)

    def unary(self):
        """zero bits up to the next one bit (consumed)"""
        q = 0
        while not self.read(1):
            q += 1
            if self.pos > self.n:
                raise ChdError("flac: ran past the data")
        return q

    def signed(self, k):
        v = self.read(k)
        return v - (1 << k) if k and v >> (k - 1) else v

    def align(self):
        self.pos = (self.pos + 7) & ~7


def huffman_decoder(bits, numcodes, maxbits):
    """the code lengths in MAME's RLE form, canonical codes; returns decode()"""
    nb = 5 if maxbits >= 16 else 4 if maxbits >= 8 else 3
    lens = []
    while len(lens) < numcodes:
        v = bits.read(nb)
        if v != 1:
            lens.append(v)
        else:
            v = bits.read(nb)
            if v == 1:
                lens.append(v)
            else:
                rep = bits.read(nb) + 3
                lens.extend([v] * rep)
    if len(lens) != numcodes:
        raise ChdError("bad huffman table")
    histo = [0] * 33
    for L in lens:
        if L > maxbits:
            raise ChdError("bad huffman table")
        histo[L] += 1
    start = 0
    for L in range(32, 0, -1):
        nxt = (start + histo[L]) >> 1
        histo[L] = start
        start = nxt
    table = [None] * (1 << maxbits)
    for sym, L in enumerate(lens):
        if L > 0:
            code = histo[L]
            histo[L] += 1
            shift = maxbits - L
            base = code << shift
            for k in range(1 << shift):
                table[base + k] = (sym, L)

    def decode():
        save = bits.pos
        idx = bits.read(maxbits)
        e = table[idx]
        if e is None:
            raise ChdError("bad huffman code")
        bits.pos = save + e[1]
        return e[0]
    return decode


def _lzma_props(hunkbytes):
    """the decoder properties MAME's encoder writes (level 9, reduceSize = hunk size)"""
    dict_size = 1 << 26
    if dict_size > hunkbytes:
        for i in range(11, 31):
            if hunkbytes <= 2 << i:
                dict_size = 2 << i
                break
            if hunkbytes <= 3 << i:
                dict_size = 3 << i
                break
    return [{"id": lzma.FILTER_LZMA1, "dict_size": dict_size, "lc": 3, "lp": 0, "pb": 2}]


def _lzma(src, outlen, hunkbytes):
    d = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=_lzma_props(hunkbytes))
    out = d.decompress(src, max_length=outlen)
    if len(out) != outlen:
        raise ChdError("lzma: short hunk")
    return out


def _zlib(src, outlen):
    d = zlib.decompressobj(-15)
    out = d.decompress(src, outlen)
    if len(out) < outlen:
        out += d.flush()
    if len(out) != outlen:
        raise ChdError("zlib: short hunk")
    return out[:outlen]


def _zstd(src, outlen):
    try:
        import compression.zstd as zs      # Python 3.14
    except ImportError:
        raise ChdError("zstd hunks need Python 3.14 (remake the image with -c lzma,zlib)")
    out = zs.decompress(src)
    return out[:outlen]


# ---- FLAC (cdfl: CD audio, or a data hunk that happened to come out smallest that way) ----
def _rice_residual(bits, blocksize, order, out):
    method = bits.read(2)
    if method > 1:
        raise ChdError("flac: bad residual coding")
    pbits = 4 if method == 0 else 5
    esc = (1 << pbits) - 1
    porder = bits.read(4)
    for part in range(1 << porder):
        n = (blocksize >> porder) - (order if part == 0 else 0)
        k = bits.read(pbits)
        if k == esc:
            raw = bits.read(5)
            for _ in range(n):
                out.append(bits.signed(raw))
        else:
            for _ in range(n):
                v = (bits.unary() << k) | bits.read(k)
                out.append((v >> 1) ^ -(v & 1))


_FIXED = [[], [1], [2, -1], [3, -3, 1], [4, -6, 4, -1]]


def _subframe(bits, blocksize, bps):
    if bits.read(1):
        raise ChdError("flac: bad subframe")
    t = bits.read(6)
    wasted = 0
    if bits.read(1):
        wasted = bits.unary() + 1
        bps -= wasted
    if t == 0:
        s = [bits.signed(bps)] * blocksize
    elif t == 1:
        s = [bits.signed(bps) for _ in range(blocksize)]
    elif 8 <= t <= 12 or t >= 32:
        if t < 32:
            order = t - 8
            coefs, shift = _FIXED[order], 0
        else:
            order = t - 31
        s = [bits.signed(bps) for _ in range(order)]
        if t >= 32:
            prec = bits.read(4) + 1
            if prec == 16:
                raise ChdError("flac: bad LPC precision")
            shift = bits.signed(5)
            coefs = [bits.signed(prec) for _ in range(order)]
        res = []
        _rice_residual(bits, blocksize, order, res)
        for r in res:
            acc = 0
            for j, c in enumerate(coefs):
                acc += c * s[-1 - j]
            s.append(r + (acc >> shift))
    else:
        raise ChdError(f"flac: subframe type {t}")
    if wasted:
        s = [v << wasted for v in s]
    return s


def _flac(src, samples):
    """the frames of a headerless stream (2 channels, 16 bits), 'samples' per channel;
    returns (the samples as big-endian 16-bit L, R pairs, the bytes the frames took)"""
    bits = Bits(src)
    out = bytearray()
    done = 0
    while done < samples:
        if bits.read(14) != 0x3FFE:
            raise ChdError("flac: lost frame sync")
        bits.read(2)
        bsc, src_ = bits.read(4), bits.read(4)
        chan, ssc = bits.read(4), bits.read(3)
        bits.read(1)
        # frame / sample number, UTF-8 style
        b = bits.read(8)
        extra = 0
        while b & (0x80 >> extra) and extra < 7:
            extra += 1
        for _ in range(max(0, extra - 1)):
            bits.read(8)
        if bsc == 1:
            bs = 192
        elif 2 <= bsc <= 5:
            bs = 576 << (bsc - 2)
        elif bsc == 6:
            bs = bits.read(8) + 1
        elif bsc == 7:
            bs = bits.read(16) + 1
        elif bsc >= 8:
            bs = 256 << (bsc - 8)
        else:
            raise ChdError("flac: reserved block size")
        if src_ == 12:
            bits.read(8)
        elif src_ in (13, 14):
            bits.read(16)
        bits.read(8)                                    # header CRC-8
        bps = {0: 16, 4: 16}.get(ssc)
        if bps is None:
            raise ChdError("flac: not 16-bit")
        if chan == 1:
            a, c = _subframe(bits, bs, bps), _subframe(bits, bs, bps)
            left, right = a, c
        elif chan == 8:                                 # left, side
            a, sd = _subframe(bits, bs, bps), _subframe(bits, bs, bps + 1)
            left, right = a, [x - y for x, y in zip(a, sd)]
        elif chan == 9:                                 # side, right
            sd, c = _subframe(bits, bs, bps + 1), _subframe(bits, bs, bps)
            left, right = [x + y for x, y in zip(sd, c)], c
        elif chan == 10:                                # mid, side
            m, sd = _subframe(bits, bs, bps), _subframe(bits, bs, bps + 1)
            left, right = [], []
            for x, y in zip(m, sd):
                x = (x << 1) | (y & 1)
                left.append((x + y) >> 1)
                right.append((x - y) >> 1)
        else:
            raise ChdError("flac: not 2 channels")
        bits.align()
        bits.read(16)                                   # frame CRC-16
        for x, y in zip(left, right):
            out += struct.pack(">hh", x, y)
        done += bs
    return bytes(out[:samples * 4]), bits.pos >> 3


# CD sync header and the ECC tables for sectors whose ECC chdman left out
_SYNC = bytes([0x00] + [0xFF] * 10 + [0x00])


def _ecc_tables():
    f = [0] * 256
    b = [0] * 256
    for i in range(256):
        j = (i << 1) ^ (0x11D if i & 0x80 else 0)
        f[i] = j & 0xFF
        b[i ^ j & 0xFF] = i
    return f, b


_ECC_F, _ECC_B = _ecc_tables()


def _ecc_compute(sector, major_count, minor_count, major_mult, minor_inc, dest):
    size = major_count * minor_count
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        ecc_a = ecc_b = 0
        for _ in range(minor_count):
            temp = sector[0xC + index]
            index += minor_inc
            if index >= size:
                index -= size
            ecc_a ^= temp
            ecc_b ^= temp
            ecc_a = _ECC_F[ecc_a]
        ecc_a = _ECC_B[_ECC_F[ecc_a] ^ ecc_b]
        sector[dest + major] = ecc_a
        sector[dest + major + major_count] = ecc_a ^ ecc_b


def _ecc_generate(sector):
    """MODE1: P and Q parity from the header and data (bytes 0x81C..0x92F)"""
    _ecc_compute(sector, 86, 24, 2, 86, 0x81C)
    _ecc_compute(sector, 52, 43, 86, 88, 0x8C8)


class Chd:
    def __init__(self, path):
        self.f = open(path, "rb")
        h = self.f.read(124)
        if h[:8] != b"MComprHD":
            raise ChdError("not a CHD image")
        ver = struct.unpack(">I", h[12:16])[0]
        if ver != 5:
            raise ChdError(f"CHD version {ver}: only version 5 is read (chdman 0.145+)")
        self.codecs = [h[16 + 4 * i:20 + 4 * i] for i in range(4)]
        self.logical, self.mapoff, self.metaoff = struct.unpack(">QQQ", h[32:56])
        self.hunkbytes, self.unitbytes = struct.unpack(">II", h[56:64])
        if h[104:124] != bytes(20):
            raise ChdError("a CHD with a parent image is not read here")
        self.hunks = (self.logical + self.hunkbytes - 1) // self.hunkbytes
        self.meta = self._metadata()
        self._read_map()
        self.cd = self.unitbytes == CD_FRAME
        self._cache = (-1, b"")
        self._tracks()

    # ---- metadata (tracks) ----
    def _metadata(self):
        out = []
        off = self.metaoff
        while off:
            self.f.seek(off)
            tag, flags_len, nxt = struct.unpack(">4sIQ", self.f.read(16))
            n = flags_len & 0xFFFFFF
            out.append((tag, self.f.read(n)))
            off = nxt
        return out

    def _tracks(self):
        self.track_type = None
        self.data_offset = 0
        if not self.cd:
            return
        tracks = [v for t, v in self.meta if t in (b"CHT2", b"CHTR", b"CHCD")]
        if not tracks:
            raise ChdError("a CD image without track metadata")
        text = tracks[0].rstrip(b"\0").decode("ascii", "replace")
        kv = dict(w.split(":", 1) for w in text.split() if ":" in w)
        # a game disc's data is its first track (any audio tracks come after it)
        self.track_type = kv.get("TYPE", "")
        if self.track_type == "MODE1":
            self.data_offset = 0
        elif self.track_type in ("MODE1_RAW", "MODE2_RAW"):
            self.data_offset = 16 if self.track_type == "MODE1_RAW" else 24
        elif self.track_type in ("MODE2_FORM1",):
            self.data_offset = 0
        else:
            raise ChdError(f"first track is {self.track_type}, not a data track")

    # ---- the hunk map ----
    def _read_map(self):
        self.f.seek(self.mapoff)
        mh = self.f.read(16)
        mapbytes = struct.unpack(">I", mh[0:4])[0]
        firstoffs = int.from_bytes(mh[4:10], "big")
        lengthbits, selfbits, parentbits = mh[12], mh[13], mh[14]
        bits = Bits(self.f.read(mapbytes))
        decode = huffman_decoder(bits, 16, 8)
        comp = [0] * self.hunks
        rep = 0
        last = 0
        for i in range(self.hunks):
            if rep > 0:
                comp[i] = last
                rep -= 1
                continue
            v = decode()
            if v == RLE_SMALL:
                comp[i] = last
                rep = 2 + decode()
            elif v == RLE_LARGE:
                comp[i] = last
                rep = 2 + 16 + (decode() << 4)
                rep += decode()
            else:
                comp[i] = last = v
        self.map = []
        cur = firstoffs
        last_self = last_parent = 0
        units_per_hunk = self.hunkbytes // self.unitbytes
        for i in range(self.hunks):
            c = comp[i]
            length = offset = 0
            if c <= TYPE3:
                length = bits.read(lengthbits)
                offset = cur
                cur += length
                bits.read(16)
            elif c == NONE:
                length = self.hunkbytes
                offset = cur
                cur += length
                bits.read(16)
            elif c == SELF:
                offset = last_self = bits.read(selfbits)
            elif c == PARENT:
                offset = last_parent = bits.read(parentbits)
            elif c in (SELF_0, SELF_1):
                if c == SELF_1:
                    last_self += 1
                c, offset = SELF, last_self
            elif c == PARENT_SELF:
                c, offset = PARENT, i * units_per_hunk
                last_parent = offset
            elif c in (PARENT_0, PARENT_1):
                if c == PARENT_1:
                    last_parent += units_per_hunk
                c, offset = PARENT, last_parent
            else:
                raise ChdError(f"bad map entry {c}")
            self.map.append((c, length, offset))

    # ---- hunks ----
    def hunk(self, i, depth=0):
        if self._cache[0] == i:
            return self._cache[1]
        c, length, offset = self.map[i]
        if c == SELF:
            if depth > 8:
                raise ChdError("self reference loop")
            out = self.hunk(offset, depth + 1)
        elif c == PARENT:
            raise ChdError("a hunk from a parent image")
        elif c == NONE:
            self.f.seek(offset)
            out = self.f.read(self.hunkbytes)
        else:
            self.f.seek(offset)
            out = self._decompress(self.codecs[c], self.f.read(length))
        self._cache = (i, out)
        return out

    def _decompress(self, codec, src):
        n = self.hunkbytes
        if codec == b"lzma":
            return _lzma(src, n, n)
        if codec == b"zlib":
            return _zlib(src, n)
        if codec == b"zstd":
            return _zstd(src, n)
        if codec in (b"cdlz", b"cdzl", b"cdzs"):
            return self._cd_hunk(codec, src)
        if codec == b"cdfl":
            return self._cdfl_hunk(src)
        raise ChdError(f"a hunk compressed with '{codec.decode('ascii', 'replace')}', which is not read here "
                       "(remake the image: chdman createdvd -c lzma,zlib)")

    def _cd_hunk(self, codec, src):
        n = self.hunkbytes
        frames = n // CD_FRAME
        clen_bytes = 2 if n < 65536 else 3
        ecc_bytes = (frames + 7) // 8
        hdr = ecc_bytes + clen_bytes
        base = int.from_bytes(src[ecc_bytes:ecc_bytes + clen_bytes], "big")
        data_len = frames * CD_DATA
        body = src[hdr:hdr + base]
        if codec == b"cdlz":
            data = _lzma(body, data_len, data_len)
        elif codec == b"cdzl":
            data = _zlib(body, data_len)
        else:
            data = _zstd(body, data_len)
        rest = src[hdr + base:]
        if codec == b"cdzs":
            sub = _zstd(rest, frames * CD_SUB)
        else:
            sub = _zlib(rest, frames * CD_SUB) if rest else bytes(frames * CD_SUB)
        out = bytearray(n)
        for k in range(frames):
            sec = bytearray(data[k * CD_DATA:(k + 1) * CD_DATA])
            if src[k >> 3] & (1 << (k & 7)):
                sec[0:12] = _SYNC
                _ecc_generate(sec)
            out[k * CD_FRAME:k * CD_FRAME + CD_DATA] = sec
            out[k * CD_FRAME + CD_DATA:(k + 1) * CD_FRAME] = sub[k * CD_SUB:(k + 1) * CD_SUB]
        return bytes(out)

    def _cdfl_hunk(self, src):
        """FLAC for the sectors (as 16-bit stereo, big-endian), zlib for the subcode; no ECC map"""
        n = self.hunkbytes
        frames = n // CD_FRAME
        data, used = _flac(src, frames * CD_DATA // 4)
        sub = _zlib(src[used:], frames * CD_SUB) if src[used:] else bytes(frames * CD_SUB)
        out = bytearray(n)
        for k in range(frames):
            out[k * CD_FRAME:k * CD_FRAME + CD_DATA] = data[k * CD_DATA:(k + 1) * CD_DATA]
            out[k * CD_FRAME + CD_DATA:(k + 1) * CD_FRAME] = sub[k * CD_SUB:(k + 1) * CD_SUB]
        return bytes(out)

    # ---- sectors ----
    @property
    def sectors(self):
        if self.cd:
            return self.logical // CD_FRAME
        return self.logical // SECTOR

    def read(self, lsn, count):
        out = bytearray()
        if not self.cd:
            pos, end = lsn * SECTOR, (lsn + count) * SECTOR
            while pos < end:
                h, o = divmod(pos, self.hunkbytes)
                take = min(end - pos, self.hunkbytes - o)
                out += self.hunk(h)[o:o + take]
                pos += take
            return bytes(out)
        per = self.hunkbytes // CD_FRAME
        for s in range(lsn, lsn + count):
            h, k = divmod(s, per)
            base = k * CD_FRAME + self.data_offset
            out += self.hunk(h)[base:base + SECTOR]
        return bytes(out)

    def codec_counts(self):
        names = {SELF: "copy of another hunk", PARENT: "parent", NONE: "stored"}
        counts = {}
        for c, _, _ in self.map:
            name = names.get(c) or self.codecs[c].decode("ascii", "replace")
            counts[name] = counts.get(name, 0) + 1
        return counts


class Iso:
    def __init__(self, path):
        self.f = open(path, "rb")
        self.sectors = os.path.getsize(path) // SECTOR

    def read(self, lsn, count):
        self.f.seek(lsn * SECTOR)
        return self.f.read(count * SECTOR)


def is_chd(path):
    with open(path, "rb") as f:
        return f.read(8) == b"MComprHD"


def open_disc(path):
    """a .chd or a plain 2048-byte-sector image (.iso), by its contents"""
    return Chd(path) if is_chd(path) else Iso(path)


if __name__ == "__main__":
    c = Chd(sys.argv[1])
    print(f"CHD v5, {c.logical} bytes, hunks of {c.hunkbytes} bytes ({c.hunks}), units of {c.unitbytes}")
    print("codecs:", [x.decode("ascii", "replace") for x in c.codecs if x != bytes(4)])
    for tag, v in c.meta:
        print("metadata", tag.decode("ascii", "replace"), v.rstrip(b"\0").decode("ascii", "replace")[:120])
    print("hunks by codec:", c.codec_counts())
    pvd = c.read(16, 1)
    print("sector 16:", pvd[1:6], "volume", pvd[40:72].decode("ascii", "replace").strip(), "sectors", c.sectors)
