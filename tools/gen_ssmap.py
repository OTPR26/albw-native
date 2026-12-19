#!/usr/bin/env python3
"""Save states: the static data ranges that hold game state, from the GNU ld map of build/albw.

usage: tools/gen_ssmap.py <binary>.map <binary>  >  <binary>.ssmap   (tools/link.sh)

Output (read by native/runtime/savestate.c at the first save / load):
    albw_data <hex address>                 the map belongs to this binary
    <hex start> <hex size> <object>         one line per range (adjacent input sections merged)

A range is every input section of the output sections .data and .bss (and COMMON) whose object
is one of ours (under build/) and not a host-side or separately-saved module:
  host side   native/platform/* (window, GL, input, menu, layout), native/render/* (GL renderer),
              native/assets/* (ROM readers: an open file and its path table),
              native/audio/output.o (device ring), native/audio/fx.o, runtime prof / crash /
              fatal / entry / lowmem / savestate / ss_ctx
  own code    sdk/os.o, sdk/gfx.o, sdk/fs.o, sdk/memory.o (savestate.c saves them through their
              functions), sdk/snd.o and audio/mixer.o (their voices: albw_ss_add_range),
              sdk/light.o (a cache keyed by game addresses, rebuilt as needed)
  host input  sdk/menu_gesture.o (the keys and contact held on the single-screen popup: the player's hands,
              so a load keeps a held one the popup's until let go)
  text hooks  native/arabic.o, native/arabic_archive.o (hooks.cpp's thread_local layout cache; with -femulated-tls, on
              Windows and Android, its index slots sit in .data and are handed out lazily per process,
              so a restored slot in a fresh process could share another variable's storage), and
              runtime/emutls.o, the allocator itself (its pthread key, lock and index counter: a restored
              counter would hand out indices the loading process already gave away; slots pinned at
              boot, runtime/intrinsics.o, get the same indices in every process)
Everything else - the game's generated data (albw_data / albw_bss), the decompiled objects, the
native game-function overrides, the remaining sdk modules - is saved."""
import os, re, sys

MAX_STATIC_RANGES = 248  # matches SS_MAX_STATIC_RANGES (SS_MAX_RANGES - 8) in native/runtime/ss_convert.h

EXCLUDE = [
    r"/native/platform/", r"/native/render/", r"/native/audio/output\.o$", r"/native/audio/fx\.o$",
    r"/native/audio/mixer\.o$",
    r"/native/runtime/(prof|crash|fatal|entry|lowmem|savestate|ss_ctx|ss_convert|pmem|emutls)\.o$",
    r"/native/sdk/(os|gfx|fs|memory|snd|light|menu_gesture)\.o$",
    r"/native/assets/",   # ROM readers (romfs table, fd): host side, used by runtime/neighbour_terrain.c
    r"/native/arabic(_archive)?\.o$",   # Arabic text hooks: host-side cache, emulated-TLS slots (see above)
]

def lld_ranges(lines):
    """LLVM lld's map (the Android build): "VMA LMA Size Align Out/In/Symbol", the output section,
    input section ("<object>:(<section>)") and symbol in columns indented by 0, 8 and 16."""
    out_sec, ranges, albw_data = None, [], None
    for line in lines[1:]:
        m = re.match(r"^\s*([0-9a-f]+) +[0-9a-f]+ +([0-9a-f]+) +\d+ (.*)$", line)
        if not m:
            continue
        addr, size, rest = int(m.group(1), 16), int(m.group(2), 16), m.group(3)
        name = rest.lstrip(" ")
        indent = len(rest) - len(name)
        if indent == 0:
            out_sec = name
        elif out_sec not in (".data", ".bss", ".albw_rw", ".albw_zi"):
            continue
        elif indent >= 16:
            if name == "albw_data":
                albw_data = addr
        else:
            mi = re.match(r"^(.*):\((\S+)\)$", name)
            if mi and size:
                ranges.append((addr, size, mi.group(1), mi.group(2)))
    return ranges, albw_data


