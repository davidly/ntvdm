"""Exercise both CPU modes with small DOS COM programs. No assembler required."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EMU = Path(os.environ.get('NTVDM', ROOT / ('ntvdm.exe' if os.name == 'nt' else 'ntvdm'))).resolve()


class InstructionTests(unittest.TestCase):
    def guest(self, checks, enabled=True, handler='', trace=False):
        # Fall through each conditional jump to a numbered failure exit.
        code = bytearray()
        for n, check in enumerate(checks, 1):
            code.extend(bytes.fromhex(check + f' 05 b8 {n:02x} 4c cd 21'))
        code.extend(bytes.fromhex('b8 00 4c cd 21'))
        if handler:
            self.assertLess(len(code), 256)
            code = code.ljust(256, b'\0') + bytes.fromhex(handler)
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, 'TEST.COM').write_bytes(code)
            args = [] if os.name == 'nt' else ['-u']
            if enabled:
                args.append('-186')
            if trace:
                args.extend(['-t', '-i'])
            result = subprocess.run([str(EMU), *args, '-r:.', 'TEST.COM'], cwd=folder,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout[-500:])
            if trace:
                return next(Path(folder).glob('*.log')).read_text(errors='replace')

    def test_immediate_shift_and_rotate(self):
        log = self.guest([
            'ba 40 00 c1 ea 03 83 fa 08 74',  # SHR DX,3 as used by VGA.DRV
            'c6 06 00 04 80 c0 06 00 04 01 80 3e 00 04 01 74',  # ROL byte [400],1
            'b8 ff 7f 05 01 00 c1 c0 20 70',  # count 32 leaves overflow unchanged
            'b1 20 d3 c0 70',  # masked zero via CL must also preserve overflow
            'b1 21 d3 e8 3d 00 40 74',  # CL also masked to five bits
        ], trace=True)
        self.assertRegex(log, r'shr +dx, 3')
        self.assertRegex(log, r'rol +byte ptr \[0400h\], 1')

    def test_original_8086(self):
        self.guest([
            'b8 00 80 b1 21 d3 e8 09 c0 74',  # no count mask
            '31 c0 64 05 b8 ff 4c cd 21 09 c0 74',  # undocumented JZ
            'e8 02 00 eb 01 c1 09 c0 74',  # undocumented near RET
        ], enabled=False)

    def test_stack(self):
        self.guest([
            '68 34 12 6a 80 58 3d 80 ff 74',
            '58 3d 34 12 74',
            '89 e3 60 89 e5 39 5e 06 74',  # original SP in PUSHA frame
            '31 db 31 c0 61 39 dc 74',
            '3d 34 12 74',
            '89 e3 c8 08 00 00 89 e0 29 d8 83 f8 f6 74',
            'c7 46 fe 34 12 c8 00 00 02 81 7e fe 34 12 74',  # outer frame
            '39 6e fc 74',  # saved inner frame pointer
            'c9 c9 39 dc 74',
        ])

    def test_signed_multiply(self):
        log = self.guest([
            'b8 fd ff 6b d8 fe 71',  # -3 * -2 fits
            '83 fb 06 74',
            '69 c3 00 40 70',  # 6 * 4000h overflows
            '72',
            '3d 00 80 74',
            'a3 00 04 69 16 00 04 ff ff 70',  # -32768 * -1
            '81 fa 00 80 74',
        ], trace=True)
        self.assertRegex(log, r'imul +dx, word ptr \[0400h\], ffffh')

    def test_bound(self):
        # Handler increments CX and sets AX to a valid index for the retry.
        self.guest([
            'ba 00 02 b8 05 25 cd 21 31 c9 '
            'c7 06 00 04 fe ff c7 06 02 04 03 00 '
            'b8 fe ff 62 06 00 04 b8 03 00 62 06 00 04 09 c9 74',
            '40 62 06 00 04 83 f9 01 74',
            'b8 fd ff 62 06 00 04 83 f9 02 74',
        ], handler='41 31 c0 cf')

    def test_port_strings(self):
        self.guest([
            'ba ff 02 bf 00 04 b9 03 00 fc f3 6c 81 ff 03 04 74',
            '09 c9 74',
            'fd 6d 81 ff 01 04 74',
            'be 00 04 f3 6e 81 fe 00 04 74',  # zero repetitions
            '6e 81 fe ff 03 74',
            'b9 02 00 f3 2e 6f fc 81 fe fb 03 74',
            '09 c9 74',
        ])


if __name__ == '__main__':
    unittest.main()
