#!/usr/bin/env python3
"""Regression: padded ELF64 lld maps and absolute build paths retain save ranges."""
from pathlib import Path
import subprocess
import sys
from compile import ROOT
b = ROOT / 'build/arm64-tests'
b.mkdir(parents=True, exist_ok=True)
p = b / 'map-fixture.map'
base = ROOT / 'build/arm64/nobj'
p.write_text(f'''             VMA              LMA     Size Align Out     In      Symbol
         1000000          1000000       40    16 .data
         1000000          1000000       10     4         {base}/native/game/fixture.o:(.data.fixture)
         1000000          1000000        0     1                 fixture
         1000020          1000020       10     4         {base}/native/platform/platform.o:(.data.host)
         2000000          2000000       20    16 .albw_rw
         2000000          2000000       20     4         {ROOT}/build/arm64/game.o:(.albw_rw)
         2000000          2000000        0     1                 albw_data
''')
r = subprocess.run([sys.executable, str(ROOT / 'tools/gen_ssmap.py'), str(p), 'unused'],
                   capture_output=True, text=True, check=True)
lines = r.stdout.splitlines()
assert lines[0] == 'albw_data 2000000', lines
assert any(x.startswith('1000000 10 ') for x in lines), lines
assert any(x.startswith('2000000 20 ') for x in lines), lines
assert not any(x.startswith('1000020 ') for x in lines), lines
p.unlink()
print('ARM64 map regression: saved game ranges and host exclusions passed')
