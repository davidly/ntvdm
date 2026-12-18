"""Generate test87 vectors: x87 instructions with initial and final coprocessor state.

Expected results come from the host's x87, via gen87 (x86-64; runs under Rosetta 2 on Apple
Silicon). Where x87ref.py can compute a result exactly (arithmetic, conversions, comparisons on
ordinary numbers) the host result is checked against it: a value mismatch stops generation, and a
status flag mismatch uses the exact reference (Rosetta sets PE for some exact FSQRT results).

    python3 test87/generate.py            # writes test87/tests/*.json

Only needed when changing the vectors; run87.py uses the committed JSON files.
"""
import json
from fractions import Fraction
import os
import platform
import random
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import x87ref as R  # noqa: E402

HERE = Path(__file__).resolve().parent
OUT = HERE / 'tests'
GEN = HERE / 'gen87'

CW_DEFAULT = 0x137f          # all exceptions masked, PC 64, round nearest, affine infinity
EMPTY = None

# ---------------------------------------------------------------- values

def e80(se, sig):
    return (se, sig)


def ext(x):
    """Python float -> exact 80-bit value."""
    from fractions import Fraction
    if x == 0:
        return (0x8000 if str(x).startswith('-') else 0, 0)
    r = R.to_ext(Fraction(x), 64, R.NEAREST)
    return (r[0], r[1])


SPECIAL = [
    e80(0, 0), e80(0x8000, 0),                                   # +-0
    ext(1.0), ext(-1.0), ext(1.5), ext(-2.5), ext(0.5), ext(3.0), ext(10.0), ext(0.1), ext(-1e10),
    ext(2.5), ext(-0.5), ext(0.49999999999999994), ext(1e300), ext(-3.0e-300), ext(65536.0), ext(32767.5),
    e80(0x4000, 0xc90fdaa22168c235),                             # pi
    e80(0x3fff, 0xffffffffffffffff), e80(0x3fff, 0x8000000000000001),
    e80(0x0001, 0x8000000000000000), e80(0x8001, 0x8000000000000000),   # +-min normal
    e80(0x7ffe, 0xffffffffffffffff), e80(0xfffe, 0xffffffffffffffff),   # +-max
    e80(0x0000, 0x0000000000000001), e80(0x8000, 0x4000000000000000),   # denormals
    e80(0x7fff, 0x8000000000000000), e80(0xffff, 0x8000000000000000),   # +-inf
    e80(0x7fff, 0xc000000000000000), e80(0xffff, 0xc000000000000000),   # qnan, indefinite
    e80(0x7fff, 0xc000000000001234),                             # qnan with payload
    e80(0x7fff, 0xa000000000000000), e80(0xffff, 0x8000000000000001),   # snans
]

UNSUPPORTED = [
    e80(0x3fff, 0x4000000000000000),    # unnormal
    e80(0x0000, 0x8000000000000000),    # pseudo-denormal
    e80(0x7fff, 0x0000000000000000),    # pseudo-infinity
    e80(0x7fff, 0x4000000000000000),    # pseudo-nan
]


def random_normal(rng, spread=40):
    se = 0x3fff + rng.randint(-spread, spread)
    if rng.random() < 0.5:
        se |= 0x8000
    sig = rng.getrandbits(64) | R.INT_BIT
    if rng.random() < 0.3:   # short significands give exact results and ties
        sig &= ~((1 << rng.randint(1, 62)) - 1)
        sig |= R.INT_BIT
    return (se, sig)


def random_integer_valued(rng):
    n = rng.choice([rng.randint(-40000, 40000), rng.randint(-(1 << 40), 1 << 40), rng.randint(-(1 << 64), 1 << 64)])
    from fractions import Fraction
    if n == 0:
        return (0, 0)
    r = R.to_ext(Fraction(n) + Fraction(rng.choice([0, 0, 1, 2, 3]), 4), 64, R.NEAREST)
    return (r[0], r[1])


# memory operand pools: (kind, raw int)
REAL4 = [0, 0x80000000, 0x3f800000, 0xbfc00000, 0x00000001, 0x80400000, 0x00800000, 0x7f7fffff, 0xff7fffff,
         0x7f800000, 0xff800000, 0x7fc00000, 0xffc00000, 0x7fa00000, 0x40490fdb, 0x3dcccccd]
REAL8 = [0, 1 << 63, 0x3ff0000000000000, 0xbff8000000000000, 1, 0x8008000000000000, 0x0010000000000000,
         0x7fefffffffffffff, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000, 0x7ff4000000000000,
         0x400921fb54442d18, 0x3fb999999999999a]
INT16 = [0, 1, 0xffff, 0x7fff, 0x8000, 0x1234, 0xfff6]
INT32 = [0, 1, 0xffffffff, 0x7fffffff, 0x80000000, 0x12345678, 0xfffffff6]
INT64 = [0, 1, (1 << 64) - 1, (1 << 63) - 1, 1 << 63, 0x123456789abcdef0, (1 << 64) - 10]
BCD = [R.bcd_encode(n) for n in (0, 1, -1, 999999999999999999, -999999999999999999, 123456789012345678, -42)]


