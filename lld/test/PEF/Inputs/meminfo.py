#!/usr/bin/env python3
"""Print the memory settings of a Mac file in MacBinary form, for the tests of
the memory plan: the SIZE resource's flags and sizes (KiB), then each
__mac_memory_config (48 bytes: 'MEMC', version 1) found in the data fork or
in a resource, field by field.

  meminfo.py FILE.bin"""
import struct
import sys

blob = open(sys.argv[1], "rb").read()
dlen, rlen = struct.unpack_from(">II", blob, 83)
data = blob[128:128 + dlen]
rsrc = blob[128 + (dlen + 127) // 128 * 128:][:rlen]
data_off, map_off = struct.unpack_from(">II", rsrc, 0)
tlist = map_off + struct.unpack_from(">H", rsrc, map_off + 24)[0]
places = [("data", data)]
for t in range(struct.unpack_from(">H", rsrc, tlist)[0] + 1):
    rtype, count, refs = struct.unpack_from(">4sHH", rsrc, tlist + 2 + 8 * t)
    for j in range(count + 1):
        rid, _, at = struct.unpack_from(">hhI", rsrc, tlist + refs + 12 * j)
        at = data_off + (at & 0xFFFFFF)
        body = rsrc[at + 4:at + 4 + struct.unpack_from(">I", rsrc, at)[0]]
        name = f"{rtype.decode('mac_roman')} {rid}"
        if rtype == b"SIZE":
            flags, pref, least = struct.unpack(">HII", body[:10])
            print(f"{name}: flags {flags:04x} size {pref // 1024} "
                  f"min {least // 1024}")
        places.append((name, body))
for where, body in places:
    at = body.find(b"MEMC\x00\x01")
    while at >= 0:
        (flags, pool, pool_min, toolbox, threads, proxies, thread_stack,
         overflow_max, size_kb, min_kb) = struct.unpack_from(
             ">HIIIHHIIII", body, at + 6)
        print(f"{where} +{at}: MEMC flags {flags:04x} pool {pool} "
              f"pool_min {pool_min} toolbox {toolbox} threads {threads} "
              f"proxies {proxies} thread_stack {thread_stack} "
              f"overflow_max {overflow_max:x} size {size_kb} min {min_kb} "
              f"reserved {body[at + 40:at + 48].hex()}")
        at = body.find(b"MEMC\x00\x01", at + 1)
