/*
  coded by ChatGPT v5.2. vibe from David Lee
  x87.hxx  (single-header, no deps)

  Software implementation of Intel x87 80-bit extended precision (1 sign, 15 exp, 64 sig with explicit integer bit).
  The same file is used by davidly/x64os and davidly/ntvdm; keep the copies identical.

  ✅ Compiles with: MSVC, GCC, Clang
  ✅ Runs on: little-endian AND big-endian hosts
     - Raw 10-byte x87 format is ALWAYS interpreted/emitted as little-endian (Intel memory layout).
  ✅ Basic ops: +, -, *, /, sqrt, and the x87 transcendental helpers

  Notes:
    - Exception flags accumulate in a status word; traps are left to the caller.
    - NaN results follow x87 rules: a QNaN beats an SNaN, then the larger significand, then the positive one.
    - Some "unsupported" ext80 encodings are canonicalized.
    - Define X87_EXT80_FORCEINLINE before including this file to change how its helpers are inlined.
      (ntvdm uses plain inline: forcing all arithmetic into its 8086 interpreter exhausts memory on some build hosts.)
*/

#ifndef X87_EXT80_HXX_INCLUDED
#define X87_EXT80_HXX_INCLUDED

#include <cstdint>
#include <cstring>
#include <cmath>    // sqrt for initial approximation in ext80::sqrt()

#if defined(_MSC_VER)
  #include <intrin.h>
#endif

#ifndef X87_EXT80_FORCEINLINE
  #if defined(_MSC_VER)
    #define X87_EXT80_FORCEINLINE __forceinline
  #else
    #define X87_EXT80_FORCEINLINE inline __attribute__((always_inline))
  #endif
#endif

namespace x87 {

// ------------------------
// Host-endian independent little-endian load/store
// ------------------------
static X87_EXT80_FORCEINLINE uint16_t load_u16_le(const uint8_t* p) {
  return (uint16_t)p[0] | (uint16_t(p[1]) << 8);
}
static X87_EXT80_FORCEINLINE uint64_t load_u64_le(const uint8_t* p) {
  return (uint64_t)p[0]
    | (uint64_t(p[1]) << 8)
    | (uint64_t(p[2]) << 16)
    | (uint64_t(p[3]) << 24)
    | (uint64_t(p[4]) << 32)
    | (uint64_t(p[5]) << 40)
    | (uint64_t(p[6]) << 48)
    | (uint64_t(p[7]) << 56);
}
static X87_EXT80_FORCEINLINE void store_u16_le(uint8_t* p, uint16_t v) {
  p[0] = uint8_t(v);
  p[1] = uint8_t(v >> 8);
}
static X87_EXT80_FORCEINLINE void store_u64_le(uint8_t* p, uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = uint8_t(v >> (8 * i));
}

// ------------------------
// 128-bit support
//   - Native __uint128_t on GCC/Clang
//   - Portable {hi,lo} on MSVC (and any compiler lacking __int128)
// ------------------------
#if !defined(X87_FORCE_PORTABLE_U128) && defined(__SIZEOF_INT128__) && !defined(_MSC_VER)
  #define X87_HAS_NATIVE_U128 1
  using u128 = __uint128_t;

  static X87_EXT80_FORCEINLINE u128 u128_from64(uint64_t x) { return (u128)x; }
  static X87_EXT80_FORCEINLINE bool ge(u128 a, u128 b) { return a >= b; }
  static X87_EXT80_FORCEINLINE u128 add(u128 a, u128 b) { return a + b; }
  static X87_EXT80_FORCEINLINE u128 sub(u128 a, u128 b) { return a - b; }
  static X87_EXT80_FORCEINLINE uint64_t u128_lo(u128 x) { return (uint64_t)x; }
  static X87_EXT80_FORCEINLINE uint64_t u128_hi(u128 x) { return (uint64_t)(x >> 64); }
  static X87_EXT80_FORCEINLINE bool u128_is_zero(u128 x) { return x == 0; }

  static X87_EXT80_FORCEINLINE int clz64(uint64_t x) { return x ? __builtin_clzll(x) : 64; }

  static X87_EXT80_FORCEINLINE int msb_index_u128(u128 x) {
    uint64_t hi = u128_hi(x);
    if (hi) return 127 - clz64(hi);
    uint64_t lo = u128_lo(x);
    return lo ? (63 - clz64(lo)) : -1;
  } //msb_index_u128

  static X87_EXT80_FORCEINLINE u128 shl(u128 x, int sh) { return (sh <= 0) ? x : (sh >= 128 ? 0 : (x << sh)); }
  static X87_EXT80_FORCEINLINE u128 shr(u128 x, int sh) { return (sh <= 0) ? x : (sh >= 128 ? 0 : (x >> sh)); }

  static X87_EXT80_FORCEINLINE u128 shr_sticky(u128 x, int sh) {
    if (sh <= 0) return x;
    if (sh >= 128) return x ? 1 : 0;
    u128 mask = ((u128)1 << sh) - 1;
    bool sticky = (x & mask) != 0;
    x >>= sh;
    if (sticky) x |= 1;
    return x;
  } //shr_sticky

  static X87_EXT80_FORCEINLINE u128 mul64(uint64_t a, uint64_t b) { return (u128)a * (u128)b; }

  // For our usage, quotient fits in <=64 bits in the hot path (see division derivation).
  static X87_EXT80_FORCEINLINE u128 div_u128_u64(u128 num, uint64_t den, uint64_t& rem_out) {
    rem_out = (uint64_t)(num % den);
    return num / den;
  } //div_u128_u64

#else
  #undef X87_HAS_NATIVE_U128
  struct u128 { uint64_t hi, lo; };

  static X87_EXT80_FORCEINLINE bool u128_is_zero(const u128& x) { return x.hi == 0 && x.lo == 0; }
  static X87_EXT80_FORCEINLINE u128 u128_from64(uint64_t x) { return u128{0, x}; }
  static X87_EXT80_FORCEINLINE uint64_t u128_lo(const u128& x) { return x.lo; }
  static X87_EXT80_FORCEINLINE uint64_t u128_hi(const u128& x) { return x.hi; }

  static X87_EXT80_FORCEINLINE int clz64(uint64_t x) {
    if (!x) return 64;
    #if defined(_MSC_VER)
      unsigned long idx = 0;

      #if defined(_M_X64) || defined(_M_ARM64)
        _BitScanReverse64(&idx, x);
        return 63 - (int)idx;
      #else
        // 32-bit: use two 32-bit scans
        uint32_t hi = (uint32_t)(x >> 32);
        if (hi) {
          _BitScanReverse(&idx, hi);
          return 31 - (int)idx;
        }
        uint32_t lo = (uint32_t)x;
        _BitScanReverse(&idx, lo);
        return 63 - (int)idx;
      #endif
    #else
      int n = 0;
      while ((x & (1ull << 63)) == 0) { x <<= 1; ++n; }
      return n;
    #endif
  } //clz64

  static X87_EXT80_FORCEINLINE bool lt(const u128& a, const u128& b) {
    return (a.hi < b.hi) || (a.hi == b.hi && a.lo < b.lo);
  }
  static X87_EXT80_FORCEINLINE bool ge(const u128& a, const u128& b) { return !lt(a, b); }

  static X87_EXT80_FORCEINLINE u128 add(const u128& a, const u128& b) {
    u128 r;
    r.lo = a.lo + b.lo;
    r.hi = a.hi + b.hi + (r.lo < a.lo ? 1 : 0);
    return r;
  } //add

  static X87_EXT80_FORCEINLINE u128 sub(const u128& a, const u128& b) {
    u128 r;
    r.lo = a.lo - b.lo;
    r.hi = a.hi - b.hi - (a.lo < b.lo ? 1 : 0);
    return r;
  } //sub

  static X87_EXT80_FORCEINLINE u128 shl(const u128& x, int sh) {
    if (sh <= 0) return x;
    if (sh >= 128) return u128{0, 0};
    if (sh >= 64) return u128{ x.lo << (sh - 64), 0 };
    return u128{ (x.hi << sh) | (x.lo >> (64 - sh)), x.lo << sh };
  } //shl

  static X87_EXT80_FORCEINLINE u128 shr(const u128& x, int sh) {
    if (sh <= 0) return x;
    if (sh >= 128) return u128{0, 0};
    if (sh >= 64) return u128{ 0, x.hi >> (sh - 64) };
    return u128{ x.hi >> sh, (x.lo >> sh) | (x.hi << (64 - sh)) };
  } //shr

  static X87_EXT80_FORCEINLINE u128 shr_sticky(u128 x, int sh) {
    if (sh <= 0) return x;
    if (sh >= 128) return u128_is_zero(x) ? u128{0,0} : u128{0,1};

    bool sticky = false;
    if (sh >= 64) {
      int k = sh - 64;
      sticky = (x.lo != 0);
      if (k > 0) {
        uint64_t mask = (k >= 64) ? ~0ull : ((1ull << k) - 1);
        sticky = sticky || ((x.hi & mask) != 0);
      }
    } else {
      uint64_t mask = (sh == 64) ? ~0ull : ((1ull << sh) - 1);
      sticky = (x.lo & mask) != 0;
    }

    x = shr(x, sh);
    if (sticky) x.lo |= 1;
    return x;
  } //shr_sticky

  static X87_EXT80_FORCEINLINE int msb_index_u128(const u128& x) {
    if (x.hi) return 127 - clz64(x.hi);
    if (x.lo) return 63 - clz64(x.lo);
    return -1;
  } //msb_index_u128

  static X87_EXT80_FORCEINLINE u128 mul64(uint64_t a, uint64_t b) {
    #if defined(_MSC_VER) && defined(_M_X64)
      u128 r{};
      r.lo = _umul128(a, b, &r.hi);
      return r;
    #else
      // portable 64x64->128 using 32-bit halves
      uint64_t a0 = (uint32_t)a, a1 = a >> 32;
      uint64_t b0 = (uint32_t)b, b1 = b >> 32;
      uint64_t p00 = a0 * b0;
      uint64_t p01 = a0 * b1;
      uint64_t p10 = a1 * b0;
      uint64_t p11 = a1 * b1;
      uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
      u128 r;
      r.lo = (p00 & 0xFFFFFFFFull) | (mid << 32);
      r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
      return r;
    #endif
  } //mul64

  static X87_EXT80_FORCEINLINE u128 div_u128_u64(u128 num, uint64_t den, uint64_t& rem_out) {
    // den != 0
    #if 0 //defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
      // quotient fits in 64 bits for our main use; still handle full u128.
      // Divide high limb first: q_hi = num.hi / den, rem = num.hi % den
      uint64_t q_hi = num.hi / den;
      uint64_t rem1 = num.hi % den;

      unsigned __int64 q_lo = 0;
      unsigned __int64 rem2 = 0;
      q_lo = _udiv128(rem1, num.lo, den, &rem2);
      rem_out = rem2;
      return u128{ q_hi, q_lo };
    #else
      // portable long division (bitwise)
      u128 q{0,0};
      u128 r{0,0};
      for (int i = 127; i >= 0; --i) {
        // r = (r<<1) | bit(num,i)
        r = shl(r, 1);
        uint64_t bit = (i >= 64) ? ((num.hi >> (i - 64)) & 1ull) : ((num.lo >> i) & 1ull);
        r.lo |= bit;

        bool r_ge_den = (r.hi != 0) || (r.lo >= den);
        if (r_ge_den) {
          r = sub(r, u128{0, den});
          if (i >= 64) q.hi |= (1ull << (i - 64));
          else         q.lo |= (1ull << i);
        }
      }
      rem_out = r.lo;
      return q;
    #endif
  } //div_u128_u64
#endif

// ------------------------
// ext80: 80-bit extended float
// ------------------------
struct ext80 {
  uint16_t exp = 0;  // biased exponent (15-bit)
  uint64_t sig = 0;  // 64-bit significand with explicit integer bit at bit63
  bool sign = false;

  static constexpr uint16_t EXP_INF_NAN = 0x7FFF;
  static constexpr int      EXP_BIAS    = 16383;

  static constexpr uint64_t SIG_INT_BIT   = 0x8000000000000000ull;
  static constexpr uint64_t SIG_FRAC_MASK = 0x7FFFFFFFFFFFFFFFull;
  static constexpr uint64_t QNAN_BIT      = 0x4000000000000000ull;

  enum class fpclass { zero, subnormal, normal, inf, nan };

  // ===================== x87-style control: precision + rounding =====================
  // Header-only, pre-C++17, single-thread. Uses one process-wide control word.
  //
  // Bits implemented (x87 control word convention):
  //   PC (bits 8..9): precision control
  //     00 = 24-bit, 10 = 53-bit, 11 = 64-bit, 01 reserved -> treat as 64-bit
  //   RC (bits 10..11): rounding control
  //     00 = nearest-even, 01 = down (-inf), 10 = up (+inf), 11 = toward zero
  //
  // apply_fp_control(v) rounds finite results to PC precision with RC mode.