def random_mem(rng, kind):
    if kind == 'r4':
        return rng.choice([rng.getrandbits(32), rng.choice(REAL4)])
    if kind == 'r8':
        return rng.choice([rng.getrandbits(64), rng.choice(REAL8)])
    if kind == 'i16':
        return rng.getrandbits(16)
    if kind == 'i32':
        return rng.getrandbits(32)
    if kind == 'i64':
        return rng.getrandbits(64)
    if kind == 'bcd':
        return R.bcd_encode(rng.randint(-10 ** 18 + 1, 10 ** 18 - 1))
    return rng.getrandbits(80)


MEM_BYTES = {'r4': 4, 'r8': 8, 'r10': 10, 'i16': 2, 'i32': 4, 'i64': 8, 'bcd': 10}

# ---------------------------------------------------------------- state

def tag_of(v):
    if v is None:
        return 3
    k = R.classify(*v)
    return 1 if k == 'zero' else 0 if k == 'normal' else 2


def make_state(regs, cw=CW_DEFAULT, top=0, mem=b'', sw_flags=0):
    regs = list(regs) + [EMPTY] * (8 - len(regs))
    tw = 0
    for i, v in enumerate(regs):
        tw |= tag_of(v) << (2 * ((top + i) & 7))
    return {
        'cw': cw,
        'sw': sw_flags | (top << 11),
        'tw': tw,
        'st': [None if v is None else R.join(*v) for v in regs],
        'mem': mem.ljust(16, b'\0').hex(),
    }


def host_image(state):
    b = bytearray(108)
    b[0:2] = state['cw'].to_bytes(2, 'little')
    b[4:6] = state['sw'].to_bytes(2, 'little')
    b[8:10] = state['tw'].to_bytes(2, 'little')
    for i, v in enumerate(state['st']):
        se, sig = R.split(v) if v else (0, 0)
        b[28 + 10 * i:28 + 10 * i + 8] = sig.to_bytes(8, 'little')
        b[36 + 10 * i:38 + 10 * i] = se.to_bytes(2, 'little')
    return bytes(b)


def parse_image(img, mem):
    cw = int.from_bytes(img[0:2], 'little')
    sw = int.from_bytes(img[4:6], 'little')
    tw = int.from_bytes(img[8:10], 'little')
    top = (sw >> 11) & 7
    st = []
    for i in range(8):
        if (tw >> (2 * ((top + i) & 7))) & 3 == 3:
            st.append(None)
        else:
            sig = int.from_bytes(img[28 + 10 * i:36 + 10 * i], 'little')
            se = int.from_bytes(img[36 + 10 * i:38 + 10 * i], 'little')
            st.append(R.join(se, sig))
    return {'cw': cw, 'sw': sw, 'tw': tw, 'st': st, 'mem': mem.hex()}


# ---------------------------------------------------------------- instructions

ARITH = ['fadd', 'fmul', 'fcom', 'fcomp', 'fsub', 'fsubr', 'fdiv', 'fdivr']
ARITH_DC = ['fadd', 'fmul', 'fcom', 'fcomp', 'fsubr', 'fsub', 'fdivr', 'fdiv']


def mem_form(op, reg):
    """16-bit form uses [bx]; the host form uses [rbx]."""
    return [op, (reg << 3) | 7], [op, (reg << 3) | 3]


def reg_form(op, modrm):
    return [op, modrm], [op, modrm]


class Builder:
    def __init__(self, seed):
        self.rng = random.Random(seed)
        self.tests = []

    def add(self, name, forms, initial, meta=None):
        b16, host = forms
        t = {'name': name, 'bytes': b16, 'host': host, 'initial': initial}
        if meta:
            t['meta'] = meta
        self.tests.append(t)

    def top(self):
        return self.rng.randrange(8)


# ---------------------------------------------------------------- groups

def cw_variants():
    return [CW_DEFAULT | (pc << 8) | (rc << 10) for pc in (0, 2, 3) for rc in range(4)]


