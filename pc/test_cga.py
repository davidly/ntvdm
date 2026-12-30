"""Exercise the release GUI with a small 8086 .COM program and no physical display."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

# The guest exits with the number of the first failed check.
code = bytearray()
checks = []


def emit(data):
    code.extend(bytes.fromhex(data))


def word(n):
    return n.to_bytes(2, 'little').hex()


def bios(ax, bx=0, cx=0, dx=0):
    emit(f'b8 {word(ax)} bb {word(bx)} b9 {word(cx)} ba {word(dx)} cd 10')


def check(description, compare):
    checks.append(description)
    emit(f'{compare} 74 05 b8 {len(checks):02x} 4c cd 21')


def memory(segment, address, value):
    emit(f'b8 {word(segment)} 8e c0')  # mov es,ax
    check(f'{segment:04x}:{address:04x} expected {value:02x}',
          f'26 80 3e {word(address)} {value:02x}')


def mode(n, width):
    bios(n)
    bios(0x0f00)
    check(f'mode {n} and column count', f'3d {word(width * 256 + n)}')
    memory(0x40, 0x49, n)
    memory(0x40, 0x4a, width)


for n in (4, 5, 6):
    width = 80 if n == 6 else 40
    mask = 1 if n == 6 else 3
    mode(n, width)
    memory(0x40, 0x4d, 0x40)  # 16 KiB page
    memory(0xb800, 0, 0)
    bios(0x0c00 + mask)
    memory(0xb800, 0, 0x80 if n == 6 else 0xc0)
    bios(0x0c01, cx=width * 8 - 1, dx=199)
    memory(0xb800, 0x3f3f, 1)
    bios(0x0d00, cx=width * 8 - 1, dx=199)
    check('bottom right pixel', '3c 01')
    bios(0x0c81, cx=width * 8 - 1, dx=199)
    memory(0xb800, 0x3f3f, 0)
    # Write directly to the odd bank, then read through the BIOS.
    emit('26 c6 06 00 20 80')
    bios(0x0d00, dx=1)
    check('odd bank', '3c 01' if n == 6 else '3c 02')
    bios(0x0c01, cx=width * 8)
    memory(0xb800, 80, 0)
    bios(0x0b00, bx=0x0012)
    bios(0x0b00, bx=0x0101)
    memory(0x40, 0x66, 0x32)
    bios(0x80 + n)
    memory(0xb800, 0x2000, 0x80)
    bios(0x0200, dx=0x0100)
    bios(0x0941, bx=mask, cx=1)
    bios(0x0601, dx=0x1800 + width - 1)
    bios(0x0200)
    bios(0x0800)
    check('scrolled ROM glyph', '3c 41')
    mode(3, 80)
    memory(0xb800, 0, 32)

for n in (0, 1):
    mode(n, 40)
    bios(0x0507)
    bios(0x0941, bx=0x070e, cx=1)
    memory(0xb800, 0x3800, 65)
    memory(0x40, 0x4f, 0x38)
    mode(3, 80)

emit('b8 00 4c cd 21')
exe = Path(__file__).resolve().with_name('pc.exe' if os.name == 'nt' else 'pc')
with tempfile.TemporaryDirectory() as directory:
    Path(directory, 'CGA.COM').write_bytes(code)
    for options in ([], ['-cga']):
        args = [str(exe), *options, '-r:.', 'CGA.COM']
        result = subprocess.run(args, cwd=directory, timeout=15,
                                env=dict(os.environ, SDL_VIDEODRIVER='dummy'))
        rc = result.returncode
        if rc:
            error = checks[rc - 1] if 1 <= rc <= len(checks) else 'unexpected exit'
            raise SystemExit(f'{args} failed at check {rc} ({error})')
        print(f'{len(checks)} CGA checks passed ({options or "default"}).')

# Exercise the interpreter's own graphics routines and mode switches.
# Write the result to disk because some versions clear the screen at exit.
basic = """10 SCREEN 1:CLS:LINE (8,7)-(70,60),3,B
20 PAINT (12,12),2,3
30 IF POINT(8,7)<>3 OR POINT(12,12)<>2 OR POINT(7,7)<>0 THEN GOTO 120
40 DIM A%(500):GET (8,7)-(30,16),A%:PUT (100,80),A%,PSET
50 IF POINT(100,80)<>3 OR POINT(104,85)<>2 THEN GOTO 120
60 SCREEN 2:CLS:LINE (0,0)-(639,199),1
70 IF POINT(639,199)<>1 OR POINT(0,0)<>1 THEN GOTO 120
80 SCREEN 0:WIDTH 40:CLS
90 WIDTH 80:CLS:OPEN "O",1,"PASS.TXT":PRINT #1,"CGA OK":CLOSE:SYSTEM
120 SCREEN 0:WIDTH 80:PRINT "FAILED":SYSTEM
"""
with tempfile.TemporaryDirectory() as directory:
    folder = Path(directory)
    shutil.copyfile(exe.parent.parent / 'gwbasic' / 'GWBASIC.EXE', folder / 'GWBASIC.EXE')
    (folder / 'CHECK.BAS').write_bytes(basic.replace('\n', '\r\n').encode('ascii'))
    flags = [] if os.name == 'nt' else ['-u']
    for options in ([], ['-cga']):
        args = [str(exe), *flags, *options, '-r:.', 'GWBASIC.EXE', 'CHECK.BAS']
        subprocess.run(args, cwd=folder, timeout=15, check=True,
                       env=dict(os.environ, SDL_VIDEODRIVER='dummy'))
        marker = folder / 'PASS.TXT'
        if not marker.exists() or not marker.read_bytes().startswith(b'CGA OK'):
            raise SystemExit(f'{args} failed GW-BASIC graphics checks')
        marker.unlink()
        print(f'GW-BASIC graphics passed ({options or "default"}).')
