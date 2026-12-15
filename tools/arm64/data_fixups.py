#!/usr/bin/env python3
"""Replace 32-bit game-data address relocations with a 64-bit loader fixup table.

Android's ARM64 loader does not accept dynamic ABS32 relocations. Game pointer
slots stay four bytes; a native startup routine checks and fills each slot.
"""
import re


def rewrite(text):
    result, fixups = [], []
    for line in text.splitlines():
        m = re.match(r'\s*\.long\s+([A-Za-z_.$][\w.$]*(?:\s*[+-]\s*(?:0x[0-9A-Fa-f]+|\d+))?)\s*$', line)
        if m:
            name = f'.Lalbw_ptrfix_{len(fixups)}'
            result += [name + ':', '    .long 0']
            fixups.append((name, m[1]))
        else:
            result.append(line)
    result += ['    .section albw_data_fixups,"aw",%progbits', '    .p2align 3']
    for target, value in fixups:
        result += [f'    .xword {target}', f'    .xword {value}']
    return '\n'.join(result) + '\n'