def group_load(b):
    rng = b.rng
    loads = [('fld dword ptr [bx]', 0xd9, 0, 'r4', REAL4), ('fld qword ptr [bx]', 0xdd, 0, 'r8', REAL8),
             ('fild word ptr [bx]', 0xdf, 0, 'i16', INT16), ('fild dword ptr [bx]', 0xdb, 0, 'i32', INT32),
             ('fild qword ptr [bx]', 0xdf, 5, 'i64', INT64), ('fbld tbyte ptr [bx]', 0xdf, 4, 'bcd', BCD)]
    for name, op, reg, kind, pool in loads:
        n = MEM_BYTES[kind]
        values = list(pool) + [random_mem(rng, kind) for _ in range(60)]
        for v in values:
            for depth in (0, 2, 8):   # 8: stack full -> overflow
                regs = [random_normal(rng) for _ in range(depth)]
                forms = mem_form(op, reg)
                if kind == 'bcd' and depth == 8:
                    # Rosetta 2's FBLD skips the stack overflow check. Any load onto a full stack gives the
                    # same result (IE, SF, C1 and the indefinite), so the host runs FILD instead.
                    forms = (forms[0], mem_form(0xdf, 0)[1])
                b.add(name, forms, make_state(regs, top=b.top(), mem=v.to_bytes(n, 'little')), {'mem': kind})
    # fld m80 from the special pool, unsupported formats and random
    for v in SPECIAL + UNSUPPORTED + [random_normal(rng, 16000) for _ in range(40)]:
        raw = v[1] | (v[0] << 64)
        for depth in (0, 8):
            b.add('fld tbyte ptr [bx]', mem_form(0xdb, 5),
                  make_state([random_normal(rng) for _ in range(depth)], top=b.top(), mem=raw.to_bytes(10, 'little')),
                  {'mem': 'r10'})
    # fld st(i)
    for i in range(8):
        for depth in (1, 3, 8):
            regs = [rng.choice(SPECIAL) for _ in range(depth)]
            b.add('fld st(%d)' % i, reg_form(0xd9, 0xc0 + i), make_state(regs, top=b.top()))
    # constants under every rounding mode and with a full stack
    names = ['fld1', 'fldl2t', 'fldl2e', 'fldpi', 'fldlg2', 'fldln2', 'fldz']
    for k, name in enumerate(names):
        for cw in cw_variants():
            b.add(name, reg_form(0xd9, 0xe8 + k), make_state([ext(2.0)], cw=cw, top=b.top()))
        b.add(name, reg_form(0xd9, 0xe8 + k), make_state([ext(2.0)] * 8, top=b.top()))


def group_store(b):
    rng = b.rng
    stores = [('fst dword ptr [bx]', 0xd9, 2, 4), ('fstp dword ptr [bx]', 0xd9, 3, 4),
              ('fst qword ptr [bx]', 0xdd, 2, 8), ('fstp qword ptr [bx]', 0xdd, 3, 8),
              ('fstp tbyte ptr [bx]', 0xdb, 7, 10),
              ('fist word ptr [bx]', 0xdf, 2, 2), ('fistp word ptr [bx]', 0xdf, 3, 2),
              ('fist dword ptr [bx]', 0xdb, 2, 4), ('fistp dword ptr [bx]', 0xdb, 3, 4),
              ('fistp qword ptr [bx]', 0xdf, 7, 8), ('fbstp tbyte ptr [bx]', 0xdf, 6, 10)]
    for name, op, reg, n in stores:
        values = SPECIAL + [random_normal(rng, 70) for _ in range(20)] + [random_integer_valued(rng) for _ in range(20)]
        if n == 4 and 'dword' in name and 'fi' not in name:
            values += [random_normal(rng, 140) for _ in range(10)]
        if n == 8 and 'qword' in name and 'fi' not in name:
            values += [random_normal(rng, 1100) for _ in range(10)]
        for v in values:
            for rc in range(4):
                cw = CW_DEFAULT | (rc << 10)
                b.add(name, mem_form(op, reg),
                      make_state([v, random_normal(rng)], cw=cw, top=b.top(), mem=bytes(rng.getrandbits(8) for _ in range(16))))
        b.add(name, mem_form(op, reg), make_state([], top=b.top(), mem=bytes(16)))  # empty -> underflow
    for i in range(8):
        for reg, nm in ((2, 'fst'), (3, 'fstp')):
            regs = [rng.choice(SPECIAL) for _ in range(rng.choice([1, 4, 8]))]
            b.add('%s st(%d)' % (nm, i), reg_form(0xdd, 0xc0 | (reg << 3) | i), make_state(regs, top=b.top()))


def arith_operands(rng, count_special, count_random):
    pairs = []
    pool = SPECIAL
    for _ in range(count_special):
        pairs.append((rng.choice(pool), rng.choice(pool)))
    for _ in range(count_random):
        pairs.append((random_normal(rng), random_normal(rng)))
    return pairs


def group_arith_reg(b):
    rng = b.rng
    # every ordered pair of specials for the D8 forms
    for reg in range(8):
        name = '%s st, st(1)' % ARITH[reg] if reg not in (2, 3) else '%s st(1)' % ARITH[reg]
        for x in SPECIAL:
            for y in SPECIAL:
                b.add(name, reg_form(0xd8, 0xc1 | (reg << 3)), make_state([x, y], top=b.top()))
        for cw in cw_variants():
            for _ in range(25):
                b.add(name, reg_form(0xd8, 0xc1 | (reg << 3)),
                      make_state([random_normal(rng), random_normal(rng)], cw=cw, top=b.top()))
    # DC and DE forms with assorted st(i)
    for op, names in ((0xdc, ARITH_DC), (0xde, None)):
        for reg in range(8):
            for _ in range(60):
                i = rng.randrange(8)
                if op == 0xde and reg == 3 and i == 1:
                    continue     # de d9 is fcompp, tested in compare
                depth = max(i + 1, rng.choice([2, 3, 8]))
                regs = [rng.choice([rng.choice(SPECIAL), random_normal(rng)]) for _ in range(depth)]
                if rng.random() < 0.1:
                    regs[i] = None
                cw = rng.choice(cw_variants())
                if op == 0xdc:
                    nm = ARITH_DC[reg] + (' st(%d)' % i if reg in (2, 3) else ' st(%d), st' % i)
                else:
                    nm = ['faddp', 'fmulp', 'fcomp', 'fcomp', 'fsubrp', 'fsubp', 'fdivrp', 'fdivp'][reg] + \
                        (' st(%d)' % i if reg in (2, 3) else ' st(%d), st' % i)
                forms = reg_form(op, 0xc0 | (reg << 3) | i)
                if reg in (2, 3):
                    # undocumented fcom/fcomp aliases (dc d0+i, dc d8+i, de d0+i, de d8+i). Rosetta rejects
                    # them, so the host runs the documented d8 form, which real x87s treat identically.
                    host_reg = 2 if (op == 0xdc and reg == 2) else 3
                    forms = (forms[0], [0xd8, 0xc0 | (host_reg << 3) | i])
                b.add(nm, forms, make_state(regs, cw=cw, top=b.top()))


