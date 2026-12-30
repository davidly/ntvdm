"""Check actual SDL mono output without opening the user's audio device."""
from array import array
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile

app = Path(__file__).resolve().with_name('pc.exe' if os.name == 'nt' else 'pc')
rate = 48000


def run(folder, *args, driver='disk'):
    raw = folder / 'sound.raw'
    if raw.exists():
        raw.unlink()
    env = dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER=driver,
               SDL_DISKAUDIOFILE=raw.name)
    flags = [] if os.name == 'nt' else ['-u']
    result = subprocess.run([str(app), '-r:.', *flags, *args], cwd=folder, env=env,
                   timeout=8, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if not raw.exists():
        return array('h')
    samples = array('h', raw.read_bytes())
    # SDL can convert the mono callback to stereo for the disk device.
    # Count frames, not interleaved channel samples, when measuring pitch.
    spec = re.search(rb'channels=(\d+) freq=(\d+)', result.stderr)
    if spec:
        channels, frequency = map(int, spec.groups())
        if frequency != rate or channels not in (1, 2):
            raise SystemExit(f'Unexpected SDL disk format: {spec.group()}')
        if channels == 2:
            if samples[::2] != samples[1::2]:
                raise SystemExit('Stereo channels differ for mono PC speaker output')
            samples = samples[::2]
    return samples


def check_tone(samples, expected, minimum=0.04):
    # Find the longest run of cycles at the requested pitch. Allow one
    # sample of quantization at either end of a cycle.
    crossings = [i for i in range(1, len(samples)) if samples[i-1] < 0 <= samples[i]]
    start = count = longest = span = 0
    for a, b in zip(crossings, crossings[1:]):
        if abs(b - a - rate / expected) > 2:
            count = 0
            continue
        if not count:
            start = a
        count += 1
        if count > longest:
            longest, span = count, b - start
    pitch = longest * rate / span if span else 0
    if span < minimum * rate or abs(pitch - expected) > expected * 0.01:
        raise SystemExit(f'Expected {expected} Hz, found {pitch:.1f} Hz for {span/rate:.3f}s')
    print(f'{pitch:.1f} Hz for {span/rate:.3f}s')


with tempfile.TemporaryDirectory() as directory:
    folder = Path(directory)
    # Wait for BIOS ticks via 0040:006C between port writes.
    def wait(ticks):
        return f'a1 6c 00 8b 1e 6c 00 29 c3 83 fb {ticks:02x} 72 f5 '

    code = ('b8 40 00 8e d8 b0 b6 e6 43 '  # PIT channel 2, square wave
            'b0 97 e6 42 b0 0a e6 42 '    # divisor 2711
            'e4 61 0c 03 e6 61 '          # enable speaker
            'e4 61 24 03 3c 03 74 05 b8 01 4c cd 21 '  # read back gate
            + wait(5) + 'e4 61 24 fc e6 61 ' + wait(4) +
            'b0 4b e6 42 b0 05 e6 42 b0 03 e6 61 ' + wait(5) +
            'b0 00 e6 61 b8 00 4c cd 21')
    (folder / 'PORTS.COM').write_bytes(bytes.fromhex(code))
    samples = run(folder, 'PORTS.COM')
    check_tone(samples, 440, 0.09)
    check_tone(samples, 880, 0.09)
    active = [i for i, sample in enumerate(samples) if abs(sample) > 500]
    if max(b - a for a, b in zip(active, active[1:])) < rate * 0.07:
        raise SystemExit('Speaker gate did not silence the output')

    for call in ('b4 02 b2 07 cd 21', 'b8 07 0e cd 10'):
        (folder / 'BELL.COM').write_bytes(bytes.fromhex(call + ' b8 00 4c cd 21'))
        check_tone(run(folder, 'BELL.COM'), 896)
    if run(folder, '-mute', 'BELL.COM'):
        raise SystemExit('Muted application opened the audio device')
    run(folder, 'BELL.COM', driver='unavailable')

    # PLAY waits on GW-BASIC's reprogrammed channel 0. At the normal BIOS
    # interrupt rate this takes over 15 seconds instead of about half a second.
    shutil.copyfile(app.parent.parent / 'gwbasic' / 'GWBASIC.EXE', folder / 'GWBASIC.EXE')
    shutil.copyfile(app.parent.parent / 'gwbasic' / 'SPEAKER.BAS', folder / 'TEST.BAS')
    samples = run(folder, 'GWBASIC.EXE', 'TEST.BAS')
    check_tone(samples, 440)
    check_tone(samples, 880)
    if run(folder, '-mute', 'GWBASIC.EXE', 'TEST.BAS'):
        raise SystemExit('Muted GW-BASIC opened the audio device')
    print('PC speaker tests passed.')
