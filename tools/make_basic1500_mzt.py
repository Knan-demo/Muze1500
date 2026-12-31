#!/usr/bin/env python3
"""Generate samples/BASIC1500.MZT: the bundled BASIC body plus all
runtime patches mz1500_load_basic() applies, as a standalone MZT
image (extent 1200h..FFFFh).

Run this after any change to the bundled-BASIC patch table in
src/mz1500.c or to src/basic_data.c, so the shipped MZT cannot go
stale against the core's built-in BASIC.  Usage:

    python3 tools/make_basic1500_mzt.py [output-path]

The output defaults to samples/BASIC1500.MZT in this tree.  The
file is deliberately not named BASIC.mzt: the libretro frontend
treats any content with that name as a dummy that boots the
built-in BASIC without reading the file.

Note: load the MZT through the QD path (the frontend default).
Direct tape-style loading drops everything at D000h and above,
which would lose the patch stubs placed there.
"""
import hashlib
import os
import re
import sys

TREE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    TREE, "samples", "BASIC1500.MZT")

# BASIC body.
with open(os.path.join(TREE, "src", "basic_data.c")) as f:
    src = f.read()
m = re.search(r"mz1500_basic_body\[(\d+)\] = \{(.*?)\};", src, re.S)
body = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", m.group(2)))
assert len(body) == int(m.group(1)), (len(body), m.group(1))
print(f"body {len(body)} bytes, 1200h..{0x1200 + len(body) - 1:04X}h")

img = bytearray(0x10000)
img[0x1200:0x1200 + len(body)] = body

# Runtime patches from the mz1500_load_basic() patch[] table.
with open(os.path.join(TREE, "src", "mz1500.c")) as f:
    c = f.read()
start = c.index("patch[] = {")
end = c.index("};", start)
tab = re.sub(r"/\*.*?\*/", "", c[start:end], flags=re.S)  # strip comments
entries = re.findall(r"\{\s*(0x[0-9a-fA-F]+),\s*(\d+),\s*\{(.*?)\}\s*\}",
                     tab, re.S)
print(f"patch entries: {len(entries)}")
total = 0
for addr_s, len_s, bytes_s in entries:
    addr, ln = int(addr_s, 16), int(len_s)
    bs = bytes(int(x.strip(), 0) for x in bytes_s.split(",") if x.strip())
    assert len(bs) == ln, (addr_s, ln, len(bs))
    assert addr >= 0x1200 and addr + ln <= 0x10000, addr_s
    img[addr:addr + ln] = bs
    total += ln
print(f"patch bytes total {total}, highest end "
      f"{max(int(a, 16) + int(l) for a, l, _ in entries):04X}h")

payload = bytes(img[0x1200:0x10000])
hdr = bytearray(128)
hdr[0] = 1
name = b"1500 BASIC"
for k in range(17):
    hdr[1 + k] = name[k] if k < len(name) else 13
hdr[0x12] = len(payload) & 0xFF
hdr[0x13] = (len(payload) >> 8) & 0xFF
hdr[0x14], hdr[0x15] = 0x00, 0x12   # load address 1200h
hdr[0x16], hdr[0x17] = 0x00, 0x12   # exec address 1200h
data = bytes(hdr) + payload
os.makedirs(os.path.dirname(os.path.abspath(OUT)), exist_ok=True)
with open(OUT, "wb") as f:
    f.write(data)
print(f"{OUT}: {len(data)} bytes (hdr 128 + body {len(payload)} = "
      f"1200h..FFFFh), sha256 {hashlib.sha256(data).hexdigest()}")