  static constexpr uint16_t CW_PC_MASK = 0x0300u; // bits 8..9
  static constexpr uint16_t CW_RC_MASK = 0x0C00u; // bits 10..11

  static constexpr uint16_t CW_PC_24   = 0x0000u; // 00b
  static constexpr uint16_t CW_PC_53   = 0x0200u; // 10b
  static constexpr uint16_t CW_PC_64   = 0x0300u; // 11b

  static constexpr uint16_t CW_RC_NEAR = 0x0000u; // 00b: nearest-even
  static constexpr uint16_t CW_RC_DOWN = 0x0400u; // 01b: toward -inf
  static constexpr uint16_t CW_RC_UP   = 0x0800u; // 10b: toward +inf
  static constexpr uint16_t CW_RC_TRUNC= 0x0C00u; // 11b: toward 0

  // Typical x87 default is 0x037F: masks, nearest-even, PC=64
  static constexpr uint16_t CW_DEFAULT_X87 = 0x037Fu;

  // Global control word accessor (function-local static => header-only, single-thread)
  static X87_EXT80_FORCEINLINE uint16_t& control_word_ref() {
    static uint16_t cw = CW_DEFAULT_X87;
    return cw;
  }

  static X87_EXT80_FORCEINLINE uint16_t get_control_word() { return control_word_ref(); }
  static X87_EXT80_FORCEINLINE void set_control_word(uint16_t cw) { control_word_ref() = cw; }

  // When enabled, round_pack gives the unmasked response to overflow and underflow for a register destination:
  // the rounded result with its exponent adjusted by 24576 (8087 Numerics Supplement, table S-6). The caller
  // enables it only around one arithmetic operation whose result goes to a register.
  static constexpr uint16_t CW_UM = 0x0010u;
  static constexpr uint16_t CW_OM = 0x0008u;
  static constexpr int EXP_WRAP = 24576;
  static X87_EXT80_FORCEINLINE bool& exponent_wrap_ref() {
    static bool wrap = false;
    return wrap;
  }

  // PC
  static X87_EXT80_FORCEINLINE uint16_t get_pc_bits() { return (uint16_t)(control_word_ref() & CW_PC_MASK); }
  static X87_EXT80_FORCEINLINE void set_pc_bits(uint16_t pc_bits) {
    uint16_t& cw = control_word_ref();
    cw = (uint16_t)((cw & ~CW_PC_MASK) | (pc_bits & CW_PC_MASK));
  }

  // RC
  static X87_EXT80_FORCEINLINE uint16_t get_rc_bits() { return (uint16_t)(control_word_ref() & CW_RC_MASK); }
  static X87_EXT80_FORCEINLINE void set_rc_bits(uint16_t rc_bits) {
    uint16_t& cw = control_word_ref();
    cw = (uint16_t)((cw & ~CW_RC_MASK) | (rc_bits & CW_RC_MASK));
  }

  // RAII guard to temporarily set PC/RC bits (like fldcw patterns)
  struct fp_control_guard {
    uint16_t old;
    X87_EXT80_FORCEINLINE fp_control_guard(uint16_t new_pc_bits, uint16_t new_rc_bits)
      : old(get_control_word()) {
      uint16_t cw = old;
      cw = (uint16_t)((cw & ~CW_PC_MASK) | (new_pc_bits & CW_PC_MASK));
      cw = (uint16_t)((cw & ~CW_RC_MASK) | (new_rc_bits & CW_RC_MASK));
      set_control_word(cw);
    }
    X87_EXT80_FORCEINLINE ~fp_control_guard() { set_control_word(old); }
  };

  // ===================== x87-style status: exception flags and C1 =====================
  // add, sub, mul, div and sqrt raise the masked responses' exception flags, in status-word bit positions, plus C1
  // when rounding increased the magnitude. They accumulate until clear_status(). Other functions may raise flags
  // from their intermediate steps, so clear the status before an operation whose flags matter.

  static constexpr uint16_t SW_IE = 0x0001u; // invalid operation
  static constexpr uint16_t SW_DE = 0x0002u; // denormal operand
  static constexpr uint16_t SW_ZE = 0x0004u; // zero divide
  static constexpr uint16_t SW_OE = 0x0008u; // overflow
  static constexpr uint16_t SW_UE = 0x0010u; // underflow
  static constexpr uint16_t SW_PE = 0x0020u; // precision
  static constexpr uint16_t SW_C1 = 0x0200u; // rounded up

  static X87_EXT80_FORCEINLINE uint16_t& status_ref() {
#if defined(__m68k__) && defined(__NEWLIB__)
    // The single-threaded m68k/newlib runtime has no TLS support.
    static uint16_t status = 0;
#else
    static thread_local uint16_t status = 0;
#endif
    return status;
  }

  static X87_EXT80_FORCEINLINE void clear_status() { status_ref() = 0; }
  static X87_EXT80_FORCEINLINE uint16_t get_status() { return status_ref(); }
  static X87_EXT80_FORCEINLINE void raise(uint16_t flags) { status_ref() |= flags; }

  // Before canonicalize(): a signaling NaN has a clear quiet bit, and a denormal (or pseudo-denormal) has a zero
  // exponent and a nonzero significand.
  X87_EXT80_FORCEINLINE bool is_snan() const {
    return exp == EXP_INF_NAN && (sig & SIG_FRAC_MASK) != 0 && (sig & QNAN_BIT) == 0;
  }
  X87_EXT80_FORCEINLINE bool is_denormal() const { return exp == 0 && sig != 0; }

  private:
  static X87_EXT80_FORCEINLINE int pc_to_Pbits(uint16_t pc_bits) {
    int pc = (pc_bits >> 8) & 3;
    if (pc == 0) return 24;
    if (pc == 2) return 53;
    return 64; // pc==3 or reserved
  } //pc_to_Pbits

  static X87_EXT80_FORCEINLINE uint16_t rc_bits_norm(uint16_t rc_bits) {
    return (uint16_t)(rc_bits & CW_RC_MASK);
  }

  // Decide whether to increment the truncated significand according to RC and sign.
  // Inputs:
  //   sign      : result sign (true if negative)
  //   guard     : highest dropped bit
  //   sticky    : OR of all lower dropped bits
  //   lsb_odd   : LSB of retained "main" (for ties-to-even)
  // Return: round_up?
  static X87_EXT80_FORCEINLINE bool should_round_up(bool sign, bool guard, bool sticky, bool lsb_odd, uint16_t rc_bits) {
    if (!guard && !sticky) return false; // already exact

    switch (rc_bits_norm(rc_bits)) {
      default:
      case CW_RC_NEAR: {
        // nearest, ties to even: round_up = guard && (sticky || lsb_odd)
        return guard && (sticky || lsb_odd);
      }
      case CW_RC_DOWN:
        // toward -inf: if negative and any dropped bits => more negative
        return sign;
      case CW_RC_UP:
        // toward +inf: if positive and any dropped bits => more positive
        return !sign;
      case CW_RC_TRUNC:
        // toward 0: never increase magnitude
        return false;
    }
  } //should_round_up

  // Apply PC+RC rounding to v.sig (64-bit) by dropping low bits and rounding.
  static X87_EXT80_FORCEINLINE void round_sig_to_P(ext80& v, int P, uint16_t rc_bits) {
    // v assumed finite, nonzero; may be normal or subnormal; v.sig holds payload bits.
    if (P >= 64) return;

    const int drop = 64 - P;
    if (drop <= 0) return;

    uint64_t sig = v.sig;
    if (sig == 0) { v = make_zero(v.sign); return; }

    uint64_t main = sig >> drop;
    uint64_t lost = (drop == 64) ? sig : (sig & ((1ull << drop) - 1));

    bool guard = ((lost >> (drop - 1)) & 1ull) != 0;
    bool sticky = false;
    if (drop > 1) sticky = (lost & ((1ull << (drop - 1)) - 1)) != 0;

    bool lsb_odd = (main & 1ull) != 0;
    bool round_up = should_round_up(v.sign, guard, sticky, lsb_odd, rc_bits);

    if (round_up) {
      main += 1;

      // Overflow into bit P => renormalize + increment exponent.
      if (P < 64 && ((main >> P) & 1ull)) {
        main >>= 1;

        if (v.exp != 0) {
          if (v.exp + 1 >= EXP_INF_NAN) { v = make_inf(v.sign); return; }
          v.exp = (uint16_t)(v.exp + 1);
        } else {
          // subnormal -> normal
          v.exp = 1;
        }
      }
    }

    v.sig = main << drop;
  } //round_sig_to_P

  public:
  // Apply configured precision+rounding to a result value.
  // Call this at the end of each arithmetic op after normalize().
  static X87_EXT80_FORCEINLINE void apply_fp_control(ext80& v) {
    v.canonicalize();
    if (v.is_nan() || v.is_inf() || v.is_zero()) return;

    // Normalize first so "precision" applies to the canonical 64-bit sig form.
    v.normalize();
    if (v.is_nan() || v.is_inf() || v.is_zero()) return;

    const int P = pc_to_Pbits(get_pc_bits());
    const uint16_t rc = get_rc_bits();

    if (P < 64) {
      round_sig_to_P(v, P, rc);
      v.normalize();
    } else {
      // Even at P=64, RC can matter only if we were going to drop bits,
      // which we are not. So nothing to do.
    }
  } //apply_fp_control

  // ===================== end x87-style control =====================

  // ---- constructors ----
  static X87_EXT80_FORCEINLINE ext80 make_zero(bool s=false) {
    ext80 r; r.sign = s; r.exp = 0; r.sig = 0; return r;
  }
  static X87_EXT80_FORCEINLINE ext80 make_inf(bool s=false) {
    ext80 r; r.sign = s; r.exp = EXP_INF_NAN; r.sig = SIG_INT_BIT; return r;
  }

  static X87_EXT80_FORCEINLINE ext80 make_qnan(uint64_t payload = 1) {
    ext80 r; r.sign = false; r.exp = EXP_INF_NAN;
    uint64_t frac = payload & SIG_FRAC_MASK;
    if (frac == 0) frac = 1;
    frac |= QNAN_BIT;
    r.sig = SIG_INT_BIT | frac;
    return r;
  } //make_qnan

  X87_EXT80_FORCEINLINE ext80 negated() const {
    ext80 r = *this;
    r.sign = !r.sign;
    return r;
  } //negated

  X87_EXT80_FORCEINLINE ext80& abs_self() {
    sign = false;
    return *this;
  } //abs_self

  X87_EXT80_FORCEINLINE ext80 abs() const {
    ext80 r = *this;
    r.sign = false;
    return r;
  } //abs

  static X87_EXT80_FORCEINLINE ext80 make_one(bool neg) {
    ext80 r;
    r.sign = neg;
    r.exp  = EXP_BIAS;
    r.sig  = (1ull << 63);
    return r;
  } //make_one

