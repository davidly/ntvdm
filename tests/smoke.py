"""Quick smoke test for ntvdm. Assumes ntvdm has been built in the repo root.

    python3 tests/smoke.py            # run everything (well under a minute)
    python3 tests/smoke.py -k x87     # only checks whose name contains x87
    python3 tests/smoke.py --update   # rewrite the baselines after an intended change

Checks:
  programs   prebuilt sample programs in this repo (Turbo Pascal 3, MSC 1), output compared to baselines
  build      compile, link and run with MSC 1, MSC 3, TASM and QuickBASIC 7.1 from this repo
  x87        tests/test_8087.py (without the dos_compilers tests) and a sample of the test87 vectors
  dos        DOS handles, timers, cursor, keyboard and optional 80186 instructions
  cpu        test86/runall.py: the edge cases and a sample of the SingleStepTests corpus, plus all
             of it when test86/fetch.py has downloaded it; skipped if test86/test86 hasn't been built (test86/ms.sh)
  disasm     the instruction disassembler against a golden listing, when a C++ compiler is available

More thorough: test87/run87.py (all x87 vectors), tests/runall.sh
(every compiler suite), and perfrun.sh in the sibling dos_compilers repo.
"""
import argparse
import gzip
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TESTS = ROOT / 'tests'
BASE = TESTS / 'smoke_baseline'
EXE = 'ntvdm.exe' if os.name == 'nt' else 'ntvdm'
EMU = Path(os.environ.get('NTVDM', ROOT / EXE)).resolve()
UPPER = ['-u'] if os.name != 'nt' else []

# Lines that depend on the host clock or on programs that poll it.
VOLATILE = re.compile(r'elapsed|seconds|time:|runtime in ms|8086 cycles|clock rate|approx ms', re.I)


class Failure(Exception):
    pass


