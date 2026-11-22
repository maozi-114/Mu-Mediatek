#!/usr/bin/env python3
"""Check U3 static map against the saved boot FDT; pass FDT as argv[1]."""
import re, subprocess, sys
from pathlib import Path
fdt = sys.argv[1]
def get(*args):
    return subprocess.check_output(["fdtget", *args], text=True).split()
def reg(node):
    v = [int(x, 16) for x in get("-t", "x", fdt, node, "reg")]
    assert len(v) == 4, (node, v)
    return (v[0] << 32 | v[1], v[2] << 32 | v[3])
base, size = reg("/memory")
assert (base, size) == (0x40000000, 0x100000000)
source = (Path(__file__).resolve().parents[1] / "Library/PlatformMemoryMapLib/PlatformMemoryMapLib.c").read_text()
pat = r'\{\s*"([^"]+)"\s*,\s*(0x[0-9A-Fa-f]+)\s*,\s*(0x[0-9A-Fa-f]+)\s*,\s*AddMem\s*,\s*(\w+)\s*,\s*\w+\s*,\s*(\w+)'
regions = [(n, int(a,16), int(a,16)+int(s,16), typ, mem) for n,a,s,typ,mem in re.findall(pat,source)]
assert regions
for n,a,b,typ,mem in regions:
    assert b > a, n
    if typ == "SYS_MEM" or mem == "Conv":
        assert base <= a < b <= base+size, (n, hex(a),hex(b))
for i, x in enumerate(regions):
    for y in regions[i+1:]:
        assert x[2] <= y[1] or y[2] <= x[1], (x,y)
nodes = [x for x in get("-l", fdt, "/reserved-memory") if re.fullmatch(r"mblock-\d+-.*",x)]
assert len(nodes) == 20 and {int(n.split("-")[1]) for n in nodes} == set(range(1,21))
for node in nodes:
    a,s = reg("/reserved-memory/"+node); b=a+s
    assert s and base <= a < b <= base+size, node
    assert not any(mem == "Conv" and a < end and start < b for _,start,end,_,mem in regions), node
    covering = sorted((start,end) for _,start,end,typ,mem in regions if typ == "MEM_RES" and mem == "Reserv" and a < end and start < b)
    cur=a
    for start,end in covering:
        assert start <= cur, (node, hex(cur))
        cur=max(cur,end)
    assert cur >= b, (node,hex(cur),hex(b))
print(f"PASS: {len(nodes)} mblocks reserved, no Conv overlap, SYS_MEM within FDT RAM; {len(regions)} non-overlapping regions")