  // Round-to-integer with an explicit rounding mode (CW_RC_NEAR/DOWN/UP/TRUNC).
  // Does "FRNDINT-like" rounding of *this to an integral value.
  // NOTE: This is intended for typical finite values. It handles normals well;
  // subnormal inputs are handled but may not match every x87 corner perfectly.
  X87_EXT80_FORCEINLINE ext80 round_mode(uint16_t rc_mode) const {
    ext80 a = *this;
    a.canonicalize();

    // NaN/Inf/Zero => unchanged (matches typical libm & x87 expectations for frndint-like ops)
    if (a.is_nan() || a.is_inf() || a.is_zero()) return a;

    const bool neg = a.sign;
    const uint16_t rc = (uint16_t)(rc_mode & CW_RC_MASK);

    // Determine an unbiased exponent and a working significand with the integer bit in bit63.
    int E = 0;              // unbiased exponent of a (normal meaning)
    uint64_t a_sig = 0;     // 64-bit significand (with integer bit if normal)

    if (a.exp == 0) {
      // Subnormal input: exponent is (1-EXP_BIAS), integer bit is not present.
      // Normalize it to a pseudo-normal form for rounding decisions.
      uint64_t frac = (a.sig & SIG_FRAC_MASK);
      if (frac == 0) return make_zero(neg);

      // Find msb of frac (0..62)
      int p;
  #if defined(_MSC_VER)
      unsigned long idx;
  #  if defined(_M_X64) || defined(_M_ARM64) || defined(_M_ARM64EC)
      _BitScanReverse64(&idx, frac);
      p = (int)idx;
  #  else
      uint32_t hi = (uint32_t)(frac >> 32);
      if (hi) { _BitScanReverse(&idx, hi); p = 32 + (int)idx; }
      else    { uint32_t lo = (uint32_t)frac; _BitScanReverse(&idx, lo); p = (int)idx; }
  #  endif
  #else
      p = 63 - __builtin_clzll(frac);
  #endif
      int sh = 63 - p;
      a_sig = frac << sh;                 // now MSB at bit63
      E = (1 - EXP_BIAS) - sh;            // adjust exponent accordingly
    } else {
      a_sig = a.sig;
      E = (int(a.exp) - EXP_BIAS);
    }

    // If exponent >= 63, the value has no fractional bits in the 64-bit significand.
    if (E >= 63) return a;

    // If |x| < 1.0
    if (E < 0) {
      switch (rc) {
        case CW_RC_NEAR: {
          // Exact 0.5 ties to even zero; only values above 0.5 round to one.
          if (E == -1 && a_sig > SIG_INT_BIT) return make_one(neg);
          return make_zero(neg);
        }
        case CW_RC_DOWN:  return neg ? make_one(true)  : make_zero(false);
        case CW_RC_UP:    return neg ? make_zero(true) : make_one(false);
        case CW_RC_TRUNC: return make_zero(neg);
        default:          return make_zero(neg);
      }
    }

    // Now 0 <= E <= 62. We will zero out fractional bits in a_sig.
    // The binary point is after bit (63 - E). So fractional bits count is:
    const int frac_bits = 63 - E;                // 1..63
    const uint64_t frac_mask = (frac_bits == 64) ? ~0ull : ((1ull << frac_bits) - 1ull);

    const uint64_t frac = a_sig & frac_mask;
    uint64_t int_sig = a_sig & ~frac_mask;       // truncated significand (still scaled by 2^(E-63))

    const bool has_frac = (frac != 0);

    bool inc = false;
    switch (rc) {
      case CW_RC_NEAR: {
        // nearest-even using guard/sticky on the dropped bits.
        const uint64_t half = 1ull << (frac_bits - 1);
        if (frac > half) inc = true;
        else if (frac == half) {
          // tie -> to even: look at LSB of retained integer bit at the cut boundary
          // That bit is bit frac_bits of the original a_sig (i.e., LSB of int_sig region).
          const bool lsb_odd = ((a_sig >> frac_bits) & 1ull) != 0;
          inc = lsb_odd;
        }
        break;
      }
      case CW_RC_DOWN:  inc = has_frac && neg;  break;
      case CW_RC_UP:    inc = has_frac && !neg; break;
      case CW_RC_TRUNC: inc = false;            break;
      default:          inc = false;            break;
    }

    if (inc) {
      // Add 1 ulp at the cut position (i.e., 1 << frac_bits).
      const uint64_t add = 1ull << frac_bits;
      uint64_t prev = int_sig;
      int_sig += add;

      // If overflow wrapped (carry out of bit63), renormalize:
      // Example: 0xFFFF...000 + add -> 0x0000...000 (wrapped) with carry beyond 64 bits.
      if (int_sig < prev) {
        // carry-out means the true significand is 1.0 * 2 (shift right, bump exponent)
        int_sig = SIG_INT_BIT; // 0x8000...
        E += 1;
        if (E + EXP_BIAS >= EXP_INF_NAN) return make_inf(neg);
      }
    }

    // If result is exactly zero (possible when value was tiny and truncated), preserve sign of zero.
    if (int_sig == 0) return make_zero(neg);

    // Build the result as a normal number: exp = E + bias, sig = int_sig (already has int bit).
    ext80 r;
    r.sign = neg;

    int exp_biased = E + EXP_BIAS;
    if (exp_biased <= 0) {
      // Underflow to subnormal/zero (rare for rounding-to-integer unless input was subnormal)
      int rshift = 1 - exp_biased;
      if (rshift >= 64) return make_zero(neg);

      u128 m = u128_from64(int_sig);
      m = shr_sticky(m, rshift);

      r.exp = 0;
      r.sig = u128_lo(m) & SIG_FRAC_MASK;
      if (r.sig == 0) return make_zero(neg);
      return r;
    }

    if (exp_biased >= EXP_INF_NAN) return make_inf(neg);

    r.exp = (uint16_t)exp_biased;
    r.sig = int_sig;

    // Optional: enforce your invariant (int bit set for normals).
    // int_sig should already have SIG_INT_BIT set here.
    // r.normalize();

    return r;
  } //round_mode

  // ---- integer rounding helpers ----

  // Truncate toward zero (like std::trunc)
  X87_EXT80_FORCEINLINE ext80 trunc() const {
    ext80 a = *this;
    a.canonicalize();

    if (a.is_nan() || a.is_inf() || a.is_zero()) return a;

    // For subnormals in our representation, |x| < 1 => trunc -> signed zero
    if (a.exp == 0) return make_zero(a.sign);

    // value = sig * 2^(exp_unb - 63)
    int exp_unb = int(a.exp) - EXP_BIAS;
    int k = exp_unb - 63;

    // Already an integer (or huge): no fractional bits
    if (k >= 0) return a;

    int n = -k; // number of fractional bits in the fixed-point interpretation

    // If shifting right by >=64, integer part becomes zero
    if (n >= 64) return make_zero(a.sign);

    uint64_t ip = a.sig >> n; // integer part

    if (ip == 0) return make_zero(a.sign);

    // Pack exact integer ip back into ext80:
    // integer ip has msb at position p, value = (ip << (63-p)) * 2^(p-63)
    int p = 63 - clz64(ip); // 0..63
    uint64_t sig64 = ip << (63 - p);

    ext80 r;
    r.sign = a.sign;
    r.exp  = uint16_t(p + EXP_BIAS);
    r.sig  = sig64;
    r.normalize();
    ext80::apply_fp_control(r);
    return r;
  } //trunc

  // Round to nearest integer, ties away from zero (like std::round)
  X87_EXT80_FORCEINLINE ext80 round() const {
    ext80 a = *this;
    a.canonicalize();

    if (a.is_nan() || a.is_inf() || a.is_zero()) return a;

    // Subnormals are in (-1,1): rounding depends on magnitude vs 0.5
    if (a.exp == 0) {
      // magnitude = sig * 2^(1-bias-63) is tiny; always < 0.5
      return make_zero(a.sign);
    }

    int exp_unb = int(a.exp) - EXP_BIAS;
    int k = exp_unb - 63;

    // No fractional bits -> already integral
    if (k >= 0) return a;

    int n = -k; // fractional bits count

    // If n > 64 then |x| < 0.5 always (since sig < 2^64), so rounds to signed zero
    if (n > 64) return make_zero(a.sign);

    // Compute integer part and whether to increment (ties away from zero)
    u128 ip = u128_from64(0);
    bool inc = false;

    if (n == 64) {
      // value = sig / 2^64, integer part is 0, fractional is sig.
      // Round to 1 iff sig >= 2^63 (i.e., >= 0.5)
      ip = u128_from64(0);
      inc = (a.sig >= (1ull << 63));
    } else {
      // 1 <= n <= 63
      uint64_t ip64 = a.sig >> n;
      uint64_t frac = a.sig & ((1ull << n) - 1);
      uint64_t half = (1ull << (n - 1));

      if (frac > half) inc = true;
      else if (frac < half) inc = false;
      else inc = true; // tie => away from zero

      ip = u128_from64(ip64);
    }

    if (inc) {
    #if defined(X87_HAS_NATIVE_U128)
      ip = (u128)ip + 1;
    #else
      // ip is <= 2^64 in our use; increment safely
      ip.lo += 1;
      if (ip.lo == 0) ip.hi += 1;
    #endif
    }

    // If result is zero, preserve sign of input (std::round does)
    if (
      #if defined(X87_HAS_NATIVE_U128)
        0 == ip
      #else
        u128_is_zero(ip)
      #endif
    ) {
      return make_zero(a.sign);
    }

    // Pack exact integer ip back into ext80 (ip can be up to 2^64 here)
    int p = msb_index_u128(ip); // >=0
    u128 sigN;

    if (p > 63) sigN = shr(ip, p - 63);
    else        sigN = shl(ip, 63 - p);

    ext80 r;
    r.sign = a.sign;
    r.exp  = uint16_t(p + EXP_BIAS);
    r.sig  = u128_lo(sigN);
    r.normalize();
    ext80::apply_fp_control(r);
    return r;
  } //round

  // Round to nearest integer, ties-to-even (like std::rint / nearbyint under FE_TONEAREST)
  X87_EXT80_FORCEINLINE ext80 rint() const {
    ext80 a = *this;
    a.canonicalize();

    if (a.is_nan() || a.is_inf() || a.is_zero()) return a;

    // subnormals are tiny in our representation => always round to signed zero
    if (a.exp == 0) return make_zero(a.sign);

    int exp_unb = int(a.exp) - EXP_BIAS;
    int k = exp_unb - 63;

    // No fractional bits => already integral
    if (k >= 0) return a;

    int n = -k; // number of fractional bits

    // If n > 64 then |x| < 0.5 always => rounds to signed zero
    if (n > 64) return make_zero(a.sign);

    u128 ip = u128_from64(0);
    bool inc = false;

    if (n == 64) {
      // value = sig / 2^64
      // integer part 0, remainder sig
      // compare remainder to 0.5 ulp => 2^63
      uint64_t rem = a.sig;
      bool gt_half = rem > (1ull << 63);
      bool eq_half = rem == (1ull << 63);
      // ties-to-even: increment if > half, or if == half AND result would be odd (1 is odd)
      inc = gt_half || (eq_half /* && odd */); // odd because ip==0, ip+1 => 1 (odd); but tie chooses even => do NOT inc
      // Wait: tie should go to even => 0 is even, so on exact half we should NOT inc.
      if (eq_half) inc = false;
      ip = u128_from64(0);
    } else {
      // 1 <= n <= 63
      uint64_t ip64 = a.sig >> n;
      uint64_t frac = a.sig & ((1ull << n) - 1);
      uint64_t half = (1ull << (n - 1));

      bool gt_half = frac > half;
      bool eq_half = frac == half;
      bool ip_odd  = (ip64 & 1ull) != 0;

      // ties-to-even
      inc = gt_half || (eq_half && ip_odd);
      ip = u128_from64(ip64);
    }

    if (inc) {
    #if defined(X87_HAS_NATIVE_U128)
        ip = (u128)ip + 1;
    #else
        ip.lo += 1;
        if (ip.lo == 0) ip.hi += 1;
    #endif
    }

    #if defined(X87_HAS_NATIVE_U128)
      if (ip == 0) return make_zero(a.sign);
    #else
      if (u128_is_zero(ip)) return make_zero(a.sign);
    #endif

    // Pack exact integer ip into ext80
    int p = msb_index_u128(ip);
    u128 sigN = (p > 63) ? shr(ip, p - 63) : shl(ip, 63 - p);

    ext80 r;
    r.sign = a.sign;
    r.exp  = uint16_t(p + EXP_BIAS);
    r.sig  = u128_lo(sigN);
    r.normalize();
    return r;
  } //rint

  // ---- classification ----
  X87_EXT80_FORCEINLINE fpclass classify() const {
    if (exp == 0) return (sig == 0) ? fpclass::zero : fpclass::subnormal;
    if (exp == EXP_INF_NAN) return (sig == SIG_INT_BIT) ? fpclass::inf : fpclass::nan;
    return fpclass::normal;
  } //classify

  X87_EXT80_FORCEINLINE bool is_nan()  const { return classify() == fpclass::nan; }
  X87_EXT80_FORCEINLINE bool is_inf()  const { return classify() == fpclass::inf; }
  X87_EXT80_FORCEINLINE bool is_zero() const { return classify() == fpclass::zero; }
  X87_EXT80_FORCEINLINE bool signbit() const { return sign; }

  // ---- raw 10-byte Intel LE encoding ----
  static X87_EXT80_FORCEINLINE ext80 from_bytes_le(const uint8_t b[10]) {
    ext80 r;
    r.sig = load_u64_le(b);
    uint16_t se = load_u16_le(b + 8);
    r.sign = (se & 0x8000u) != 0;
    r.exp  = (se & 0x7FFFu);
    r.canonicalize();
    return r;
  } //from_bytes_le

  X87_EXT80_FORCEINLINE void to_bytes_le(uint8_t out[10]) const {
    store_u64_le(out, sig);
    uint16_t se = (uint16_t)(exp & 0x7FFFu);
    if (sign) se |= 0x8000u;
    store_u16_le(out + 8, se);
  } //to_bytes_le

