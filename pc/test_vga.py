"""Test release GUI video memory and BIOS calls with an 8086 COM guest and QBX."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

exe = Path(__file__).resolve().with_name('pc.exe' if os.name == 'nt' else 'pc')
env = dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy')
flags = [] if os.name == "nt" else ["-u"]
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


def reg(index, value, port=0x3ce):
    emit(f'ba {word(port)} b8 {index:02x} {value:02x} ef')


def pixel(x, y, value, page=0):
    bios(0x0d00, page << 8, x, y)
    check(f'pixel ({x}, {y}) on page {page} expected {value}', f'3c {value:02x}')


bios(0x1200, 0x10)
check('EGA memory size', '83 fb 03')
emit('bf 00 50')  # ES:DI points to a free buffer in the COM segment
bios(0x1b00)
check('VGA state function', '3c 1b')
check('display code', '80 3e 25 50 08')
check('VGA memory size', '80 3e 31 50 03')

for mode, w, h, ink in [(13, 320, 200, 15), (14, 640, 200, 15), (15, 640, 350, 3),
                        (16, 640, 350, 15), (17, 640, 480, 1), (18, 640, 480, 15),
                        (19, 320, 200, 233)]:
    bios(mode)
    bios(0x0f00)
    check(f'mode {mode} and columns', f'3d {word(mode + w // 8 * 256)}')
    bios(0x0c00 + ink, cx=w-1, dx=h-1)
    pixel(w-1, h-1, ink)
    bios(0x80 + mode)
    pixel(w-1, h-1, ink)
    if mode != 19:
        bios(0x0c81, cx=w-1, dx=h-1)
        pixel(w-1, h-1, ink ^ 1)
    if mode <= 16:
        bios(0x0c01, 0x100)
        pixel(0, 0, 1, 1)
        pixel(0, 0, 0)
        bios(0x0501)
        bios(0x0f00)
        check('active graphics page', '80 ff 01')
        bios(0x0500)
    bios(0x0200, dx=0x0100)
    bios(0x0941, 1, 1)
    bios(0x0601, dx=0x0201)
    bios(0x0200)
    bios(0x0800)
    check('scroll and glyph readback', '3c 41')
    bios(mode)
    pixel(w-1, h-1, 0)

bios(18)
emit('b8 00 a0 8e c0 31 ff')  # ES:DI = A000:0000
reg(2, 5, 0x3c4)
emit('26 c6 05 80')
pixel(0, 0, 5)
reg(4, 2)
emit('26 a0 00 00')
check('plane select', '3c 80')
reg(2, 15, 0x3c4)
reg(5, 1)
emit('26 c6 45 01 00')
pixel(8, 0, 5)
reg(5, 2)
reg(8, 0x40)
emit('26 c6 05 0a')
pixel(0, 0, 5)
pixel(1, 0, 10)
reg(5, 8)
reg(2, 10)
emit('26 8a 05')
check('color compare', '3c 40')
reg(5, 3)
reg(0, 7)
reg(8, 255)
emit('26 c6 05 20')
pixel(2, 0, 7)
pixel(1, 0, 10)
reg(5, 0)
reg(1, 15)
reg(3, 0x18)
reg(8, 0x80)
emit('26 80 0d 00')  # OR byte ptr es:[di],0 loads latches, XORs set/reset
pixel(0, 0, 2)
bios(19)
emit('31 ff b8 89 ab b9 00 7d fc f3 ab')  # REP STOSW
pixel(318, 199, 137)
pixel(319, 199, 171)
emit('26 a1 fe f9')
check('chain-4 word access', '3d 89 ab')
bios(0x1010, 203, 0x2a1e, 0x3f00)
emit('ba c7 03 b0 cb ee 42 42 ec')
check('DAC red', '3c 3f')
emit('ec')
check('DAC green', '3c 2a')
emit('ec')
check('DAC blue', '3c 1e')
# Open PIXELS.BIN read/write, move four bytes into A000, then save
# a different group of four pixels at the file's current position.
emit('ba 00 40 b8 02 3d cd 21 89 c3 1e 06 1f')
emit('31 d2 b9 04 00 b4 3f cd 21')
check('DOS read into video RAM', '83 f8 04')
emit('ba 04 00 b9 04 00 b4 40 cd 21 1f')
check('DOS write from video RAM', '83 f8 04')
emit('b4 3e cd 21')
pixel(0, 0, 1)
pixel(3, 0, 4)
bios(3)
bios(0x0f00)
check('back to text', '3d 03 50')
emit('b8 00 4c cd 21')

with tempfile.TemporaryDirectory() as directory:
    folder = Path(directory)
    code.extend(bytes(0x4000 - 0x100 - len(code)))
    code.extend(b'PIXELS.BIN\0')
    pixels = folder / 'PIXELS.BIN'
    pixels.write_bytes(bytes([1, 2, 3, 4]))
    (folder / 'VIDEO.COM').write_bytes(code)
    rc = subprocess.run([str(exe), *flags, '-r:.', 'VIDEO.COM'], cwd=folder, env=env, timeout=15).returncode
    if rc:
        desc = checks[rc-1] if 1 <= rc <= len(checks) else 'unexpected exit'
        raise SystemExit(f'Video check {rc} failed ({desc})')
    if pixels.read_bytes()[4:] != bytes([137, 171, 137, 171]):
        raise SystemExit('Unexpected pixel data saved from A000')
    print(f'{len(checks)} EGA/VGA checks passed.')

    # Run a separate, real DOS graphics library through the CPU and video ports.
    shutil.copyfile(exe.parent.parent / 'qbx' / 'QBX.EXE', folder / 'QBX.EXE')
    modes = [7, 8, 9, 11, 12, 13]
    lines = ['OPEN "O", 1, "CHECK.TXT"']
    for mode in modes:
        lines += [f'SCREEN {mode}', 'CLS', 'LINE (7,7)-(90,100),1,B', 'PAINT (20,20),1',
                  'PRINT #1, POINT(7,7), POINT(20,20), POINT(6,7)']
    lines += ['DEF SEG = &HA000', 'POKE 63999,203', 'PRINT #1, POINT(319,199)',
              'CLOSE', 'SCREEN 0', 'SYSTEM', '']
    (folder / 'VIDEO.BAS').write_bytes('\r\n'.join(lines).encode('ascii'))
    subprocess.run([str(exe), *flags, '-r:.', 'QBX.EXE', '/RUN', 'VIDEO.BAS'],
                   cwd=folder, env=env, timeout=15, check=True)
    result = (folder / 'CHECK.TXT').read_bytes().rstrip(b'\x1a').split()
    if list(map(int, result)) != [1, 1, 0]*len(modes) + [203]:
        raise SystemExit(f'Unexpected QBX graphics results {result}')
    print('QBX graphics passed.')
