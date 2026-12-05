#!/usr/bin/env python3
"""Widen XenosRecomp's constant-array accessors to the array they declare, in place.

Same rule as gtav/src/native/constant_array_fix.h (the game's shader compiler and the launcher's
phone translation): XenosRecomp bounds an accessor by the constant table's register count, which
can be smaller than the declared array. GTA V's sun passes declare deferredLightParams[4] with a
count of 1, so the sun direction and colour read 0.0 (no direct sunlight, no sun shadows).

Usage: widen_constant_arrays.py FILE.hlsl [...]
"""
import re
import sys

DECL = re.compile(r'float4 (\w+)\[(\d+)\] : packoffset\(c\d+\);')


def widen(text):
    for m in DECL.finditer(text):
        name, size = m.group(1), int(m.group(2))
        bound = re.compile(r'(#define ' + re.escape(name) + r'\(INDEX\) select\(\(INDEX\) < )(\d+)(, .*?min\(INDEX, )(\d+)\)')

        def repl(b):
            if int(b.group(2)) >= size:
                return b.group(0)
            return '%s%d%s%d)' % (b.group(1), size, b.group(3), size - 1)

        text = bound.sub(repl, text)
    return text


for path in sys.argv[1:]:
    with open(path) as f:
        src = f.read()
    out = widen(src)
    if out != src:
        with open(path, 'w') as f:
            f.write(out)
