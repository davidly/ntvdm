"""Small DOS guests for the optional math coprocessor. No assembler required."""
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EMU = Path(os.environ.get('NTVDM', ROOT / ('ntvdm.exe' if os.name == 'nt' else 'ntvdm'))).resolve()
COMPILERS = ROOT.parent / 'dos_compilers'


def run_dos(folder, *args):
    options = ['-u'] if os.name != 'nt' else []
    return subprocess.run([str(EMU), *options, '-r:.', '-c', *args], cwd=folder,
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          timeout=30)


class CoprocessorTests(unittest.TestCase):
    def guest(self, code, data=b'', count=2, enabled=True):
        # Code at 0100, filename at 0400, inputs at 0500, result block at 0800.
        # Write results to disk via DOS, even when the guest returns binary zeros.
        exe = bytes.fromhex(code + ' ba 00 04 31 c9 b4 3c cd 21 89 c3 ba 00 08 b9')
        exe += struct.pack('<H', count) + bytes.fromhex('b4 40 cd 21 b4 3e cd 21 b8 00 4c cd 21')
        self.assertLess(len(exe), 0x300)
        exe = (exe.ljust(0x300, b'\0') + b'OUT.BIN\0').ljust(0x400, b'\0') + data
        exe = exe.ljust(0x700 + count, b'\0')
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / 'TEST.COM').write_bytes(exe)
            args = ['-87'] if enabled else []
            r = run_dos(folder, *args, 'TEST.COM')
            self.assertEqual(r.returncode, 0, r.stdout)
            result = (folder / 'OUT.BIN').read_bytes()
            self.assertEqual(len(result), count)
            return result

    def test_detection_and_disabled_esc_length(self):
        # INT 11h, BIOS word 40:10, FNINIT, FLD1, FSTP m32, FNSTCW m16.
        code = ('cd 11 a3 00 08 b8 40 00 8e c0 26 a1 10 00 a3 02 08 '
                'db e3 d9 e8 d9 1e 04 08 9b d9 3e 08 08')
        for enabled in (False, True):
            bios, bda, value, cw = struct.unpack('<HHfH', self.guest(code, count=10, enabled=enabled))
            self.assertEqual((bios & 2, bda & 2), (2 * enabled,) * 2)
            self.assertEqual((value, cw), (1.0, 0x3ff) if enabled else (0, 0))

    def test_register_arithmetic_and_pop(self):
        for opcode, result in [('c1', 10), ('c9', 16), ('e1', -6), ('e9', 6),
                               ('f1', .25), ('f9', 4)]:
            with self.subTest(opcode=opcode):
                code = 'df 06 00 05 df 06 02 05 de ' + opcode + ' dd 1e 00 08 df e0 a3 08 08'
                got, sw = struct.unpack('<dH', self.guest(code, struct.pack('<hh', 8, 2), 10))
                self.assertEqual((got, sw & 0x3800), (result, 0))

    def test_rounding_and_integer_indefinite(self):
        code = 'd9 2e 00 05 dd 06 02 05 df 1e 00 08 9b dd 3e 02 08'
        for mode, expected in enumerate([-2, -3, -2, -2]):
            data = struct.pack('<Hd', 0x37f | mode << 10, -2.5)
            result, sw = struct.unpack('<hH', self.guest(code, data, 4))
            self.assertEqual((result, sw & 0x23f), (expected, 0x220 if mode == 1 else 0x20))
        result, sw = struct.unpack('<hH', self.guest(code, struct.pack('<Hd', 0x37f, 32768), 4))
        self.assertEqual((result, sw & 0x3f), (-32768, 1))

    def test_extended_round_trip_and_bcd(self):
        # The integer cannot be represented exactly as a host double.
        value = -9007199254740993
        code = 'df 2e 00 05 db 3e 00 06 db 2e 00 06 df 36 00 08 df 26 00 08 df 3e 0a 08'
        result = self.guest(code, struct.pack('<q', value), 18)
        self.assertEqual(result, bytes.fromhex('93 09 74 54 92 19 07 90 00 80') + struct.pack('<q', value))

    def test_unsupported_extended_operand(self):
        # FLD m80, copy back unchanged, reload and attempt a square root.
        data = struct.pack('<QH', 0, 0x4000)
        result = self.guest('db 2e 00 05 db 3e 00 08 db 2e 00 05 d9 fa '
                            'df e0 a3 0a 08 db 3e 0c 08', data, 22)
        self.assertEqual(result[:10], data)
        self.assertEqual(result[10] & 1, 1)
        self.assertEqual(result[12:], struct.pack('<QH', 0xc000000000000000, 0xffff))

    def test_save_restore(self):
        # Load 1 and 0, FNSAVE (14-byte environment + eight registers), check
        # reset via FNSTSW AX, FRSTOR, then pop both values.
        code = ('d9 e8 d9 ee dd 36 00 08 df e0 a3 5e 08 dd 26 00 08 '
                'df 1e 60 08 df 1e 62 08')
        result = self.guest(code, count=100)
        self.assertEqual(struct.unpack_from('<HHH', result), (0x3ff, 0x3000, 0x1fff))
        self.assertEqual(struct.unpack_from('<HHH', result, 94), (0, 0, 1))

    def test_segment_override_and_wrap(self):
        # ES=DS+1000h. Write 1.0 at ES:fffe, then load through ES:[bx+si-2].
        # The upper two bytes must wrap to ES:0000.
        code = ('8c d8 05 00 10 8e c0 d9 e8 26 d9 1e fe ff 26 a1 00 00 a3 00 08 '
                '31 db 31 f6 26 d9 40 fe df 1e 02 08')
        self.assertEqual(self.guest(code, count=4), struct.pack('<HH', 0x3f80, 1))

    def test_comparison_and_stack_fault(self):
        # Compare 0 with 1, pop both, underflow, clear exceptions.
        code = ('d9 e8 d9 ee de d9 df e0 a3 00 08 d9 c0 df e0 a3 02 08 db e2 df e0 a3 04 08')
        a, b, c = struct.unpack('<HHH', self.guest(code, count=6))
        self.assertEqual((a & 0x7f00, b & 0x241, c & 0x7f), (0x100, 0x41, 0))

    def test_transcendentals_and_remainder(self):
        # sqrt(9), 2^1 - 1, log2(8), then 10 % 3 and quotient bits.
        code = ('df 06 00 05 d9 fa df 1e 00 08 d9 e8 d9 f0 df 1e 02 08 '
                'd9 e8 df 06 02 05 d9 f1 df 1e 04 08 '
                'df 06 04 05 df 06 06 05 d9 f8 df e0 a3 08 08 df 1e 06 08')
        result = self.guest(code, struct.pack('<hhhh', 9, 8, 3, 10), 10)
        a, b, c, r, sw = struct.unpack('<5H', result)
        self.assertEqual((a, b, c, r, sw & 0x4700), (3, 1, 3, 1, 0x4200))

    def test_busy_poll(self):
        # FNSTSW memory samples BUSY without waiting. Repeat to ensure that
        # the first poll did not drain the operation, then synchronize.
        code = ('d9 e8 d9 fa dd 3e 00 08 dd 3e 02 08 9b dd 3e 04 08')
        words = struct.unpack('<3H', self.guest(code, count=6))
        self.assertEqual([w & 0x8000 for w in words], [0x8000, 0x8000, 0])


    # Point INT 2 (NMI, the PC's 8087 interrupt) at a handler at 0520 that
    # stores the status word at 0810, clears the exceptions and counts at 0812.
    NMI = '31 c0 8e c0 26 c7 06 08 00 20 05 26 8c 0e 0a 00 '
    HANDLER = bytes.fromhex('dd 3e 10 08 db e2 ff 06 12 08 cf')
    # 1.5 * 2^16383, whose square overflows even the extended range.
    HUGE = struct.pack('<QH', 0xc000000000000000, 0x7ffe)

    def nmi_guest(self, code, cw, data=b'', count=20):
        data = struct.pack('<H', cw) + data
        return self.guest(self.NMI + code, data.ljust(0x20, b'\0') + self.HANDLER, count)

    def test_unmasked_zero_divide_interrupts(self):
        # IEM=0: FLDCW, 1/0 raises INT before WAIT and leaves the stack alone.
        code = 'd9 2e 00 05 d9 e8 d9 ee d8 f9 9b dd 1e 00 08 9b'
        value, _, sw, n = struct.unpack('<dQHH', self.nmi_guest(code, 0x037b))
        self.assertEqual((value, sw & 0xff, n), (0.0, 0x84, 1))

    def test_interrupt_disabled_holds_busy_until_wait(self):
        # IEM=1: IR and BUSY stay set without an interrupt; WAIT forces INT.
        code = ('d9 2e 00 05 d9 e8 d9 ee d8 f9 dd 3e 14 08 a1 12 08 a3 16 08 '
                '9b dd 3e 18 08')
        result = self.nmi_guest(code, 0x03fb, count=26)
        handled, n, polled, before, after = struct.unpack_from('<5H', result, 16)
        self.assertEqual((handled & 0xff, n, polled & 0x80ff, before, after & 0x80ff),
                         (0x84, 1, 0x8084, 0, 0))

    def test_clear_exceptions_cancels_request(self):
        code = 'd9 2e 00 05 d9 e8 d9 ee d8 f9 db e2 dd 3e 14 08 9b'
        polled, = struct.unpack_from('<H', self.nmi_guest(code, 0x03fb, count=22), 20)
        n, = struct.unpack_from('<H', self.nmi_guest(code, 0x03fb), 18)
        self.assertEqual((polled & 0x80ff, n), (0, 0))

    def test_unmasked_overflow_wraps_register_exponent(self):
        # The register keeps the significand with the exponent less 24576.
        code = 'd9 2e 00 05 db 2e 02 05 d8 c8 9b db 3e 00 08 9b'
        sig, exp, sw, n = struct.unpack('<QH6xHH', self.nmi_guest(code, 0x0377, self.HUGE))
        self.assertEqual((sig, exp, sw & 0xff, n),
                         (0x9000000000000000, 32767 + 16383 - 24576, 0x88, 1))

    def test_unmasked_overflow_skips_store_and_pop(self):
        code = 'd9 2e 00 05 db 2e 02 05 d9 1e 20 08 9b db 3e 00 08 9b'
        result = self.nmi_guest(code, 0x0377, self.HUGE, count=0x24)
        sw, n = struct.unpack_from('<HH', result, 16)
        self.assertEqual((result[:10], result[0x20:], sw & 0x8f, (sw >> 11) & 7, n),
                         (self.HUGE, bytes(4), 0x88, 7, 1))

    def test_projective_infinity(self):
        # FNINIT selects projective closure; FLDCW 13FF selects affine.
        inf = struct.pack('<fH', float('inf'), 0x13ff)
        compare = 'd9 06 00 05 d9 e8 de d9 df e0 a3 00 08 d9 1e 02 08'
        test = 'd9 06 00 05 d9 e4 df e0 a3 00 08 d9 1e 02 08'
        add = 'd9 06 00 05 d9 06 00 05 de c1 df e0 a3 00 08 d9 1e 02 08'
        root = 'd9 06 00 05 d9 fa df e0 a3 00 08 d9 1e 02 08'
        for code, projective, affine in [
                (compare, 0x4501, 0x0100),  # not comparable, or 1 < inf
                (test, 0x4501, 0),
                (add, (1, 0xffc00000), (0, 0x7f800000)),
                (root, (1, 0xffc00000), (0, 0x7f800000))]:
            for mode, expected in (('', projective), ('d9 2e 04 05 ', affine)):
                with self.subTest(code=code, mode=mode):
                    sw, value = struct.unpack('<HI', self.guest('db e3 ' + mode + code, inf, 6))
                    got = sw & 0x4701 if code in (compare, test) else (sw & 1, value)
                    self.assertEqual(got, expected)