def ntvdm(args, cwd, timeout=60):
    r = subprocess.run([str(EMU), *UPPER, '-c', *args], cwd=cwd, stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    return r.returncode, r.stdout.decode('latin-1').replace('\r\n', '\n')


def stable(text):
    return '\n'.join(line.rstrip() for line in text.split('\n') if not VOLATILE.search(line)).strip() + '\n'


def baseline(name, text, update):
    path = BASE / (name + '.txt')
    if update or not path.exists():
        BASE.mkdir(exist_ok=True)
        path.write_text(text)
        return 'baseline written'
    want = path.read_text()
    if want != text:
        w, g = want.split('\n'), text.split('\n')
        for i, (a, b) in enumerate(zip(w + [''] * len(g), g + [''] * len(w))):
            if a != b:
                raise Failure('%s differs from %s at line %d:\n      want: %s\n      got:  %s' %
                              (name, path.relative_to(ROOT), i + 1, a, b))
    return None


# ---------------------------------------------------------------- checks

# (path relative to the repo root, what built it).
PROGRAMS = [
    ('turbo3dos/ttt.COM', 'Turbo Pascal 3'),
    ('turbo3dos/hello.COM', 'Turbo Pascal 3'),
    ('msc_v1/SIEVE.EXE', 'Microsoft C 1 (Lattice)'),
    ('msc_v1/CC.EXE', 'Microsoft C 1 (Lattice)'),
]


def baseline_name(path):
    # Named by folder and file, since several programs are called ttt.
    p = Path(path)
    return (p.parent.name + '_' + p.stem).lower()


def check_programs(update, work):
    notes, ran = [], 0
    for name, _ in PROGRAMS:
        if not (ROOT / name).exists():
            raise Failure('%s is missing from the repo' % name)
        target = 'P' + Path(name).suffix.upper()
        shutil.copy(ROOT / name, work / target)
        rc, out = ntvdm(['-x', target], work)
        (work / target).unlink()
        if rc != 0:
            raise Failure('%s exited with %d:\n%s' % (name, rc, out[-500:]))
        ran += 1
        n = baseline('program_' + baseline_name(name), stable(out), update)
        if n:
            notes.append(name + ': ' + n)
    return '%d programs' % ran + ('; ' + '; '.join(notes) if notes else '')


# (name, files to copy into the build folder as (repo path, DOS name), commands, exe).
# The tools are copied into the build folder with uppercase names, because -u uppercases every
# DOS path, and on case-sensitive hosts the repo's lowercase folder names would not be found.
# A repo path that is a folder is copied with all of its names uppercased.
BUILDS = [
    ('msc1', [('msc_v1/MC1.EXE', 'MC1.EXE'), ('msc_v1/MC2.EXE', 'MC2.EXE'), ('msc_v1/LINK.EXE', 'LINK.EXE'),
              ('msc_v1/ttt.c', 'TTT.C'), ('msc_v1/STDIO.H', 'STDIO.H'), ('msc_v1/CTYPE.H', 'CTYPE.H'),
              ('msc_v1/C.OBJ', 'C.OBJ'), ('msc_v1/MC.LIB', 'MC.LIB')],
     [['MC1', 'TTT'], ['MC2', 'TTT'], ['LINK', 'TTT+C,TTT,TTT.MAP,MC;']], 'TTT.EXE'),
    ('msc3', [('msc_v3/CL.EXE', 'CL.EXE'), ('msc_v3/P0.EXE', 'P0.EXE'), ('msc_v3/P1.EXE', 'P1.EXE'),
              ('msc_v3/P2.EXE', 'P2.EXE'), ('msc_v3/P3.EXE', 'P3.EXE'), ('msc_v3/LINK.EXE', 'LINK.EXE'),
              ('msc_v3/inc', 'INC'), ('msc_v3/lib/SLIBFP.LIB', 'LIB/SLIBFP.LIB'),
              ('msc_v3/lib/SLIBC.LIB', 'LIB/SLIBC.LIB'), ('msc_v3/lib/EM.LIB', 'LIB/EM.LIB'),
              ('msc_v3/ttt.c', 'TTT.C')],
     [['CL', '/Ox', '/AS', '/Gs', '/Ze', '-I', 'INC', '-c', 'TTT.C'],
      ['LINK', 'TTT,TTT,TTT,LIB\\SLIBFP+LIB\\SLIBC+LIB\\EM;']], 'TTT.EXE'),
    ('tasm', [('tasm/Tasm.exe', 'TASM.EXE'), ('tasm/Tlink.exe', 'TLINK.EXE'), ('tests/smoke.asm', 'SMOKE.ASM')],
     [['TASM', 'SMOKE.ASM'], ['TLINK', 'SMOKE.OBJ']], 'SMOKE.EXE'),
] + [
    # BC can't load itself unless the build folder is mapped to C:\ with -r.
    ('qbx_' + name.lower(),
     [('qbx/BC.EXE', 'BC.EXE'), ('qbx/LINK.EXE', 'LINK.EXE'), ('qbx/BCL71ENR.LIB', 'BCL71ENR.LIB'),
      ('qbx/%s.BAS' % name, name + '.BAS')],
     [['-r:.', 'BC', name + '.BAS', name + '.OBJ', name + '.LST', '/O'],
      ['-r:.', 'LINK', '%s,,%s,,,;' % (name, name)]],
     name + '.EXE')
    for name in ('E', 'SIEVE', 'TTT')
]


def copy_upper(src, dest):
    if src.is_dir():
        dest.mkdir(parents=True)
        for f in src.iterdir():
            copy_upper(f, dest / f.name.upper())
    else:
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(src, dest)


def find_exe(folder, exe):
    # Linkers on case-sensitive hosts may write smoke.exe for SMOKE.EXE.
    for f in folder.iterdir():
        if f.name.upper() == exe.upper():
            return f.name
    return None


def check_build(update, work):
    notes, ran = [], []
    for name, files, commands, exe in BUILDS:
        missing = [src for src, _ in files if not (ROOT / src).exists()]
        if missing:
            raise Failure('%s: %s missing from the repo' % (name, ', '.join(missing)))
        folder = Path(tempfile.mkdtemp(prefix='.smoke_', dir=ROOT))
        try:
            for src, dos_name in files:
                copy_upper(ROOT / src, folder / dos_name)
            for cmd in commands:
                rc, out = ntvdm(cmd, folder, timeout=120)
                if rc != 0:
                    raise Failure('%s: %s exited with %d:\n%s' % (name, cmd[-1], rc, out[-800:]))
            built = find_exe(folder, exe)
            if not built:
                raise Failure('%s: %s was not built:\n%s' % (name, exe, out[-800:]))
            rc, out = ntvdm(['-x', built], folder)
            if rc != 0:
                raise Failure('%s: %s exited with %d:\n%s' % (name, exe, rc, out[-500:]))
            ran.append(name)
            n = baseline('build_' + name, stable(out), update)
            if n:
                notes.append(name + ': ' + n)
        finally:
            shutil.rmtree(folder, ignore_errors=True)
    return ', '.join(ran) + ('; ' + '; '.join(notes) if notes else '')


def python_check(args, timeout=300):
    r = subprocess.run([sys.executable, *args], cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=timeout, env=dict(os.environ, NTVDM=str(EMU)))
    out = r.stdout.decode(errors='replace')
    if r.returncode != 0:
        raise Failure('%s failed:\n%s' % (' '.join(args), out[-1500:]))
    return out


def check_x87(update, work):
    out = python_check(['tests/test_8087.py', 'CoprocessorTests', 'TimingTests'])
    ran = re.search(r'Ran (\d+) tests', out)
    vec = python_check(['test87/run87.py', '--sample', '10'])
    total = re.search(r'total\s+(\d+) tests\s+(\d+) failed\s+(\d+) known', vec)
    return '%s unit tests; %s vectors, %s known failures' % (ran and ran.group(1), total and total.group(1),
                                                            total and total.group(3))


def check_dos(update, work):
    counts = []
    for script in ('tests/test_dos_handles.py', 'tests/test_timer_registers.py', 'tests/test_cursor.py', 'tests/test_keyboard.py',
                   'tests/test_80186.py'):
        out = python_check([script])
        m = re.search(r'Ran (\d+) tests', out)
        counts.append(m.group(1) if m else '?')
    return ' + '.join(counts) + ' unit tests'


def check_cpu(update, work):
    binary = ROOT / 'test86' / ('test86.exe' if os.name == 'nt' else 'test86')
    if not binary.exists():
        return 'SKIP: test86/test86 not built (see test86/ms.sh)'
    # runall.py runs test86/tests (the checked-in files, plus the converted SingleStepTests corpus
    # when it is present), test86/sample and test86/edge_cases.
    out = python_check(['test86/runall.py'])
    m = re.search(r'(\d+) files, (\d+) passed', out)
    corpus = any((ROOT / 'test86' / 'tests' / f).exists() for f in ('00.t86', '00.json'))
    return '%s files%s' % (m.group(1) if m else '?', '' if corpus else
                           ' (a sample of the SingleStepTests corpus; for all of it run test86/fetch.py)')


DISASM_HARNESS = r'''
#include <djl_os.hxx>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <djltrace.hxx>
#include <djl8086d.hxx>
CDJLTrace tracer;
int main()
{
    CDisassemble8086 d;
    for ( int op = 0; op < 256; op++ )
        for ( int m = 0; m < 256; m++ )
        {
            uint8_t code[ 8 ] = { (uint8_t) op, (uint8_t) m, 0x34, 0x12, 0x78, 0x56, 0x90, 0x90 };
            d.ClearLastIP();
            const char * p = d.Disassemble( code );
            printf( "%02x %02x %d %s\n", op, m, d.BytesConsumed(), p );
        }
    return 0;
}
'''


def check_disasm(update, work):
    cxx = os.environ.get('CXX') or shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
    if not cxx:
        return 'SKIP: no C++ compiler'
    (work / 'dis.cxx').write_text(DISASM_HARNESS)
    exe = work / 'dis'
    r = subprocess.run([cxx, '-std=c++17', '-O1', '-I', str(ROOT), str(work / 'dis.cxx'), '-o', str(exe)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise Failure('disassembler harness did not compile:\n' + r.stdout.decode(errors='replace')[-1500:])
    # The Windows C runtime writes \r\n in text mode; the baseline uses \n.
    text = subprocess.run([str(exe)], stdout=subprocess.PIPE, check=True).stdout.decode().replace('\r\n', '\n')
    path = BASE / 'disasm.txt.gz'
    if update or not path.exists():
        BASE.mkdir(exist_ok=True)
        with gzip.open(path, 'wt') as f:
            f.write(text)
        return '65536 encodings; baseline written'
    with gzip.open(path, 'rt') as f:
        want = f.read()
    if want != text:
        diffs = [(a, b) for a, b in zip(want.split('\n'), text.split('\n')) if a != b]
        raise Failure('%d encodings disassemble differently, e.g.\n      want: %s\n      got:  %s' %
                      (len(diffs), diffs[0][0], diffs[0][1]))
    return '65536 encodings'


CHECKS = [('programs', check_programs), ('build', check_build), ('x87', check_x87), ('dos', check_dos),
          ('cpu', check_cpu), ('disasm', check_disasm)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('-k', action='append', default=[], help='run only checks whose name contains this')
    ap.add_argument('--update', action='store_true', help='rewrite baselines')
    args = ap.parse_args()

    if not EMU.exists():
        sys.exit('ntvdm not found at %s: build it first (m.sh or m.bat), or set NTVDM' % EMU)

    failed = 0
    start = time.time()
    with tempfile.TemporaryDirectory() as tmp:
        for name, fn in CHECKS:
            if args.k and not any(k in name for k in args.k):
                continue
            t = time.time()
            work = Path(tmp) / name
            work.mkdir()
            try:
                detail = fn(args.update, work)
                status = 'SKIP' if detail.startswith('SKIP') else 'PASS'
                print('%s  %-9s %5.1fs  %s' % (status, name, time.time() - t, detail.replace('SKIP: ', '')))
            except (Failure, subprocess.TimeoutExpired, OSError) as e:
                failed += 1
                print('FAIL  %-9s %5.1fs  %s' % (name, time.time() - t, e))
            sys.stdout.flush()
    print('%s in %.1fs' % ('FAILED: %d check(s)' % failed if failed else 'all passed', time.time() - start))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
