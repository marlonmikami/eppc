"""Minimal ELF32 little-endian loader for PS2 executables."""
import struct
from dataclasses import dataclass


@dataclass
class Section:
    name: str
    type: int
    flags: int
    addr: int
    offset: int
    size: int


class Elf:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        d = self.data
        if d[:4] != b"\x7fELF":
            raise ValueError("not an ELF file")
        (_, _, _, _, self.entry, phoff, shoff, _, _, phentsize, phnum,
         shentsize, shnum, shstrndx) = struct.unpack_from("<16sHHIIIIIHHHHHH", d, 0)
        self.segments = []
        for n in range(phnum):
            p = struct.unpack_from("<8I", d, phoff + n * phentsize)
            if p[0] == 1:  # PT_LOAD
                self.segments.append(dict(offset=p[1], vaddr=p[2], filesz=p[4], memsz=p[5]))
        raw = [struct.unpack_from("<10I", d, shoff + n * shentsize) for n in range(shnum)]
        strtab = raw[shstrndx]
        names = d[strtab[4]:strtab[4] + strtab[5]]
        self.sections = []
        for s in raw:
            nm = names[s[0]:names.index(b"\0", s[0])].decode()
            self.sections.append(Section(nm, s[1], s[2], s[3], s[4], s[5]))

    def section(self, name):
        return next(s for s in self.sections if s.name == name)

    def image(self):
        """The loaded memory image: (base address, bytearray up to memsz)."""
        seg = self.segments[0]
        img = bytearray(seg["memsz"])
        img[:seg["filesz"]] = self.data[seg["offset"]:seg["offset"] + seg["filesz"]]
        return seg["vaddr"], img

    def words(self, sec):
        return struct.unpack_from(f"<{sec.size // 4}I", self.data, sec.offset)
