"""Drive DOS keyboard calls through redirected stdin, a PTY or a private Windows console."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == 'nt'
EMU = Path(os.environ.get('NTVDM', ROOT / ('ntvdm.exe' if WINDOWS else 'ntvdm'))).resolve()
EXIT = bytes.fromhex('b8 00 4c cd 21')
FAIL = bytes.fromhex('74 05 b8 01 4c cd 21')  # JE over exit(1)
READY = bytes.fromhex('b2 2e b4 02 cd 21')    # print a progress dot


def flags(value):
    # Wait for the BIOS data area without calling INT 16h, then check AH=02h.
    return (bytes.fromhex('b8 40 00 8e c0 26 80 3e 17 00') + bytes([value]) +
            bytes.fromhex('75 f8 b4 02 cd 16 3c') + bytes([value]) + FAIL)


def key(scan, ascii_code=0):
    return bytes.fromhex('31 c0 cd 16 3d') + bytes([ascii_code, scan]) + FAIL


def raw(scan):
    return bytes.fromhex('e4 60 3c 80 74 fa 3c') + bytes([scan]) + FAIL


def guest(steps):
    return READY + b''.join(check + READY for _, check in steps) + EXIT


class RedirectedTests(unittest.TestCase):
    def test_high_bytes(self):
        # Exercise direct input, CR lookahead and a final byte just before EOF.
        data = b'\xffA\r\xff\xc1B\r\n\r\xff'
        checks = (key(0, 255) + key(30, 65) + key(28, 13) + key(0, 255) +
                  key(0, 193) + key(48, 66) + key(28, 13) + key(28, 13) + key(0, 255))
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, 'KEYS.COM').write_bytes(checks + EXIT)
            result = subprocess.run([str(EMU), '-r:.', '-c', 'KEYS.COM'], cwd=folder,
                                    input=data, capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)


@unittest.skipIf(WINDOWS, 'PTY input')
class TerminalTests(unittest.TestCase):
    def drive(self, steps, mode='kitty'):
        import pty
        import select
        import time
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, 'KEYS.COM').write_bytes(guest(steps))
            master, slave = pty.openpty()
            self.addCleanup(os.close, master)
            self.addCleanup(os.close, slave)
            env = os.environ.copy()
            env.pop('NTVDM_LEGACY_KEYS', None)
            if mode == 'nested':
                env['OS'] = 'ARMOS'
            with subprocess.Popen([str(EMU), '-r:.', '-c', 'KEYS.COM'], stdin=slave,
                                  stdout=slave, cwd=folder, env=env) as proc:
                def expect(s):
                    data = b''
                    deadline = time.monotonic() + 3
                    while len(data) < len(s):
                        if not select.select([master], [], [], max(0, deadline - time.monotonic()))[0]:
                            self.fail(f'expected {s!r}, got {data!r}, exit {proc.poll()}')
                        data += os.read(master, len(s) - len(data))
                    self.assertEqual(data, s)
                try:
                    if mode != 'nested':
                        expect(b'\x1b[?u')
                    if mode == 'kitty':
                        os.write(master, b'\x1b[?0u')
                        expect(b'\x1b[>31u\x1b[?1004h')
                    expect(b'.')
                    for sequence, _ in steps:
                        with self.subTest(sequence=sequence):
                            for part in sequence.split(b'|'):
                                os.write(master, part)
                                if b'|' in sequence:
                                    time.sleep(.04)
                            expect(b'.')
                    if mode == 'kitty':
                        expect(b'\x1b[?1004l\x1b[<u')
                    self.assertEqual(proc.wait(2), 0)
                finally:
                    if proc.poll() is None:
                        proc.kill()

    def test_modifiers(self):
        self.drive([
            (b'\x1b[574|43;3u', flags(8)),        # left Alt alone
            (b'\x1b[102;3u', key(33) + flags(8)),
            (b'\x1b[102;3:3u\x1b[57443;1:3u', flags(0)),
            (b'\x1b[57447;2u', flags(1)),
            (b'\x1b[57441;2u', flags(3)),
            (b'\x1b[57447;2:3u', flags(2)),
            (b'\x1b[57441;1:3u\x1b[57448;5u', flags(4)),
            (b'\x1b[105;5u', key(23, 9)),         # Ctrl+I
            (b'\x1b[O', flags(0)),                 # focus out
            (b'\x1b[9u', key(15, 9)),             # Tab
            (b'\x1b[57413u', key(78, 43)),        # keypad +
            (b'\x1b[97:65;2;65u', key(30, 65)),
            (b'\x1b[1;5D', key(115)),             # Ctrl+Left
            (b'\x1b[15;3~', key(108)),            # Alt+F5
        ])

    def test_locks(self):
        self.drive([
            (b'\x1b[57358;65u', flags(64)),
            (b'\x1b[57360;193u', flags(96)),
            (b'\x1b[57359;193u', flags(112)),
            (b'\x1b[2;193~', flags(240) + key(82)),
            (b'\x1b[2;193:2~', key(82) + flags(240)),
            (b'\x1b[2;193:3~\x1b[2;193~', flags(112) + key(82)),
        ])

    def test_raw(self):
        self.drive([(b'\x1b[57443;3u', raw(56)), (b'\x1b[57443;1:3u', raw(184))])

    def test_fallback(self):
        for mode in ('legacy', 'nested'):
            self.drive([(b'\x1bf', key(33)), (b'\x1b[D', key(75)), (b'x', key(45, 120))], mode)


def windows_console_test():
    import ctypes as c
    import struct
    import time
    win = c.WinDLL('kernel32', use_last_error=True)
    win.GetStdHandle.restype = c.c_void_p
    stdin = c.c_void_p(win.GetStdHandle(-10))
    stdout = c.c_void_p(win.GetStdHandle(-11))
    # (down, virtual key, scan code, control key state). No text for modifiers.
    steps = [
        ((1, 18, 56, 2), flags(8)), ((0, 18, 56, 0), flags(0)),
        ((1, 16, 54, 16), flags(1)), ((1, 16, 42, 16), flags(3)),
        ((0, 16, 54, 16), flags(2)), ((0, 16, 42, 0), flags(0)),
        ((1, 17, 29, 8), flags(4)), ((0, 17, 29, 0), flags(0)),
        ((1, 20, 58, 128), flags(64)), ((1, 144, 69, 160), flags(96)),
        ((1, 145, 70, 224), flags(112)),
        ((1, 45, 82, 224), flags(240) + key(82)),
        ((1, 45, 82, 224), key(82) + flags(240)),
        ((0, 45, 82, 224), flags(240)), ((1, 45, 82, 224), flags(112) + key(82)),
    ]
    count = c.c_ulong()
    with tempfile.TemporaryDirectory() as folder:
        Path(folder, 'KEYS.COM').write_bytes(guest(steps))
        with subprocess.Popen([str(EMU), '-r:.', '-c', 'KEYS.COM'], cwd=folder) as proc:
            try:
                for i, ((down, vk, scan, state), _) in enumerate(steps):
                    char = c.create_unicode_buffer(2)
                    for _ in range(300):
                        if not win.ReadConsoleOutputCharacterW(stdout, char, 1, i, c.byref(count)):
                            raise c.WinError(c.get_last_error())
                        if char.value == '.':
                            break
                        time.sleep(.01)
                    else:
                        raise RuntimeError(f'Missing progress dot {i}, exit {proc.poll()}')
                    record = struct.pack('<HHIHHHHI', 1, 0, down, 1, vk, scan, 0, state)
                    if not win.WriteConsoleInputW(stdin, record, 1, c.byref(count)):
                        raise c.WinError(c.get_last_error())
                if proc.wait(3) != 0:
                    raise RuntimeError('Incorrect final key or flags')
            finally:
                if proc.poll() is None:
                    proc.kill()


@unittest.skipUnless(WINDOWS, 'Windows console events')
class WindowsTests(unittest.TestCase):
    def test_console(self):
        # A private console allows injecting events without touching the user's input.
        with tempfile.TemporaryDirectory() as folder:
            report = Path(folder, 'error.txt')
            result = subprocess.run([sys.executable, str(Path(__file__).resolve()), '--console', str(report)],
                                    creationflags=subprocess.CREATE_NO_WINDOW, timeout=20)
            if result.returncode:
                self.fail(report.read_text() if report.exists() else 'Console helper failed')


if __name__ == '__main__':
    if sys.argv[1:2] == ['--console']:
        import traceback
        try:
            windows_console_test()
        except Exception:
            Path(sys.argv[2]).write_text(traceback.format_exc())
            sys.exit(1)
    else:
        unittest.main()
