"""Exercise DOS loading and drive queries with standalone 8086 programs."""
from pathlib import Path
import os
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXE = Path(os.environ.get('NTVDM', ROOT / ('ntvdm.exe' if os.name == 'nt' else 'ntvdm'))).resolve()


class LoaderTests(unittest.TestCase):
    def run_guest(self, name, image):
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, name).write_bytes(image)
            cmd = [str(EXE)] + ([] if os.name == 'nt' else ['-u'])
            subprocess.run([*cmd, '-r:.', name], cwd=folder, timeout=5, check=True)

    def test_high_load(self):
        # No extra paragraphs. The relocated image ends at PSP:2.
        header = struct.pack('<14H', 0x5a4d, 288, 1, 1, 2, 0, 0, 0, 254, 0, 0, 0, 28, 0)
        relocation = struct.pack('<HH', 64, 0)
        code = bytes.fromhex(
            '8c c8 2e 3b 06 40 00 74 05 b8 01 4c cd 21 '  # CS matches relocation
            '83 c0 10 3b 06 02 00 74 05 b8 02 4c cd 21 '
            'bb ff ff b4 48 cd 21 72 05 b8 03 4c cd 21 '  # no remaining space
            '09 db 74 05 b8 04 4c cd 21 b8 00 4c cd 21')
        self.run_guest('HIGH.EXE', header + relocation + code.ljust(256, b'\0'))

    def test_exit_from_embedded_psp(self):
        # Set INT 22h to CS:0120, create a PSP at CS+50h, then terminate.
        # The PSP has no EXEC register save area. SS must still equal CS.
        program = bytes.fromhex(
            'ba 20 01 b8 22 25 cd 21 8c ca 83 c2 50 be 00 10 b4 55 cd 21 '
            'b8 00 4c cd 21').ljust(32, b'\x90')
        self.run_guest('PSP.COM', program + bytes.fromhex(
            '8c d0 8c ca 39 d0 74 05 b8 01 4c cd 21 b8 00 4c cd 21'))

    def test_drive_map(self):
        self.run_guest('MAP.COM', bytes.fromhex(
            'b8 0e 44 bb 03 00 cd 21 72 04 84 c0 74 05 b8 01 4c cd 21 b8 00 4c cd 21'))


if __name__ == '__main__':
    unittest.main()
