#!/usr/bin/env python3
"""Cross-compiles test86 for the Linux emulators in the sibling repos, so runall.py -e can run it in them.

    python3 build_guests.py             # all six
    python3 build_guests.py rvos m68    # only these

Builds guest/<emulator>/test86. Needs Linux or macOS, with armos, rvos, sparcos, m68 and x64os
(which has x32os too) checked out next to ntvdm and their cross-compilers installed as those repos
describe. To use another compiler, set NESTED_<EMULATOR>_CXX, e.g. NESTED_RVOS_CXX; it is the same
variable that their tools/build-nested-emulators.py uses, and the flags here match that script's.

Exits with the number of failed builds.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
SIBLINGS = HERE.parent.parent
GUEST_DIR = HERE / 'guest'

X86_FLAGS = ['-fcf-protection=none', '-U_FORTIFY_SOURCE']

# emulator: (repo, compiler names, flags, libraries)
GUESTS = {
    'armos': ('armos', ['aarch64-buildroot-linux-gnu-g++', 'aarch64-linux-gnu-g++'], ['-march=armv8-a'], []),
    'rvos': ('rvos', ['riscv64-buildroot-linux-gnu-g++', 'riscv64-linux-gnu-g++'],
             ['-march=rv64gc', '-mabi=lp64d'], ['-latomic']),
    'sparcos': ('sparcos', ['sparc-linux-g++'], ['-mcpu=v8', '-DTARGET_BIG_ENDIAN'], []),
    'm68': ('m68', ['m68k-elf-g++'], ['-mcpu=68000', '-DTARGET_BIG_ENDIAN', '-fno-use-cxa-atexit'], []),
    'x64os': ('x64os', ['x86_64-buildroot-linux-gnu-g++', 'x86_64-linux-gnu-g++'], X86_FLAGS, []),
    'x32os': ('x64os', ['i686-buildroot-linux-gnu-g++', 'i686-linux-gnu-g++'],
              X86_FLAGS + ['-msse2', '-mfpmath=sse'], []),
}


def guest_path(name):
    return GUEST_DIR / name / 'test86'


def emulator_path(name):
    return SIBLINGS / GUESTS[name][0] / (name + ('.exe' if os.name == 'nt' else ''))


def find_compiler(name):
    repo, compilers, _, _ = GUESTS[name]
    variable = 'NESTED_%s_CXX' % name.upper()
    override = os.environ.get(variable)
    if override:
        found = shutil.which(os.path.expanduser(override))
        if not found:
            raise FileNotFoundError('%s is set to %s, which is not a program' % (variable, override))
        return os.path.abspath(found)
    # Toolchain folders end in the host they run on, except for sparcos/gcc-14.3.0 on Linux.
    host = 'macos' if sys.platform == 'darwin' else 'linux'
    folders = ['toolchains/*-' + host, 'gcc-*-' + host] + (['gcc-14.3.0'] if host == 'linux' else [])
    for compiler in compilers:
        for folder in folders:
            for path in sorted((SIBLINGS / repo).glob(folder + '/bin/' + compiler), reverse=True):
                return str(path)
    for compiler in compilers:
        if shutil.which(compiler):
            return shutil.which(compiler)
    raise FileNotFoundError('no %s in %s or on the path; set %s' % (compilers[0], SIBLINGS / repo, variable))


def build(name):
    _, _, flags, libraries = GUESTS[name]
    output = guest_path(name)
    with tempfile.TemporaryDirectory(prefix='test86-%s-' % name) as work:
        binary = Path(work) / 'test86'

        def run(*command):
            r = subprocess.run([str(c) for c in command], stdin=subprocess.DEVNULL,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if r.returncode:
                raise RuntimeError(r.stdout.decode(errors='replace'))

        try:
            cxx = find_compiler(name)
            command = [cxx, '-O2', '-DNDEBUG', '-DI8086_TEST_HARNESS', '-fsigned-char', '-ffunction-sections',
                       '-fdata-sections', '-static', '-Wl,--gc-sections', *flags, '-I' + str(HERE.parent)]
            sources = [HERE / 'test86.cxx', HERE.parent / 'i8086.cxx']
            objects = []
            if name == 'm68':
                # There is no Linux C library for the 68000: use newlib with m68's startup code and system calls.
                runtime = SIBLINGS / 'm68' / 'c_tests'
                start = Path(work) / 'm68start.o'
                run(Path(cxx).with_name('m68k-elf-as'), '-mcpu=68000', runtime / 'm68start.s', '-o', start)
                command += ['-I' + str(runtime), '-I' + str(runtime / 'bits'), '-I' + str(runtime.parent),
                            '@' + str(runtime / 'm68_ieee_compat.flags'), '-Wl,--section-start=.init=0x4000']
                sources += [runtime / 'newlib68.c', runtime / 'm68_ieee_compat.c']
                objects = [start]
            run(*command, '-x', 'c++', *sources, '-x', 'none', *objects, '-o', binary, '-lm', *libraries)
            output.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(binary, output)
        except (OSError, RuntimeError) as e:
            return name, str(e).strip() or repr(e)
    return name, None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('emulators', nargs='*', metavar='emulator', help='any of %s (default: all)' % ', '.join(GUESTS))
    args = ap.parse_args()
    for name in args.emulators:
        if name not in GUESTS:
            ap.error('unknown emulator %s; use any of %s' % (name, ', '.join(GUESTS)))

    failed = 0
    with ThreadPoolExecutor(min(len(GUESTS), os.cpu_count() or 1)) as pool:
        for name, error in pool.map(build, args.emulators or GUESTS):
            if error:
                failed += 1
                print('%s: FAILED\n%s' % (name, error))
            else:
                print('%s: built %s' % (name, guest_path(name).relative_to(HERE)))
    sys.exit(failed)


if __name__ == '__main__':
    main()
