# test87: x87 instruction vectors

About 34,000 single-instruction tests of ntvdm's 8087 emulation, in the spirit of test86.
Each test gives the instruction bytes, the coprocessor state before (control, status and
tag words, ST0-ST7 as 80-bit hex, and a 16-byte memory operand at `[bx]`) and the expected
state after.

    python3 test87/run87.py                # all vectors, about a second
    python3 test87/run87.py store misc     # files whose names contain store or misc
    python3 test87/run87.py --sample 10    # every 10th test
    python3 test87/run87.py -v --strict    # show every failure, including known ones

`run87.py` turns batches of tests into .COM programs that FRSTOR the initial state, run the
instruction, FNSAVE the result and write it to a file, then runs them with `ntvdm -87`. So
each test goes through the CPU's ESC decoding and addressing as well as `i8087.hxx`.

`known_failures.txt` lists the vectors ntvdm fails today. They're reported but don't fail the
run, so a new failure stands out. After fixing something, `--update-known` rewrites the list.

## Files

| File | Tests |
|---|---|
| load.json | FLD m32/m64/m80, FILD m16/m32/m64, FBLD, FLD ST(i), the constants under each rounding mode, loads onto a full stack |
| store.json | FST/FSTP m32/m64/m80, FIST/FISTP m16/m32/m64, FBSTP under each rounding mode, FST/FSTP ST(i), stores from an empty stack |
| arith_reg.json | D8, DC and DE register forms: every ordered pair of special values, and random values under all 12 rounding x precision settings |
| arith_mem.json | D8, DC, DA and DE memory forms with real4, real8, int32 and int16 operands |
| compare.json | FTST, FXAM, FCOMPP, FUCOM, FUCOMP, FUCOMPP |
| misc.json | FCHS, FABS, FSQRT, FRNDINT, FXTRACT, FSCALE, FPREM, FPREM1, FXCH, FFREE, FINCSTP, FDECSTP, FNOP, FNCLEX, FNINIT, FLDCW, FNSTCW, FNSTSW |
| trans.json | F2XM1, FYL2X, FYL2XP1, FPTAN, FPATAN within the 8087's documented input ranges; FSIN, FCOS, FSINCOS for \|x\| <= 1 |

The special values include signed zeros, denormals, the smallest and largest normals, infinities,
quiet and signaling NaNs, values on rounding boundaries and, for some instructions, the formats
the 80387 calls unsupported (unnormals, pseudo-denormals, pseudo-infinity and pseudo-NaN).

## How the expected results were made

`generate.py` builds the tests and runs each instruction on the host's x87 with `gen87.c`, an
x86-64 program. On Apple Silicon it runs under Rosetta 2, and Rosetta's x87 is a software
emulation that isn't quite right, so results are checked independently:

* `x87ref.py` computes exact results with Python fractions for arithmetic, square root,
  integer, BCD and real stores on ordinary operands (about 12,500 tests), including the
  PE and C1 flags. Where Rosetta differs, the exact result is used. That fixed 6
  divisions that round near a halfway point.
* Transcendental results come from MPFR (`mpfr87.c`), correctly rounded, with a 2 ulp
  tolerance and PE ignored. Rosetta's FYL2XP1 was up to 109 ulps off. C1 is ignored for
  all transcendental tests, since it's undefined after them on the 8087.
* Rosetta sets PE for FPTAN and FSINCOS on a full stack, where nothing is computed, so
  PE is ignored for those two tests.
* Rosetta's FBLD doesn't check for stack overflow, and it rejects the undocumented DC/DE
  FCOM aliases. Those tests run an equivalent instruction on the host.

The expected results are therefore 80387-style behavior, with these 8087 adjustments:

* FNINIT sets the control word to 03FFh (IEM set), as on the 8087.
* Tests use affine infinity (control word bit 12 set). Projective mode is covered by
  `tests/test_8087.py`, from the 8087 manual.
* Exceptions are masked. Unmasked responses and the NMI are in `tests/test_8087.py`.
* Two NaN operands with equal significands and different signs give the positive one, as
  Rosetta 2 and x64os do (Intel documents only that the larger significand wins).

Regenerating needs an x86-64 host or Rosetta, a C compiler, and MPFR (`brew install mpfr`):

    python3 test87/generate.py

Generation is deterministic (fixed seeds), so the files only change when the generator does.
After regenerating, rerun `run87.py --update-known`, since test numbers may change.
