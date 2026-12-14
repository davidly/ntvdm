"""BIOS IRQ0 must preserve registers clobbered by an INT 1Ch tick hook.

Run with NTVDM=/path/to/ntvdm python3 tests/test_timer_registers.py.
The IBM BASIC integration check uses the sibling dos_compilers checkout.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EMULATOR = Path(os.environ.get('NTVDM', str(ROOT / ('ntvdm.exe' if os.name == 'nt' else 'ntvdm')))).resolve()
HOST_OPTIONS = [] if os.name == 'nt' else ['-u']


class TimerRegisterTests(unittest.TestCase):
    def run_guest(self, folder, program, flags=()):
        return subprocess.run([str(EMULATOR), *HOST_OPTIONS, '-r:.', '-c'] + list(flags) + [program],
                              cwd=str(folder), stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              universal_newlines=True, timeout=15)

    def test_bios_wrapper_preserves_ds_ax_dx_flags_and_stack(self):
        code = bytearray()
        failures = []
        def emit(value):
            code.extend(bytes.fromhex(value))
        def check():
            emit('75 00')  # jne failure
            failures.append(len(code) - 1)
        emit('0e 1f ba 00 00 b8 1c 25 cd 21')  # DS=CS; install tick hook
        emit('89 e5 b8 34 12 ba 78 56')  # save SP; AX=1234h, DX=5678h
        emit('bb d7 0e 53 9d cd 08 9c 5b')  # set flags; INT 8; capture flags
        emit('3d 34 12'); check()
        emit('81 fa 78 56'); check()
        emit('8c d8 8c c9 39 c8'); check()  # DS must still equal CS
        emit('39 ec'); check()  # SP must still equal saved SP in BP
        emit('81 e3 d5 0c 81 fb d5 0c'); check()  # arithmetic/direction flags
        emit('b8 00 4c cd 21')
        failure = len(code)
        emit('b8 01 4c cd 21')
        handler = len(code) + 0x100
        emit('31 c0 8e d8 31 d2 cf')  # clobber AX, DS, DX; IRET
        code[3:5] = handler.to_bytes(2, 'little')
        for offset in failures:
            code[offset] = failure - (offset + 1)
        with tempfile.TemporaryDirectory(prefix='ntvdm-timer-') as directory:
            folder = Path(directory)
            (folder / 'TIMER.COM').write_bytes(code)
            result = self.run_guest(folder, 'TIMER.COM')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_ibm_basic_matrix_under_frequent_timer_interrupts(self):
        source = ROOT.parent / 'dos_compilers' / 'IBM PC BASIC Compiler v1.0'
        if not all((source / name).is_file() for name in ('MM.EXE', 'BASRUN.EXE')):
            self.skipTest('IBM BASIC MM.EXE and BASRUN.EXE are not available')
        with tempfile.TemporaryDirectory(prefix='ntvdm-ibm-mm-') as directory:
            folder = Path(directory)
            for name in ('MM.EXE', 'BASRUN.EXE'):
                shutil.copy2(str(source / name), str(folder / name))
            for rate in (1000000, 4770000, 20000000, 100000000, 1000000000):
                with self.subTest(clock_hz=rate):
                    result = self.run_guest(folder, 'MM.EXE', ['-x', '-s:' + str(rate)])
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertRegex(result.stdout, r'SUM\s*=\s*465880\s')


if __name__ == '__main__':
    unittest.main()
