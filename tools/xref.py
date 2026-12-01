"""Cross-reference index for the game binary.

Function boundaries come from .eh_frame_hdr (every compiled function has an
FDE). Each function is disassembled with capstone; calls and references to
absolute addresses (imm32 operands and RIP-relative memory operands) are
recorded. The index is cached next to this script as a pickle.

    py -3 tools/xref.py <game> build          # build the cache (needs: pip install capstone)
    py -3 tools/xref.py <game> str <regex>    # functions referencing matching strings
    py -3 tools/xref.py <game> fn <addr>      # strings, callers and callees of a function
    py -3 tools/xref.py <game> dis <addr>     # disassemble a function
"""
import bisect
import os
import pickle
import re
import struct
import sys

import capstone


class Image:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        d = self.data
        phoff, = struct.unpack_from("<Q", d, 0x20)
        phnum, = struct.unpack_from("<H", d, 0x38)
        self.loads = []
        self.ehhdr = None
        for i in range(phnum):
            t, fl, off, va, pa, fsz, msz, al = struct.unpack_from("<IIQQQQQQ", d, phoff + 56 * i)
            if t == 1:
                self.loads.append((va, off, fsz))
            elif t == 0x6474E550:
                self.ehhdr = va

    def off(self, va):
        for v, o, n in self.loads:
            if v <= va < v + n:
                return o + va - v
        return None

    def read(self, va, n):
        o = self.off(va)
        return None if o is None else self.data[o:o + n]

    def u32(self, va):
        return struct.unpack("<I", self.read(va, 4))[0]

    def i32(self, va):
        return struct.unpack("<i", self.read(va, 4))[0]

    def cstr(self, va, maxlen=200):
        o = self.off(va)
        if o is None:
            return None
        e = self.data.find(b"\0", o, o + maxlen)
        if e < 0:
            return None
        s = self.data[o:e]
        if len(s) < 3 or any(c < 0x20 and c not in (9, 10, 13) or c > 0x7E for c in s):
            return None
        return s.decode()

    def functions(self):
        """(start, size) of every FDE listed in .eh_frame_hdr's binary search table."""
        h = self.ehhdr
        ver, pe, fce, te = self.read(h, 4)
        assert ver == 1 and te == 0x3B, (ver, te)
        p = h + 4
        # eh_frame_ptr (pe encoding, assume sdata4 pcrel or datarel)
        p += 4
        assert fce == 0x03
        count = self.u32(p)
        p += 4
        out = []
        for i in range(count):
            loc = h + self.i32(p + 8 * i)
            fde = h + self.i32(p + 8 * i + 4)
            # FDE: length, CIE pointer, pc_begin (pcrel sdata4), pc_range (udata4)
            pc_begin = fde + 8 + self.i32(fde + 8)
            pc_range = self.u32(fde + 12)
            out.append((loc, pc_range if pc_begin == loc else 0))
        return sorted(out)


def build(img):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    funcs = img.functions()
    calls = {}    # func -> list of (site, target)
    refs = {}     # func -> list of (site, addr)
    for i, (start, size) in enumerate(funcs):
        code = img.read(start, size)
        if not code:
            continue
        c, r = [], []
        for ins in md.disasm(code, start):
            if ins.mnemonic in ("call", "jmp") and ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM:
                tgt = ins.operands[0].imm
                if ins.mnemonic == "call" or not (start <= tgt < start + size):
                    c.append((ins.address, tgt))
                continue
            for op in ins.operands:
                if op.type == capstone.x86.X86_OP_IMM and 0x400000 <= op.imm < 0x2400000:
                    r.append((ins.address, op.imm))
                elif op.type == capstone.x86.X86_OP_MEM:
                    if op.mem.base == capstone.x86.X86_REG_RIP:
                        r.append((ins.address, ins.address + ins.size + op.mem.disp))
                    elif op.mem.base == 0 and 0x400000 <= op.mem.disp < 0x2400000:
                        r.append((ins.address, op.mem.disp))
        calls[start] = c
        refs[start] = r
        if i % 5000 == 0:
            print(f"  {i}/{len(funcs)}", file=sys.stderr)
    return {"funcs": funcs, "calls": calls, "refs": refs}


def load(path):
    cache = os.path.join(os.path.dirname(os.path.abspath(__file__)), "__pycache__", "xref.pickle")
    img = Image(path)
    if not os.path.exists(cache):
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        idx = build(img)
        pickle.dump(idx, open(cache, "wb"))
    return img, pickle.load(open(cache, "rb"))


class Index:
    def __init__(self, img, idx):
        self.img = img
        self.funcs = idx["funcs"]
        self.starts = [f[0] for f in self.funcs]
        self.size = dict(self.funcs)
        self.calls = idx["calls"]
        self.refs = idx["refs"]
        self.callers = {}
        for f, cs in self.calls.items():
            for site, t in cs:
                self.callers.setdefault(t, []).append((site, f))

    def func_of(self, addr):
        i = bisect.bisect_right(self.starts, addr) - 1
        return self.starts[i] if i >= 0 else None

    def strings(self, f):
        out = []
        for site, a in self.refs.get(f, []):
            s = self.img.cstr(a)
            if s:
                out.append((site, a, s))
        return out


def main():
    img, idx = load(sys.argv[1])
    ix = Index(img, idx)
    cmd = sys.argv[2] if len(sys.argv) > 2 else "build"
    if cmd == "str":
        rx = re.compile(sys.argv[3])
        for f in ix.starts:
            hits = [s for s in ix.strings(f) if rx.search(s[2])]
            if hits:
                print(f"{f:#x} (size {ix.size[f]}, {len(ix.callers.get(f, []))} callers)")
                for site, a, s in hits:
                    print(f"    {site:#x}: {s!r}")
    elif cmd == "fn":
        f = ix.func_of(int(sys.argv[3], 16))
        print(f"function {f:#x} size {ix.size[f]}")
        for site, a, s in ix.strings(f):
            print(f"  str  {site:#x}: {s!r}")
        for site, t in ix.calls.get(f, []):
            print(f"  call {site:#x} -> {t:#x}")
        for site, c in ix.callers.get(f, []):
            print(f"  from {site:#x} in {c:#x}")
    elif cmd == "dis":
        f = ix.func_of(int(sys.argv[3], 16))
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        for ins in md.disasm(img.read(f, ix.size[f]), f):
            note = ""
            m = re.search(r"0x[0-9a-f]+", ins.op_str)
            if m:
                s = img.cstr(int(m.group(0), 16))
                if s:
                    note = f"   ; {s!r}"
            print(f"  {ins.address:#x}: {ins.mnemonic} {ins.op_str}{note}")
    print(f"{len(ix.funcs)} functions", file=sys.stderr)


if __name__ == "__main__":
    main()