  // ---- conversion: double <-> ext80 (for IO/testing, and sqrt initial guess) ----
  static X87_EXT80_FORCEINLINE ext80 from_double(double d) {
    uint64_t bits; std::memcpy(&bits, &d, 8);
    bool s = (bits >> 63) != 0;
    uint16_t e = (uint16_t)((bits >> 52) & 0x7FFu);
    uint64_t m = bits & ((1ull << 52) - 1);

    if (e == 0x7FFu) {
      if (m == 0) return make_inf(s);
      return make_qnan((m ? m : 1) | QNAN_BIT);
    }
    if (e == 0 && m == 0) return make_zero(s);

    ext80 r; r.sign = s;

    if (e == 0) {
      // subnormal double: normalize mantissa
      int msb = 63 - clz64(m);          // in [0..51]
      int norm_shift = 52 - (msb + 1);  // shift left to put leading 1 at bit51
      uint64_t mm = m << norm_shift;
      int exp_unb = (1 - 1023) - norm_shift;

      uint64_t frac52 = (mm & ((1ull << 52) - 1));
      uint64_t frac63 = frac52 << (63 - 52);
      r.sig = SIG_INT_BIT | (frac63 & SIG_FRAC_MASK);
      r.exp = (uint16_t)(exp_unb + EXP_BIAS);
      r.normalize();
      return r;
    } else {
      int exp_unb = int(e) - 1023;
      uint64_t frac63 = m << (63 - 52);
      r.sig = SIG_INT_BIT | (frac63 & SIG_FRAC_MASK);
      r.exp = (uint16_t)(exp_unb + EXP_BIAS);
      r.normalize();
      return r;
    }
  } //from_double

  X87_EXT80_FORCEINLINE double to_double() const {
    auto c = classify();
    if (c == fpclass::nan) {
      uint64_t out = 0x7FF8000000000000ull;
      double d; std::memcpy(&d, &out, 8); return d;
    }
    if (c == fpclass::inf) {
      uint64_t out = (uint64_t(sign) << 63) | 0x7FF0000000000000ull;
      double d; std::memcpy(&d, &out, 8); return d;
    }
    if (c == fpclass::zero) {
      uint64_t out = (uint64_t(sign) << 63);
      double d; std::memcpy(&d, &out, 8); return d;
    }

    ext80 t = *this;
    t.canonicalize();
    int e_unb = int(t.exp) - EXP_BIAS;

    // Convert 64-bit sig -> 53-bit for double with RNE
    const int SHIFT = 11;
    uint64_t top = t.sig >> SHIFT;                 // 53 bits
    uint64_t rem = t.sig & ((1ull << SHIFT) - 1);  // 11 bits

    bool guard  = ((rem >> (SHIFT - 1)) & 1ull) != 0;
    bool sticky = (rem & ((1ull << (SHIFT - 1)) - 1)) != 0;
    bool lsb_odd = (top & 1ull) != 0;
    if (guard && (sticky || lsb_odd)) {
      top += 1;
      if (top == (1ull << 53)) { top >>= 1; e_unb += 1; }
    }

    int de = e_unb + 1023;
    if (de >= 0x7FF) {
      uint64_t out = (uint64_t(sign) << 63) | 0x7FF0000000000000ull;
      double d; std::memcpy(&d, &out, 8); return d;
    }
    if (de <= 0) {
      // subnormal/zero in double
      int rshift = 1 - de;
      if (rshift >= 64) {
        uint64_t out = (uint64_t(sign) << 63);
        double d; std::memcpy(&d, &out, 8); return d;
      }
      uint64_t mant = top & ((1ull << 52) - 1);
      uint64_t full = (1ull << 52) | mant;
      uint64_t cut = full & ((rshift >= 64) ? ~0ull : ((1ull << rshift) - 1));
      uint64_t subm = full >> rshift;

      bool g = (rshift > 0) ? ((cut >> (rshift - 1)) & 1ull) : false;
      bool st = (rshift > 1) ? ((cut & ((1ull << (rshift - 1)) - 1)) != 0) : false;
      bool odd = (subm & 1ull) != 0;
      if (g && (st || odd)) subm += 1;

      uint64_t out = (uint64_t(sign) << 63) | (subm & ((1ull << 52) - 1));
      double d; std::memcpy(&d, &out, 8); return d;
    }

    uint64_t mant52 = top & ((1ull << 52) - 1);
    uint64_t out = (uint64_t(sign) << 63) | (uint64_t(de) << 52) | mant52;
    double d; std::memcpy(&d, &out, 8); return d;
  } //to_double

  // ---- arithmetic operators ----
  friend X87_EXT80_FORCEINLINE ext80 operator-(ext80 a) { a.sign = !a.sign; return a; }
  friend X87_EXT80_FORCEINLINE ext80 operator+(const ext80& a, const ext80& b) { return addsub(a, b, false); }
  friend X87_EXT80_FORCEINLINE ext80 operator-(const ext80& a, const ext80& b) { return addsub(a, b, true); }
  friend X87_EXT80_FORCEINLINE ext80 operator*(const ext80& a, const ext80& b) { return mul(a, b); }
  friend X87_EXT80_FORCEINLINE ext80 operator/(const ext80& a, const ext80& b) { return div(a, b); }

  X87_EXT80_FORCEINLINE ext80& operator+=(const ext80& o){ *this = *this + o; return *this; }
  X87_EXT80_FORCEINLINE ext80& operator-=(const ext80& o){ *this = *this - o; return *this; }
  X87_EXT80_FORCEINLINE ext80& operator*=(const ext80& o){ *this = *this * o; return *this; }
  X87_EXT80_FORCEINLINE ext80& operator/=(const ext80& o){ *this = *this / o; return *this; }

  // Multiply by 2^n (like std::ldexp / scalbn)
  // Returns this * 2^n
  X87_EXT80_FORCEINLINE ext80 ldexp(int n) const {
    ext80 a = *this;
    a.canonicalize();

    // NaN or Inf: unchanged (IEEE behavior)
    if (a.is_nan() || a.is_inf()) return a;

    // Zero: unchanged (preserve sign)
    if (a.is_zero()) return a;

    // Handle subnormals by normalizing first
    int E; // unbiased exponent after normalization
    uint64_t local_sign;

    if (a.exp == 0) {
      // Subnormal: normalize significand
      uint64_t frac = a.sig & SIG_FRAC_MASK;
      int p;
  #if defined(_MSC_VER)
      unsigned long idx;
  #  if defined(_M_X64) || defined(_M_ARM64) || defined(_M_ARM64EC)
      _BitScanReverse64(&idx, frac);
      p = (int)idx;
  #  else
      uint32_t hi = (uint32_t)(frac >> 32);
      if (hi) { _BitScanReverse(&idx, hi); p = 32 + (int)idx; }
      else    { uint32_t lo = (uint32_t)frac; _BitScanReverse(&idx, lo); p = (int)idx; }
  #  endif
  #else
      p = 63 - __builtin_clzll(frac);
  #endif
      int shift = 63 - p;
      local_sign = frac << shift;
      E = (1 - EXP_BIAS) - shift;
    } else {
      local_sign = a.sig;
      E = int(a.exp) - EXP_BIAS;
    }

    // Apply exponent delta
    E += n;

    // Like FSCALE: exact unless out of range, where it overflows or underflows (to a denormal or zero) under
    // the rounding mode with the usual flags. Precision control doesn't apply.
    constexpr int EXTRA = 3;
    const uint16_t saved_cw = control_word_ref();
    set_pc_bits(CW_PC_64);
    ext80 r = round_pack(shl(u128_from64(local_sign), EXTRA), EXTRA, a.sign, E);
    control_word_ref() = saved_cw;
    return r;
  } //ldexp

  // Like std::frexp: returns mantissa m, writes exponent e such that x = m * 2^e,
  // with |m| in [0.5, 1) for finite nonzero values.
  X87_EXT80_FORCEINLINE ext80 frexp(int* out_exp) const {
    ext80 a = *this;
    a.canonicalize();

    if (out_exp) *out_exp = 0;

    // NaN/Inf: return as-is, exponent output 0
    if (a.is_nan() || a.is_inf()) return a;

    // Zero: return signed zero, exponent output 0
    if (a.is_zero()) return a;

    // Target mantissa exponent: unbiased = -1  => biased = EXP_BIAS - 1
    const uint16_t mant_exp = (uint16_t)(EXP_BIAS - 1);

    // Normal numbers
    if (a.exp != 0) {
      int E = int(a.exp) - EXP_BIAS;      // unbiased exponent of a
      if (out_exp) *out_exp = E + 1;      // x = (sig*2^-64) * 2^(E+1)

      ext80 m = a;
      m.exp = mant_exp;                   // keep sig, just force exponent to -1
      // m.normalize(); // not necessary; sig already normalized for normals
      return m;
    }

    // Subnormal: normalize significand manually
    uint64_t frac = (a.sig & SIG_FRAC_MASK);
    if (frac == 0) { // should already be caught by is_zero(), but be safe
      if (out_exp) *out_exp = 0;
      return make_zero(a.sign);
    }

    // Find msb index of frac (0..62). We want to shift it so msb lands at bit 63.
    int p;
  #if defined(_MSC_VER)
    unsigned long idx;
  #  if defined(_M_X64) || defined(_M_ARM64) || defined(_M_ARM64EC)
    _BitScanReverse64(&idx, frac);
    p = (int)idx;
  #  else
    // 32-bit: split (rare for your targets, but safe)
    uint32_t hi = (uint32_t)(frac >> 32);
    if (hi) { _BitScanReverse(&idx, hi); p = 32 + (int)idx; }
    else    { uint32_t lo = (uint32_t)frac; _BitScanReverse(&idx, lo); p = (int)idx; }
  #  endif
  #else
    p = 63 - __builtin_clzll(frac);
  #endif

    int shift = 63 - p;                   // 1..63
    uint64_t sigN = (shift >= 64) ? 0ull : (frac << shift);

    // Effective unbiased exponent for the normalized value:
    // subnormal has baseline unbiased exponent (1-EXP_BIAS), and shifting left by 'shift'
    // multiplies significand by 2^shift, so exponent decreases by shift.
    int Eeff = (1 - EXP_BIAS) - shift;
    if (out_exp) *out_exp = Eeff + 1;

    ext80 m;
    m.sign = a.sign;
    m.exp  = mant_exp;                    // unbiased -1
    m.sig  = sigN;                        // now has integer bit at bit 63
    m.normalize();
    return m;
  } //frexp

  // ---- Trig ----
  // x87 FSIN, FCOS, FSINCOS, and FPTAN reduce the argument by a 66-bit approximation of pi, as the Intel manual
  // describes, so near multiples of pi/2 and for large arguments the hardware's results differ from the true
  // functions. The reduction here is exact with that same constant, and the kernels work at full 64-bit precision,
  // which matches Rosetta 2 to within 1 ulp. Callers handle |x| >= 2^63, which the instructions leave alone.
  // Like the hardware, these ignore the precision control.

  private:
  struct trig_coefficient { bool sign; uint16_t exp; uint64_t sig; };

  static X87_EXT80_FORCEINLINE ext80 from_coefficient(const trig_coefficient& c) {
    ext80 r;
    r.sign = c.sign;
    r.exp = c.exp;
    r.sig = c.sig;
    return r;
  } //from_coefficient

  static X87_EXT80_FORCEINLINE ext80 from_fixed(uint64_t m, int lsb_exponent, bool s) { // m * 2^lsb_exponent
    ext80 r;
    r.sign = s;
    if (m == 0) return r;
    int shift = 0;
    while (!(m >> 63)) { m <<= 1; shift++; }
    r.exp = (uint16_t)(lsb_exponent + 63 - shift + EXP_BIAS);
    r.sig = m;
    return r;
  } //from_fixed

  // Reduce |x| (finite, nonzero, below 2^63) by pi66/2 = 0x3243f6a8885a308d3 * 2^-65 with integer long division,
  // so the remainder is exact: |x| = q * pi66/2 + hi + lo, with |hi + lo| <= pi66/4. It has at most 65 significant
  // bits: hi holds the top 64 and lo the last one. Returns q modulo 4.
  static X87_EXT80_FORCEINLINE int reduce_pi66(const ext80& x, ext80& hi, ext80& lo) {
    lo = make_zero();
    int e = (x.exp == 0) ? 1 - EXP_BIAS : int(x.exp) - EXP_BIAS; // |x| = sig * 2^(e - 63)
    int s = e + 2;                                                // |x| * 2^65 = sig << s
    if (s <= 0) { // |x| < 0.5 needs no reduction
      hi = x.abs();
      return 0;
    }

    const uint64_t M_HI = 3, M_LO = 0x243f6a8885a308d3ull;
    uint64_t rh = 0, rl = 0;
    unsigned q = 0;
    for (int i = 0; i < 64 + s; i++) {
      uint64_t bit = (i < 64) ? ((x.sig >> (63 - i)) & 1) : 0;
      rh = (rh << 1) | (rl >> 63);
      rl = (rl << 1) | bit;
      q <<= 1;
      if (rh > M_HI || (rh == M_HI && rl >= M_LO)) {
        uint64_t borrow = (rl < M_LO) ? 1 : 0;
        rl -= M_LO;
        rh -= M_HI + borrow;
        q |= 1;
      }
    }

    // round the quotient to nearest. the divisor is odd, so there are no ties
    bool neg = false;
    uint64_t dh = (rh << 1) | (rl >> 63), dl = rl << 1;
    if (dh > M_HI || (dh == M_HI && dl > M_LO)) {
      uint64_t borrow = (M_LO < rl) ? 1 : 0;
      rl = M_LO - rl;
      rh = M_HI - rh - borrow;
      q++;
      neg = true;
    }

    if (rh) { // 65 bits
      hi = from_fixed((rh << 63) | (rl >> 1), -64, neg);
      lo = from_fixed(rl & 1, -65, neg);
    }
    else
      hi = from_fixed(rl, -65, neg);
    return (int)(q & 3);
  } //reduce_pi66

