"""Check BIOS font switches and row counts with tiny DOS guests."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == 'nt'
EMULATOR = Path(os.environ.get('NTVDM', ROOT / ('ntvdm.exe' if WINDOWS else 'ntvdm'))).resolve()


class VideoRowsTests(unittest.TestCase):
    def test_font_switches(self):
        # Works 3 sets the BIOS data area's rows-minus-one before AX=1112h.
        works = bytes.fromhex('b8 40 00 8e d8 c6 06 84 00 2a')
        small = bytes.fromhex('b8 12 11 31 db cd 10')
        large = bytes.fromhex('b8 14 11 31 db cd 10')
        query = bytes.fromhex('b8 30 11 31 db cd 10')  # DL = rows-1, CX = height
        for setup, rows, height in [(works + small, 43, 8), (small, 50, 8),
                                    (works + small + large, 25, 16)]:
            with self.subTest(rows=rows), tempfile.TemporaryDirectory() as folder:
                code = setup + query + bytes.fromhex(
                    f'80 fa {rows-1:02x} 75 0a 83 f9 {height:02x} 75 05 '
                    'b8 00 4c cd 21 b8 01 4c cd 21')
                Path(folder, 'ROWS.COM').write_bytes(code)
                options = dict(creationflags=subprocess.CREATE_NO_WINDOW) if WINDOWS else {}
                subprocess.run([str(EMULATOR), '-r:.', '-c', 'ROWS.COM'], cwd=folder,
                               timeout=10, check=True, **options)


if __name__ == '__main__':
    unittest.main()
