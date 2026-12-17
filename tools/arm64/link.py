#!/usr/bin/env python3
"""Link the experimental Android ARM64 port after --arch android-arm64."""
import concurrent.futures as cf
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

from compile import (ROOT, HERE, build_bridge, compile_source, game_commands, input_record_matches,
                     ndk_toolchain, retry_tools, write_input_record)
from data_fixups import rewrite

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import buildcache  # noqa: E402  (tools/buildcache.py: the tree lock tools/link.sh and build_decomp.py take)
import link_checks  # noqa: E402  (tools/link_checks.py: the forbidden-stub list tools/link.sh uses too)

TREE_LOCK = None


def take_tree_lock():
    """Hold this tree's build lock until this process ends, as tools/link.sh and tools/build_decomp.py do
    (tools/link.sh execs this script before it takes the lock). ALBW_BUILD_CACHE=0: none, as there."""
    global TREE_LOCK
    if os.environ.get('ALBW_BUILD_CACHE', '1') == '0':
        return None
    TREE_LOCK = buildcache.TreeLock('tools/arm64/link.py').acquire()
    return TREE_LOCK

os.chdir(ROOT)
LLVM = Path(os.environ.get('ALBW_LLVM_BIN', str(Path(shutil.which('clang')).parent)))
os.environ['PATH'] = str(LLVM) + os.pathsep + os.environ['PATH']
os.environ['ALBW_ARCH'] = 'android-arm64'
NDK = Path(os.environ['ANDROID_NDK_HOME'])
TC = ndk_toolchain(NDK)
CC = str(TC / 'bin/aarch64-linux-android24-clang')
B = ROOT / 'build/arm64'
D = ROOT / 'build/decomp-android-arm64'
SDL = ROOT / 'build/deps/sdl3-android-arm64-v8a'
GAME_DIRS = ('game', 'robust', 'gameplay', 'compilefix', 'framework', 'core', 'route', 'hot')
EXTRA = ['-DALBW_LINK_GAME_003E6AA8', '-DALBW_V4', '-DALBW_ANDROID', '-DALBW_GLES']
for name in GAME_DIRS:
    EXTRA += ['-I', str(ROOT / 'native' / name)]
FLAGS = ['-std=gnu11', '-fms-extensions', '-O2', '-g', '-fPIC', '-femulated-tls', '-fno-strict-aliasing',
         '-ffp-contract=off', '-fsigned-char', '-DALBW_ANDROID', '-DALBW_GLES',
         '-DALBW_ARM64_LAYOUT', '-include', 'native/include/android_compat.h',
         '-I', str(ROOT / 'native/include'), '-I', str(SDL / 'include'), *EXTRA]


def code_bin():
    # the game-code image, chosen as tools/link.sh and build_decomp.py choose it
    p = Path(os.environ.get('ALBW_CODE_BIN') or ROOT / 'build/rom/eu_code.bin')
    return p if p.is_file() else ROOT.parent / 'albw-decomp-ai/rom/eu_code.bin'


