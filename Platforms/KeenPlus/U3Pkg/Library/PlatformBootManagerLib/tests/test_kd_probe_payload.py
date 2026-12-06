#!/usr/bin/env python3
"""Reassemble the actual diagnostic probe and verify the checked-in payload.

Console implementations may clobber x0/x15. The call site must fall straight
through to restoration, without the old x15-controlled branch back to the call.
"""
from pathlib import Path
import re
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'U3KdProbePayload.c').read_text()
array = source.split('{', 1)[1].split('}', 1)[0]
expected = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', array))
with tempfile.TemporaryDirectory(prefix='u3-probe-payload-') as temp:
    obj = Path(temp) / 'probe.o'
    binary = Path(temp) / 'probe.bin'
    subprocess.run(['clang', '--target=aarch64-none-elf', '-c',
                    str(root / 'U3KdFailureProbe.S'), '-o', str(obj)], check=True)
    subprocess.run(['llvm-objcopy', '-O', 'binary', '--only-section=.text',
                    str(obj), str(binary)], check=True)
    actual = binary.read_bytes()
assert actual == expected, 'Regenerate U3KdProbePayload.c from U3KdFailureProbe.S'
assert len(actual) == 374
word = lambda offset: struct.unpack_from('<I', actual, offset)[0]
assert word(0xa0) == 0xd63f0280  # blr x20, exactly one console call
for offset in (0x98, 0xa4, 0xa8):
    assert word(offset) == 0xd503201f  # no x15 loop, no second call with x0=0
assert word(0xac) == 0x100003e9  # immediately recover slots pointer after call
assert word(0xf4) == 0xd61f0120  # tail-call original event after state restore
assert struct.unpack_from('<QQQ', actual, 0x128) == (0x232c28, 0x418b0, 0x10278)
assert actual[0x140:].decode('utf-16le') == 'U3KD:F 00000000 00000000\r\n\0'
print('PASS: assembly/C payload match; one console call, no volatile-counter loop; installer offsets unchanged')
