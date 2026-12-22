# Print what the loader section of a PEF container says, and the disassembly-free
# facts of its sections, from Apple's description of the format (Mac OS Runtime
# Architectures, chapter 8). Every address of the data section that the loader
# relocates is followed as the loader would.
import struct
import sys

d = open(sys.argv[1], "rb").read()


def u16(o):
    return struct.unpack_from(">H", d, o)[0]


def u32(o):
    return struct.unpack_from(">I", d, o)[0]


def text(b):
    return b.decode("ascii", "backslashreplace")


assert d[:12] == b"Joy!peffpwpc"
sections = []
for i in range(u16(32)):
    h = 40 + 28 * i
    sections.append(struct.unpack_from(">iIIIIIBBB", d, h))
for i, (_, _, total, unpacked, packed, off, kind, share, align) in enumerate(sections):
    print(f"section {i}: kind {kind} share {share} align {1 << align} total {total}")
base = sections[2][5]
main_sec, main_off, init_sec, _, term_sec, _ = struct.unpack_from(">iIiIiI", d, base)
nlibs, nsyms, nrel, rel_off, str_off, hash_off, hash_pow, nexp = struct.unpack_from(
    ">8I", d, base + 24
)
print(f"main {main_sec} init {init_sec} term {term_sec} exports {nexp}")


def string(o):
    o += base + str_off
    return text(d[o : d.index(b"\0", o)])


symbols = []
for i in range(nlibs):
    name, _, _, count, first = struct.unpack_from(">5I", d, base + 56 + 24 * i)
    flags = d[base + 56 + 24 * i + 20]
    print(f"library {string(name)} flags {flags:02x}")
    for k in range(first, first + count):
        w = u32(base + 56 + 24 * nlibs + 4 * k)
        symbols.append(string(w & 0xFFFFFF))
        print(f"  import {symbols[-1]} class {w >> 24:02x}")

data = sections[1][5]
pos = 0
at = {}


def put(what):
    global pos
    at[pos] = what
    pos += 4


for i in range(nrel):
    h = base + 56 + 24 * nlibs + 4 * nsyms + 12 * i
    sec, _, count, first = struct.unpack_from(">HHII", d, h)
    assert sec == 1
    p = base + rel_off + first
    end = p + 2 * count
    while p < end:
        op = u16(p)
        p += 2
        if op >> 9 == 0x20:
            for _ in range((op & 0x1FF) + 1):
                put("code")
        elif op >> 9 == 0x21:
            for _ in range((op & 0x1FF) + 1):
                put("data")
        elif op >> 9 == 0x30:
            put(symbols[op & 0x1FF])
        elif op >> 12 == 8:
            pos += (op & 0xFFF) + 1
        elif op >> 10 == 0x28:
            pos = (op & 0x3FF) << 16 | u16(p)
            p += 2
        elif op >> 10 == 0x29:
            put(symbols[(op & 0x3FF) << 16 | u16(p)])
            p += 2
        else:
            sys.exit(f"unknown relocation {op:04x}")
for a, what in sorted(at.items()):
    word = u32(data + a)
    if what in ("code", "data"):
        print(f"word {a:x}: {what}+{word:x}")
    else:
        print(f"word {a:x}: import {what}+{word:x}")
start = at.get(main_off)
print(f"main descriptor: {start}")