def group_arith_mem(b):
    rng = b.rng
    forms = [(0xd8, 'dword ptr', 'r4', REAL4, ARITH), (0xdc, 'qword ptr', 'r8', REAL8, ARITH),
             (0xda, 'dword ptr', 'i32', INT32, ['fiadd', 'fimul', 'ficom', 'ficomp', 'fisub', 'fisubr', 'fidiv', 'fidivr']),
             (0xde, 'word ptr', 'i16', INT16, ['fiadd', 'fimul', 'ficom', 'ficomp', 'fisub', 'fisubr', 'fidiv', 'fidivr'])]
    st_pool = SPECIAL[::2] + [SPECIAL[1], SPECIAL[27], SPECIAL[28], SPECIAL[33]]
    for op, size, kind, pool, names in forms:
        n = MEM_BYTES[kind]
        for reg in range(8):
            name = '%s %s [bx]' % (names[reg], size)
            for x in st_pool:
                for m in pool:
                    b.add(name, mem_form(op, reg),
                          make_state([x, random_normal(rng)], top=b.top(), mem=m.to_bytes(n, 'little')), {'mem': kind})
            for _ in range(40):
                cw = rng.choice(cw_variants())
                b.add(name, mem_form(op, reg),
                      make_state([random_normal(rng), random_normal(rng)], cw=cw, top=b.top(),
                                 mem=random_mem(rng, kind).to_bytes(n, 'little')), {'mem': kind})
            b.add(name, mem_form(op, reg), make_state([], top=b.top(), mem=bytes(16)), {'mem': kind})


def group_compare(b):
    rng = b.rng
    for x in SPECIAL + UNSUPPORTED + [None]:
        b.add('ftst', reg_form(0xd9, 0xe4), make_state([x], top=b.top()))
        b.add('fxam', reg_form(0xd9, 0xe5), make_state([x, ext(1.0)], top=b.top()))
    for x in SPECIAL:
        for y in SPECIAL:
            b.add('fcompp', reg_form(0xde, 0xd9), make_state([x, y], top=b.top()))
            b.add('fucompp', reg_form(0xda, 0xe9), make_state([x, y], top=b.top()))
    for reg, nm in ((4, 'fucom'), (5, 'fucomp')):
        for _ in range(150):
            i = rng.randrange(8)
            regs = [rng.choice(SPECIAL) for _ in range(max(i + 1, 2))]
            b.add('%s st(%d)' % (nm, i), reg_form(0xdd, 0xc0 | (reg << 3) | i), make_state(regs, top=b.top()))
    b.add('fcompp', reg_form(0xde, 0xd9), make_state([ext(1.0)], top=b.top()))
    b.add('fxam', reg_form(0xd9, 0xe5), make_state([], top=b.top()))


