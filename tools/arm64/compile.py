#!/usr/bin/env python3
"""Experimental ARM32-layout -> native AArch64 compiler. Not a complete game build.

The frontend preserves the original C++ object layout. layout_bridge then maps
pointer values to LLVM's 32-bit pointer address space, before AArch64 codegen.
All game code, data, heaps and stacks MUST be below 2 GiB at runtime.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
# the Android NDK revision the ARM64 port is tested with (the default of tools/link.sh, build_decomp.py and
# gen_stubs.py too; tools/tests/arm64_tools_test.py NdkPin keeps them equal). Another revision: a warning.
TESTED_NDK = '30.0.14904198'


def llvm_pin():
    """the LLVM major in tools/llvm_version (the one CI and the host tests use)"""
    return int(''.join(ch for ch in (ROOT / 'tools' / 'llvm_version').read_text() if ch.isdigit()))


def _major(text):
    m = re.search(r'(?:clang version|LLVM version|^)\s*(\d+)\.\d+', text, re.M)
    return int(m.group(1)) if m else None


def check_llvm_pin(llvm_bin):
    """The bridge (built against llvm-config), the frontend (clang) and the backend (llc) of llvm_bin are
    one LLVM, the major in tools/llvm_version: their IR, its printer and the AS271 lowering the bridge
    relies on change between majors. RuntimeError naming the tool otherwise; the major when they agree."""
    pin = llvm_pin()
    llvm_bin = Path(llvm_bin)
    for tool, args in (('llvm-config', ['--version']), ('clang', ['--version']), ('llc', ['--version'])):
        exe = llvm_bin / tool
        try:
            out = subprocess.check_output([str(exe), *args], text=True, stderr=subprocess.STDOUT)
        except (OSError, subprocess.CalledProcessError) as e:
            raise RuntimeError(f'ARM64: {exe}: {e} (LLVM {pin}, tools/llvm_version, is required)')
        major = _major(out)
        if major != pin:
            raise RuntimeError(f'ARM64: {exe} is LLVM {major}, the pin is {pin} (tools/llvm_version): the layout '
                               f'bridge, clang and llc must be that one LLVM (ALBW_LLVM_BIN / PATH)')
    return pin


def ndk_revision(ndk):
    """Pkg.Revision of an NDK's source.properties, or None"""
    try:
        text = (Path(ndk) / 'source.properties').read_text()
    except OSError:
        return None
    m = re.search(r'^Pkg\.Revision\s*=\s*(\S+)', text, re.M)
    return m.group(1) if m else None


def ndk_toolchain(ndk):
    host = 'darwin-x86_64' if platform.system() == 'Darwin' else 'linux-x86_64'
    tc = Path(ndk) / 'toolchains/llvm/prebuilt' / host
    if not tc.is_dir():
        raise RuntimeError(f'NDK toolchain not found: {tc}')
    rev = ndk_revision(ndk)
    if (rev or '').split('-')[0] != TESTED_NDK and not _NDK_WARNED:   # (30.0.14904198-beta1 is that revision)
        _NDK_WARNED.append(rev)
        print(f'ARM64: WARNING: NDK {rev or "of unknown revision"} at {ndk}; tested with {TESTED_NDK}',
              file=sys.stderr, flush=True)
    return tc


_NDK_WARNED = []


def _sha256(data):
    return hashlib.sha256(data).hexdigest()


def _file_sha256(path):
    try:
        return _sha256(Path(path).read_bytes())
    except OSError:
        return None


def build_bridge(llvm_bin, build):
    """The layout bridge executable for this LLVM, (re)built when what it is built from differs from
    what the existing one was built from: the source text, `llvm-config --version`, the flags and
    libraries llvm-config names, the clang++ used. Content, not timestamps (a checkout or cp -p keeps
    an old time on new text); a stamp next to the executable records those inputs and the executable's
    own digest (a binary replaced by hand or by another LLVM's build is rebuilt)."""
    llvm_bin = Path(llvm_bin)
    build.mkdir(parents=True, exist_ok=True)
    exe = build / 'layout_bridge'
    stamp_file = build / 'layout_bridge.stamp'
    source = HERE / 'layout_bridge.cpp'
    config = str(llvm_bin / 'llvm-config')
    check_llvm_pin(llvm_bin)
    version = subprocess.check_output([config, '--version'], text=True).strip()
    flag_text = subprocess.check_output([
        config, '--cxxflags', '--ldflags', '--libs', 'core', 'irreader',
        'transformutils', 'bitwriter', '--system-libs'], text=True)
    cxx = llvm_bin / 'clang++'
    inputs = json.dumps({'source': _sha256(source.read_bytes()), 'llvm': version, 'flags': flag_text,
                         'cxx': str(cxx.resolve())}, sort_keys=True)
    try:
        recorded = json.loads(stamp_file.read_text())
    except (OSError, ValueError):
        recorded = {}
    if exe.exists() and recorded.get('inputs') == inputs and recorded.get('exe') == _file_sha256(exe):
        return exe
    temporary = exe.with_suffix('.next')
    subprocess.run([str(cxx), str(source), *shlex.split(flag_text), '-o', str(temporary)], check=True)
    temporary.replace(exe)
    stamp_file.write_text(json.dumps({'inputs': inputs, 'exe': _file_sha256(exe)}) + '\n')
    return exe


