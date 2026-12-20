#!/usr/bin/env python3
"""Downloads the full SingleStepTests 8088 V2 test set and converts it into tests/ for runall.py.

    python3 fetch.py                # everything: about 760 MB to download, 140 MB once converted
    python3 fetch.py 00 F7.4        # only these opcode files

The downloaded files go in test86/download, which is deleted once they are converted. If a download
fails or is interrupted, run this again to continue it. Needs curl, which Windows 10 and later,
macOS and most Linux distributions have.

This replaces files in tests/ with the same names. sample/, which is checked in, has the first 1,000
tests of each of these files, so this is only needed for more thorough testing.
"""
import argparse
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
DOWNLOAD = HERE / 'download'
# A fixed commit, so that everyone tests with the same files. sample/ was made from it too.
COMMIT = 'c31d3b082796236f73c30b1b724bb8d3580cd445'
URL = 'https://raw.githubusercontent.com/SingleStepTests/8088/%s/v2/%s'


def download(name):
    """Returns an error message, or None if the file was downloaded now or earlier."""
    path = DOWNLOAD / name
    if path.exists():
        return None
    part = DOWNLOAD / (name + '.part')
    r = subprocess.run(['curl', '-sSfL', '--retry', '3', '--connect-timeout', '20', '--max-time', '600',
                        '-o', str(part), URL % (COMMIT, name)],
                       stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        return '%s: %s' % (name, r.stdout.decode(errors='replace').strip())
    part.replace(path)  # only complete files get their final name
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('opcodes', nargs='*', help='opcode files to fetch, such as 00 or F7.4 (default: all)')
    args = ap.parse_args()

    # sample/ has every file in the set, so it doubles as the list of names.
    available = sorted(f.stem for f in (HERE / 'sample').glob('*.t86'))
    unknown = [o for o in args.opcodes if o not in available]
    if unknown:
        sys.exit('no such opcode file: %s' % ', '.join(unknown))
    if not shutil.which('curl'):
        sys.exit('curl is needed to download the tests')
    names = [o + '.json.gz' for o in args.opcodes or available]

    DOWNLOAD.mkdir(exist_ok=True)
    errors = []
    with ThreadPoolExecutor(8) as pool:
        for i, error in enumerate(pool.map(download, names), 1):
            if error:
                errors.append(error)
            print('\rdownloaded %d of %d' % (i - len(errors), len(names)), end='', flush=True)
    print()
    if errors:
        sys.exit('%s\n%d failed; run this again to continue' % ('\n'.join(errors[:5]), len(errors)))

    r = subprocess.run([sys.executable, str(HERE / 'convert_singlesteptests.py'), str(DOWNLOAD),
                        str(HERE / 'tests'), '--split'])
    if r.returncode != 0:
        sys.exit('conversion failed; the downloaded files are still in %s' % DOWNLOAD)
    shutil.rmtree(DOWNLOAD)


if __name__ == '__main__':
    main()