class TimingTests(unittest.TestCase):
    def cycles(self, code, step=False, enabled=True):
        # Two initialized operands and an idle coprocessor before the test.
        with tempfile.TemporaryDirectory() as tmp:
            binary = bytes.fromhex('d9 e8 d9 e8 9b ' + code + ' b8 00 4c cd 21')
            (Path(tmp) / 'TIME.COM').write_bytes(binary)
            args = ['-p', '-x']
            if step:
                args.append('-j')
            if enabled:
                args.append('-87')
            r = run_dos(tmp, *args, 'TIME.COM')
            self.assertEqual(r.returncode, 0, r.stdout)
            match = re.search(rb'8086 cycles:\s*([0-9,]+)', r.stdout)
            self.assertIsNotNone(match, r.stdout)
            return int(match.group(1).replace(b',', b''))

    def test_instruction_times(self):
        base = self.cycles('')
        for code, clocks in [
                ('d8 c1', 85), ('d8 c9', 97), ('d8 f1', 198), ('d9 fa', 183),
                ('d9 eb d8 c8', 19 + 138),  # pi * pi uses the long path
                ('d9 f1', 950), ('d9 06 00 05', 6 + 43), ('dd 06 00 05', 6 + 46),
                ('d9 16 00 05', 6 + 87), ('dd 36 00 05', 6 + 210),
                ('d8 e1', 85), ('d8 e9', 87), ('dc e1', 87), ('dc e9', 85),  # FSUB/FSUBR
                # Odd addresses cost two more bus cycles, or one for word operands.
                ('d9 06 01 05', 6 + 43 + 8), ('df 06 01 05', 6 + 50 + 4),
                ('d9 2e 01 05', 12 + 6 + 3),  # CPU-bound: ESC with a dummy read
                ('d9 3e 01 05', 6 + 15 + 8 + 3), ('dd 36 01 05', 6 + 210 + 8),
                ('dd 26 01 05', 6 + 210 + 8)]:
            with self.subTest(code=code):
                self.assertEqual(self.cycles(code + ' 9b') - base, clocks)

    def test_overlap_and_serialization(self):
        base = self.cycles('')
        self.assertEqual(self.cycles('9b') - base, 3)
        self.assertEqual(self.cycles('d9 fa') - base, 2)  # ESC only, no final wait
        self.assertEqual(self.cycles('d9 fa 9b 9b') - base, 183 + 3)
        self.assertEqual(self.cycles('d9 fa ' + '90 ' * 20 + '9b') - base, 183)
        self.assertEqual(self.cycles('d9 fa ' + '90 ' * 70 + '9b') - base, 2 + 70 * 3 + 3)
        self.assertEqual(self.cycles('d9 fa d8 c1 9b') - base, 183 + 85)
        self.assertEqual(self.cycles('d9 fa 90 d8 c1 9b', step=True) -
                         self.cycles('', step=True), 183 + 85)

    def test_slice_boundaries(self):
        # The default 2000-cycle quantum ends inside this series.
        for step in (False, True):
            self.assertEqual(self.cycles('d9 fa ' * 30 + '9b', step) -
                             self.cycles('', step), 30 * 183)

    def test_cpu_times(self):
        # Intel's 8086 table for even addresses, plus effective address time.
        base = self.cycles('', enabled=False)
        for code, clocks in [
                ('90', 3), ('50 58', 11 + 8), ('01 d8', 3), ('03 07', 9 + 5),
                ('01 07', 16 + 5), ('83 c0 01', 4), ('83 07 01', 17 + 5), ('83 3f 01', 10 + 5),
                ('8b 00', 8 + 7), ('8b 01', 8 + 8), ('8b 40 02', 8 + 11), ('8b 06 00 05', 8 + 6),
                ('26 8b 07', 2 + 8 + 5), ('a1 00 05', 10), ('8d 40 02', 2 + 11),
                ('f7 27', 139 + 5), ('ff 07', 15 + 5), ('ff 37 8f 07', 16 + 5 + 17 + 5),
                ('9c 9d', 10 + 8), ('e8 00 00 58', 19 + 8)]:
            with self.subTest(code=code):
                self.assertEqual(self.cycles('bb 00 05 31 f6 31 ff ' + code, enabled=False) -
                                 self.cycles('bb 00 05 31 f6 31 ff', enabled=False), clocks)

    def test_disabled_timing(self):
        self.assertEqual(self.cycles('d9 fa 9b', enabled=False) -
                         self.cycles('', enabled=False), 1 + 4)


