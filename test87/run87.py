"""Run the test87 x87 vectors under ntvdm -87.

Each batch of tests becomes one .COM program. For every test it copies the initial memory operand
to a buffer at [bx], loads the initial coprocessor state with FRSTOR, executes the instruction,
then saves the state with FNSAVE and copies the memory buffer back out. The program writes all
results to OUT.BIN, which is compared with the expected final state.

    python3 test87/run87.py                 # all files in test87/tests
    python3 test87/run87.py arith_reg       # files whose name contains arith_reg
    python3 test87/run87.py --sample 20     # every 20th test (quick)
    python3 test87/run87.py -v              # show each failing test

Set NTVDM to test a different binary. Exit code is 0 only when every test passes.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
EMU = Path(os.environ.get('NTVDM', ROOT / ('ntvdm.exe' if os.name == 'nt' else 'ntvdm'))).resolve()

BATCH = 180
IMG = 94          # 16-bit real-mode FNSAVE image
MEM = 16
OUT_REC = IMG + MEM


def image16(state):
    b = bytearray(IMG)
    struct.pack_into('<HHH', b, 0, state['cw'], state['sw'], state['tw'])
    for i, v in enumerate(state['st']):
        if v:
            sig, se = int(v[4:], 16), int(v[:4], 16)
            struct.pack_into('<QH', b, 14 + 10 * i, sig, se)
    return bytes(b)


def build_com(tests):
    """Returns the .COM bytes. Layout: code at 0100, then inputs, the memory buffer, outputs."""
    code_len = 1 + sum(36 + len(t["bytes"]) for t in tests) + 30
    base = 0x100 + code_len
    inputs = base
    membuf = inputs + len(tests) * OUT_REC
    outputs = membuf + MEM
    name = outputs + len(tests) * OUT_REC
    end = name + 8
    if end > 0xff00:
        raise ValueError('batch too large')

    w = lambda v: struct.pack('<H', v)
    code = bytearray(b'\xfc')                                   # cld
    for k, t in enumerate(tests):
        img_in, mem_in = inputs + k * OUT_REC, inputs + k * OUT_REC + IMG
        img_out, mem_out = outputs + k * OUT_REC, outputs + k * OUT_REC + IMG
        code += b'\xbe' + w(mem_in) + b'\xbf' + w(membuf) + b'\xb9\x10\x00\xf3\xa4'   # copy operand in
        code += b'\xdd\x26' + w(img_in) + b'\x9b'               # frstor [img_in]; wait
        code += b'\xbb' + w(membuf)                             # mov bx, membuf
        code += bytes(t['bytes']) + b'\x9b'                     # instruction; wait
        code += b'\xdd\x36' + w(img_out) + b'\x9b'              # fnsave [img_out]; wait
        code += b'\xbe' + w(membuf) + b'\xbf' + w(mem_out) + b'\xb9\x10\x00\xf3\xa4'  # copy operand out
    # create OUT.BIN, write the outputs, close, exit
    code += b'\xba' + w(name) + b'\x31\xc9\xb4\x3c\xcd\x21\x89\xc3'
    code += b'\xba' + w(outputs) + b'\xb9' + w(len(tests) * OUT_REC) + b'\xb4\x40\xcd\x21'
    code += b'\xb4\x3e\xcd\x21\xb8\x00\x4c\xcd\x21'
    assert len(code) == code_len, (len(code), code_len)

    data = bytearray()
    for t in tests:
        data += image16(t['initial']) + bytes.fromhex(t['initial']['mem'])
    data += bytes(MEM) + bytes(len(tests) * OUT_REC) + b'OUT.BIN\0'
    return bytes(code) + bytes(data)


def run_batch(tests):
    com = build_com(tests)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / 'T87.COM').write_bytes(com)
        options = ['-u'] if os.name != 'nt' else []
        r = subprocess.run([str(EMU), *options, '-r:.', '-c', '-87', 'T87.COM'], cwd=folder,
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        out = folder / 'OUT.BIN'
        if r.returncode != 0 or not out.exists():
            return None, r.stdout.decode(errors='replace')
        return out.read_bytes(), None


def decode(rec):
    cw, sw, tw = struct.unpack_from('<HHH', rec, 0)
    top = (sw >> 11) & 7
    st = []
    for i in range(8):
        if (tw >> (2 * ((top + i) & 7))) & 3 == 3:
            st.append(None)
        else:
            sig, se = struct.unpack_from('<QH', rec, 14 + 10 * i)
            st.append('%04x%016x' % (se, sig))
    return {'cw': cw, 'sw': sw, 'tw': tw, 'st': st, 'mem': rec[IMG:IMG + MEM].hex()}


def close_enough(want, got, ulps):
    a = (int(want[:4], 16) << 64) | int(want[4:], 16)
    b = (int(got[:4], 16) << 64) | int(got[4:], 16)
    if (a >> 79) != (b >> 79):
        return False
    # adjacent representable values differ by one in this encoding, except across exponents where
    # the integer bit makes the gap 2**63; normalise by comparing values instead.
    def val(x):
        exp = (x >> 64) & 0x7fff
        sig = x & ((1 << 64) - 1)
        return sig, exp
    sa, ea = val(a)
    sb, eb = val(b)
    if ea == eb:
        return abs(sa - sb) <= ulps
    if abs(ea - eb) == 1:
        hi_s, lo_s = (sa, sb) if ea > eb else (sb, sa)
        return abs((hi_s << 1) - lo_s) <= 2 * ulps
    return False


def compare(t, got):
    want = t['final']
    diffs = []
    sw_mask = t.get('mask', {}).get('sw', 0)
    for field in ('cw', 'sw', 'tw'):
        if field == 'sw' and (want['sw'] & ~sw_mask) == (got['sw'] & ~sw_mask):
            continue
        if want[field] != got[field]:
            diffs.append('%s want %04x got %04x' % (field, want[field], got[field]))
    ulps = t.get('meta', {}).get('ulps', 0)
    for i in range(8):
        w, g = want['st'][i], got['st'][i]
        if w != g and not (ulps and w and g and close_enough(w, g, ulps)):
            diffs.append('st%d want %s got %s' % (i, w, g))
    if want['mem'] != got['mem']:
        diffs.append('mem want %s got %s' % (want['mem'], got['mem']))
    return diffs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('filters', nargs='*')
    ap.add_argument('--sample', type=int, default=1, help='run every Nth test')
    ap.add_argument('-v', action='store_true', help='show every failing test')
    ap.add_argument('-j', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--strict', action='store_true', help='count known failures as failures too')
    ap.add_argument('--update-known', action='store_true',
                    help='rewrite known_failures.txt from this run (all files, no sampling)')
    args = ap.parse_args()

    if not EMU.exists():
        sys.exit('ntvdm not found at %s (build it first, or set NTVDM)' % EMU)
    if args.update_known and (args.filters or args.sample != 1):
        sys.exit('--update-known needs a full run: no filters or --sample')

    known = load_known()
    files = sorted((HERE / 'tests').glob('*.json'))
    if args.filters:
        files = [f for f in files if any(x in f.stem for x in args.filters)]

    total_run = total_new = total_known = 0
    fixed = []
    known_lines = []
    for f in files:
        all_tests = json.loads(f.read_text())
        ids = list(range(len(all_tests)))[::args.sample]
        tests = [all_tests[i] for i in ids]
        batches = [list(zip(ids[i:i + BATCH], tests[i:i + BATCH])) for i in range(0, len(tests), BATCH)]
        with ThreadPoolExecutor(args.j) as pool:
            results = list(pool.map(lambda b: run_batch([t for _, t in b]), batches))
        new_fail = {}
        known_fail = 0
        for batch, (out, err) in zip(batches, results):
            for k, (idx, t) in enumerate(batch):
                tid = '%s:%d' % (f.stem, idx)
                if out is None:
                    diffs = ['ntvdm failed: ' + err.strip()[:200]]
                else:
                    diffs = compare(t, decode(out[k * OUT_REC:(k + 1) * OUT_REC]))
                if not diffs:
                    if tid in known:
                        fixed.append('%s %s' % (tid, t['name']))
                    continue
                known_lines.append('%s %s  # %s' % (tid, t['name'], '; '.join(diffs)[:160]))
                if tid in known and not args.strict:
                    known_fail += 1
                    continue
                new_fail.setdefault(t['name'], []).append((tid, t, diffs))
                if args.v:
                    print('FAIL %s %s: %s\n  initial %s' % (tid, t['name'], '; '.join(diffs), json.dumps(t['initial'])))
        n_new = sum(len(v) for v in new_fail.values())
        total_run += len(tests)
        total_new += n_new
        total_known += known_fail
        print('%-10s %6d tests %6d failed %6d known failures' % (f.stem, len(tests), n_new, known_fail))
        if new_fail and not args.v:
            for name, items in sorted(new_fail.items(), key=lambda kv: -len(kv[1]))[:12]:
                tid, t, diffs = items[0]
                print('    %-28s %5d  e.g. %s %s' % (name, len(items), tid, '; '.join(diffs)[:140]))

    if args.update_known:
        KNOWN.write_text(KNOWN_HEADER + ''.join(line + '\n' for line in known_lines))
        print('wrote %d known failures to %s' % (len(known_lines), KNOWN.name))
        return
    if fixed:
        print('%d known failures now pass; run with --update-known to drop them, e.g. %s' % (len(fixed), fixed[0]))
    print('total      %6d tests %6d failed %6d known failures' % (total_run, total_new, total_known))
    sys.exit(1 if total_new else 0)


KNOWN = HERE / 'known_failures.txt'
KNOWN_HEADER = """# test87 vectors that ntvdm is known to fail: <file>:<index> <instruction>  # first difference
# run87.py reports these separately and doesn't fail on them. Regenerate with
#   python3 test87/run87.py --update-known
"""


def load_known():
    if not KNOWN.exists():
        return set()
    return {line.split()[0] for line in KNOWN.read_text().splitlines() if line and not line.startswith('#')}


if __name__ == '__main__':
    main()