def run(args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def output(args):
    return subprocess.check_output([str(a) for a in args], text=True)


def main():
    take_tree_lock()
    B.mkdir(parents=True, exist_ok=True)
    run([sys.executable, 'tools/check_arm_ptrs.py', '-q'])
    bridge = build_bridge(LLVM, ROOT / 'build/arm64-tools')
    # what besides the commands and the files read makes a native object (ALBW_ARM64_RETRY records)
    tools = retry_tools(bridge, LLVM)
    sources = [ROOT / p for p in (
        'native/arabic/archive.c', 'native/arabic/hooks.cpp',
        'native/platform/platform.c', 'native/platform/android.c',
        'native/audio/mixer.c', 'native/audio/fx.c', 'native/audio/output.c',
        'native/assets/romfs.c', 'native/assets/yaz0.c', 'native/assets/sarc.c',
        'native/assets/bch.c', 'native/assets/texture.c')]
    for group in ('runtime', 'render', 'sdk', *GAME_DIRS):
        sources += sorted((ROOT / 'native' / group).glob('*.c'))
    # AArch64 passes LMS's alloc and free callbacks in separate registers.
    # The matched long long setter loses the second callback on dialogue cleanup.
    lms_setter = ROOT / 'native/refs/lms/func_0011F054.c'
    sources += [HERE / 'layout_init.c', lms_setter]
    native = []

    def one(source):
        rel = source.relative_to(ROOT)
        obj = B / 'nobj' / rel.with_suffix('.o')
        # Keep the text hook caches excluded by gen_ssmap, as in tools/link.sh.
        if rel.parent == Path('native/arabic'):
            obj = B / 'nobj/native' / ('arabic.o' if source.suffix == '.cpp' else 'arabic_archive.o')
        obj.parent.mkdir(parents=True, exist_ok=True)
        retry = os.environ.get('ALBW_ARM64_RETRY') == '1'
        dep = obj.with_suffix('.d')
        # va_start/va_arg must use Android's native AArch64 va_list, not the
        # ARM32 frontend's four-byte list. These overrides use explicit u32 game layouts.
        native_varargs = {'native/core/crt_thumb.c', 'native/game/func_003E6AA8.c',
                          'native/game/func_004994B0.c'}
        game = source.parent.name in GAME_DIRS and str(rel) not in native_varargs
        # Build the native layer every invocation: included platform .c files and
        # compiler/layout changes must never leave stale objects behind. ALBW_ARM64_RETRY=1 reuses an
        # object only when its input record (tools/arm64/compile.py) still matches: the same commands
        # and tools, and every file the compiler read (its -MD list) unchanged.
        started = time.time_ns()   # a file the compiler read that changes after this: no record
        try:
            if game:
                commands, _ = game_commands(source, obj, NDK, LLVM, bridge, EXTRA, dep)
                if retry and obj.exists() and input_record_matches(obj, commands, tools):
                    return obj
                compile_source(source, obj, NDK, LLVM, bridge, extra_flags=EXTRA, depfile=dep)
            else:
                more = ['-DALBW_PLAT_ZLIB'] if source.name == 'platform.c' else []
                if source.name == 'snd_silent.c':
                    more += ['-DALBW_REAL_SND']
                if source.name == 'layout_init.c':
                    more += ['-DALBW_ARM64_GAME']
                flags = FLAGS
                if source.suffix == '.cpp':
                    flags = [f for f in FLAGS if not f.startswith('-std=')]
                    more += ['-std=c++17', '-fno-exceptions', '-fno-rtti']
                ir = obj.with_suffix('.native.ll')
                fixed = obj.with_suffix('.fixed.ll')
                # Use the same LLVM major for the frontend and layout tool.
                commands = [[str(LLVM / 'clang'), '--target=aarch64-linux-android24', '--sysroot=' + str(TC / 'sysroot'),
                             *flags, *more, '-w', '-S', '-emit-llvm', '-g0', '-MD', '-MF', dep, source, '-o', ir],
                            [bridge, ir, fixed, '--native'],
                            [LLVM / 'llc', '-relocation-model=pic', '-filetype=obj', '--function-sections',
                             '--data-sections', '--emulated-tls', fixed, '-o', obj]]
                commands = [[str(a) for a in c] for c in commands]
                if retry and obj.exists() and input_record_matches(obj, commands, tools):
                    return obj
                try:
                    for command in commands:
                        run(command, capture_output=True, text=True)
                finally:
                    ir.unlink(missing_ok=True)
                    fixed.unlink(missing_ok=True)
            write_input_record(obj, commands, dep, tools, started)
        except subprocess.CalledProcessError as e:
            obj.unlink(missing_ok=True)
            (B / (source.name + '.error.log')).write_text(e.stderr or str(e))
            raise RuntimeError(f'{rel}: {(e.stderr or str(e)).splitlines()[0]}') from e
        return obj

    failures = []
    with cf.ThreadPoolExecutor(max_workers=int(os.environ.get('ALBW_JOBS', '6'))) as pool:
        tasks = {pool.submit(one, s): s for s in sources}
        for f in cf.as_completed(tasks):
            try:
                native.append(f.result())
            except Exception as e:
                failures.append(str(e))
    native.sort()  # stable link layout regardless of compiler completion order
    if failures:
        print('\n'.join(failures[:25]), file=sys.stderr)
        raise SystemExit(f'{len(failures)} native source(s) failed; details in {B}')
    print(f'native ARM64 objects: {len(native)}', flush=True)
    if '--native-only' in sys.argv:
        return
    if not (D / 'report.json').exists():
        raise SystemExit('Run tools/build_decomp.py --snapshot decomp --arch android-arm64 first')
    report = json.loads((D / 'report.json').read_text())
    if report['failed']:
        raise SystemExit(f"decomp build has {len(report['failed'])} failures")
    matched = [obj for obj in report['objects'] if Path(obj).name == lms_setter.stem + '.cpp.final.o']
    if len(matched) != 1:
        raise SystemExit('Expected exactly one matched LMS_SetMemFuncs object')
    report['objects'].remove(matched[0])
    native_syms = output(['llvm-nm', '-u', '--format=just-symbols', *native])
    decomp_list = B / 'decomp-objects.txt'
    decomp_list.write_text('\n'.join(report['objects']) + '\n')
    weak_defs = output(['llvm-nm', '-A', '--defined-only', '@' + str(decomp_list)])
    native_syms += '\n' + '\n'.join(re.findall(r'\s[VvWw]\s+(data_[0-9A-F]{8})$', weak_defs, re.M))
    syms = B / 'native_syms.txt'
    syms.write_text(native_syms)
    addr_taken = B / 'addr_taken.txt'
    taken = set((ROOT / 'decomp/addr_taken.txt').read_text().split())
    for group in (*GAME_DIRS, 'sdk'):
        for source in (ROOT / 'native' / group).glob('*.c'):
            taken.update(re.findall(r'&(DAT_00[1-6][0-9a-f]{5})\b', source.read_text()))
    for source in D.rglob('*.c'):
        taken.update(re.findall(r'&(DAT_00[1-6][0-9a-f]{5})\b', source.read_text()))
    addr_taken.write_text('\n'.join(sorted(taken)) + '\n')
    data = B / 'gamedata.s'
    run([sys.executable, 'tools/gen_data.py', '--addr-taken', addr_taken,
         '--code', code_bin(), '--report', D / 'report.json',
         '--map', ROOT / 'decomp/eu_usa_map.json', '--extra', syms, '--out', data])
    data.write_text(rewrite(data.read_text()))
    dataobj = B / 'gamedata.o'
    run([CC, '-c', data, '-o', dataobj])
    run(['llvm-objcopy', '--set-section-flags', '.albw_ro=alloc,load,contents,data',
         '--rename-section', '.rodata.albw_pool=.data.albw_pool,alloc,load,contents,data',
         '--rename-section', '.rodata.albw_init=.data.albw_init,alloc,load,contents,data', dataobj])
    objects = B / 'objects.txt'
    objects.write_text('\n'.join([*report['objects'], str(dataobj)]) + '\n')
    gameobj = B / 'game.o'
    run(['ld.lld', '-m', 'aarch64elf', '-r', '-o', gameobj, '@' + str(objects)])
    aliases = []
    for p in ('native/symbol_aliases.txt', 'native/symbol_aliases_manual.txt'):
        aliases += [s for s in Path(p).read_text().splitlines() if s.strip() and not s.startswith('#')]
    for s in output(['llvm-nm', '-u', '--format=just-symbols', gameobj]).split():
        if re.fullmatch(r'func_[0-9A-F]{8}', s) and 0x693000 <= int(s[5:], 16) < 0x7AFE34:
            aliases.append(s + ' data_' + s[5:])
    aliasfile = B / 'aliases.txt'; aliasfile.write_text('\n'.join(aliases) + '\n')
    run(['llvm-objcopy', '--redefine-syms=' + str(aliasfile), gameobj])
    locations = {}
    for row in output(['llvm-objdump', '-t', gameobj]).splitlines():
        fields = row.split()
        if len(fields) >= 6 and fields[-3].startswith('.text'):
            locations[fields[-1]] = (fields[-3], int(fields[0], 16))
    wraps = []
    for line in (ROOT / 'native/wraps.txt').read_text().splitlines():
        if line.strip() and not line.startswith('#'):
            f = line.split()[0]
            if f not in locations:
                raise SystemExit('Missing wrapped decomp definition: ' + f)
            section, value = locations[f]
            wraps += ['--add-symbol', f'{f}__decomp={section}:{value},global,function']
    run(['llvm-objcopy', *wraps, '--remove-section=.init_array', '--remove-section=.rela.init_array',
         '--remove-section=.ctors', '--remove-section=.rela.ctors', gameobj])
    defs = set(output(['llvm-nm', '--defined-only', '--format=just-symbols', *native]).split())
    impls = output(['llvm-nm', '--defined-only', '--format=just-symbols', gameobj]).split()
    asm = ['.text']
    for impl in sorted(set(x for x in impls if x.endswith('__impl'))):
        f = impl[:-6]
        if f in defs:
            continue
        asm += [f'.globl {f}', f'.type {f},%function', '.p2align 2', f'{f}:',
                'sub sp, sp, #144', 'stp x19, x30, [sp, #128]', 'mov x19, x0']
        for i in range(16):
            asm += [f'ldr x9, [sp, #{144 + 8*i}]', f'str x9, [sp, #{8*i}]']
        asm += [f'bl {impl}', 'mov x0, x19', 'ldp x19, x30, [sp, #128]', 'add sp, sp, #144', 'ret']
    thunks = B / 'thunks.s'; thunks.write_text('\n'.join(asm) + '\n')
    thunkobj = B / 'thunks.o'; run([CC, '-c', thunks, '-o', thunkobj]); native.append(thunkobj)
    stubs = B / 'stubs.c'
    if os.environ.get('ALBW_ARM64_REUSE_STUBS') != '1' or not stubs.exists():
        stubs.write_text(output([sys.executable, 'tools/gen_stubs.py', gameobj, *native]))
    stubs.write_text(stubs.read_text().replace('"../native/runtime/runtime.h"',
                                               '"../../native/runtime/runtime.h"'))
    bad = link_checks.forbidden_stubs(stubs.read_text())
    if bad:
        raise SystemExit('link: undefined port helper(s) stubbed; refusing link:\n' + '\n'.join(bad))
    stubobj = B / 'stubs.o'; run([CC, *FLAGS, '-w', '-c', stubs, '-o', stubobj])
    defined = B / 'defined.txt'
    defined.write_text(output(['llvm-nm', '--defined-only', '--format=just-symbols', *native, gameobj]))
    names = output([sys.executable, 'tools/gen_names.py', 'native/names.txt', defined]).split()
    out = B / 'libmain.so'
    run([CC, '-shared', '-Wl,-Bsymbolic', '-Wl,-soname,libmain.so', '-Wl,-z,max-page-size=16384',
         '-Wl,--image-base=0x60000000', '-Wl,--build-id=sha1', '-o', out, *native, stubobj, gameobj,
         '-L', SDL / 'lib', '-lSDL3', '-lm', '-lz', '-llog', '-landroid', '-lEGL', '-ldl',
         *names, '-Wl,-Map=' + str(out) + '.map'])
    dyn = output(['llvm-readelf', '-W', '--dyn-syms', out])
    for line in dyn.splitlines():
        fields = line.split()
        if len(fields) >= 8 and fields[6] != 'UND' and re.match(r'^(gl|egl|glX)[A-Z]', fields[7]):
            raise SystemExit('Exported GL variable: ' + fields[7])
    # the checks tools/link.sh runs on what it links, from the same scripts: functions that run on into
    # the next one (fatal here, where the pinned llvm-objdump always runs and the scan finds nothing
    # on a good link; ALBW_STRICT_FALLTHROUGH=0: a warning; exit 2: the check did not run) and the
    # save-state never_blocks[] list (ALBW_NO_NEVER_BLOCKS_CHECK=1: skipped)
    ft = subprocess.run([sys.executable, 'tools/fallthrough_bin.py', str(out)],
                        env=dict(os.environ, LLVM_OBJDUMP=os.environ.get('LLVM_OBJDUMP') or str(LLVM / 'llvm-objdump')))
    if ft.returncode:
        what = 'fall-through check not run' if ft.returncode == 2 else 'functions without a return'
        if os.environ.get('ALBW_STRICT_FALLTHROUGH', '1') == '1':
            raise SystemExit(f'link: ERROR: {what} (above)')
        print(f'link: WARNING: {what} (above)', file=sys.stderr, flush=True)
    if os.environ.get('ALBW_NO_NEVER_BLOCKS_CHECK', '0') == '1':
        print('link: never_blocks check skipped (ALBW_NO_NEVER_BLOCKS_CHECK=1)', file=sys.stderr, flush=True)
    else:
        run([sys.executable, 'tools/check_never_blocks.py', LLVM / 'llvm-nm', out,
             ROOT / 'native/runtime/ss_convert.c'])
    with open(str(out) + '.ssmap', 'w') as stream:
        run([sys.executable, 'tools/gen_ssmap.py', str(out) + '.map', out], stdout=stream)
    print(f'linked {out}', flush=True)


if __name__ == '__main__':
    try:
        main()
    except subprocess.CalledProcessError as error:
        raise SystemExit(f'ARM64 tool failed (exit {error.returncode}): {error.cmd[0]}')
