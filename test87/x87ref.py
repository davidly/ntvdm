"""Exact reference arithmetic for checking generated x87 vectors.

Independent of the host x87 and of ntvdm's x87.hxx: values are Python Fractions and
rounding is done here. Functions return None when the case is outside what they model
(denormal or special operands, out-of-range results); those vectors rely on the host only.
"""
from fractions import Fraction
from math import isqrt

BIAS = 16383
INT_BIT = 1 << 63
FRAC_MASK = INT_BIT - 1

# rounding control
NEAREST, DOWN, UP, ZERO = 0, 1, 2, 3
PREC = {0: 24, 2: 53, 3: 64}   # precision control field -> significand bits

# status word bits
IE, DE, ZE, OE, UE, PE, SF = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40
C0, C1, C2, C3 = 0x100, 0x200, 0x400, 0x4000


def split(v):
    """'3fff8000000000000000' -> (se, sig)."""
    return int(v[:4], 16), int(v[4:], 16)


def join(se, sig):
    return '%04x%016x' % (se, sig)


def classify(se, sig):
    exp = se & 0x7fff
    if exp == 0:
        if sig == 0:
            return 'zero'
        return 'denormal' if not sig & INT_BIT else 'pseudodenormal'
    if exp == 0x7fff:
        if not sig & INT_BIT:
            return 'unsupported'
        frac = sig & FRAC_MASK
        if frac == 0:
            return 'inf'
        return 'qnan' if frac >> 62 else 'snan'
    return 'normal' if sig & INT_BIT else 'unsupported'


def value(se, sig):
    exp = se & 0x7fff
    e = (1 if exp == 0 else exp) - BIAS - 63
    v = Fraction(sig) * (Fraction(2) ** e)
    return -v if se & 0x8000 else v


def is_finite_ok(se, sig):
    return classify(se, sig) in ('zero', 'normal')


def round_mag(a, prec, rc, negative):
    """Round |a| > 0 to prec significant bits. Returns (n, e, inexact) with a ~= n * 2**(e - prec + 1),
    n in [2**(prec-1), 2**prec)."""
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if Fraction(2) ** e > a:
        e -= 1
    if Fraction(2) ** (e + 1) <= a:
        e += 1
    scaled = a * (Fraction(2) ** (prec - 1 - e))
    n, rem = divmod(scaled.numerator, scaled.denominator)
    rem = Fraction(rem, scaled.denominator)
    inexact = rem != 0
    if inexact:
        if rc == NEAREST:
            if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and n & 1):
                n += 1
        elif rc == UP and not negative:
            n += 1
        elif rc == DOWN and negative:
            n += 1
    if n == 1 << prec:
        n >>= 1
        e += 1
    return n, e, inexact


def rounded_up(q, r):
    """True when the rounded magnitude r (a Fraction) is larger than the exact magnitude q: C1 after rounding."""
    return abs(r) > abs(q)


def to_ext(q, prec, rc, zero_sign=0):
    """Round an exact Fraction to an 80-bit register value. Returns (se, sig, inexact) or None
    if the result isn't a normal extended number (overflow, underflow or denormal)."""
    if q == 0:
        return (0x8000 if zero_sign else 0), 0, False
    neg = q < 0
    n, e, inexact = round_mag(abs(q), prec, rc, neg)
    biased = e + BIAS
    if biased < 1 or biased > 0x7ffe:
        return None
    return (biased | (0x8000 if neg else 0)), n << (64 - prec), inexact


def to_real(q, bits, rc, zero_sign=0):
    """Round to an IEEE real4 (bits=32) or real8 (bits=64) memory value. Returns (int, inexact) or
    None if the result is not a normal number in that format."""
    prec, ebits = (24, 8) if bits == 32 else (53, 11)
    bias = (1 << (ebits - 1)) - 1
    if q == 0:
        return ((1 << (bits - 1)) if zero_sign else 0), False
    neg = q < 0
    n, e, inexact = round_mag(abs(q), prec, rc, neg)
    biased = e + bias
    if biased < 1 or biased >= (1 << ebits) - 1:
        return None
    r = (biased << (prec - 1)) | (n & ((1 << (prec - 1)) - 1))
    if neg:
        r |= 1 << (bits - 1)
    return r, inexact


def real_value(bits, raw):
    """Exact value of an IEEE real4/real8, or None for inf/nan."""
    prec, ebits = (24, 8) if bits == 32 else (53, 11)
    bias = (1 << (ebits - 1)) - 1
    sign = raw >> (bits - 1)
    exp = (raw >> (prec - 1)) & ((1 << ebits) - 1)
    frac = raw & ((1 << (prec - 1)) - 1)
    if exp == (1 << ebits) - 1:
        return None
    if exp == 0:
        v = Fraction(frac) * Fraction(2) ** (1 - bias - (prec - 1))
    else:
        v = Fraction(frac | (1 << (prec - 1))) * Fraction(2) ** (exp - bias - (prec - 1))
    return -v if sign else v


def round_int(q, rc):
    """Round an exact Fraction to an integer under rc. Returns (int, inexact)."""
    fl = q.numerator // q.denominator
    rem = q - fl
    if rem == 0:
        return fl, False
    if rc == NEAREST:
        if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and fl & 1):
            return fl + 1, True
        return fl, True
    if rc == DOWN:
        return fl, True
    if rc == UP:
        return fl + 1, True
    return (fl + 1 if q < 0 else fl), True


def sqrt_frac(q, prec_bits):
    """sqrt of a positive Fraction, accurate enough to round to prec_bits correctly: returns a Fraction
    that is either exact or lies strictly between the true value and any rounding boundary."""
    # scale so that the integer sqrt has plenty of bits beyond prec_bits, then add a sticky half-unit.
    shift = 2 * (prec_bits + 70) + max(0, q.denominator.bit_length() - q.numerator.bit_length())
    shift += shift & 1
    num = q.numerator << shift
    s = isqrt(num // q.denominator)
    exact = s * s * q.denominator == num
    base = Fraction(s, 1 << (shift // 2))
    if exact:
        return base
    return base + Fraction(1, 1 << (shift // 2 + 1))   # sticky: strictly inside the interval


def bcd_value(raw):
    """Packed BCD (10 bytes little-endian int) -> int, or None if a digit is invalid."""
    digits = 0
    mult = 1
    for i in range(9):
        b = (raw >> (8 * i)) & 0xff
        lo, hi = b & 0xf, b >> 4
        if lo > 9 or hi > 9:
            return None
        digits += (lo + 10 * hi) * mult
        mult *= 100
    return -digits if raw >> 79 else digits


def bcd_encode(n):
    neg = n < 0
    n = abs(n)
    raw = 0
    for i in range(9):
        two = n % 100
        n //= 100
        raw |= ((two // 10) << 4 | (two % 10)) << (8 * i)
    if neg:
        raw |= 1 << 79
    return raw
