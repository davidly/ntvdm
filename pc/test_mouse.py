"""Build the SDL test host and exercise INT 33h and the PS/2 BIOS with a tiny DOS guest."""
from pathlib import Path
import os
import subprocess
import tempfile


def guest(mode, row, dy):
    code = bytearray()
    checks = []

    def emit(hex_bytes):
        code.extend(bytes.fromhex(hex_bytes))

    def word(n):
        return n.to_bytes(2, 'little').hex()

    def mouse(fn, bx=0, cx=0, dx=0):
        emit(f'b8 {word(fn)} bb {word(bx)} b9 {word(cx)} ba {word(dx)} cd 33')

    def check(desc, compare):
        checks.append(desc)
        emit(f'{compare} 74 05 b8 {len(checks):02x} 4c cd 21')

    emit(f'b8 {word(mode)} cd 10')
    mouse(0)
    check('driver installed', '3d ff ff')
    check('three buttons', '83 fb 03')
    mouse(7, cx=80, dx=240)
    mouse(8, cx=16, dx=64)
    mouse(4, cx=2, dx=150)
    mouse(3)
    check('horizontal limit', '83 f9 50')
    check('vertical limit', '83 fa 40')
    mouse(0x15)
    check('save buffer size is under 256 bytes', '80 ff 00')
    mouse(0x16, dx=0x600)
    mouse(0)
    mouse(0x17, dx=0x600)
    mouse(3)
    check('position restored', '83 f9 50')
    mouse(0)
    mouse(1)
    # Handler at CS:0500 ORs callback flags and button states into two
    # words, then trashes BP and AX before RETF. The driver must restore them.
    emit('0e 07 31 c0 a3 00 07 a3 02 07 bd 34 12')
    mouse(0x0c, cx=127, dx=0x500)
    emit('31 c0 cd 16')  # wait for an on-screen K after all three clicks
    check('keyboard routing', '3c 6b')
    check('register preservation', '81 fd 34 12')
    check('all seven event bits', '81 3e 00 07 7f 00')
    check('button states in callbacks', '83 3e 02 07 07')
    mouse(0x14)
    check('previous callback mask', '83 f9 7f')
    check('previous callback offset', '81 fa 00 05')
    mouse(3)
    check('buttons released', '83 fb 00')
    # The final motion is from the center toward the upper right before the
    # keyboard click. Motion counts retain sub-cell resolution.
    mouse(0x0b)
    check('horizontal motion', '81 f9 a5 00')
    check('negative vertical motion', f'83 fa {dy & 255:02x}')
    mouse(0x0b)
    check('horizontal motion consumed', '83 f9 00')
    check('vertical motion consumed', '83 fa 00')
    for button in range(3):
        for fn in (5, 6):
            mouse(fn, bx=button)
            check(f'button {button} function {fn} count', '83 fb 01')
            check('horizontal position', '81 f9 40 01')
            check('vertical position', f'81 fa {word(row)}')
            mouse(fn, bx=button)
            check('count consumed', '83 fb 00')
    emit('b8 00 4c cd 21')
    code.extend(bytes(0x400 - len(code)))
    emit('2e 09 06 00 07 2e 09 1e 02 07 31 ed 31 c0 cb')
    return code, checks


def bios_guest():
    # Install a three-byte mouse handler and wait for the same SDL sequence.
    code = bytearray.fromhex(
        '0e 07 31 c0 a3 00 07 a3 02 07 bd 34 12 '
        'b8 05 c2 bb 00 03 cd 15 '
        'b8 07 c2 bb 00 05 cd 15 '
        'b8 00 c2 bb 00 01 cd 15 '
        '31 c0 cd 16 '
        '3c 6b 74 05 b8 01 4c cd 21 '
        '81 fd 34 12 74 05 b8 02 4c cd 21 '
        '80 3e 00 07 3f 74 05 b8 03 4c cd 21 '
        '80 3e 02 07 a5 74 05 b8 04 4c cd 21 '
        '80 3e 03 07 1b 74 05 b8 05 4c cd 21 b8 00 4c cd 21')
    code.extend(bytes(0x400 - len(code)))
    # After PUSH BP, [BP+12] is status, [BP+10] X, [BP+8] Y.
    # OR the flags and sum deltas modulo 256, then clobber BP and AX.
    code.extend(bytes.fromhex(
        '55 89 e5 8a 46 0c 2e 08 06 00 07 8a 46 0a 2e 00 06 02 07 '
        '8a 46 08 2e 00 06 03 07 5d 31 ed 31 c0 cb'))
    return code, ['keyboard', 'registers', 'buttons and signs', 'X motion', 'Y motion']


root = Path(__file__).resolve().parent
with tempfile.TemporaryDirectory() as temp:
    win = os.name == 'nt'
    command = ['cmd.exe', '/d', '/c', 'm.bat'] if win else ['bash', 'm.sh']
    subprocess.run([*command, '--smoke', temp], cwd=root, check=True)
    exe = Path(temp, 'pc.exe' if win else 'pc')
    for mode, row, dy in [(3, 96, -27), (1, 96, -27), (4, 100, -27), (6, 100, -27),
                          (0x10, 175, -47), (0x12, 240, -64), (0x13, 100, -27), ('PS/2', 0, 0)]:
        program, checks = bios_guest() if mode == 'PS/2' else guest(mode, row, dy)
        Path(temp, 'MOUSE.COM').write_bytes(program)
        result = subprocess.run([str(exe), '-r:.', 'MOUSE.COM'], cwd=temp, timeout=12,
                                env=dict(os.environ, SDL_VIDEODRIVER='dummy', NTVDM_MOUSE_TEST='1'))
        rc = result.returncode
        if rc:
            error = checks[rc-1] if 1 <= rc <= len(checks) else 'unexpected exit'
            raise SystemExit(f'Mode {mode} failed check {rc} ({error})')
        print(f'Mode {mode} passed {len(checks)} mouse checks.')