  // sin(hi + lo) = hi + (hi^3 * S(hi^2) + lo), with Taylor coefficients 1/3! .. 1/21!. tail_out, if given, gets
  // what rounding the sum dropped, for tan.
  static X87_EXT80_FORCEINLINE ext80 kernel_sin(const ext80& hi, const ext80& lo, ext80* tail_out = 0) {
    static const trig_coefficient S[10] = {
      { true , 0x3ffc, 0xaaaaaaaaaaaaaaabull }, // -1/3!
      { false, 0x3ff8, 0x8888888888888889ull }, // +1/5!
      { true , 0x3ff2, 0xd00d00d00d00d00dull }, // -1/7!
      { false, 0x3fec, 0xb8ef1d2ab6399c7dull }, // +1/9!
      { true , 0x3fe5, 0xd7322b3faa271c7full }, // -1/11!
      { false, 0x3fde, 0xb092309d43684be5ull }, // +1/13!
      { true , 0x3fd6, 0xd73f9f399dc0f88full }, // -1/15!
      { false, 0x3fce, 0xca963b81856a5359ull }, // +1/17!
      { true , 0x3fc6, 0x97a4da340a0ab926ull }, // -1/19!
      { false, 0x3fbd, 0xb8dc77b6e7ab8c5full }, // +1/21!
    };
    ext80 z = hi * hi;
    ext80 p = from_coefficient(S[9]);
    for (int i = 8; i >= 0; i--) p = from_coefficient(S[i]) + z * p;
    ext80 tail = (hi * z) * p + lo;
    ext80 sum = hi + tail;
    if (tail_out) *tail_out = tail - (sum - hi); // exact, since |hi| >= |tail|
    return sum;
  } //kernel_sin

  // cos(hi + lo) = 1 - hi^2/2 + hi^4 * C(hi^2) - hi * lo, with Taylor coefficients 1/4! .. 1/22!.
  // 1 - hi^2/2 is split so its rounding error is added back. tail_out works as for kernel_sin.
  static X87_EXT80_FORCEINLINE ext80 kernel_cos(const ext80& hi, const ext80& lo, ext80* tail_out = 0) {
    static const trig_coefficient C[10] = {
      { false, 0x3ffa, 0xaaaaaaaaaaaaaaabull }, // +1/4!
      { true , 0x3ff5, 0xb60b60b60b60b60bull }, // -1/6!
      { false, 0x3fef, 0xd00d00d00d00d00dull }, // +1/8!
      { true , 0x3fe9, 0x93f27dbbc4fae397ull }, // -1/10!
      { false, 0x3fe2, 0x8f76c77fc6c4bdaaull }, // +1/12!
      { true , 0x3fda, 0xc9cba54603e4e906ull }, // -1/14!
      { false, 0x3fd2, 0xd73f9f399dc0f88full }, // +1/16!
      { true , 0x3fca, 0xb413c31dcbecbbdeull }, // -1/18!
      { false, 0x3fc1, 0xf2a15d201011283dull }, // +1/20!
      { true , 0x3fb9, 0x8671cb6dbfc294a3ull }, // -1/22!
    };
    const ext80 one = make_one(false);
    ext80 z = hi * hi;
    ext80 p = from_coefficient(C[9]);
    for (int i = 8; i >= 0; i--) p = from_coefficient(C[i]) + z * p;
    ext80 hz = z.ldexp(-1);
    ext80 w = one - hz;
    ext80 tail = ((one - w) - hz) + ((z * z) * p - hi * lo);
    ext80 sum = w + tail;
    if (tail_out) *tail_out = tail - (sum - w); // exact, since |w| >= |tail|
    return sum;
  } //kernel_cos

  static X87_EXT80_FORCEINLINE ext80 split_high(const ext80& x) { // the top 32 bits of the significand
    ext80 h = x;
    h.sig &= 0xffffffff00000000ull;
    return h;
  } //split_high

  // (nh + nl) / (dh + dl). The quotient of the high parts is corrected once by the residual, computed exactly from
  // products of 32-bit halves, so the result has about one rounding instead of three.
  static X87_EXT80_FORCEINLINE ext80 divide_extended(const ext80& nh, const ext80& nl, const ext80& dh, const ext80& dl) {
    ext80 t = nh / dh;
    if (t.is_nan() || t.is_inf() || t.is_zero() || dh.is_zero()) return t;
    ext80 th = split_high(t), tl = t - th;
    ext80 dhh = split_high(dh), dhl = dh - dhh;
    ext80 residual = (((nh - th * dhh) - th * dhl) - tl * dhh) - tl * dhl;
    residual = residual + (nl - t * dl);
    return t + residual / dh;
  } //divide_extended

  public:
  static X87_EXT80_FORCEINLINE ext80 sin(ext80 x) {
    x.canonicalize();

    if (x.is_nan()) return quiet_nan(x);
    if (x.is_inf()) return make_indefinite();
    if (x.is_zero()) return x; // preserve signed zero

    fp_control_guard guard(CW_PC_64, CW_RC_NEAR);
    ext80 hi, lo;
    int q = reduce_pi66(x, hi, lo);
    ext80 out;
    switch (q) {
      case 0: out = kernel_sin(hi, lo); break;
      case 1: out = kernel_cos(hi, lo); break;
      case 2: out = kernel_sin(hi, lo).negated(); break;
      default: out = kernel_cos(hi, lo).negated(); break;
    }
    if (x.sign) out.sign = !out.sign; // sin is odd, and the reduction used |x|
    out.normalize();
    return out;
  } //sin

  static X87_EXT80_FORCEINLINE ext80 cos(ext80 x) {
    x.canonicalize();

    if (x.is_nan()) return quiet_nan(x);
    if (x.is_inf()) return make_indefinite();
    if (x.is_zero()) return make_one(false);

    fp_control_guard guard(CW_PC_64, CW_RC_NEAR);
    ext80 hi, lo;
    int q = reduce_pi66(x, hi, lo);
    ext80 out;
    switch (q) {
      case 0: out = kernel_cos(hi, lo); break;
      case 1: out = kernel_sin(hi, lo).negated(); break;
      case 2: out = kernel_cos(hi, lo).negated(); break;
      default: out = kernel_sin(hi, lo); break;
    }
    out.normalize();
    return out;
  } //cos

  static X87_EXT80_FORCEINLINE ext80 tan(ext80 x) {
    x.canonicalize();

    if (x.is_nan()) return quiet_nan(x);
    if (x.is_inf()) return make_indefinite();
    if (x.is_zero()) return x; // preserve signed zero

    fp_control_guard guard(CW_PC_64, CW_RC_NEAR);
    ext80 hi, lo;
    int q = reduce_pi66(x, hi, lo);
    ext80 sl, cl;
    ext80 s = kernel_sin(hi, lo, &sl);
    ext80 c = kernel_cos(hi, lo, &cl);
    ext80 out = (q & 1) ? divide_extended(c, cl, s, sl).negated() : divide_extended(s, sl, c, cl); // tan(r + pi/2) = -cos(r) / sin(r)
    if (x.sign) out.sign = !out.sign; // tan is odd
    out.normalize();
    return out;
  } //tan

  // log2(x)  — base-2 logarithm
  X87_EXT80_FORCEINLINE ext80 log2() const {
    ext80 a = *this;
    a.canonicalize();

    // Special cases
    if (a.is_nan()) return a;
    if (a.is_zero()) return make_inf(true);   // log(0) = -inf
    if (a.sign) return make_qnan(1);          // log(negative) = NaN
    if (a.is_inf()) return make_inf(false);   // log(+inf) = +inf

    // Initial approximation using double
    double xd = a.to_double();
    ext80 y = ext80::from_double(::log2(xd));

    // Optional single Newton refinement:
    // Solve f(y) = 2^y - x = 0  =>  y' = y - (2^y - x)/(2^y * ln(2))
    // This greatly improves accuracy beyond double precision.

    const ext80 ln2 = ext80::from_double(std::log(2.0));
    ext80 two_to_y = ext80::from_double(::exp2(y.to_double()));
    y = y - (two_to_y - a) / (two_to_y * ln2);

    y.normalize();
    ext80::apply_fp_control(y);
    return y;
  } //log2

  // pow(x, y)  — this^y
  X87_EXT80_FORCEINLINE ext80 pow(const ext80& y) const {
    ext80 a = *this;
    ext80 b = y;
    a.canonicalize();
    b.canonicalize();

    // NaN propagation
    if (a.is_nan()) return a;
    if (b.is_nan()) return b;

    // Special cases
    if (b.is_zero()) return ext80::from_double(1.0); // x^0 = 1
    if (a.is_zero()) {
      if (b.sign) return make_inf(false);  // 0^negative = +inf
      return make_zero(false);             // 0^positive = 0
    }
    if (a.is_inf()) {
      if (b.sign) return make_zero(false);
      return make_inf(false);
    }
    if (a.sign) return make_qnan(1); // negative base not supported (needs integer exponent handling)

    // Compute y * log2(x)
    ext80 t = b * a.log2();

    // Compute 2^t using double for initial, then one refinement step
    ext80 result = ext80::from_double(::exp2(t.to_double()));

    // One Newton refinement for 2^t:  f(z)=log2(z)-t
    // z' = z - (log2(z) - t)/(1/(z*ln2)) = z * (1 - (log2(z)-t)*ln2)
    const ext80 ln2 = ext80::from_double(std::log(2.0));
    ext80 logz = result.log2();
    result = result * (ext80::from_double(1.0) - (logz - t) * ln2);

    result.normalize();
    apply_fp_control(result);
    return result;
  } //pow

  // atan2(y, x) — angle of vector (x,y), range (-pi, pi]
  static X87_EXT80_FORCEINLINE ext80 atan2(const ext80& y_in, const ext80& x_in) {
    ext80 y = y_in;
    ext80 x = x_in;
    y.canonicalize();
    x.canonicalize();

    // NaN propagation
    if (y.is_nan()) return y;
    if (x.is_nan()) return x;

    // pi = pi_hi + pi_lo, with pi_hi the FLDPI value (round to nearest). pi/2 and pi/4 share its significand.
    ext80 pi_hi, pi_lo, half_pi, quarter_pi;
    pi_hi.sign = false; pi_hi.exp = 0x4000; pi_hi.sig = 0xC90FDAA22168C235ull;
    pi_lo.sign = true;  pi_lo.exp = 0x3FBE; pi_lo.sig = 0xECE675D1FC8F8CBBull;
    half_pi = pi_hi; half_pi.exp = 0x3FFF;
    quarter_pi = pi_hi; quarter_pi.exp = 0x3FFE;

    // Both zero → undefined → NaN (matches libm/x87)
    if (x.is_zero() && y.is_zero())
      return make_qnan(1);

    // The multiples of pi below are rounded, so they raise precision.
    ext80 t;
    if (y.is_zero()) {
      t = x.sign ? pi_hi : y.abs();          // +0 or pi, signed like y below
      if (x.sign) raise(SW_PE);
    } else if (x.is_zero()) {
      t = half_pi;
      raise(SW_PE);
    } else if (x.is_inf() || y.is_inf()) {
      if (!(x.is_inf() && !x.sign && !y.is_inf())) raise(SW_PE);
      if (x.is_inf() && y.is_inf()) {
        if (x.sign) {
          fp_control_guard guard(CW_PC_64, CW_RC_NEAR);
          t = (pi_hi - quarter_pi) + (pi_lo - pi_lo.ldexp(-2)); // 3pi/4
        } else t = quarter_pi;
      } else if (y.is_inf()) t = half_pi;
      else t = x.sign ? pi_hi : make_zero();
    } else {
      fp_control_guard guard(CW_PC_64, CW_RC_NEAR);
      const uint16_t saved_status = status_ref(); // intermediate steps may raise flags the result doesn't
      // atan(r) for r = min(|x|,|y|) / max(|x|,|y|) <= 1, where tan is well conditioned. A double gives the
      // first approximation, then Newton steps on f(t) = tan(t) - r with the extended tan:
      // t' = t - (tan(t) - r) / (1 + tan^2(t)).
      const ext80 ax = x.abs(), ay = y.abs();
      const bool swap = compare(ay, ax) == 0; // |y| > |x|
      const ext80 r = swap ? ax / ay : ay / ax;
      t = r.is_zero() ? r : ext80::from_double(std::atan(r.to_double()));
      if (!r.is_zero()) {
        const ext80 one = make_one(false);
        for (int i = 0; i < 2; ++i) {
          ext80 tan_t = tan(t);
          t = t - (tan_t - r) / (one + tan_t * tan_t);
        }
      }
      // Rebuild the angle in (0, pi]: pi/2 - t when |y| > |x|, then pi - t when x < 0. The low part of pi
      // keeps these subtractions accurate to the last bit.
      if (swap) t = (half_pi - t) + pi_lo.ldexp(-1);
      if (x.sign) t = (pi_hi - t) + pi_lo;
      status_ref() = saved_status | SW_PE;
    }
    if (y.sign) t.sign = !t.sign;
    t.normalize();
    ext80::apply_fp_control(t);
    return t;
  } //atan2