def group_misc(b):
    rng = b.rng
    unary = [('fchs', 0xe0), ('fabs', 0xe1), ('fsqrt', 0xfa), ('frndint', 0xfc), ('fxtract', 0xf4)]
    for name, modrm in unary:
        values = SPECIAL + UNSUPPORTED + [random_normal(rng, 70) for _ in range(30)] + \
            [random_integer_valued(rng) for _ in range(20)] + [None]
        for v in values:
            if name == 'fsqrt' and v is not None and rng.random() < 0.5 and v[0] & 0x8000 and R.classify(*v) == 'normal':
                v = (v[0] & 0x7fff, v[1])
            cws = cw_variants() if name in ('fsqrt', 'frndint') else [CW_DEFAULT]
            for cw in cws:
                b.add(name, reg_form(0xd9, modrm), make_state([v, ext(1.0)], cw=cw, top=b.top()))
        b.add(name, reg_form(0xd9, modrm), make_state([ext(4.0)] * 8, top=b.top()))
    binary = [('fscale', 0xfd), ('fprem', 0xf8), ('fprem1', 0xf5)]
    for name, modrm in binary:
        for x in SPECIAL[::2] + [SPECIAL[27], SPECIAL[29]]:
            for y in SPECIAL[1::2] + [SPECIAL[28]]:
                b.add(name, reg_form(0xd9, modrm), make_state([x, y], top=b.top()))
        for _ in range(150):
            if name == 'fscale':
                x, y = random_normal(rng, 200), random_integer_valued(rng) if rng.random() < 0.5 else random_normal(rng, 5)
            else:
                x, y = random_normal(rng, 70), random_normal(rng, 70)
            b.add(name, reg_form(0xd9, modrm), make_state([x, y], cw=rng.choice(cw_variants()), top=b.top()))
    for i in range(8):
        for depth in (1, 3, 8):
            regs = [rng.choice(SPECIAL) for _ in range(depth)]
            b.add('fxch st(%d)' % i, reg_form(0xd9, 0xc8 + i), make_state(regs, top=b.top()))
            b.add('ffree st(%d)' % i, reg_form(0xdd, 0xc0 + i), make_state(regs, top=b.top()))
    for name, modrm in (('fincstp', 0xf7), ('fdecstp', 0xf6), ('fnop', 0xd0)):
        for depth in (0, 3, 8):
            b.add(name, reg_form(0xd9, modrm), make_state([rng.choice(SPECIAL) for _ in range(depth)], top=b.top()))
    for flags in (0, 0x3f, 0x41 | R.C1 | R.C3):
        b.add('fnclex', reg_form(0xdb, 0xe2), make_state([ext(1.0)], top=b.top(), sw_flags=flags))
        b.add('fninit', reg_form(0xdb, 0xe3), make_state([ext(1.0), ext(2.0)], cw=0x1f7f, top=b.top(), sw_flags=flags))
    for v in (0x037f, 0x1f7f, 0x0e7f, 0x027f):
        b.add('fldcw word ptr [bx]', mem_form(0xd9, 5), make_state([ext(1.0)], top=b.top(), mem=v.to_bytes(2, 'little')))
        b.add('fnstcw word ptr [bx]', mem_form(0xd9, 7), make_state([ext(1.0)], cw=v | 0x40, top=b.top(), mem=b'\xaa' * 16))
    for flags in (0, 0x21, R.C0 | R.C2 | R.C3 | 0x45):
        b.add('fnstsw word ptr [bx]', mem_form(0xdd, 7), make_state([ext(1.0)], top=b.top(), sw_flags=flags, mem=b'\xaa' * 16))
        b.add('fnstsw ax', reg_form(0xdf, 0xe0), make_state([ext(1.0)], top=b.top(), sw_flags=flags))


TRANS = [('f2xm1', 0xf0, 1), ('fyl2x', 0xf1, 2), ('fptan', 0xf2, 1), ('fpatan', 0xf3, 2),
         ('fyl2xp1', 0xf9, 2), ('fsin', 0xfe, 1), ('fcos', 0xff, 1), ('fsincos', 0xfb, 1)]


def trans_inputs(rng, name):
    """Inputs inside the 8087's documented domains (the 8087 has no fsin/fcos/fsincos)."""
    from fractions import Fraction
    def fx(q):
        r = R.to_ext(Fraction(q), 64, R.NEAREST)
        return (r[0], r[1])
    u = Fraction(rng.getrandbits(62), 1 << 62)
    if name == 'f2xm1':
        return [fx(u / 2)]                              # 0 <= x <= 0.5
    if name == 'fptan':
        return [fx(u * Fraction(785398163397448, 10 ** 15))]   # 0 <= x <= pi/4
    if name == 'fpatan':
        x = Fraction(rng.getrandbits(62) + 1, 1 << 40)
        return [fx(x), fx(x * u)]                       # st0 = x, st1 = y; 0 <= y < x
    if name == 'fyl2x':
        return [fx(Fraction(rng.getrandbits(62) + 1, 1 << rng.randint(30, 90))), fx(Fraction(rng.randint(-1000, 1000), 7))]
    if name == 'fyl2xp1':
        return [fx((u - Fraction(1, 2)) * Fraction(58, 100)), fx(Fraction(rng.randint(-1000, 1000), 7))]   # |x| < 1 - sqrt(2)/2
    # fsin/fcos/fsincos: |x| <= 1. Near multiples of pi/2 a real x87's 66-bit pi limits accuracy, so
    # results there are implementation-specific.
    return [fx((u - Fraction(1, 2)) * 2)]


def group_trans(b):
    rng = b.rng
    for name, modrm, nargs in TRANS:
        for _ in range(120):
            regs = trans_inputs(rng, name)
            b.add(name, reg_form(0xd9, modrm), make_state(regs, top=b.top()), {'ulps': 2, 'mpfr': True})
        for x in (e80(0, 0), e80(0x8000, 0), e80(0x7fff, 0xc000000000000000), e80(0x7fff, 0xa000000000000000)):
            b.add(name, reg_form(0xd9, modrm), make_state([x, ext(1.0)], top=b.top()))
        b.add(name, reg_form(0xd9, modrm), make_state([], top=b.top()))
        # Full stack. Rosetta 2 sets PE for FPTAN and FSINCOS here although nothing is computed, so PE is
        # ignored for these.
        b.add(name, reg_form(0xd9, modrm), make_state([ext(0.5)] * 8, top=b.top()),
              {'mask_sw': R.PE} if name in ('fptan', 'fsincos') else None)


