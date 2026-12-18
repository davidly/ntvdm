"""Quick smoke test for ntvdm. Assumes ntvdm has been built in the repo root.

    python3 tests/smoke.py            # run everything (well under a minute)
    python3 tests/smoke.py -k x87     # only checks whose name contains x87
    python3 tests/smoke.py --update   # rewrite the baselines after an intended change

Checks:
  programs   prebuilt sample programs in this repo (Turbo Pascal 3, MSC 1), output compared to baselines
  build      compile, link and run with MSC 1, MSC 3 and TASM from this repo
             Both also run extra programs and toolchains (Turbo C 2, MSC 5, Turbo Pascal 7, QuickPascal...)
             when they have been copied into the repo root; those are listed as skipped otherwise.
  x87        tests/test_8087.py (without the dos_compilers tests) and a sample of the test87 vectors
  dos        tests/test_dos_handles.py and tests/test_timer_registers.py
  cpu        test86 edge cases, when test86/test86 has been built (test86/ms.sh)
  disasm     the instruction disassembler against a golden listing, when a C++ compiler is available

More thorough: test86 (full CPU suite), test87/run87.py (all x87 vectors), tests/runall.sh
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

# (path relative to the repo root, what built it, required). Optional programs are not in the repo;
# they run when someone has copied them into the repo root.
PROGRAMS = [
    ('turbo3dos/ttt.COM', 'Turbo Pascal 3', True),
    ('turbo3dos/hello.COM', 'Turbo Pascal 3', True),
    ('msc_v1/SIEVE.EXE', 'Microsoft C 1 (Lattice)', True),
    ('msc_v1/CC.EXE', 'Microsoft C 1 (Lattice)', True),
    ('ttt8086.com', 'hand-written 8086 assembly', False),
    ('ttt.exe', 'Microsoft C', False),
    ('tttmsc3.exe', 'Microsoft C 3', False),
    ('ttt_qp.exe', 'QuickPascal', False),
    ('ttt_tp70.exe', 'Turbo Pascal 7', False),
    ('tp100.com', 'compiled BASIC', False),
]


def baseline_name(path):
    # Repo programs are named by folder and file (several are called ttt); optional ones keep their old names.
    p = Path(path)
    return (p.parent.name + '_' + p.stem if p.parent.name else p.stem).lower()


def check_programs(update, work):
    notes, ran, skipped = [], 0, []
    for name, _, required in PROGRAMS:
        if not (ROOT / name).exists():
            if required:
                raise Failure('%s is missing from the repo' % name)
            skipped.append(Path(name).stem)
            continue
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
    return '%d programs' % ran + ('; skipped (not present): ' + ', '.join(skipped) if skipped else '') + \
        ('; ' + '; '.join(notes) if notes else '')


# (name, files to copy into the build folder as (repo path, DOS name), commands, exe, required).
# Builds run in a folder in the repo root, so ..\ reaches the toolchains.
MSC3 = '..\\msc_v3\\'
BUILDS = [
    ('msc1', [('msc_v1/ttt.c', 'TTT.C'), ('msc_v1/STDIO.H', 'STDIO.H'), ('msc_v1/CTYPE.H', 'CTYPE.H'),
              ('msc_v1/C.OBJ', 'C.OBJ'), ('msc_v1/MC.LIB', 'MC.LIB')],
     [['../msc_v1/MC1', 'TTT'], ['../msc_v1/MC2', 'TTT'], ['../msc_v1/LINK', 'TTT+C,TTT,TTT.MAP,MC;']], 'TTT.EXE', True),
    ('msc3', [('msc_v3/ttt.c', 'TTT.C')],
     [['-e:path=..\\msc_v3', '../msc_v3/CL', '/Ox', '/AS', '/Gs', '/Ze', '-I', MSC3 + 'inc', '-c', 'TTT.C'],
      ['../msc_v3/LINK', 'TTT,TTT,TTT,%slib\\slibfp+%slib\\slibc+%slib\\em;' % (MSC3, MSC3, MSC3)]], 'TTT.EXE', True),
    ('tasm', [('tests/smoke.asm', 'SMOKE.ASM')],
     [['../tasm/Tasm', 'SMOKE.ASM'], ['../tasm/Tlink', 'SMOKE.OBJ']], 'SMOKE.EXE', True),
    # Optional: these toolchains and sources are not in the repo.
    ('tc2', [('tests/e.c', 'E.C'), ('TC2', None)],
     [['-e:path=..\\TC2', '../TC2/tcc', '-I..\\TC2\\INCLUDE', '-L..\\TC2\\LIB', 'E.C']], 'E.EXE', False),
    ('msc5', [('tests/SIEVE.C', 'SIEVE.C'), ('MSC_V5', None)],
     [['-h', '-e:path=..\\MSC_V5', '../MSC_V5/cl', '/Ox', '/AS', '-I', '..\\MSC_V5\\INC',
       'SIEVE.C', '/link', '..\\MSC_V5\\LIB\\slibce']], 'SIEVE.EXE', False),
    ('tp7', [('tests/TAP.PAS', 'TAP.PAS'), ('TP_70', None)], [['-r:..', '../TP_70/BIN/TPC', 'TAP.PAS']], 'TAP.EXE', False),
    ('tasm_delay', [('tests/delay.asm', 'DELAY.ASM'), ('TASM', None)],
     [['../TASM/TASM', 'DELAY.ASM', '/O'], ['../TASM/TLINK', 'DELAY.OBJ']], 'DELAY.EXE', False),
]


def find_exe(folder, exe):
    # Linkers on case-sensitive hosts may write smoke.exe for SMOKE.EXE.
    for f in folder.iterdir():
        if f.name.upper() == exe.upper():
            return f.name
    return None


def check_build(update, work):
    notes, ran, skipped = [], [], []
    for name, files, commands, exe, required in BUILDS:
        missing = [src for src, _ in files if not (ROOT / src).exists()]
        if missing:
            if required:
                raise Failure('%s: %s missing from the repo' % (name, ', '.join(missing)))
            skipped.append(name)
            continue
        folder = Path(tempfile.mkdtemp(prefix='.smoke_', dir=ROOT))
        try:
            for src, dos_name in files:
                if dos_name:
                    shutil.copy(ROOT / src, folder / dos_name)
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
    return ', '.join(ran) + ('; skipped (not present): ' + ', '.join(skipped) if skipped else '') + \
        ('; ' + '; '.join(notes) if notes else '')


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
    for script in ('tests/test_dos_handles.py', 'tests/test_timer_registers.py'):
        out = python_check([script])
        m = re.search(r'Ran (\d+) tests', out)
        counts.append(m.group(1) if m else '?')
    return '%s + %s unit tests' % tuple(counts)


def check_cpu(update, work):
    binary = ROOT / 'test86' / ('test86.exe' if os.name == 'nt' else 'test86')
    if not binary.exists():
        return 'SKIP: test86/test86 not built (see test86/ms.sh)'
    files = sorted((ROOT / 'test86' / 'edge_cases').glob('*.json'))
    for f in files:
        r = subprocess.run([str(binary), str(f)], cwd=work, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=60)
        if r.returncode != 0:
            raise Failure('test86 %s failed:\n%s' % (f.name, r.stdout.decode(errors='replace')[-800:]))
    return '%d edge-case files' % len(files)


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
        sys.exit('ntvdm not found at %s: build it first (m.sh, mmac.sh or m.bat), or set NTVDM' % EMU)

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