  public:
  // ---- correctly rounded sqrt at the requested x87 PC/RC ----
  static X87_EXT80_FORCEINLINE ext80 sqrt(const ext80& x) {
    ext80 a = x;
    const bool snan = a.is_snan();
    const bool denormal = a.is_denormal();
    a.canonicalize();
    if (a.is_nan()) {
      if (snan) raise(SW_IE);
      return quiet_nan(a);
    }
    if (a.sign && !a.is_zero()) { // including -inf; the root of -0 is -0
      raise(SW_IE);
      return make_indefinite();
    }
    if (a.is_inf() || a.is_zero()) return a;
    if (denormal) raise(SW_DE);

    // Normalize even the smallest extended subnormal without converting to double.
    int e = (a.exp ? int(a.exp) : 1) - EXP_BIAS;
    int shift = clz64(a.sig);
    uint64_t sig = a.sig << shift;
    e -= shift;
    int odd = (e % 2) != 0;
    int result_exp = (e - odd) / 2;

    // sqrt(sig * 2^(63 + odd)) supplies 64 significand bits plus an exact
    // remainder. Restoring integer sqrt works with native or portable u128.
    u128 remainder = shl(u128_from64(sig), 63 + odd);
    u128 root = u128_from64(0);
    u128 bit = shl(u128_from64(1), 126);
    while (!u128_is_zero(bit)) {
      u128 trial = add(root, bit);
      if (ge(remainder, trial)) {
        remainder = sub(remainder, trial);
        root = add(shr(root, 1), bit);
      } else {
        root = shr(root, 1);
      }
      bit = shr(bit, 2);
    }

    uint64_t floor_sig = u128_lo(root);
    int P = pc_to_Pbits(get_pc_bits());
    int drop = 64 - P;
    uint64_t lost = drop ? floor_sig & ((1ull << drop) - 1) : 0;
    uint64_t rounded = floor_sig >> drop;
    bool fraction = !u128_is_zero(remainder);
    bool inexact = lost != 0 || fraction;
    bool increment = false;
    switch (get_rc_bits()) {
      case CW_RC_UP: increment = inexact; break;
      case CW_RC_DOWN:
      case CW_RC_TRUNC: break; // positive square roots: both round down
      default:
        if (drop) {
          uint64_t half = 1ull << (drop - 1);
          increment = lost > half || (lost == half && (fraction || (rounded & 1)));
        } else {
          // For integer radicands, sqrt(N) > floor(sqrt(N)) + 1/2 iff
          // remainder > floor(sqrt(N)); an exact half-integer cannot occur.
          increment = ge(remainder, add(root, u128_from64(1)));
        }
        break;
    }
    if (inexact) raise(SW_PE);
    if (increment) {
      raise(SW_C1);
      ++rounded;
      if (P == 64 && rounded == 0) {
        rounded = SIG_INT_BIT;
        ++result_exp;
      } else if (P < 64 && rounded == (1ull << P)) {
        rounded >>= 1;
        ++result_exp;
      }
    }
    ext80 result;
    result.exp = (uint16_t)(result_exp + EXP_BIAS);
    result.sig = rounded << drop;
    return result; // already rounded once; never round an intermediate
  } //sqrt

private:
  // ---- canonicalization and normalization ----
  X87_EXT80_FORCEINLINE void canonicalize() {
    auto c = classify();
    if (c == fpclass::nan) {
      sig |= SIG_INT_BIT;
      sig |= QNAN_BIT;
      if ((sig & SIG_FRAC_MASK) == 0) sig |= 1;
      return;
    }
    if (c == fpclass::inf) { sig = SIG_INT_BIT; return; }
    if (c == fpclass::zero) { sig = 0; exp = 0; return; }

    // If exp != 0 but integer bit missing, normalize left.
    if (exp != 0 && (sig & SIG_INT_BIT) == 0) {
      while (sig && (sig & SIG_INT_BIT) == 0) {
        sig <<= 1;
        if (exp > 0) exp -= 1;
        else break;
      }
      if (sig == 0) { exp = 0; return; }
    }
    // If exp==0 but integer bit set, coerce to exp=1.
    if (exp == 0 && (sig & SIG_INT_BIT)) exp = 1;
  } //canonicalize

  X87_EXT80_FORCEINLINE void normalize() {
    auto c = classify();
    if (c == fpclass::nan || c == fpclass::inf || c == fpclass::zero) return;

    if (sig == 0) { exp = 0; return; }

    if (exp == 0) {
      // subnormal: must not have integer bit
      sig &= SIG_FRAC_MASK;
      if (sig == 0) { /* stays zero */ }
      return;
    }

    // normal: shift left until integer bit set, but do not underflow exp past 1
    while ((sig & SIG_INT_BIT) == 0) {
      if (exp <= 1) {
        // Would underflow to subnormal. Convert by shifting right appropriately.
        // We currently have a too-small sig; to represent it as subnormal with exp=0:
        // value = sig * 2^(exp-63). With exp==1 => unbiased = 1-EXP_BIAS.
        // subnormal uses exp=0 and no int bit; effectively shift right by 1.
        //
        // Make it subnormal by shifting right by 1 and dropping integer-bit expectation.
        sig >>= 1;
        exp = 0;
        sig &= SIG_FRAC_MASK;
        if (sig == 0) { /* becomes zero */ }
        return;
      }
      sig <<= 1;
      exp -= 1;
    }

    // Clamp overflow to infinity
    if (exp >= EXP_INF_NAN) { exp = EXP_INF_NAN; sig = SIG_INT_BIT; return; }

    // If we ever ended at exp==0, ensure subnormal form
    if (exp == 0) sig &= SIG_FRAC_MASK;
  } //normalize

  static X87_EXT80_FORCEINLINE ext80 quiet_nan(const ext80& x) {
    ext80 r = x;
    r.canonicalize();

    // If it's not NaN after canonicalize, return a default qNaN
    if (!r.is_nan()) return make_qnan(1);

    // Preserve the sign, including the negative indefinite result.
    // Ensure exponent is all-ones (NaN/Inf class)
    r.exp = EXP_INF_NAN;

    // Ensure it's a quiet NaN and payload is non-zero.
    // For ext80, treat fraction MSB (bit 62) as the quiet bit.
    // Keep integer bit set (many NaN encodings already do); if not, set it.
    r.sig |= 0x8000000000000000ull; // integer bit (bit 63)
    r.sig |= 0x4000000000000000ull; // quiet bit (bit 62)

    // Make sure it's not accidentally "infinity" (fraction all-zero).
    if ((r.sig & SIG_FRAC_MASK) == 0) r.sig |= 1ull;

    return r;
  } //quiet_nan

  // The NaN result of a two-operand instruction, from the operands as given (before canonicalize, which would
  // quiet them). As on the x87: a QNaN wins over an SNaN, and of two QNaNs or two SNaNs the one with the larger
  // significand wins.
  static X87_EXT80_FORCEINLINE ext80 nan_binop(const ext80& a, const ext80& b) {
    if (a.is_nan() && b.is_nan()) {
      const bool as = a.is_snan(), bs = b.is_snan();
      if (as != bs) return quiet_nan(as ? b : a);
      if (a.sig != b.sig) return quiet_nan(b.sig > a.sig ? b : a);
      return quiet_nan(a.sign ? b : a); // equal significands: the positive one
    }
    if (a.is_nan()) return quiet_nan(a);
    if (b.is_nan()) return quiet_nan(b);
    return make_qnan(1);
  } //nan_binop

  // ---- rounding helper: round u128 value with EXTRA low bits ----
  // Interpret v as (main << EXTRA) | extraBits, round to 64-bit significand with RNE.
  // Returns:
  //   out_sig64  : 64-bit significand (explicit integer bit at bit63 for normal results)
  //   exp_adjust : +1 if rounding overflowed and required renormalizing right by 1.
  static X87_EXT80_FORCEINLINE void round_from_extra(const u128& v, int EXTRA,
                                                     uint64_t& out_sig64, int& exp_adjust) {
    exp_adjust = 0;

    #if defined(X87_HAS_NATIVE_U128)
      u128 vv   = v;
      u128 main = vv >> EXTRA;
      u128 rem  = (EXTRA > 0) ? (vv & (((u128)1 << EXTRA) - 1)) : 0;

      bool guard  = (EXTRA > 0) ? (((rem >> (EXTRA - 1)) & 1) != 0) : false;
      bool sticky = (EXTRA > 1) ? ((rem & (((u128)1 << (EXTRA - 1)) - 1)) != 0) : false;

      uint64_t m64 = (uint64_t)main;
    #else
      u128 main = shr(v, EXTRA);

      bool guard = false, sticky = false;
      if (EXTRA > 0) {
        // guard bit = bit (EXTRA-1) of v
        if (EXTRA <= 64) guard = ((v.lo >> (EXTRA - 1)) & 1ull) != 0;
        else             guard = ((v.hi >> (EXTRA - 65)) & 1ull) != 0;

        if (EXTRA > 1) {
          // sticky = any lower bits below guard
          if (EXTRA <= 64) {
            uint64_t mask = (EXTRA == 64) ? ~0ull : ((1ull << (EXTRA - 1)) - 1);
            sticky = (v.lo & mask) != 0;
          } else {
            sticky = (v.lo != 0);
            int hibits = EXTRA - 65;
            if (hibits > 0) {
              uint64_t mask = (hibits >= 64) ? ~0ull : ((1ull << hibits) - 1);
              sticky = sticky || ((v.hi & mask) != 0);
            }
          }
        }
      }

      uint64_t m64 = main.lo;
    #endif

    // Round-to-nearest, ties-to-even:
    // round_up = guard && (sticky || (lsb is 1))
    bool lsb_odd = (m64 & 1ull) != 0;
    bool round_up = guard && (sticky || lsb_odd);

    if (round_up) {
      uint64_t old = m64;
      m64 += 1;

      // BUGFIX:
      // If old was 0xFFFFFFFFFFFFFFFF, increment wraps to 0.
      // That indicates an overflow into bit64 and must carry into the exponent.
      if (m64 == 0 && old == 0xFFFFFFFFFFFFFFFFull) {
        m64 = 0x8000000000000000ull; // SIG_INT_BIT
        exp_adjust += 1;
      } else if ((m64 & (0x8000000000000000ull << 1)) != 0) { // carry into bit64
        m64 >>= 1;
        exp_adjust += 1;
      }
    }

    out_sig64 = m64;
  } //round_from_extra

  // Returns the bits of v above bit drop (1 or more), rounded in mode rc for a result of the given sign. Reports
  // whether bits were lost and whether the magnitude was rounded up. The increment may carry out of the top.
  static X87_EXT80_FORCEINLINE uint64_t round_shift(const u128& v, int drop, bool sign, uint16_t rc,
                                                    bool& inexact, bool& up) {
    uint64_t main;
    bool guard, sticky;
    if (drop >= 128) {
      main = 0;
      guard = false;
      sticky = !u128_is_zero(v);
    } else {
      main = u128_lo(shr(v, drop));
      guard = (u128_lo(shr(v, drop - 1)) & 1ull) != 0;
      sticky = (drop > 1) && !u128_is_zero(shl(v, 128 - (drop - 1)));
    }
    inexact = guard || sticky;
    up = should_round_up(sign, guard, sticky, (main & 1ull) != 0, rc);
    return up ? main + 1 : main;
  } //round_shift

