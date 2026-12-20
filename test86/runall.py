#!/usr/bin/env python3
"""Runs test86 on every test file, one worker per core, and prints a summary.

    python3 runall.py                   # sample/, tests/, tests/undocumented/ and edge_cases/
    python3 runall.py edge_cases        # only the given folders (and their undocumented/ subfolders)
    python3 runall.py -k D0 -k FF.      # only files whose name contains one of these
    python3 runall.py -e rvos -e m68    # run test86 inside these emulators; -e all for all six

Exits with the number of failed files (0 if all passed, at most 255).

sample/ is checked in, and has the first 1,000 cases per opcode of the SingleStepTests 8088 V2
corpus, which was captured from real hardware; see sample/README.md.
tests/*.t86 is all of that corpus, up to 10,000 cases per opcode. It isn't checked in; fetch.py
downloads and converts it.
edge_cases/ is checked in; see edge_cases/README.md.

-e runs guest/<emulator>/test86, which build_guests.py cross-compiles, inside the Linux emulators
armos, rvos, sparcos, m68, x64os and x32os from the repos next to ntvdm.
"""
import argparse
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import build_guests

HERE = Path(__file__).resolve().parent
EXE = HERE / ('test86.exe' if os.name == 'nt' else 'test86')


def test_files(folders, filters):
    files = []
    for folder in folders:
        folder = Path(folder)
        if not folder.is_absolute():
            folder = HERE / folder
        if not folder.is_dir():
            sys.exit('test folder not found: %s' % folder)
        for d in (folder, folder / 'undocumented'):
            if d.is_dir():
                # The corpus is .t86; the edge cases are JSON. If a file has both forms, run the .t86.
                binary = sorted(d.glob('*.t86'))
                stems = {f.stem for f in binary}
                files += binary + [f for f in sorted(d.glob('*.json')) if f.stem not in stems]
    if filters:
        files = [f for f in files if any(k in f.name for k in filters)]
    return files


def run(command, path):
    r = subprocess.run([str(c) for c in command] + [str(path)], cwd=HERE, stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return path, r.returncode, r.stdout.decode(errors='replace')


def run_all(command, files, label):
    """Runs every file and prints the failures and a summary. Returns the number of failed files."""
    workers = os.cpu_count() or 1
    start = time.time()
    with ThreadPoolExecutor(workers) as pool:
        results = list(pool.map(lambda path: run(command, path), files))
    elapsed = time.time() - start

    failed = 0
    for path, returncode, out in results:
        if returncode or 'great success' not in out:
            failed += 1
            print('=== %s%s ===' % (label, path.relative_to(HERE) if path.is_relative_to(HERE) else path))
            print('\n'.join(out.rstrip().split('\n')[-5:]))
    print('-' * 40)
    print('%s%d files, %d passed, %d failed, %.1fs wall clock, %d workers' %
          (label, len(files), len(files) - failed, failed, elapsed, workers), flush=True)
    return failed


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('folders', nargs='*', help='test folders (default: sample, tests and edge_cases)')
    ap.add_argument('-k', action='append', default=[], help='run only files whose name contains this')
    ap.add_argument('-e', action='append', default=[], choices=[*build_guests.GUESTS, 'all'], metavar='EMULATOR',
                    help='run test86 inside this emulator: %s or all' % ', '.join(build_guests.GUESTS))
    args = ap.parse_args()

    if args.e:
        names = list(build_guests.GUESTS) if 'all' in args.e else list(dict.fromkeys(args.e))
        runs = [([build_guests.emulator_path(n), build_guests.guest_path(n)], n + ': ') for n in names]
        for (emulator, guest), _ in runs:
            if not emulator.exists():
                sys.exit('emulator not found at %s: build it first' % emulator)
            if not guest.exists():
                sys.exit('%s not found: build it first (build_guests.py)' % guest)
    else:
        runs = [([EXE], '')]
        if not EXE.exists():
            sys.exit('test86 not found at %s: build it first (ms.sh, or m.bat on Windows)' % EXE)
    folders = args.folders or [f for f in ('sample', 'tests', 'edge_cases') if (HERE / f).is_dir()]
    files = test_files(folders, args.k)
    if not files:
        sys.exit('no *.t86 or *.json test files found in %s' % ', '.join(map(str, folders)))

    failed = sum(run_all(command, files, label) for command, label in runs)
    sys.exit(min(failed, 255))


if __name__ == '__main__':
    main()