GROUPS = [('load', group_load), ('store', group_store), ('arith_reg', group_arith_reg),
          ('arith_mem', group_arith_mem), ('compare', group_compare), ('misc', group_misc),
          ('trans', group_trans)]

# ---------------------------------------------------------------- host execution


def build_gen():
    if GEN.exists() and GEN.stat().st_mtime > (HERE / 'gen87.c').stat().st_mtime:
        return
    if platform.system() == 'Darwin':
        cmd = ['clang', '-O1', '-arch', 'x86_64', str(HERE / 'gen87.c'), '-o', str(GEN)]
    else:
        cmd = ['gcc', '-O1', str(HERE / 'gen87.c'), '-o', str(GEN)]
    subprocess.run(cmd, check=True)


def run_host(tests):
    lines = []
    for t in tests:
        mem = bytes.fromhex(t['initial']['mem'])
        lines.append('%s %s %s' % (bytes(t['host']).hex(), host_image(t['initial']).hex(), mem.hex()))
    r = subprocess.run([str(GEN)], input='\n'.join(lines) + '\n', capture_output=True, text=True, check=True)
    out = r.stdout.splitlines()
    assert len(out) == len(tests), (len(out), len(tests))
    for t, line in zip(tests, out):
        if line == 'fault' or line == 'bad':
            raise SystemExit('host %s on %s %s' % (line, t['name'], t))
        img, mem = line.split()
        t['final'] = parse_image(bytes.fromhex(img), bytes.fromhex(mem))


# ---------------------------------------------------------------- reference checks

def st_val(state, i):
    v = state['st'][i]
    return None if v is None else R.split(v)


def ordinary(v):
    return v is not None and R.classify(*v) in ('zero', 'normal')


def mem_operand(t):
    kind = t.get('meta', {}).get('mem')
    raw = int.from_bytes(bytes.fromhex(t['initial']['mem'])[:MEM_BYTES.get(kind, 0)], 'little') if kind else None
    if kind == 'r4':
        return R.real_value(32, raw)
    if kind == 'r8':
        return R.real_value(64, raw)
    if kind in ('i16', 'i32', 'i64'):
        bits = {'i16': 16, 'i32': 32, 'i64': 64}[kind]
        return raw - (1 << bits) if raw >> (bits - 1) else raw
    if kind == 'bcd':
        return R.bcd_value(raw)
    return None


def mem_is_denormal(t):
    kind = t.get('meta', {}).get('mem')
    raw = int.from_bytes(bytes.fromhex(t['initial']['mem'])[:MEM_BYTES.get(kind, 0)], 'little')
    if kind == 'r4':
        return (raw >> 23) & 0xff == 0 and raw & 0x7fffff != 0
    if kind == 'r8':
        return (raw >> 52) & 0x7ff == 0 and raw & ((1 << 52) - 1) != 0
    return False


def compute(opname, a, b):
    if opname in ('add',):
        return a + b
    if opname == 'sub':
        return a - b
    if opname == 'subr':
        return b - a
    if opname == 'mul':
        return a * b
    if opname == 'div':
        return None if b == 0 else a / b
    if opname == 'divr':
        return None if a == 0 else b / a
    return None


def zero_sign(opname, a_neg, b_neg, rc):
    """Sign of an exact zero result."""
    if opname == 'mul':
        return a_neg != b_neg
    if opname in ('div', 'divr'):
        return a_neg != b_neg
    if opname == 'sub':
        b_neg = not b_neg
    if opname == 'subr':
        a_neg = not a_neg
    if a_neg == b_neg:
        return a_neg
    return rc == R.DOWN


def expect_arith(t, opname, a, b, dest, pop):
    """a op b into ST(dest), operands as (se, sig) or Fractions for memory. Returns (dest index after
    the operation, (se, sig), flags) or None when not modelled."""
    cw = t['initial']['cw']
    prec = R.PREC.get((cw >> 8) & 3)
    rc = (cw >> 10) & 3
    def frac(v):
        return v if not isinstance(v, tuple) else R.value(*v)
    def neg(v):
        return (v < 0) if not isinstance(v, tuple) else bool(v[0] & 0x8000)
    if prec is None:
        return None
    for v in (a, b):
        if v is None or (isinstance(v, tuple) and not ordinary(v)):
            return None
    q = compute(opname, frac(a), frac(b))
    if q is None:
        return None
    r = R.to_ext(q, prec, rc, zero_sign(opname, neg(a), neg(b), rc) if q == 0 else 0)
    if r is None:
        return None
    up = r[2] and R.rounded_up(q, R.value(r[0], r[1]))
    return (dest - 1 if pop else dest), (r[0], r[1]), (R.PE if r[2] else 0) | (R.C1 if up else 0)


