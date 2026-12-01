#!/usr/bin/env python3
"""Inventory an x86-64 ELF executable that has no section headers.

Reads PT_DYNAMIC directly and prints the imported symbols, the relocation
types, and the init/fini arrays. This is the same information the Windows
loader needs, so it doubles as a reference for what the loader must handle.

usage: elfinfo.py <elf> [--json out.json]
"""
import json
import struct
import sys

PT_LOAD, PT_DYNAMIC = 1, 2
DT = {
    0: "NULL", 1: "NEEDED", 2: "PLTRELSZ", 3: "PLTGOT", 4: "HASH", 5: "STRTAB",
    6: "SYMTAB", 7: "RELA", 8: "RELASZ", 9: "RELAENT", 10: "STRSZ", 11: "SYMENT",
    12: "INIT", 13: "FINI", 20: "PLTREL", 23: "JMPREL", 25: "INIT_ARRAY",
    26: "FINI_ARRAY", 27: "INIT_ARRAYSZ", 28: "FINI_ARRAYSZ",
    0x6FFFFEF5: "GNU_HASH", 0x6FFFFFF0: "VERSYM", 0x6FFFFFFE: "VERNEED",
    0x6FFFFFFF: "VERNEEDNUM",
}
R_X86_64 = {
    0: "NONE", 1: "64", 5: "COPY", 6: "GLOB_DAT", 7: "JUMP_SLOT",
    8: "RELATIVE", 16: "DTPMOD64", 17: "DTPOFF64", 18: "TPOFF64", 37: "IRELATIVE",
}
STT = {0: "NOTYPE", 1: "OBJECT", 2: "FUNC", 6: "TLS", 10: "GNU_IFUNC"}
STB = {0: "LOCAL", 1: "GLOBAL", 2: "WEAK", 10: "GNU_UNIQUE"}


class Elf:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        d = self.data
        if d[:4] != b"\x7fELF" or d[4] != 2:
            raise SystemExit("not a 64-bit ELF")
        (self.e_type, self.e_machine, _, self.entry, self.phoff, _, _, _,
         self.phentsize, self.phnum) = struct.unpack_from("<HHIQQQIHHH", d, 16)
        self.phdrs = []
        for i in range(self.phnum):
            self.phdrs.append(struct.unpack_from("<IIQQQQQQ", d, self.phoff + i * self.phentsize))
        self.dyn = {}
        self.needed = []
        for p in self.phdrs:
            if p[0] == PT_DYNAMIC:
                off = p[2]
                while True:
                    tag, val = struct.unpack_from("<qQ", d, off)
                    off += 16
                    if tag == 0:
                        break
                    if tag == 1:
                        self.needed.append(val)
                    else:
                        self.dyn[tag] = val

    def v2o(self, va):
        for p in self.phdrs:
            if p[0] == PT_LOAD and p[3] <= va < p[3] + p[5]:
                if va - p[3] >= p[5]:
                    return None  # bss
                return p[2] + (va - p[3])
        raise ValueError(f"unmapped va {va:#x}")

    def cstr(self, va):
        o = self.v2o(va)
        return self.data[o:self.data.index(b"\0", o)].decode("latin-1")

    def u64(self, va):
        return struct.unpack_from("<Q", self.data, self.v2o(va))[0]

    def symcount(self):
        if 4 in self.dyn:  # DT_HASH: nbucket, nchain; nchain == symbol count
            return struct.unpack_from("<II", self.data, self.v2o(self.dyn[4]))[1]
        raise SystemExit("no DT_HASH; symbol count unknown")

    def sym(self, i):
        o = self.v2o(self.dyn[6]) + i * 24
        name, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", self.data, o)
        return {
            "name": self.cstr(self.dyn[5] + name) if name else "",
            "type": STT.get(info & 0xF, str(info & 0xF)),
            "bind": STB.get(info >> 4, str(info >> 4)),
            "shndx": shndx, "value": value, "size": size,
        }

    def relocs(self, start_tag, size_tag):
        if start_tag not in self.dyn:
            return []
        base, n = self.v2o(self.dyn[start_tag]), self.dyn[size_tag] // 24
        out = []
        for i in range(n):
            off, info, addend = struct.unpack_from("<QQq", self.data, base + i * 24)
            out.append({"offset": off, "type": R_X86_64.get(info & 0xFFFFFFFF, str(info & 0xFFFFFFFF)),
                        "sym": info >> 32, "addend": addend})
        return out


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    e = Elf(sys.argv[1])
    strtab = e.dyn[5]
    print(f"entry {e.entry:#x}")
    print("needed:", ", ".join(e.cstr(strtab + n) for n in e.needed))
    for tag, val in sorted(e.dyn.items()):
        print(f"  {DT.get(tag, hex(tag)):<14} {val:#x}")

    nsym = e.symcount()
    syms = [e.sym(i) for i in range(nsym)]
    rel = e.relocs(7, 8) + e.relocs(23, 2)
    types = {}
    for r in rel:
        types[r["type"]] = types.get(r["type"], 0) + 1
    print(f"\n{nsym} dynamic symbols, {len(rel)} relocations:", types)

    imports, exports = {}, []
    for r in rel:
        if r["sym"]:
            s = syms[r["sym"]]
            if s["shndx"] == 0:
                imports.setdefault(s["name"], set()).add(r["type"])
            elif r["type"] == "COPY":
                imports.setdefault(s["name"], set()).add("COPY")
    for s in syms:
        if s["shndx"] != 0 and s["name"] and s["bind"] != "LOCAL":
            exports.append(s)

    print(f"\nimports ({len(imports)}):")
    for name in sorted(imports):
        print(f"  {name:<48} {','.join(sorted(imports[name]))}")
    print(f"\nexported/defined symbols ({len(exports)}):")
    for s in exports:
        print(f"  {s['name']:<48} {s['type']:<7} {s['value']:#x} size={s['size']}")

    for tag, sz, label in ((25, 27, "init_array"), (26, 28, "fini_array")):
        if tag in e.dyn:
            ptrs = [e.u64(e.dyn[tag] + 8 * i) for i in range(e.dyn[sz] // 8)]
            print(f"\n{label}:", " ".join(f"{p:#x}" for p in ptrs))

    if "--json" in sys.argv:
        out = sys.argv[sys.argv.index("--json") + 1]
        json.dump({"imports": {k: sorted(v) for k, v in imports.items()},
                   "relocs": rel, "symbols": syms}, open(out, "w"), indent=1)


if __name__ == "__main__":
    main()
