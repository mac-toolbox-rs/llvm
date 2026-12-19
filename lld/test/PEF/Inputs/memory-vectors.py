#!/usr/bin/env python3
"""Run the memory-plan test vectors of the Mac SDK (its
tools/link/memory-vectors.json, copied beside this script) through a linker.

  memory-vectors.py ppc|68k VECTORS.json WORKDIR LLC LINKER

For each vector of the CPU: a program whose __mac_memory_config holds the
vector's structure, which defines pthread_create when the vector has threads,
and whose image is padded with zeroed data to the vector's image_bytes (the
data section on PowerPC, the whole image on 68k), linked with the vector's
options and environment. The linker must fail when the vector expects an
error; otherwise the resolved structure (48 bytes), the SIZE resource's
sizes and the number of notes must be the vector's. Exit status 1 on a
difference."""
import json
import os
import re
import struct
import subprocess
import sys

cpu, vectors_path, work, llc, linker = sys.argv[1:6]
os.makedirs(work, exist_ok=True)
TRIPLE = {"ppc": "powerpc-apple-macos9", "68k": "m68k-apple-macos"}[cpu]
OPTIONS = {"pool": "--pool", "pool_min": "--pool-min", "toolbox": "--toolbox",
           "threads": "--threads", "thread_stack": "--thread-stack",
           "proxies": "--proxies", "overflow_max": "--overflow-max",
           "mem_flags": "--mem-flags"}
# The environment the linker sees: none of the plan's variables but the
# vector's.
BASE_ENV = {k: v for k, v in os.environ.items() if not k.startswith("MAC_")}
BASE_ENV["SOURCE_DATE_EPOCH"] = "0"


def program(v, pad):
    """The IR of the vector's program, with pad bytes of zeroed data."""
    c = v["config"]
    words = [0x4D454D43, (1 << 16) | c.get("flags", 0), c.get("pool", 0),
             c.get("pool_min", 0), c.get("toolbox", 0),
             (c.get("threads", 0xFFFF) << 16) | c.get("proxies", 0xFFFF),
             c.get("thread_stack", 0), c.get("overflow_max", 0), 0, 0, 0, 0]
    ir = [f'target triple = "{TRIPLE}"',
          "@__mac_memory_config = global [12 x i32] [" +
          ", ".join(f"i32 {w - (1 << 32) if w >= 1 << 31 else w}"
                    for w in words) + "]",
          "@__mac_stack_config = global [3 x i32] [i32 1398030667, i32 0, "
          "i32 0]",
          f"@pad = global [{pad} x i8] zeroinitializer"]
    if cpu == "68k":
        ir += ["define void @__start() {",
               "  %r = call i32 @main()",
               "  ret void", "}"]
    ir += ["define i32 @main() {",
           "  %a = load volatile i32, ptr @__mac_memory_config",
           "  %b = load volatile i32, ptr @__mac_stack_config",
           "  %c = load volatile i8, ptr @pad"]
    if v["has_threads"]:
        ir += ["  call void @pthread_create()"]
    ir += ["  ret i32 %a", "}"]
    if v["has_threads"]:
        ir += ["define void @pthread_create() {", "  ret void", "}"]
    return "\n".join(ir) + "\n"


def link(obj, out, args=(), env=None):
    cmd = [linker, "--verbose", "-o", out] + list(args) + [obj]
    return subprocess.run(cmd, capture_output=True, text=True,
                          env=env or BASE_ENV)


def image_bytes(obj, out):
    """What the linker counts of the program against the partition."""
    r = link(obj, out, ["--size", "4000000"])
    if r.returncode:
        sys.exit(f"cannot measure {obj}:\n{r.stdout}{r.stderr}")
    text = r.stdout + r.stderr
    if cpu == "ppc":
        return int(re.search(r"data (\d+)", text).group(1))
    return int(re.search(r"(\d+) bytes in CODE 1", text).group(1)) - 4


def build(v, i):
    """Compile and link the vector's program at its image size."""
    pad = 64
    for _ in range(4):
        base = os.path.join(work, f"v{i}-{pad}")
        open(base + ".ll", "w").write(program(v, pad))
        subprocess.run([llc, "-filetype=obj", base + ".ll", "-o", base + ".o"],
                       check=True)
        got = image_bytes(base + ".o", base + "-measure.bin")
        if got == v["image_bytes"]:
            return base + ".o"
        pad += v["image_bytes"] - got
        if pad < 1:
            sys.exit(f"{v['name']}: the program is larger than "
                     f"{v['image_bytes']} bytes")
    sys.exit(f"{v['name']}: cannot pad the image to {v['image_bytes']} bytes")


def resources(blob):
    """The resources of a MacBinary file: {(type, id): bytes}."""
    dlen, rlen = struct.unpack_from(">II", blob, 83)
    r = blob[128 + (dlen + 127) // 128 * 128:][:rlen]
    data_off, map_off = struct.unpack_from(">II", r, 0)
    tlist = map_off + struct.unpack_from(">H", r, map_off + 24)[0]
    out = {}
    for t in range(struct.unpack_from(">H", r, tlist)[0] + 1):
        rtype, count, refs = struct.unpack_from(">4sHH", r, tlist + 2 + 8 * t)
        for j in range(count + 1):
            rid, _, at = struct.unpack_from(">hhI", r, tlist + refs + 12 * j)
            at = data_off + (at & 0xFFFFFF)
            n = struct.unpack_from(">I", r, at)[0]
            out[(rtype, rid)] = r[at + 4:at + 4 + n]
    return out


bad = total = 0
for i, v in enumerate(json.load(open(vectors_path))):
    if v["cpu"] != cpu:
        continue
    total += 1
    obj = build(v, i)
    args = []
    for field, value in v["options"].items():
        args += [OPTIONS[field], str(value)]
    if v["size"] is not None:
        args += ["--size", str(v["size"])]
    if v["min_size"] is not None:
        args += ["--min-size", str(v["min_size"])]
    if v["stack"]:
        args += ["--stack", str(v["stack"])]
    if v["program_size"]:
        args += ["--program-size", "%d,%d" % tuple(v["program_size"])]
    env = dict(BASE_ENV)
    env.update(v["env"])
    out = os.path.join(work, f"v{i}.bin")
    r = link(obj, out, args, env)
    e = v["expect"]
    got = {"error": r.returncode != 0}
    if not got["error"]:
        blob = open(out, "rb").read()
        hits = [m.start() for m in re.finditer(b"MEMC\x00\x01", blob)]
        size = resources(blob)[(b"SIZE", -1)]
        _flags, pref, least = struct.unpack(">HII", size[:10])
        got.update(struct=blob[hits[0]:hits[0] + 48].hex() if len(hits) == 1
                   else f"{len(hits)} structures", size_kb=pref // 1024,
                   min_kb=least // 1024, notes=r.stderr.count(": note: "))
    if got != e:
        bad += 1
        print(f"FAIL {v['name']}: expected {e}, got {got}\n{r.stderr}")
print(f"{total - bad} of {total} {cpu} memory vectors agree")
sys.exit(1 if bad else 0)
