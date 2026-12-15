#!/usr/bin/env python3
"""Build and optionally run the ARM64 ABI/runtime tests. No ROM required."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from compile import ROOT, HERE, build_bridge, compile_source, ndk_toolchain
from data_fixups import rewrite


def run(args, **kwargs):
    return subprocess.run([str(x) for x in args], check=True, **kwargs)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--ndk', type=Path, default=os.environ.get('ANDROID_NDK_HOME'), required=not os.environ.get('ANDROID_NDK_HOME'))
    p.add_argument('--llvm-bin', type=Path, default=Path(shutil.which('clang')).parent)
    p.add_argument('--serial', help='Explicit ADB device serial; omit to build only')
    a = p.parse_args()
    b = ROOT / 'build/arm64-tests'; b.mkdir(parents=True, exist_ok=True)
    tc = ndk_toolchain(a.ndk)
    cc, cxx = tc / 'bin/aarch64-linux-android24-clang', tc / 'bin/aarch64-linux-android24-clang++'
    bridge = build_bridge(a.llvm_bin, ROOT / 'build/arm64-tools')
    compile_source(HERE / 'layout_smoke.cpp', b / 'layout_smoke.o', a.ndk, a.llvm_bin, bridge)
    assembly = '.data\n.globl data_pointer32\ndata_pointer32:\n.long root\n.globl data_literal32\ndata_literal32:\n.long 0x12345678\n'
    fixed = rewrite(assembly)
    assert '.long root' not in fixed and '.long 0x12345678' in fixed
    assert '.xword root' in fixed
    (b / 'data.s').write_text(fixed)
    run([cc, '-c', b / 'data.s', '-o', b / 'data.o'])
    run([cxx, '-static-libstdc++', '-shared', '-Wl,-Bsymbolic', '-Wl,-z,max-page-size=16384',
         b / 'layout_smoke.o', b / 'data.o', '-x', 'c', '-DALBW_ARM64_GAME', HERE / 'layout_init.c',
         '-o', b / 'liblayout_smoke.so'])
    run([cc, HERE / 'layout_runner.c', '-ldl', '-o', b / 'layout_runner'])
    for source, obj in [('native/hot/func_0019B51C.c', 'factory.o'),
                        ('decomp/src/ghidra_fallback/ghidra_analyzed5_v4/002/func_002E0180.c', 'factory_callee.o')]:
        compile_source(ROOT / source, b / obj, a.ndk, a.llvm_bin, bridge)
    run([cc, '-shared', '-Wl,-Bsymbolic', '-Wl,-z,max-page-size=16384',
         b / 'factory.o', b / 'factory_callee.o', HERE / 'factory_smoke.c', HERE / 'layout_init.c',
         '-o', b / 'libfactory_smoke.so'])
    compile_source(HERE / 'varargs_smoke.c', b / 'varargs_caller.o', a.ndk, a.llvm_bin, bridge)
    run([cc, '-shared', '-Wl,-Bsymbolic', '-Wl,-z,max-page-size=16384',
         b / 'varargs_caller.o', ROOT / 'native/game/func_003E6AA8.c', HERE / 'layout_init.c',
         '-o', b / 'libvarargs_smoke.so'])
    compile_source(ROOT / 'decomp/src/ghidra_fallback/ghidra_analyzed5_v4/001/func_00106FC4.c',
                   b / 'constructor.o', a.ndk, a.llvm_bin, bridge)
    run([cc, '-shared', '-Wl,-Bsymbolic', '-Wl,-z,max-page-size=16384',
         b / 'constructor.o', HERE / 'constructor_smoke.c', HERE / 'layout_init.c',
         '-o', b / 'libconstructor_smoke.so'])
    for name, source in [('context', 'ss_ctx'), ('lowmem', 'lowmem')]:
        run([cc, '-O2', '-DALBW_ANDROID', '-DALBW_ARM64_LAYOUT', HERE / (name + '_smoke.c'),
             ROOT / ('native/runtime/' + source + '.c'), '-o', b / (name + '_smoke')])
    print('ARM64 test builds and data-relocation checks passed', flush=True)
    if a.serial:
        adb = os.environ.get('ADB', 'adb')
        abi = subprocess.check_output([adb, '-s', a.serial, 'shell', 'getprop', 'ro.product.cpu.abilist'], text=True)
        if 'arm64-v8a' not in abi.split(',') and 'arm64-v8a' not in abi.split():
            p.error('The selected device does not advertise arm64-v8a')
        remote = '/data/local/tmp/albw-arm64-test'
        run([adb, '-s', a.serial, 'shell', 'mkdir', '-p', remote])
        files = ['liblayout_smoke.so', 'libfactory_smoke.so', 'libvarargs_smoke.so', 'libconstructor_smoke.so', 'layout_runner', 'context_smoke', 'lowmem_smoke']
        try:
            run([adb, '-s', a.serial, 'push', *[b / f for f in files], remote + '/'], capture_output=True)
            run([adb, '-s', a.serial, 'shell', remote + '/layout_runner', remote + '/liblayout_smoke.so'])
            run([adb, '-s', a.serial, 'shell', remote + '/layout_runner', remote + '/libfactory_smoke.so'])
            run([adb, '-s', a.serial, 'shell', remote + '/layout_runner', remote + '/libvarargs_smoke.so'])
            run([adb, '-s', a.serial, 'shell', remote + '/layout_runner', remote + '/libconstructor_smoke.so'])
            run([adb, '-s', a.serial, 'shell', remote + '/context_smoke'])
            run([adb, '-s', a.serial, 'shell', remote + '/lowmem_smoke'])
        finally:
            for f in files:
                run([adb, '-s', a.serial, 'shell', 'rm', '-f', remote + '/' + f], capture_output=True)
            run([adb, '-s', a.serial, 'shell', 'rmdir', remote], capture_output=True)


if __name__ == '__main__':
    main()