def main():
    mp, binary = sys.argv[1], sys.argv[2]
    lines = open(mp, errors="replace").read().split("\n")
    if lines and lines[0].split()[:3] == ["VMA", "LMA", "Size"]:
        lld, albw_data = lld_ranges(lines)
        lines = []
    else:
        lld = None
    out_sec = None
    ranges = []
    if lld is None:
        albw_data = None
    pending = None
    num = r"0x[0-9a-fA-F]+"
    for line in lines:
        m = re.match(r"^(\.\S+)\s+(%s)\s+(%s)" % (num, num), line)
        if m and not line.startswith(" "):
            out_sec = m.group(1)
            pending = None
            continue
        if re.match(r"^\S", line):
            out_sec = re.match(r"^(\S+)", line).group(1)
            pending = None
            continue
        if out_sec not in (".data", ".bss", ".albw_rw", ".albw_zi"):
            continue
        ms = re.match(r"^\s+(%s)\s+albw_data$" % num, line)
        if ms:
            albw_data = int(ms.group(1), 16)
            continue
        # input section: " .name  addr size file" or " .name" then "   addr size file"
        m = re.match(r"^ (\S+)\s+(%s)\s+(%s)\s+(\S.*)$" % (num, num), line)
        if not m and pending:
            m2 = re.match(r"^\s+(%s)\s+(%s)\s+(\S.*)$" % (num, num), line)
            if m2:
                m = (pending, m2.group(1), m2.group(2), m2.group(3))
            pending = None
        elif m:
            m = m.groups()
        else:
            m1 = re.match(r"^ (\.\S+|COMMON)\s*$", line)
            pending = m1.group(1) if m1 else None
            continue
        if not m:
            continue
        sec, addr, size, obj = m
        if not (sec.startswith(".data") or sec.startswith(".bss") or sec in (".albw_rw", ".albw_zi") or sec == "COMMON"):
            continue
        addr, size = int(addr, 16), int(size, 16)
        obj = obj.strip().replace("\\", "/")
        rel_obj = os.path.relpath(obj).replace("\\", "/")
        if not size or ("/build/" not in "/" + rel_obj and not obj.startswith("build/")):
            continue
        rel = "/" + obj
        if any(re.search(p, rel) for p in EXCLUDE):
            continue
        ranges.append([addr, size, os.path.basename(obj)])
    for addr, size, obj, sec in lld or []:
        if not (sec.startswith(".data") or sec.startswith(".bss") or sec in (".albw_rw", ".albw_zi") or sec == "COMMON"):
            continue
        obj = obj.replace("\\", "/")
        if os.path.isabs(obj):
            obj = os.path.relpath(obj, os.path.dirname(os.path.dirname(os.path.abspath(__file__)))).replace("\\", "/")
        if not obj.startswith("build/") or any(re.search(p, "/" + obj) for p in EXCLUDE):
            continue
        ranges.append([addr, size, os.path.basename(obj)])
    if albw_data is None:
        # the symbol line is "                0x09059a90                albw_data": find it anywhere
        for line in lines:
            ms = re.match(r"^\s+(%s)\s+albw_data\s*$" % num, line)
            if ms:
                albw_data = int(ms.group(1), 16)
                break
    if albw_data is None:
        sys.exit("gen_ssmap: albw_data not in the map")
    ranges.sort()
    merged = []
    for a, s, o in ranges:
        if merged and a <= merged[-1][0] + merged[-1][1]:   # exactly adjacent (a gap may hold an excluded object)
            end = max(merged[-1][0] + merged[-1][1], a + s)
            merged[-1][1] = end - merged[-1][0]
            if o not in merged[-1][2]:
                merged[-1][2] += "," + o if len(merged[-1][2]) < 200 else ""
        else:
            merged.append([a, s, o])
    if len(merged) > MAX_STATIC_RANGES:
        sys.exit("gen_ssmap: ERROR: %d static ranges exceeds MAX_STATIC_RANGES (%d)" % (len(merged), MAX_STATIC_RANGES))
    print("albw_data %x" % albw_data)
    total = 0
    for a, s, o in merged:
        print("%x %x %s" % (a, s, o.replace(" ", "_")))
        total += s
    sys.stderr.write("gen_ssmap: %d ranges, %d KiB\n" % (len(merged), total // 1024))

main()
