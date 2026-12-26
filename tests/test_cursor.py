"""Exercise BIOS cursor state and the ANSI redraw stream with small DOS guests."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == 'nt'
EMULATOR = Path(os.environ.get('NTVDM', ROOT / ('ntvdm.exe' if WINDOWS else 'ntvdm'))).resolve()

# INT 10h AH=FFh is ntvdm's explicit display refresh.
REFRESH = bytes.fromhex('b4 ff cd 10')
HIDE = bytes.fromhex('b9 00 20 b4 01 cd 10')
SHOW = bytes.fromhex('b9 07 06 b4 01 cd 10')
EXIT = bytes.fromhex('b8 00 4c cd 21')


def move(row, col, page=0):
    return bytes([0xb6, row, 0xb2, col, 0xb7, page, 0xb4, 2, 0xcd, 0x10])


def write(ch):
    # AH=09h, one character on page zero with attribute 07h.
    return bytes([0xb0, ord(ch)]) + bytes.fromhex('bb 07 00 b9 01 00 b4 09 cd 10')


class CursorTests(unittest.TestCase):
    def run_guest(self, program):
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, 'CURSOR.COM').write_bytes(program + EXIT)
            options = dict(creationflags=subprocess.CREATE_NO_WINDOW) if WINDOWS else {}
            result = subprocess.run([str(EMULATOR), '-r:.', '-C', '-d', 'CURSOR.COM'],
                                    cwd=folder, timeout=10, check=True, stdout=subprocess.PIPE, **options)
            return result.stdout

    def test_cp437_screen(self):
        # Write the entire DOS glyph set to B800:0000, with a marker in the
        # bottom-right corner. This exercises video memory, not teletype I/O.
        guest = bytes.fromhex('b8 00 b8 8e c0 31 ff b8 00 07 b9 00 01 ab fe c0 e2 fb '
                              '26 c7 06 9e 0f 5a 9f')
        output = self.run_guest(guest + REFRESH).decode('utf-8')
        # Python's codec uses ASCII controls in the low range. Video RAM
        # uses the original PC graphical symbols in those cells instead.
        low = (' \u263a\u263b\u2665\u2666\u2663\u2660\u2022\u25d8\u25cb\u25d9\u2642\u2640\u266a\u266b\u263c'
               '\u25ba\u25c4\u2195\u203c\u00b6\u00a7\u25ac\u21a8\u2191\u2193\u2192\u2190\u221f\u2194\u25b2\u25bc')
        expected = low + bytes(range(32, 127)).decode() + '\u2302' + bytes(range(128, 256)).decode('cp437')
        for offset in range(0, 256, 80):
            self.assertIn(expected[offset:offset + 80], output)
        self.assertIn('\x1b[1;37;104mZ', output)

    def test_cursor_query_before_refresh(self):
        # AH=03h must see the guest's new shape and position immediately,
        # even after the guest has moved another page's cursor.
        query = bytes.fromhex('b7 00 b4 03 cd 10')
        fail = bytes.fromhex('74 05 b8 01 4c cd 21')  # JE over exit(1)
        check = bytes.fromhex('81 fa 09 04') + fail + bytes.fromhex('81 f9 00 20') + fail
        self.run_guest(HIDE + move(4, 9) + move(7, 8, 1) + query + check + SHOW)

    def test_repeated_video_writes(self):
        # Seed the last cell of row 0 and the next two cells with distinct
        # attributes. The third cell must survive a two-character write.
        seed = bytes.fromhex('b8 00 b8 8e c0 bf 9e 00 fc '
                             'b8 41 17 ab b8 42 2e ab b8 43 34 ab')
        fail = bytes.fromhex('74 05 b8 01 4c cd 21')  # JE over exit(1)
        for fn, attrs in [(9, (0x1f, 0x1f)), (10, (0x17, 0x2e))]:
            with self.subTest(function=fn):
                guest = seed + move(0, 79)
                guest += bytes.fromhex('bb 1f 00 b9 02 00 b8 58') + bytes([fn, 0xcd, 0x10])
                # Query cursor position and compare the video words via SCASW.
                guest += bytes.fromhex('b4 03 cd 10 81 fa 4f 00') + fail
                guest += bytes.fromhex('bf 9e 00')
                for ch, attr in [('X', attrs[0]), ('X', attrs[1]), ('C', 0x34)]:
                    guest += bytes([0xb8, ord(ch), attr, 0xaf]) + fail
                self.run_guest(guest)

    def test_erase_bottom_row(self):
        # QBX uses AH=09h to erase its prompt before restoring the output screen.
        seed = bytes.fromhex('b8 00 b8 8e c0 bf 00 0f fc b8 58 17 b9 50 00 f3 ab')
        erase = bytes.fromhex('bb 07 00 b9 50 00 b8 20 09 cd 10')
        check = bytes.fromhex('bf 00 0f b8 20 07 b9 50 00 f3 af 74 05 b8 01 4c cd 21')
        self.run_guest(seed + move(24, 0) + erase + check)

    def test_status_line(self):
        edit = move(4, 9)
        status = move(2, 12) + write('A') + move(2, 13) + write('B')
        output = self.run_guest(edit + REFRESH + status + edit + REFRESH)
        frame = output.split(b'\x1b[?25h', 1)[1]
        self.assertTrue(frame.startswith(b'\x1b[?25l\x1b[3;1H'))
        self.assertEqual(frame.count(b'\x1b[3;'), 1)
        self.assertIn(b'AB', frame)
        self.assertIn(b'\x1b[5;10H\x1b[?25h', frame)

    def test_hidden_across_refreshes(self):
        output = self.run_guest(REFRESH + HIDE + REFRESH + move(1, 2) + write('X') +
                                REFRESH + move(6, 7) + SHOW + REFRESH)
        frame = output.split(b'\x1b[?25h', 1)[1]
        self.assertTrue(frame.startswith(b'\x1b[?25l\x1b[1;1H'))
        self.assertIn(b'X', frame)
        self.assertEqual(frame.count(b'\x1b[?25h'), 1)
        self.assertIn(b'\x1b[7;8H\x1b[?25h', frame)


if __name__ == '__main__':
    unittest.main()