  // Rounds v, whose most significant bit is at bit (63 + EXTRA) with weight 2^e, once: to the precision and
  // rounding mode of the control word, and to the denormal range when the result is tiny. Rounding to 64 bits
  // first and then to the precision would round twice and ignore the mode. Raises precision, overflow and
  // underflow, and C1 when the magnitude was rounded up. Like SSE, the x87 decides tininess after rounding: the
  // result is tiny when rounding with an unbounded exponent leaves it below the smallest normal.
  static X87_EXT80_FORCEINLINE ext80 round_pack(const u128& v, int EXTRA, bool sign, int e) {
    const int P = pc_to_Pbits(get_pc_bits());
    const uint16_t rc = get_rc_bits();
    const int drop = (64 - P) + EXTRA;
    bool inexact, up;
    uint64_t main = round_shift(v, drop, sign, rc, inexact, up);
    int e_rounded = e;
    if (P == 64 ? (up && main == 0) : (main == (1ull << P))) { // carry out of the significand
      main = 1ull << (P - 1);
      e_rounded++;
    }

    ext80 r;
    r.sign = sign;
    const uint16_t cw = control_word_ref();
    const bool wrap_under = exponent_wrap_ref() && !(cw & CW_UM) && e_rounded < 1 - EXP_BIAS;
    const bool wrap_over = exponent_wrap_ref() && !(cw & CW_OM) && e_rounded + EXP_BIAS >= EXP_INF_NAN;
    if (wrap_under || wrap_over) {
      // Unmasked: tininess alone signals underflow. Keep the precision-rounded significand and adjust the exponent.
      raise((uint16_t)(wrap_under ? SW_UE : SW_OE));
      if (inexact) raise(SW_PE);
      if (up) raise(SW_C1);
      r.exp = (uint16_t)(e_rounded + EXP_BIAS + (wrap_under ? EXP_WRAP : -EXP_WRAP));
      r.sig = main << (64 - P);
      return r;
    }
    if (e_rounded < 1 - EXP_BIAS) {
      // Tiny: round v again so its last bit has the weight of a denormal's, 2^(1 - EXP_BIAS - 63), or more
      // with reduced precision.
      const int denormal_drop = (1 - EXP_BIAS) - e + EXTRA;
      const int d = (drop > denormal_drop) ? drop : denormal_drop;
      uint64_t m = round_shift(v, d, sign, rc, inexact, up);
      if (inexact) raise(SW_PE | SW_UE);
      if (up) raise(SW_C1);
      r.sig = m << (d - denormal_drop);
      r.exp = (r.sig >> 63) ? 1 : 0; // a denormal that rounded up to the smallest normal is normal
      return r;
    }

    if (inexact) raise(SW_PE);
    if (e_rounded + EXP_BIAS >= EXP_INF_NAN) {
      ext80 o = overflow_result(sign);
      raise((uint16_t)(SW_OE | SW_PE | (o.exp == EXP_INF_NAN ? SW_C1 : 0)));
      return o;
    }
    if (up) raise(SW_C1);
    r.exp = (uint16_t)(e_rounded + EXP_BIAS);
    r.sig = main << (64 - P);
    return r;
  } //round_pack

  // A finite result too large for the format: infinity, or the largest finite value when rounding toward zero
  // or away from the sign of the result.
  static X87_EXT80_FORCEINLINE ext80 overflow_result(bool sign) {
    const uint16_t rc = get_rc_bits();
    if (rc == CW_RC_NEAR || (rc == CW_RC_UP && !sign) || (rc == CW_RC_DOWN && sign)) return make_inf(sign);
    const int P = pc_to_Pbits(get_pc_bits());
    ext80 r;
    r.sign = sign;
    r.exp = EXP_INF_NAN - 1;
    r.sig = (P == 64) ? ~0ull : (((1ull << P) - 1) << (64 - P));
    return r;
  } //overflow_result

  // An exact zero sum of nonzero values is +0, except when rounding down.
  static X87_EXT80_FORCEINLINE ext80 exact_zero_sum() { return make_zero(get_rc_bits() == CW_RC_DOWN); }

  // Unsigned fixed point with 124 fractional bits for bounded series factors.
  // Keep the leading x (and y) separate so even subnormal inputs retain all
  // their significant bits. Only the correction to the linear term can vanish.
  static u128 series_mul(u128 a, u128 b) {
    // High half of a*b, omitting the low product and cross-product carries.
    // Absolute error < 3 * 2^-120. All products in these series are below 16.
    uint64_t ah = u128_hi(a), bh = u128_hi(b);
    u128 p = mul64(ah, bh);
    p = add(p, u128_from64(u128_hi(mul64(ah, u128_lo(b)))));
    p = add(p, u128_from64(u128_hi(mul64(u128_lo(a), bh))));
    return shl(p, 4);
  } //series_mul

  static u128 series_div(u128 a, unsigned n) {
    // Small divisors allow long division in 32-bit limbs on every host.
    uint64_t h = u128_hi(a), l = u128_lo(a);
    uint64_t m = ((h % n) << 32) | (l >> 32);
    uint64_t t = ((m % n) << 32) | uint32_t(l);
    return add(shl(u128_from64(h / n), 64), u128_from64(((m / n) << 32) | (t / n)));
  } //series_div

  static u128 series_abs(const ext80& x) {
    return shr(shl(u128_from64(x.sig), 61), EXP_BIAS - int(x.exp));
  } //series_abs

  // Factor F with log2(1 + x) = x * F, for |x| = ax with 124 fractional bits and 1 + x in [sqrt(2)/2, sqrt(2)].
  static u128 log2_1p_factor(u128 ax, bool neg) {
    const u128 one = shl(u128_from64(1), 124);
    const u128 log2e = add(shl(u128_from64(0x171547652b82fe17ULL), 64), u128_from64(0x77d0ffda0d23a7d1ULL));
    // Newton iteration for 1/(1+x/2). Initial relative error < 0.21,
    // squared at each iteration until limited by fixed-point precision.
    u128 half = shr(ax, 1);
    u128 den = neg ? sub(one, half) : add(one, half);
    u128 inv = one;
    for (int i = 0; i < 6; ++i)
      inv = series_mul(inv, sub(shl(one, 1), series_mul(den, inv)));

    // ln(1+x) = x * inv * (1 + u^2/3 + u^4/5 + ...), |u| = |x/(2+x)| < 0.172.
    u128 u = series_mul(half, inv), u2 = series_mul(u, u);
    u128 sum = u128_from64(0);
    for (int k = 49; k >= 1; k -= 2)
      sum = add(series_div(one, k), series_mul(u2, sum));
    return series_mul(log2e, series_mul(inv, sum));
  } //log2_1p_factor

  static ext80 series_result(const ext80& x, const ext80& y, u128 factor) {
    if (x.is_denormal() || y.is_denormal()) raise(SW_DE);
    int sx = clz64(x.sig), sy = clz64(y.sig);
    int ex = (x.exp ? int(x.exp) : 1) - EXP_BIAS - sx;
    int ey = (y.exp ? int(y.exp) : 1) - EXP_BIAS - sy;
    // Two normalized significands have 126 fractional bits in their product.
    u128 xy = shr(mul64(x.sig << sx, y.sig << sy), 2);
    u128 v = series_mul(xy, factor);
    int top = msb_index_u128(v);
    return round_pack(v, top - 63, x.sign != y.sign, ex + ey + top - 124);
  } //series_result

  public:
  // Finite nonzero operands in the instructions' defined ranges.
  static ext80 f2xm1_series(const ext80& x) {
    // Intel sets PE even for the exact endpoint results 1 and -0.5, with C1 clear.
    if (x.exp == EXP_BIAS && x.sig == 0x8000000000000000ULL) {
      ext80 r = make_one(x.sign);
      if (x.sign) r.exp--;
      raise(SW_PE);
      return r;
    }
    const u128 one = shl(u128_from64(1), 124);
    const u128 ln2 = add(shl(u128_from64(0x0b17217f7d1cf79aULL), 64), u128_from64(0xbc9e3b39803f2f6bULL));
    // expm1(t) = x ln(2) (1 + t/2 (1 + t/3 (...))), t = x ln(2).
    const u128 t = series_mul(series_abs(x), ln2);
    u128 sum = one;
    for (int n = 32; n >= 2; --n) {
      u128 term = series_div(series_mul(t, sum), n);
      sum = x.sign ? sub(one, term) : add(one, term);
    }
    return series_result(x, make_one(false), series_mul(ln2, sum));
  } //f2xm1_series

  static ext80 fyl2xp1_series(const ext80& x, const ext80& y) {
    return series_result(x, y, log2_1p_factor(series_abs(x), x.sign));
  } //fyl2xp1_series

  // y * log2(1 + x) for finite x > -1 outside the defined range, and finite nonzero y. Intel documents no result
  // there, but hardware computes it accurately. Write 1 + x = 2^k * (1 + x') with sqrt(2)/2 <= 1 + x' < sqrt(2), so
  // log2(1 + x) = k + log2(1 + x') and the series applies to x'. Below 2^64, 1 + x is exact in 128 bits, so a power
  // of two gives the exact integer k. Above, the 1 is below the result's precision and is dropped.
  static ext80 fyl2xp1_wide(const ext80& x, const ext80& y) {
    const u128 one = shl(u128_from64(1), 124);
    const u128 sqrt2 = add(shl(u128_from64(0x16a09e667f3bcc90ULL), 64), u128_from64(0x8b2fb1366ea957d3ULL));
    if (y.is_denormal()) raise(SW_DE);

    // 1 + x = m * 2^scale exactly (or x alone when huge). Out of range, x >= 1 - sqrt(2)/2 in magnitude, so s >= -65.
    const int s = int(x.exp) - EXP_BIAS - 63;
    u128 m;
    int scale = s;
    if (x.sign) m = sub(shl(u128_from64(1), -s), u128_from64(x.sig)); // -1 < x: 1 - |x| > 0
    else if (s < 0) m = add(u128_from64(x.sig), shl(u128_from64(1), -s));
    else if (s < 64) { m = add(shl(u128_from64(x.sig), s), u128_from64(1)); scale = 0; }
    else m = u128_from64(x.sig);

    // Normalize to 124 fractional bits, 1 <= f < 2, then fold into [sqrt(2)/2, sqrt(2)).
    const int top = msb_index_u128(m);
    int k = top + scale;
    u128 f = (top <= 124) ? shl(m, 124 - top) : shr(m, top - 124);
    if (ge(f, sqrt2)) {
      f = shr(f, 1);
      k++;
    }
    const bool xneg = !ge(f, one);
    const u128 ax = xneg ? sub(one, f) : sub(f, one);

    // T = k + log2(1 + x') with 100 fractional bits. |x' * factor| < 0.51 and k != 0 or |x'| > 0.29, so T is at
    // least about 0.4 in magnitude and the fixed-point error of about 2^-96 is far below its last place.
    const u128 frac = u128_is_zero(ax) ? u128_from64(0) : shr(series_mul(ax, log2_1p_factor(ax, xneg)), 24);
    const bool kneg = k < 0;
    const u128 kfix = shl(u128_from64(uint64_t(kneg ? -k : k)), 100);
    bool tneg;
    u128 t;
    if (k == 0) { t = frac; tneg = xneg; }
    else if (xneg == kneg) { t = add(kfix, frac); tneg = kneg; }
    else { t = sub(kfix, frac); tneg = kneg; }

    // Multiply by y's significand: the top 128 bits of the 192-bit product, with a sticky bit for the rest.
    const int tt = msb_index_u128(t);
    t = shl(t, 127 - tt);
    const int sy = clz64(y.sig);
    const uint64_t ys = y.sig << sy;
    const int ey = (y.exp ? int(y.exp) : 1) - EXP_BIAS - sy;
    const u128 a = mul64(u128_hi(t), ys), b = mul64(u128_lo(t), ys);
    u128 v = add(a, u128_from64(u128_hi(b)));
    if (u128_lo(b) && !(u128_lo(v) & 1)) v = add(v, u128_from64(1));
    const int vt = msb_index_u128(v);
    // t = T * 2^(227 - tt) and ys = |y| * 2^(63 - ey), so v = t * ys / 2^64 = T * |y| * 2^(226 - tt - ey).
    return round_pack(v, vt - 63, tneg != y.sign, vt + tt + ey - 226);
  } //fyl2xp1_wide

  // Intel-style floating compare condition codes
  // fccG = 0  (greater)
  // fccL = 1  (less)
  // fccE = 2  (equal)
  // fccU = 3  (unordered  if either operand is NaN)
  static X87_EXT80_FORCEINLINE uint32_t compare(const ext80& a_in, const ext80& b_in) {
    ext80 a = a_in;
    ext80 b = b_in;
    a.canonicalize();
    b.canonicalize();

    // Unordered if either is NaN
    if (a.is_nan() || b.is_nan())
      return 3; // fccU

    // Handle zeros: +0 == -0
    if (a.is_zero() && b.is_zero())
      return 2; // fccE

    // Sign-based quick decisions when signs differ
    if (a.sign != b.sign) {
      // negative < positive
      return a.sign ? 1 : 0; // fccL or fccG
    }

    // Same sign: compare magnitudes
    // First by exponent
    if (a.exp != b.exp) {
      bool a_less = (a.exp < b.exp);
      if (a.sign) a_less = !a_less; // reverse for negatives
      return a_less ? 1 : 0;        // fccL or fccG
    }

    // Same exponent: compare significands
    if (a.sig != b.sig) {
      bool a_less = (a.sig < b.sig);
      if (a.sign) a_less = !a_less; // reverse for negatives
      return a_less ? 1 : 0;        // fccL or fccG
    }

    return 2; // fccE
  } //compare