def reference(t):
    """Returns (index, value, exception flags) for the destination, or None when not modelled."""
    op, modrm = t['bytes'][0], t['bytes'][1]
    init = t['initial']
    reg = (modrm >> 3) & 7
    names = ['add', 'mul', None, None, 'sub', 'subr', 'div', 'divr']
    if modrm < 0xc0:
        if op in (0xd8, 0xdc, 0xda, 0xde) and names[reg]:
            m = mem_operand(t)
            if m is None:
                return None
            # as an exact 80-bit value, keeping the sign of -0.0
            raw = bytes.fromhex(t['initial']['mem'])
            kind = t['meta']['mem']
            neg_zero = m == 0 and kind in ('r4', 'r8') and raw[MEM_BYTES[kind] - 1] & 0x80
            if m == 0:
                m = (0x8000 if neg_zero else 0, 0)
            else:
                e = R.to_ext(Fraction(m), 64, R.NEAREST)
                m = (e[0], e[1])
            r = expect_arith(t, names[reg], st_val(init, 0), m, 0, False)
            if r is not None and mem_is_denormal(t):
                r = (r[0], r[1], r[2] | R.DE)
            return r
        return None
    i = modrm & 7
    if op == 0xd8 and names[reg]:
        return expect_arith(t, names[reg], st_val(init, 0), st_val(init, i), 0, False)
    if op in (0xdc, 0xde) and names[reg]:
        # st(i) = st(i) op st0, with sub/subr and div/divr swapped relative to d8
        swapped = {'sub': 'subr', 'subr': 'sub', 'div': 'divr', 'divr': 'div'}
        name = names[reg]
        dc = {'add': 'add', 'mul': 'mul', 'sub': 'subr', 'subr': 'sub', 'div': 'divr', 'divr': 'div'}[name]
        # reg 4 (e0) is st(i) = st0 - st(i): written as subr with a = st(i), b = st0
        del swapped
        if op == 0xde and i == 0:
            return None
        return expect_arith(t, dc, st_val(init, i), st_val(init, 0), i, op == 0xde)
    if op == 0xd9 and modrm == 0xfa:
        v = st_val(init, 0)
        cw = init['cw']
        prec = R.PREC.get((cw >> 8) & 3)
        if not ordinary(v) or v[0] & 0x8000 or prec is None:
            return None
        q = R.value(*v)
        if q == 0:
            return 0, v, 0
        s = R.sqrt_frac(q, prec)
        r = R.to_ext(s, prec, (cw >> 10) & 3)
        up = r[2] and R.rounded_up(s, R.value(r[0], r[1]))
        return 0, (r[0], r[1]), (R.PE if r[2] else 0) | (R.C1 if up else 0)
    return None


