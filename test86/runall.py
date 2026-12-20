#!/usr/bin/env python3
"""Runs test86 on every test file, one worker per core, and prints a summary.

    python3 runall.py                   # sample/, tests/, tests/undocumented/ and edge_cases/
    python3 runall.py edge_cases        # only the given folders (and their undocumented/ subfolders)
    python3 runall.py -k D0 -k FF.      # only files whose name contains one of these

Exits with the number of failed files (0 if all passed, at most 255).

tests/*.t86 (~10,000 hardware-validated cases per opcode) are NOT checked into this repo
(about 140 MB -- see .gitignore) and must be fetched and converted separately. That corpus
originates from Tom Harte's ProcessorTests project (github.com/TomHarte/ProcessorTests, now
archived, redirects to github.com/SingleStepTests/ProcessorTests), generated with Folkert van
Heusden's assistance. Use that repo's 8088/v1 folder; github.com/SingleStepTests/8088 now has
only v2, from newer/different hardware, which works too. See
convert_singlesteptests.py in this directory for the clone and convert steps.
sample/ is checked in, and has the first 1,000 v2 cases per opcode; see sample/README.md.
edge_cases/ is checked in; see edge_cases/README.md.
"""
import argparse
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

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


def run(path):
    r = subprocess.run([str(EXE), str(path)], cwd=HERE, stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return path, r.stdout.decode(errors='replace')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('folders', nargs='*', help='test folders (default: sample, tests and edge_cases)')
    ap.add_argument('-k', action='append', default=[], help='run only files whose name contains this')
    args = ap.parse_args()

    if not EXE.exists():
        sys.exit('test86 not found at %s: build it first (ms.sh, or m.bat on Windows)' % EXE)
    folders = args.folders or [f for f in ('sample', 'tests', 'edge_cases') if (HERE / f).is_dir()]
    files = test_files(folders, args.k)
    if not files:
        sys.exit('no *.t86 or *.json test files found in %s' % ', '.join(map(str, folders)))

    workers = os.cpu_count() or 1
    start = time.time()
    with ThreadPoolExecutor(workers) as pool:
        results = list(pool.map(run, files))
    elapsed = time.time() - start

    failed = 0
    for path, out in results:
        if 'great success' not in out:
            failed += 1
            print('=== %s ===' % (path.relative_to(HERE) if path.is_relative_to(HERE) else path))
            print('\n'.join(out.rstrip().split('\n')[-5:]))
    print('-' * 40)
    print('%d files, %d passed, %d failed, %.1fs wall clock, %d workers' %
          (len(files), len(files) - failed, failed, elapsed, workers))
    sys.exit(min(failed, 255))


if __name__ == '__main__':
    main()