# ---- tools/arm64/link.py ALBW_ARM64_RETRY=1: reuse a native object only when its inputs are unchanged.
# Next to each object a record of the commands that made it, the tools (bridge executable digest, llc
# --version) and the digest of every file the compiler read (its -MD dependency file), plus the object's
# own digest. A missing or different record: the object is rebuilt.
INPUT_RECORD_SUFFIX = '.inputs.json'


def read_depfile(depfile):
    """The files a Make-style dependency file (clang -MD -MF) lists as prerequisites."""
    text = Path(depfile).read_text().replace('\\\n', ' ')
    _, _, prereqs = text.partition(': ')
    names, cur, i = [], '', 0
    while i < len(prereqs):
        ch = prereqs[i]
        if ch == '\\' and i + 1 < len(prereqs) and prereqs[i + 1] == ' ':
            cur += ' '
            i += 2
            continue
        if ch.isspace():
            if cur:
                names.append(cur)
            cur = ''
        else:
            cur += ch
        i += 1
    if cur:
        names.append(cur)
    return names


def _record(obj, commands, files, tools):
    return {'commands': [[str(a) for a in c] for c in commands], 'tools': tools,
            'files': {str(f): _file_sha256(f) for f in files}, 'object': _file_sha256(obj)}


def retry_tools(bridge, llvm_bin):
    """what besides the commands and the files read makes a native object (the `tools` of its record):
    the bridge executable, clang's and llc's --version, and the variables clang reads (CPATH, ...)"""
    if str(ROOT / 'tools') not in sys.path:
        sys.path.insert(0, str(ROOT / 'tools'))
    import buildcache
    return 'layout_bridge %s\n%s\n%s\n%s' % (buildcache.sha256_text(Path(bridge).read_bytes()),
                                              buildcache.tool_id(str(Path(llvm_bin) / 'llc')),
                                              buildcache.tool_id(str(Path(llvm_bin) / 'clang')),
                                              buildcache.compiler_env())


def write_input_record(obj, commands, depfile, tools, started=None):
    """the record of an object just built. started (time.time_ns() before the compile): a file the
    compiler read that is gone, or changed at or after it, gets no record (the object may hold its
    old text); the object is then rebuilt next time"""
    record = Path(str(obj) + INPUT_RECORD_SUFFIX)
    files = sorted(set(read_depfile(depfile)))
    for f in files:
        try:
            changed = started is not None and os.stat(f).st_mtime_ns >= started
        except OSError:
            changed = True
        if changed:
            record.unlink(missing_ok=True)
            return
    record.write_text(json.dumps(_record(obj, commands, files, tools)) + '\n')


def input_record_matches(obj, commands, tools):
    try:
        rec = json.loads(Path(str(obj) + INPUT_RECORD_SUFFIX).read_text())
    except (OSError, ValueError):
        return False
    files = list(rec.get('files', {}))
    if not files or None in rec['files'].values():
        return False
    now = _record(obj, commands, files, tools)
    return None not in now['files'].values() and rec == now


def game_commands(source, output, ndk, llvm_bin, bridge, extra_flags=(), depfile=None):
    """The three commands that compile a game source (ARM32 frontend -> layout bridge -> llc), and
    their two intermediate files. depfile: the frontend also writes the files it read there (-MD)."""
    source, output = Path(source).resolve(), Path(output).resolve()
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
    if depfile:
        cmd += ['-MD', '-MF', str(depfile)]
    commands = [cmd + [str(source), '-o', str(front)],
                [str(bridge), str(front), str(lowered)],
                [str(llvm_bin / 'llc'), '-relocation-model=pic', '-filetype=obj', '--function-sections',
                 '--data-sections', '--emulated-tls', str(lowered), '-o', str(output)]]
    return commands, (front, lowered)


def compile_source(source, output, ndk, llvm_bin, bridge, keep_ir=False, extra_flags=(), depfile=None):
    output = Path(output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    commands, temporaries = game_commands(source, output, ndk, llvm_bin, bridge, extra_flags, depfile)
    try:
        for command in commands:
            subprocess.run(command, check=True, capture_output=True, text=True)
    except subprocess.CalledProcessError:
        output.unlink(missing_ok=True)
        raise
    finally:
        if not keep_ir:
            for path in temporaries:
                path.unlink(missing_ok=True)
    return commands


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