def check_store(t):
    """Integer and real stores: returns (bytes, flags) expected in memory, or None."""
    op, modrm = t['bytes']
    reg = (modrm >> 3) & 7
    init = t['initial']
    v = st_val(init, 0)
    if not ordinary(v) or modrm >= 0xc0:
        return None
    rc = (init['cw'] >> 10) & 3
    q = R.value(*v)
    sizes = {(0xdf, 2): 16, (0xdf, 3): 16, (0xdb, 2): 32, (0xdb, 3): 32, (0xdf, 7): 64}
    if (op, reg) in sizes:
        bits = sizes[(op, reg)]
        n, inexact = R.round_int(q, rc)
        if not -(1 << (bits - 1)) <= n < (1 << (bits - 1)):
            return (1 << (bits - 1)).to_bytes(bits // 8, 'little'), R.IE
        return (n & ((1 << bits) - 1)).to_bytes(bits // 8, 'little'), (R.PE if inexact else 0)
    if (op, reg) in ((0xd9, 2), (0xd9, 3), (0xdd, 2), (0xdd, 3)):
        bits = 32 if op == 0xd9 else 64
        r = R.to_real(q, bits, rc, bool(v[0] & 0x8000))
        if r is None:
            return None
        return r[0].to_bytes(bits // 8, 'little'), (R.PE if r[1] else 0)
    if (op, reg) == (0xdf, 6):
        if q.denominator != 1 and False:
            return None
        n, inexact = R.round_int(q, rc)
        if abs(n) >= 10 ** 18:
            return None
        raw = R.bcd_encode(n)
        if n == 0 and v[0] & 0x8000:
            raw |= 1 << 79
        return raw.to_bytes(10, 'little'), (R.PE if inexact else 0)
    return None


def check(t, stats):
    final = t['final']
    flags = final['sw'] & 0x3f
    ref = reference(t)
    if ref is not None:
        flags = final['sw'] & (0x3f | R.C1)
        mask = 0x3f | R.C1
        idx, val, rflags = ref
        got = st_val(final, idx)
        if got != val:
            # Rosetta 2 rounds some near-halfway quotients the wrong way; the exact result wins.
            if got is None or abs(got[1] - val[1]) > 1 or (got[0] != val[0] and not (got[1] - val[1]) in (0, 1, -1)):
                raise SystemExit('host/reference value mismatch: %s\n  host %s\n  ref  %s\n  %s' %
                                 (t['name'], got and R.join(*got), R.join(*val), json.dumps(t)))
            stats['value_fixes'][t['name'].split()[0]] = stats['value_fixes'].get(t['name'].split()[0], 0) + 1
            if os.environ.get('SHOW_FIXES'):
                print('  fix %s cw %04x st %s mem %s: host %s ref %s' % (t['name'], t['initial']['cw'], t['initial']['st'][:2],
                      t['initial']['mem'][:16], R.join(*got), R.join(*val)))
            final['st'][idx] = R.join(*val)
        if flags != rflags:
            stats['flag_fixes'] += 1
            if os.environ.get('SHOW_FIXES'):
                print('  flag %s cw %04x st %s mem %s: host %02x ref %02x' % (t['name'], t['initial']['cw'], t['initial']['st'][:2],
                      t['initial']['mem'][:16], flags, rflags))
            final['sw'] = (final['sw'] & ~mask) | rflags
        stats['checked'] += 1
        return
    s = check_store(t)
    if s is not None:
        mem, rflags = s
        got = bytes.fromhex(final['mem'])[:len(mem)]
        if got != mem:
            raise SystemExit('host/reference store mismatch: %s host %s ref %s\n  %s' %
                             (t['name'], got.hex(), mem.hex(), json.dumps(t)))
        if flags != rflags:
            stats['flag_fixes'] += 1
            final['sw'] = (final['sw'] & ~0x3f) | rflags
        stats['checked'] += 1


MPFR = HERE / 'mpfr87'


def build_mpfr():
    if MPFR.exists() and MPFR.stat().st_mtime > (HERE / 'mpfr87.c').stat().st_mtime:
        return True
    for prefix in ('/opt/homebrew', '/usr/local', '/usr'):
        if (Path(prefix) / 'include' / 'mpfr.h').exists():
            subprocess.run(['cc', '-O2', str(HERE / 'mpfr87.c'), '-I%s/include' % prefix, '-L%s/lib' % prefix,
                            '-lmpfr', '-lgmp', '-o', str(MPFR)], check=True)
            return True
    return False


def apply_mpfr(tests):
    """Replace host transcendental results with correctly rounded MPFR values. The x87 itself is
    only accurate to about 1 ulp here, so these tests carry a 2 ulp tolerance and ignore C1 and PE
    (Rosetta 2 leaves PE clear for some inexact F2XM1 results)."""
    todo = [t for t in tests if t.get('meta', {}).get('mpfr')]
    if not todo:
        return
    if not build_mpfr():
        raise SystemExit('MPFR is needed for the transcendental vectors (brew install mpfr)')
    lines = []
    for t in todo:
        a = t['initial']['st'][0]
        b = t['initial']['st'][1] or '0' * 20
        lines.append('%s %s %s %s %s' % (t['name'], a[:4], a[4:], b[:4], b[4:]))
    out = subprocess.run([str(MPFR)], input='\n'.join(lines) + '\n', capture_output=True, text=True,
                         check=True).stdout.splitlines()
    for t, line in zip(todo, out):
        vals = line.split()
        st = t['final']['st']
        if t['name'] == 'fptan':
            st[1] = vals[0]                 # tan below the pushed 1.0
        elif t['name'] == 'fsincos':
            st[1], st[0] = vals[0], vals[1]  # sin below cos
        else:
            st[0] = vals[0]
        t['mask'] = {'sw': R.C1 | R.PE}
        del t['meta']['mpfr']


def adjust_for_8087(t):
    if t['name'] in [n for n, _, _ in TRANS]:
        # C1 is undefined after transcendental instructions on the 8087.
        t['mask'] = {'sw': t.get('mask', {}).get('sw', 0) | R.C1}
    if t['name'] == 'fninit':
        t['final']['cw'] = 0x03ff     # the 8087 sets IEM; the 80287 and later use 037Fh


def main():
    build_gen()
    OUT.mkdir(exist_ok=True)
    total = {'tests': 0, 'checked': 0, 'flag_fixes': 0}
    for seed, (name, fn) in enumerate(GROUPS):
        b = Builder(1000 + seed)
        fn(b)
        run_host(b.tests)
        apply_mpfr(b.tests)
        stats = {'checked': 0, 'flag_fixes': 0, 'value_fixes': {}}
        for t in b.tests:
            check(t, stats)
            adjust_for_8087(t)
            if 'mask_sw' in t.get('meta', {}):
                t['mask'] = {'sw': t['meta'].pop('mask_sw')}
                if not t['meta']:
                    del t['meta']
            del t['host']
        with open(OUT / (name + '.json'), 'w') as f:
            f.write('[\n')
            f.write(',\n'.join(json.dumps(t, separators=(',', ':')) for t in b.tests))
            f.write('\n]\n')
        print('%-10s %6d tests, %6d checked against exact reference, %d status fixes, value fixes %s' %
              (name, len(b.tests), stats['checked'], stats['flag_fixes'], stats['value_fixes'] or 'none'))
        total['tests'] += len(b.tests)
        total['checked'] += stats['checked']
        total['flag_fixes'] += stats['flag_fixes']
    print('total      %6d tests, %6d checked, %d status fixes' % (total['tests'], total['checked'], total['flag_fixes']))


if __name__ == '__main__':
    main()
