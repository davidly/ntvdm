"""DOS handle behavior, using tiny 8086 guests without an external assembler.

NTVDM=/path/to/ntvdm python3 tests/test_dos_handles.py
"""
import os
import shutil
from pathlib import Path
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
EMULATOR = Path(os.environ.get('NTVDM', str(ROOT / ('ntvdm.exe' if os.name == 'nt' else 'ntvdm')))).resolve()
HOST_OPTIONS = [] if os.name == 'nt' else ['-u']


class Guest:
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.fixups = []
        self.data = {'file': b'DATA.TXT\0', 'other': b'OTHER.TXT\0', 'buf': b'\0'}

    def emit(self, text):
        self.code.extend(bytes.fromhex(text))

    def label(self, name):
        self.labels[name] = len(self.code)

    def addr(self, opcode, label, add=0):
        self.emit(opcode + ' 00 00')
        self.fixups.append((len(self.code) - 2, label, 2, add))

    def jump(self, opcode, label):
        self.emit(opcode + ' 00')
        self.fixups.append((len(self.code) - 1, label, 1, 0))

    def ok(self):
        self.emit('b8 00 4c cd 21')

    def check(self, jump='72'):
        self.emit('%02x 03 e9 00 00' % (int(jump, 16) ^ 1))
        self.fixups.append((len(self.code) - 2, 'fail', 3, 0))

    def open(self, name='file', mode=0):
        self.addr('ba', name)
        self.emit('b8 %02x 3d cd 21' % mode)
        self.check()

    def read(self, handle, expected):
        self.emit('bb %02x %02x b9 01 00' % (handle & 255, handle >> 8))
        self.addr('ba', 'buf')
        self.emit('b4 3f cd 21')
        self.check()
        self.emit('3d 01 00')
        self.check('75')
        self.addr('80 3e', 'buf')
        self.emit('%02x' % ord(expected))
        self.check('75')

    def close(self, handle):
        self.emit('bb %02x %02x b4 3e cd 21' % (handle & 255, handle >> 8))
        self.check()

    def binary(self):
        self.label('fail')
        self.emit('b8 63 4c cd 21')
        for name, data in self.data.items():
            self.label(name)
            self.code.extend(data)
        for pos, label, size, add in self.fixups:
            value = self.labels[label] - pos - 1 if size == 1 else 0x100 + self.labels[label] + add
            if size == 1:
                if not -128 <= value <= 127:
                    raise ValueError('Guest conditional jump out of range: ' + label)
                value &= 255
            if size == 3:
                value = (self.labels[label] - pos - 2) & 65535
                size = 2
            self.code[pos:pos + size] = value.to_bytes(size, 'little')
        return self.code


class DosHandleTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='ntvdm-handles-')
        self.addCleanup(self.temp.cleanup)
        self.folder = Path(self.temp.name)
        (self.folder / 'DATA.TXT').write_bytes(b'ABCD')
        (self.folder / 'OTHER.TXT').write_bytes(b'XYZ')

    def run_guest(self, guest, name='TEST.COM'):
        (self.folder / name).write_bytes(guest.binary())
        r = subprocess.run([str(EMULATOR), *HOST_OPTIONS, '-r:.', '-c', name], cwd=str(self.folder),
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           universal_newlines=True, timeout=20)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn('hard termination', (r.stdout + r.stderr).lower())
        return r

    def test_installer_timestamp(self):
        # CompuShow checks installed file dates with FindFirst. Also exercise
        # DOS two-second units with 12:34:56 on June 2, 1995.
        g = Guest()
        g.open(mode=2)
        g.emit('89 c3 b9 01 00')
        g.addr('ba', 'buf')
        g.emit('b4 40 cd 21')  # buffered output must not undo the timestamp
        g.check()
        g.emit('b9 5c 64 ba c2 1e b8 01 57 cd 21')
        g.check()
        g.emit('31 c9 31 d2 b8 00 57 cd 21')
        g.check()
        g.emit('81 f9 5c 64')
        g.check('75')
        g.emit('81 fa c2 1e')
        g.check('75')
        g.emit('b4 3e cd 21')
        g.check()
        g.addr('ba', 'file')
        g.emit('31 c9 b4 4e cd 21')
        g.check()
        # The default DTA starts at PSP:80h. Time and date are at +16h/+18h.
        g.emit('81 3e 96 00 5c 64')
        g.check('75')
        g.emit('81 3e 98 00 c2 1e')
        g.check('75')
        g.ok()
        self.run_guest(g)
        stamp = (self.folder / 'DATA.TXT').stat().st_mtime
        self.assertEqual(time.localtime(stamp)[:6], (1995, 6, 2, 12, 34, 56))

    def test_invalid_timestamp(self):
        g = Guest()
        g.open(mode=2)
        g.emit('89 c3 31 c9 31 d2 b8 01 57 cd 21')  # no month or day
        g.check('73')
        g.ok()
        self.run_guest(g)

    def test_console_timestamp(self):
        g = Guest()
        g.data['console'] = b'CON\0'
        g.open('console')
        g.emit('89 c3 b8 00 57 cd 21')
        g.check()
        g.ok()
        self.run_guest(g)

    def parent(self, child, private=False):
        (self.folder / 'CHILD.COM').write_bytes(child.binary())
        p = Guest()
        # Release unused COM memory so EXEC can allocate a child.
        p.emit('bc f0 0f 0e 07 bb 00 01 b4 4a cd 21')
        p.check()
        p.open(mode=0x80 if private else 0)
        p.data['child'] = b'CHILD.COM\0'
        p.data['tail'] = b'\0\r'
        # Parameter block is finalized after data addresses are known.
        p.data['params'] = bytes(14)
        return p

    def execute(self, p):
        p.emit('8c d8')
        for offset in (4, 8, 12):
            p.addr('a3', 'params', offset)
        p.addr('bb', 'params')
        p.addr('ba', 'tail')
        # MOV [params+2],DX (command-tail offset).
        p.addr('89 16', 'params', 2)
        p.addr('c7 06', 'params', 6)
        p.emit('5c 00')
        p.addr('c7 06', 'params', 10)
        p.emit('6c 00')
        p.addr('ba', 'child')
        p.emit('b8 00 4b cd 21')
        p.check()
        p.emit('b4 4d cd 21 84 c0')
        p.check('75')

    def test_jft_far_pointer(self):
        g = Guest()
        g.emit('8c d8 39 06 36 00')
        g.check('75')
        g.emit('83 3e 34 00 18')
        g.check('75')
        g.ok()
        self.run_guest(g)

    def test_default_limit_does_not_corrupt_environment(self):
        g = Guest()
        g.emit('8b 2e 2c 00 be 0f 00')
        g.label('again')
        g.open()
        g.emit('4e')
        g.jump('75', 'again')
        g.addr('ba', 'file')
        g.emit('b8 00 3d cd 21')
        g.check('73')
        g.emit('83 f8 04')
        g.check('75')
        g.emit('a1 2c 00 39 e8')
        g.check('75')
        g.ok()
        self.run_guest(g)

    def test_dup_shares_position_and_close_is_independent(self):
        g = Guest()
        g.open()
        g.read(5, 'A')
        g.emit('bb 05 00 b4 45 cd 21')
        g.check()
        g.emit('83 f8 06')
        g.check('75')
        g.read(6, 'B')
        g.close(6)
        g.read(5, 'C')
        g.ok()
        self.run_guest(g)

    def test_dup2_uses_requested_slot_and_shares_position(self):
        g = Guest()
        g.open()
        g.open('other')
        g.emit('bb 05 00 b9 06 00 b4 46 cd 21')
        g.check()
        g.emit('83 f9 06')
        g.check('75')
        g.read(6, 'A')
        g.read(5, 'B')
        g.ok()
        self.run_guest(g)

    def test_dup2_invalid_source_does_not_close_destination(self):
        g = Guest()
        g.open()
        g.emit('bb 00 01 b9 05 00 b4 46 cd 21')
        g.check('73')
        g.emit('83 f8 06')
        g.check('75')
        g.read(5, 'A')
        g.emit('bb 05 00 b9 05 00 b4 46 cd 21')
        g.check()
        g.read(5, 'B')
        g.ok()
        self.run_guest(g)

    def test_guest_can_move_a_jft_entry_and_reuse_original_slot(self):
        g = Guest()
        g.open()
        g.emit('8a 1e 1d 00 88 1e 2b 00 c6 06 1d 00 ff')
        g.open('other')
        g.emit('83 f8 05')
        g.check('75')
        g.read(19, 'A')
        g.close(19)
        g.read(5, 'X')
        g.ok()
        self.run_guest(g)

    def test_alias_wins_even_when_system_entry_19_exists(self):
        g = Guest()
        g.open()
        g.emit('be 0e 00')
        g.label('again')
        g.open('other')
        g.emit('4e')
        g.jump('75', 'again')
        g.emit('a0 1d 00 a2 2b 00 c6 06 1d 00 ff')
        g.read(19, 'A')
        g.ok()
        self.run_guest(g)

    def test_inheritance_shares_offset_but_child_close_is_local(self):
        child = Guest()
        child.emit('80 3e 1d 00 ff')
        child.check('74')
        child.read(5, 'B')
        child.close(5)
        child.ok()
        p = self.parent(child)
        p.read(5, 'A')
        self.execute(p)
        p.read(5, 'C')
        p.ok()
        self.run_guest(p)

    def test_private_file_not_inherited_and_child_reuses_number(self):
        child = Guest()
        child.emit('80 3e 1d 00 ff')
        child.check('75')
        child.open('other')
        child.emit('83 f8 05')
        child.check('75')
        child.read(5, 'X')
        child.ok()
        p = self.parent(child, private=True)
        self.execute(p)
        p.read(5, 'A')
        p.ok()
        self.run_guest(p)

    def test_expanded_table_and_shrink_preserve_open_slots(self):
        g = Guest()
        g.emit('bc f0 0f 0e 07 bb 00 01 b4 4a cd 21')
        g.check()
        g.emit('bb 40 00 b4 67 cd 21')
        g.check()
        g.emit('be 19 00')
        g.label('again')
        g.open()
        g.emit('4e')
        g.jump('75', 'again')
        g.read(29, 'A')
        g.emit('bb 14 00 b4 67 cd 21')
        g.check('73')
        g.emit('83 f8 04')
        g.check('75')
        g.emit('be 1d 00')
        g.label('close')
        g.emit('89 f3 b4 3e cd 21')
        g.check()
        g.emit('4e 83 fe 14')
        g.jump('73', 'close')
        g.emit('bb 14 00 b4 67 cd 21')
        g.check()
        g.emit('83 3e 32 00 14')
        g.check('75')
        g.emit('8c d8 39 06 36 00')
        g.check('75')
        g.read(5, 'A')
        g.ok()
        self.run_guest(g)

    def test_child_inherits_redirected_stdout_and_parent_can_restore_it(self):
        child = Guest()
        child.data['message'] = b'child$'
        child.addr('ba', 'message')
        child.emit('b4 09 cd 21')
        child.ok()
        p = self.parent(child)
        # Handle 5 is DATA.TXT, opened read-only above; use a new writable file.
        p.close(5)
        p.data['output'] = b'OUTPUT.TXT\0'
        p.addr('ba', 'output')
        p.emit('31 c9 b4 3c cd 21')
        p.check()
        p.emit('bb 01 00 b4 45 cd 21')
        p.check()
        p.emit('bb 05 00 b9 01 00 b4 46 cd 21')
        p.check()
        self.execute(p)
        p.emit('bb 06 00 b9 01 00 b4 46 cd 21')
        p.check()
        p.close(6)
        p.close(5)
        p.ok()
        self.run_guest(p)
        self.assertEqual((self.folder / 'OUTPUT.TXT').read_bytes(), b'child')

    def test_private_console_handle_is_not_inherited(self):
        child = Guest()
        child.emit('80 3e 1d 00 ff')
        child.check('75')
        child.ok()
        p = self.parent(child)
        p.close(5)
        p.data['console'] = b'CON\0'
        p.open('console', mode=0x80)
        self.execute(p)
        p.close(5)
        p.ok()
        self.run_guest(p)

    def test_child_cleanup_releases_hidden_runtime_handles(self):
        child = Guest()
        child.open('other')
        child.emit('c6 06 1e 00 ff')  # Park child's newly opened handle 6.
        child.ok()
        p = self.parent(child)
        p.emit('be 2c 01')  # More iterations than the system-file table capacity.
        p.label('again')
        p.emit('56')
        self.execute(p)
        p.emit('5e 4e')
        p.jump('75', 'again')
        p.read(5, 'A')
        p.ok()
        self.run_guest(p)

    def test_failed_exec_rolls_back_inherited_references(self):
        import struct
        # Missing relocation list: valid image and PSP creation, then EOF.
        header = (0x5a4d, 64, 1, 1, 2, 0, 0xffff, 0, 0xfffe, 0, 0, 0, 0x1000, 0, 0, 0)
        (self.folder / 'BAD.EXE').write_bytes(struct.pack('<16H', *header) + b'X')
        child = Guest()
        child.ok()
        p = self.parent(child)
        p.close(5)
        p.data['child'] = b'BAD.EXE\0'
        p.emit('8c d8')
        for offset in (4, 8, 12):
            p.addr('a3', 'params', offset)
        p.addr('ba', 'tail')
        p.addr('89 16', 'params', 2)
        p.emit('be 2c 01')
        p.label('again')
        p.open()
        p.addr('bb', 'params')
        p.addr('ba', 'child')
        p.emit('b8 00 4b cd 21')
        p.check('73')
        p.close(5)
        p.emit('4e')
        p.jump('75', 'again')
        p.ok()
        self.run_guest(p)

    def test_open_reuses_closed_stdin_and_dup_keeps_file_alive(self):
        g = Guest()
        g.close(0)
        g.open()
        g.emit('85 c0')
        g.check('75')
        g.read(0, 'A')
        g.emit('31 db b4 45 cd 21')
        g.check()
        g.emit('83 f8 05')
        g.check('75')
        g.close(0)
        g.read(5, 'B')
        g.ok()
        self.run_guest(g)

    def test_cobol_5_compiles_under_a_different_filename(self):
        source = ROOT.parent / 'dos_compilers' / 'Microsoft COBOL v5'
        if not (source / 'BIN' / 'COBOL.EXE').is_file():
            self.skipTest('Sibling DOS compiler checkout is not available')
        target = self.folder / 'cobol'
        shutil.copytree(str(source), str(target), ignore=shutil.ignore_patterns('*.pdf', '*.PDF'))
        binary = target / 'BIN'
        shutil.copyfile(str(binary / 'COBOL.EXE'), str(binary / 'CBL.EXE'))
        for ext in ('OBJ', 'GRP', 'LST'):
            try:
                (binary / ('SIEVE.' + ext)).unlink()
            except FileNotFoundError:
                pass
        r = subprocess.run([str(EMULATOR), *HOST_OPTIONS, '-r:..', '-c', '-d',
                            'CBL.EXE', 'SIEVE,SIEVE,SIEVE,SIEVE'], cwd=str(binary),
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, universal_newlines=True, timeout=30)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('no errors', r.stdout)
        self.assertGreater((binary / 'SIEVE.OBJ').stat().st_size, 0)

    def test_access_rights_and_invalid_commit(self):
        g = Guest()
        g.open(mode=1)
        g.emit('bb 05 00 b9 01 00')
        g.addr('ba', 'buf')
        g.emit('b4 3f cd 21')
        g.check('73')
        g.emit('83 f8 05')
        g.check('75')
        g.emit('bb ff 00 b4 68 cd 21')
        g.check('73')
        g.emit('83 f8 06')
        g.check('75')
        g.ok()
        self.run_guest(g)


if __name__ == '__main__':
    unittest.main()
