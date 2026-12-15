#!/usr/bin/env python3
"""Experimental ARM32-layout -> native AArch64 compiler. Not a complete game build.

The frontend preserves the original C++ object layout. layout_bridge then maps
pointer values to LLVM's 32-bit pointer address space, before AArch64 codegen.
All game code, data, heaps and stacks MUST be below 2 GiB at runtime.
"""
import argparse
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent


def ndk_toolchain(ndk):
    host = 'darwin-x86_64' if platform.system() == 'Darwin' else 'linux-x86_64'
    tc = Path(ndk) / 'toolchains/llvm/prebuilt' / host
    if not tc.is_dir():
        raise RuntimeError(f'NDK toolchain not found: {tc}')
    return tc


def build_bridge(llvm_bin, build):
    build.mkdir(parents=True, exist_ok=True)
    exe = build / 'layout_bridge'
    source = HERE / 'layout_bridge.cpp'
    major = int(subprocess.check_output([str(llvm_bin / 'llvm-config'), '--version'], text=True).split('.')[0])
    if major < 22:
        raise RuntimeError('The ARM64 layout bridge requires LLVM 22 or newer')
    if not exe.exists() or exe.stat().st_mtime < source.stat().st_mtime:
        config = str(llvm_bin / 'llvm-config')
        flags = shlex.split(subprocess.check_output([
            config, '--cxxflags', '--ldflags', '--libs', 'core', 'irreader',
            'transformutils', 'bitwriter', '--system-libs'], text=True))
        temporary = exe.with_suffix('.next')
        subprocess.run([str(llvm_bin / 'clang++'), str(source), *flags, '-o', str(temporary)], check=True)
        temporary.replace(exe)
    return exe


def compile_source(source, output, ndk, llvm_bin, bridge, keep_ir=False, extra_flags=()):
    source, output = Path(source).resolve(), Path(output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    front = output.with_suffix('.arm32.ll')
    lowered = output.with_suffix('.arm64.ll')
    sysroot = ndk_toolchain(ndk) / 'sysroot'
    cpp = source.suffix in ('.cpp', '.cc', '.cxx')
    cmd = [str(llvm_bin / 'clang'), '--target=armv7a-linux-gnueabihf',
           '--sysroot=' + str(sysroot), '-isystem', str(sysroot / 'usr/include/arm-linux-androideabi'),
           '-D__ANDROID__', '-D__ANDROID_API__=24', '-D__ANDROID_MIN_SDK_VERSION__=24',
           '-S', '-emit-llvm', '-O1', '-g0', '-w', '-fPIC', '-ffunction-sections', '-fdata-sections',
           '-fno-common', '-fno-strict-aliasing', '-fwrapv', '-fno-exceptions',
           '-ftrivial-auto-var-init=zero', '-ffp-contract=off', '-fsigned-char',
           '-march=armv8-a', '-mfpu=neon-fp-armv8', '-mfloat-abi=hard', '-DALBW_V4',
           '-include', str(ROOT / 'native/albw_native.h'),
           '-I', str(ROOT / 'native/include'), '-I', str(ROOT / 'decomp/include'),
           '-I', str(source.parent)]
    if cpp:
        cmd += ['-x', 'c++', '-std=gnu++11', '-fno-threadsafe-statics']
    else:
        cmd += ['-std=gnu11', '-Wno-error=implicit-function-declaration',
                '-Wno-error=int-conversion', '-Wno-error=incompatible-pointer-types',
                '-Wno-error=incompatible-function-pointer-types', '-Wno-error=return-type']
    cmd += list(extra_flags)
    try:
        subprocess.run(cmd + [str(source), '-o', str(front)], check=True, capture_output=True, text=True)
        subprocess.run([str(bridge), str(front), str(lowered)], check=True, capture_output=True, text=True)
        subprocess.run([str(llvm_bin / 'llc'), '-relocation-model=pic', '-filetype=obj', '--function-sections', '--data-sections', '--emulated-tls',
                        str(lowered), '-o', str(output)], check=True, capture_output=True, text=True)
    except subprocess.CalledProcessError:
        output.unlink(missing_ok=True)
        raise
    finally:
        if not keep_ir:
            front.unlink(missing_ok=True)
            lowered.unlink(missing_ok=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=Path)
    p.add_argument('-o', '--output', type=Path, required=True)
    p.add_argument('--ndk', type=Path, default=os.environ.get('ANDROID_NDK_HOME'))
    p.add_argument('--llvm-bin', type=Path, default=os.environ.get('ALBW_LLVM_BIN', str(Path(shutil.which('clang')).parent)))
    p.add_argument('--keep-ir', action='store_true')
    a = p.parse_args()
    if not a.ndk:
        p.error('--ndk or ANDROID_NDK_HOME is required')
    bridge = build_bridge(a.llvm_bin, ROOT / 'build/arm64-tools')
    try:
        compile_source(a.source, a.output, a.ndk, a.llvm_bin, bridge, a.keep_ir)
    except subprocess.CalledProcessError as e:
        p.exit(1, (e.stderr or str(e)) + '\n')


if __name__ == '__main__':
    main()