class CompilerTests(unittest.TestCase):
    def compiler(self, name):
        source = COMPILERS / name
        if not source.is_dir():
            self.skipTest('Missing sibling dos_compilers/' + name)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        folder = Path(tmp.name) / 'compiler'
        shutil.copytree(source, folder)
        return folder

    def build(self, folder, *args):
        r = run_dos(folder, *args)
        self.assertEqual(r.returncode, 0, r.stdout)

    def check_matrix(self, folder, commands):
        for name in ('MM.EXE', 'MM.OBJ'):
            if (folder / name).exists():
                (folder / name).unlink()
        for args in commands:
            self.build(folder, *args)
        self.assertTrue((folder / 'MM.EXE').is_file())
        r = run_dos(folder, '-87', 'MM.EXE')
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertRegex(r.stdout, rb'\b465880(?:\.0+)?\s')

    def test_turbo_c(self):
        self.check_matrix(self.compiler('Borland Turbo C v2'),
                          [('tcc', '-f87', '-ms', '-Iinclude', '-Llib', 'MM.C')])

    def test_intel_c(self):
        self.check_matrix(self.compiler('Intel iC-86 Compiler v4.5'), [
            ('-e::include:=inc', 'ic86', 'MM.C', 'small', 'optimize(3)', 'mod86',
             'diagnostic(', '2', ')', 'define', '(INTELC)'),
            ('link86', r'libs\cstdoss.obj,MM.obj,c:\libs\cdoss.lib,u\cel87.lib,u\8087.lib,libs\clib87.lib',
             'TO', 'MM.EXE', 'exe')])

    def test_turbo_pascal(self):
        folder = self.compiler('Borland Turbo Pascal v7') / 'BIN'
        # Turbo Pascal's six-byte Real uses software even with $N+.
        source = folder / 'MM.PAS'
        source.write_bytes(b'{$N+,E-}\r\n' + source.read_bytes().replace(b'of real', b'of double')
                           .replace(b'Summ: real', b'Summ: double'))
        self.check_matrix(folder, [('TPC.EXE', 'MM.PAS', '-$S-')])

    def check_modes(self, folder, *program):
        for flags, expected in [((), b'fail'), (('-87',), b'pass')]:
            r = run_dos(folder, *flags, *program)
            self.assertEqual(r.returncode, 0, r.stdout)
            self.assertEqual(r.stdout.strip(), expected)

    def test_plm(self):
        folder = self.compiler('Intel PLM-83 v3.1')
        lib = COMPILERS / 'Intel iC-86 Compiler v4.5' / 'U' / '8087.LIB'
        if not lib.is_file():
            self.skipTest('Intel 8087.LIB unavailable')
        shutil.copyfile(lib, folder / '8087.LIB')
        (folder / 'FP.PLM').write_text("""fp: do;
$include(doslibs.inc)
declare (x, y, z) real;
x = 5.0;
y = 1.25;
z = x * y;
if (x = 5.0) and (z = 6.25) and (x / y = 4.0) then
    call dos_std_string_out( @( 'pass', 24h ) );
else
    call dos_std_string_out( @( 'fail', 24h ) );
call dos_exit(0);
end;
""")
        self.build(folder, 'PLM86', 'FP.PLM', 'OPTIMIZE(3)')
        self.build(folder, 'ASM86', 'DOSLIBS.ASM')
        self.build(folder, 'LINK86', 'FP.OBJ,DOSLIBS.OBJ,PLM86.LIB,8087.LIB', 'TO', 'FP.EXE', 'EXE')
        self.check_modes(folder, 'FP.EXE')

    def test_modula(self):
        for version in ('1', '1.1'):
            with self.subTest(version=version):
                folder = self.compiler('Logitech Modula-2 v' + version)
                if version == '1.1':
                    shutil.copyfile(folder / 'C87REALS.LNK', folder / 'REALS.LNK')
                (folder / 'FP.MOD').write_text("""MODULE fp;
FROM InOut IMPORT WriteString, WriteLn;
VAR x, y, z: REAL;
BEGIN
  x:=5.0; y:=1.25; z:=x*y;
  IF (x=5.0) AND (z=6.25) AND (x/y=4.0) THEN WriteString("pass") ELSE WriteString("fail") END;
  WriteLn
END fp.
""")
                self.build(folder, 'm2', 'comp', 'FP.MOD', '/S-', '/R-', '/T-')
                self.build(folder, 'm2', 'link', 'FP')
                self.check_modes(folder, 'm2', 'FP.LOD')


if __name__ == '__main__':
    unittest.main()