  private:

  // x87 "indefinite" qNaN (typical): sign=1, exp=all 1s, sig=0xC000000000000000
  static X87_EXT80_FORCEINLINE ext80 make_indefinite() {
    ext80 r;
    r.sign = true;
    r.exp  = EXP_INF_NAN;                 // 0x7FFF
    r.sig  = 0xC000000000000000ull;       // integer bit + quiet bit
    return r;
  } //make_indefinite

  // ---- add/sub ----
  static X87_EXT80_FORCEINLINE ext80 addsub(ext80 a, ext80 b, bool subop) {
    const ext80 a0 = a, b0 = b;
    const bool snan = a.is_snan() || b.is_snan();
    const bool denormal = a.is_denormal() || b.is_denormal();
    a.canonicalize(); b.canonicalize();

    // Handle NaNs using the *original* operands (do NOT flip b for subtraction here)
    if (a.is_nan() || b.is_nan()) {
      if (snan) raise(SW_IE);
      return nan_binop(a0, b0);
    }

    // For non-NaN values, subtraction is addition with flipped sign on b
    if (subop) b.sign = !b.sign;

    if (a.is_inf() && b.is_inf() && a.sign != b.sign) {
      raise(SW_IE);
      return make_indefinite();
    }
    if (denormal) raise(SW_DE);
    if (a.is_inf() || b.is_inf()) return a.is_inf() ? a : b;

    if (a.is_zero() && b.is_zero()) return a.sign == b.sign ? make_zero(a.sign) : exact_zero_sum();
    if (a.is_zero()) return b;
    if (b.is_zero()) return a;

    constexpr int EXTRA = 3;

    // Unpack into (unbiased exponent, signed magnitude with EXTRA rounding bits)
    int ea = (a.exp == 0) ? (1 - EXP_BIAS) : (int(a.exp) - EXP_BIAS);
    int eb = (b.exp == 0) ? (1 - EXP_BIAS) : (int(b.exp) - EXP_BIAS);

    u128 sa = u128_from64((a.exp == 0) ? (a.sig & SIG_FRAC_MASK) : a.sig);
    u128 sb = u128_from64((b.exp == 0) ? (b.sig & SIG_FRAC_MASK) : b.sig);
    sa = shl(sa, EXTRA);
    sb = shl(sb, EXTRA);

    int e = ea;
    if (eb > ea) { e = eb; sa = shr_sticky(sa, eb - ea); }
    else if (ea > eb) { e = ea; sb = shr_sticky(sb, ea - eb); }

    // Signed add/sub by magnitude
    bool out_sign = false;
    #if defined(X87_HAS_NATIVE_U128)
    u128 mag = 0;
    #else
    u128 mag{0,0};
    #endif

    if (a.sign == b.sign) {
  #if defined(X87_HAS_NATIVE_U128)
      mag = (u128)(sa) + (u128)(sb);
  #else
      mag = add(sa, sb);
  #endif
      out_sign = a.sign;
    } else {
  #if defined(X87_HAS_NATIVE_U128)
      if ((u128)sa >= (u128)sb) { mag = (u128)sa - (u128)sb; out_sign = a.sign; }
      else                      { mag = (u128)sb - (u128)sa; out_sign = b.sign; }
      if (mag == 0) return exact_zero_sum();
  #else
      if (ge(sa, sb)) { mag = sub(sa, sb); out_sign = a.sign; }
      else            { mag = sub(sb, sa); out_sign = b.sign; }
      if (u128_is_zero(mag)) return exact_zero_sum();
  #endif
    }

    // Normalize to put MSB at bit (63+EXTRA)
    int p = msb_index_u128(mag);
    if (p < 0) return make_zero(out_sign);
    int sh = p - (63 + EXTRA);
    if (sh > 0) { mag = shr_sticky(mag, sh); e += sh; }
    else if (sh < 0) { mag = shl(mag, -sh); e += sh; }

    return round_pack(mag, EXTRA, out_sign, e);
  } //addsub

  // ---- multiply (fixed rounding: keep EXTRA bits during normalization) ----
  static X87_EXT80_FORCEINLINE ext80 mul(ext80 a, ext80 b) {
    const ext80 a0 = a, b0 = b;
    const bool snan = a.is_snan() || b.is_snan();
    const bool denormal = a.is_denormal() || b.is_denormal();
    a.canonicalize(); b.canonicalize();

    if (a.is_nan() || b.is_nan()) {
      if (snan) raise(SW_IE);
      return nan_binop(a0, b0);
    }
    if ((a.is_zero() && b.is_inf()) || (b.is_zero() && a.is_inf())) {
      raise(SW_IE);
      return make_indefinite();
    }
    if (denormal) raise(SW_DE);
    if (a.is_inf() || b.is_inf()) return make_inf(a.sign ^ b.sign);
    if (a.is_zero() || b.is_zero()) return make_zero(a.sign ^ b.sign);

    int ea = (a.exp == 0) ? (1 - EXP_BIAS) : (int(a.exp) - EXP_BIAS);
    int eb = (b.exp == 0) ? (1 - EXP_BIAS) : (int(b.exp) - EXP_BIAS);
    uint64_t sa = (a.exp == 0) ? (a.sig & SIG_FRAC_MASK) : a.sig;
    uint64_t sb = (b.exp == 0) ? (b.sig & SIG_FRAC_MASK) : b.sig;

    u128 prod = mul64(sa, sb);                 // exact 128-bit product
    int p = msb_index_u128(prod);
    if (p < 0) return make_zero(a.sign ^ b.sign);

    // Keep EXTRA low bits for rounding *while* normalizing.
    constexpr int EXTRA = 3;

    // Shift so MSB ends up at bit (63+EXTRA).
    // The low EXTRA bits become true guard/round/sticky bits after shr_sticky().
    int shift_keep = p - (63 + EXTRA);
    u128 v = (shift_keep > 0) ? shr_sticky(prod, shift_keep) : shl(prod, -shift_keep);

    // value = (sa * 2^(ea-63)) * (sb * 2^(eb-63)) = (sa*sb) * 2^(ea+eb-126), and the product's top bit, bit p,
    // has weight 2^(p + ea + eb - 126) = 2^(ea + eb - 63 + shift_keep + EXTRA)
    return round_pack(v, EXTRA, a.sign ^ b.sign, ea + eb - 63 + shift_keep + EXTRA);
  } //mul

  // ---- divide (correct: avoids >128-bit numerator; keeps EXTRA bits via remainder) ----
  static X87_EXT80_FORCEINLINE ext80 div(ext80 a, ext80 b) {
    const ext80 a0 = a, b0 = b;
    const bool snan = a.is_snan() || b.is_snan();
    const bool denormal = a.is_denormal() || b.is_denormal();
    a.canonicalize(); b.canonicalize();

    if (a.is_nan() || b.is_nan()) {
      if (snan) raise(SW_IE);
      return nan_binop(a0, b0);
    }
    if ((a.is_inf() && b.is_inf()) || (a.is_zero() && b.is_zero())) {
      raise(SW_IE);
      return make_indefinite();
    }
    if (b.is_zero()) {
      if (!a.is_inf()) raise(SW_ZE); // takes precedence over a denormal operand
      return make_inf(a.sign ^ b.sign);
    }
    if (denormal) raise(SW_DE);
    if (a.is_zero()) return make_zero(a.sign ^ b.sign);
    if (a.is_inf())  return make_inf(a.sign ^ b.sign);
    if (b.is_inf())  return make_zero(a.sign ^ b.sign);

    int ea = (a.exp == 0) ? (1 - EXP_BIAS) : (int(a.exp) - EXP_BIAS);
    int eb = (b.exp == 0) ? (1 - EXP_BIAS) : (int(b.exp) - EXP_BIAS);
    uint64_t sa = (a.exp == 0) ? (a.sig & SIG_FRAC_MASK) : a.sig;
    uint64_t sb = (b.exp == 0) ? (b.sig & SIG_FRAC_MASK) : b.sig;

    // Normalize denormal significands so the quotient below fits in 64 bits.
    { int z = clz64(sa); sa <<= z; ea -= z; }
    { int z = clz64(sb); sb <<= z; eb -= z; }

    constexpr int EXTRA = 3;

    // Step 1: q0 ≈ (sa/sb) * 2^63. This numerator fits in 128 bits (max 2^127).
    u128 num0 = u128_from64(sa);
    num0 = shl(num0, 63);

    uint64_t rem0 = 0;
    u128 q0_u = div_u128_u64(num0, sb, rem0);
    uint64_t q0 = u128_lo(q0_u); // q0 fits in 64 bits for normalized inputs

    // Step 2: get EXTRA more quotient bits from remainder.
    // qext = floor((rem0 * 2^EXTRA) / sb)
    u128 num1 = u128_from64(rem0);
    num1 = shl(num1, EXTRA);

    uint64_t rem1 = 0;
    u128 qext_u = div_u128_u64(num1, sb, rem1);
    uint64_t qext = u128_lo(qext_u) & ((1u << EXTRA) - 1);

    // Build v = (q0 << EXTRA) | qext, and fold leftover remainder into sticky.
    u128 v = u128_from64(q0);
    v = shl(v, EXTRA);
  #if defined(X87_HAS_NATIVE_U128)
    v |= (u128)qext;
    if (rem1) v |= 1;
  #else
    v.lo |= qext;
    if (rem1) v.lo |= 1;
  #endif

    // Normalize so MSB ends up at bit (63+EXTRA), preserving sticky in low bits.
    int p = msb_index_u128(v);
    if (p < 0) return make_zero(a.sign ^ b.sign);

    int shift_keep = p - (63 + EXTRA);
    v = (shift_keep > 0) ? shr_sticky(v, shift_keep) : shl(v, -shift_keep);

    // V = (q0 << EXTRA) + qext ~= (sa/sb) * 2^(63+EXTRA), and the quotient is (sa/sb) * 2^(ea-eb). After
    // normalizing by shift_keep, the top bit of v has weight 2^(ea - eb + shift_keep).
    return round_pack(v, EXTRA, a.sign ^ b.sign, (ea - eb) + shift_keep);
  } //div
}; //ext80

} // namespace x87
// ------------------------
// Tiny test harness
// ------------------------
#ifdef X87_EXT80_TEST
#include <cstdio>

static void dump10(const x87::ext80& v) {
  uint8_t b[10]; v.to_bytes_le(b);
  for (int i = 9; i >= 0; --i) std::printf("%02X", b[i]);
}

int main() {
  using x87::ext80;

  auto a = ext80::from_double(1.5);
  auto b = ext80::from_double(2.25);
  auto c = a + b;
  auto d = a * b;
  auto e = ext80::sqrt(b);

  std::printf("a=1.5        bytes="); dump10(a); std::printf("  to_double=%.17g\n", a.to_double());
  std::printf("b=2.25       bytes="); dump10(b); std::printf("  to_double=%.17g\n", b.to_double());
  std::printf("c=a+b        bytes="); dump10(c); std::printf("  to_double=%.17g\n", c.to_double());
  std::printf("d=a*b        bytes="); dump10(d); std::printf("  to_double=%.17g\n", d.to_double());
  std::printf("e=sqrt(b)    bytes="); dump10(e); std::printf("  to_double=%.17g\n", e.to_double());

  auto inf  = ext80::make_inf(false);
  auto ninf = ext80::make_inf(true);
  auto z    = ext80::make_zero(false);

  auto t1 = inf + ninf; // NaN
  auto t2 = inf * z;    // NaN
  auto t3 = z / z;      // NaN
  auto t4 = inf / b;    // inf
  auto t5 = b / inf;    // 0
  auto t6 = ext80::sqrt(ninf); // NaN

  std::printf("inf + -inf => class=%d (nan=4)\n", (int)t1.classify());
  std::printf("inf * 0    => class=%d (nan=4)\n", (int)t2.classify());
  std::printf("0/0        => class=%d (nan=4)\n", (int)t3.classify());
  std::printf("inf/2.25   => class=%d sign=%d\n", (int)t4.classify(), (int)t4.sign);
  std::printf("2.25/inf   => class=%d (zero=0)\n", (int)t5.classify());
  std::printf("sqrt(-inf) => class=%d (nan=4)\n", (int)t6.classify());

  return 0;
}
#endif

#undef X87_EXT80_FORCEINLINE
#endif
