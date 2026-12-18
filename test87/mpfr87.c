// mpfr87: correctly rounded (64-bit significand, round to nearest) transcendental results for test87.
// Used by generate.py, because Rosetta 2's FYL2XP1 and FSIN are not accurate to the last bits.
//   clang -O2 mpfr87.c -I/opt/homebrew/include -L/opt/homebrew/lib -lmpfr -lgmp -o mpfr87
// stdin: "<op> <st0 se> <st0 sig> <st1 se> <st1 sig>" in hex.  stdout: the result(s) as 20 hex digits.
// fsincos prints sin then cos.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <mpfr.h>
static void set80(mpfr_t x, unsigned se, uint64_t sig) {
    mpfr_set_ui_2exp(x, sig >> 32, 32, MPFR_RNDN); mpfr_add_ui(x, x, sig & 0xffffffff, MPFR_RNDN);
    mpfr_mul_2si(x, x, (long)((se & 0x7fff) ? (se & 0x7fff) : 1) - 16383 - 63, MPFR_RNDN);
    if (se & 0x8000) mpfr_neg(x, x, MPFR_RNDN);
}
static void out(mpfr_t r) {
    mpfr_t q; mpfr_init2(q, 64); mpfr_set(q, r, MPFR_RNDN);
    if (mpfr_zero_p(q)) { printf(" %04x0000000000000000", mpfr_signbit(q) ? 0x8000 : 0); return; }
    mpfr_exp_t e = mpfr_get_exp(q);
    unsigned se = (unsigned)(e - 1 + 16383) | (mpfr_signbit(q) ? 0x8000 : 0);
    mpfr_abs(q, q, MPFR_RNDN); mpfr_mul_2si(q, q, 64 - e, MPFR_RNDN);
    mpz_t z; mpz_init(z); mpfr_get_z(z, q, MPFR_RNDN);
    printf(" %04x%016llx", se, (unsigned long long) mpz_get_ui(z)); mpz_clear(z); mpfr_clear(q);
}
int main() {
    char op[16]; unsigned e0, e1; unsigned long long s0, s1;
    mpfr_t x, y, r, t; mpfr_inits2(256, x, y, r, t, (mpfr_ptr)0);
    while (scanf("%15s %x %llx %x %llx", op, &e0, &s0, &e1, &s1) == 5) {
        set80(x, e0, s0); set80(y, e1, s1);
        if (!strcmp(op, "f2xm1")) { mpfr_exp2(r, x, MPFR_RNDN); mpfr_sub_ui(r, r, 1, MPFR_RNDN); out(r); }
        else if (!strcmp(op, "fyl2x")) { mpfr_log2(r, x, MPFR_RNDN); mpfr_mul(r, r, y, MPFR_RNDN); out(r); }
        else if (!strcmp(op, "fyl2xp1")) { mpfr_log1p(r, x, MPFR_RNDN); mpfr_const_log2(t, MPFR_RNDN); mpfr_div(r, r, t, MPFR_RNDN); mpfr_mul(r, r, y, MPFR_RNDN); out(r); }
        else if (!strcmp(op, "fpatan")) { mpfr_atan2(r, y, x, MPFR_RNDN); out(r); }
        else if (!strcmp(op, "fptan")) { mpfr_tan(r, x, MPFR_RNDN); out(r); }
        else if (!strcmp(op, "fsin")) { mpfr_sin(r, x, MPFR_RNDN); out(r); }
        else if (!strcmp(op, "fcos")) { mpfr_cos(r, x, MPFR_RNDN); out(r); }
        else if (!strcmp(op, "fsincos")) { mpfr_sin(r, x, MPFR_RNDN); out(r); mpfr_cos(r, x, MPFR_RNDN); out(r); }
        printf("\n");
    }
}
