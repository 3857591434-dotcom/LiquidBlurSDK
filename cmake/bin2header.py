#!/usr/bin/env python3
import pathlib, sys
src = pathlib.Path(sys.argv[1])
dst = pathlib.Path(sys.argv[2])
name = sys.argv[3]
data = src.read_bytes()
if len(data) % 4:
    data += bytes(4 - len(data) % 4)
words = [int.from_bytes(data[i:i+4], 'little') for i in range(0, len(data), 4)]
lines = []
for i in range(0, len(words), 8):
    lines.append('    ' + ', '.join(f'0x{x:08x}u' for x in words[i:i+8]) + ',')
text = '#pragma once\n#include <cstdint>\nnamespace liquidblur { namespace spirv {\n'
text += f'static const uint32_t {name}[] = {{\n' + '\n'.join(lines) + '\n};\n'
text += f'static const uint32_t {name}Size = {len(data)}u;\n'
text += '} // namespace spirv\n} // namespace liquidblur\n'
dst.parent.mkdir(parents=True, exist_ok=True)
dst.write_text(text)
