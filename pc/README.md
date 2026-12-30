# IBM PC display for ntvdm

The PC app embeds ntvdm and displays DOS video memory in an SDL2 window. Windows, Linux and macOS share the same GUI code. You can still build and use the command-line emulator independently.

![Windows 3.0 running Solitaire in 640 × 480 VGA mode above the clickable IBM PC keyboard](solitaire.jpg)

## Controls

* **F12** hides or shows the keyboard. **F11** toggles fullscreen. F1 through F10 go to DOS.
* In Windows 3.0, click inside the monitor to capture the mouse. Press **Ctrl+F12** to release it for the host or the on-screen keyboard. Switching to another window also releases it.
* Click a key to type it, or hold it to repeat. Click Shift, Ctrl or Alt before another key to make a chord. Click a modifier again to cancel it.
* The [83-key IBM PC layout](https://www.minuszerodegrees.net/5150/keyboard/5150_keyboard_support.htm) has function keys on the left. The keypad controls the cursor until you click Num Lock. Caps Lock, Num Lock and Scroll Lock stay highlighted while active.
* Exit through the DOS program to save work. Closing the window stops the emulator.

The default 80 × 25 display uses the CGA 8 × 8 character ROM and a 4:3 picture with scanlines and a blinking cursor. Use `-C:43` or `-C:50` to start with more rows. The console options `-c` and `-d` have no effect in the GUI.

## CGA graphics

![The GW-BASIC sunset demo in the SDL2 PC window](cga.jpg)

Run the included [GW-BASIC demo](../gwbasic/CGA.BAS) from the repository root. Press a key to advance from the four-color sunset to the high-resolution wireframe, then to 40-column text and back to DOS.

On Linux or macOS, run

```sh
cd gwbasic
../pc/pc -u -r:. -cga GWBASIC.EXE CGA.BAS
```

On Windows, run

```bat
cd gwbasic
..\pc\pc.exe -r:. -cga GWBASIC.EXE CGA.BAS
```

The GUI supports 40- and 80-column text, 320 × 200 four-color graphics (BIOS modes 4 and 5) and 640 × 200 two-color graphics (mode 6). The monitor simulates RGBI output. Programs can draw through BIOS pixel calls or directly into the two interleaved banks at B800:0000 and B800:2000. Palette changes take effect even if the pixels stay the same.

Use `-cga` for programs that detect the graphics adapter. It suppresses EGA/VGA detection so Turbo Pascal 5.5 can select `CGA.BGI` automatically. Keep the driver and any required font files in the DOS program directory. Programs that select a CGA mode explicitly can run without the switch.

With `-cga`, the GUI uses a fixed CGA scan rate near 60 Hz. Composite artifact colors and custom 6845 timings are unsupported.

## EGA and VGA graphics

![The 256-color sunset from VIDEO.BAS running in the IBM PC app](vga.jpg)

The GUI reports a VGA color adapter with 256 KiB of video memory by default. Run the [Microsoft BASIC demo](../qbx/VIDEO.BAS) from the repository root. Press a key to advance from the EGA curves to the VGA wireframe, then to a 256-color sunset and back to DOS.

On Linux or macOS, run

```sh
cd qbx
../pc/pc -u -r:. QBX.EXE /RUN VIDEO.BAS
```

On Windows, run

```bat
cd qbx
..\pc\pc.exe -r:. QBX.EXE /RUN VIDEO.BAS
```

| BIOS mode | Resolution | Colors |
| --- | --- | --- |
| 0Dh | 320 × 200 | 16 |
| 0Eh | 640 × 200 | 16 |
| 0Fh | 640 × 350 | 4 monochrome levels |
| 10h | 640 × 350 | 16 |
| 11h | 640 × 480 | 2 |
| 12h | 640 × 480 | 16 |
| 13h | 320 × 200 | 256 |

Programs can use BIOS graphics calls, access video memory at A000:0000 and program the palette. The emulator handles plane selection, latches, color comparison, write modes 0–3, graphics pages and the VGA DAC. Turbo Pascal programs using the Graph unit need `EGAVGA.BGI` in the driver directory.

### Video memory and timing

The default GUI reserves A0000h–BFFFFh for video, leaving a 640 KiB ceiling for conventional RAM. In EGA/VGA graphics modes, [graphics controller register 6](https://courses.cs.vt.edu/~cs3204/fall2007/pintos-stanford-anon/specs/freevga/vga/graphreg.htm) selects the 128 KiB window, the 64 KiB window at A000h, or either 32 KiB window at B000h or B800h. Changing this register does not resize the DOS allocation pool.

For programs that need more memory, `-cga` and the text-only command-line emulator normally allow DOS allocations up to B8000h (736 KiB). The BIOS still reports 640 KiB. DOS and the program itself consume part of the available memory.

Programs can poll port 3DAh for display blanking (bit 0) and vertical retrace (bit 3). Timing follows the [VGA CRT controller counters](https://jhuopsys.github.io/spring2026/assign/pintos/specs/freevga/vga/crtcreg.htm) and the pixel clock. Use `-x` to advance the scan from emulated CPU cycles. SDL presents complete frames independently, so changes made partway through a scanline or frame may appear across the entire picture.

The GUI supports common 320-pixel-wide unchained Mode X layouts, including 320 × 240 with page flipping. The display reads the programmed start address, row stride, horizontal panning and split-screen line. Arbitrary modelines and VESA/SVGA modes remain unsupported. The taller BIOS graphics fonts are scaled from the PC character ROM.

## DOS mouse

Move the pointer over the monitor to use the mouse in DOS programs. The GUI provides an INT 33h driver automatically. Clicks on the keyboard still type keys. F12 hides the keyboard without changing the DOS mouse position range.

The driver supports three buttons, position and motion queries, movement limits, press and release counts, event callbacks, and custom cursors in text, CGA, EGA and VGA modes. The GUI also supports three-byte relative PS/2 packets via the INT 15h/C2h BIOS interface and INT 71h. Direct serial and PS/2 controller access is unsupported.

## Windows 3.0 in real mode

Use a writable copy of an installed Windows 3.0 directory named `WIN3` in a dedicated folder. The tested installations use MOUSE.DRV and have program groups pointing to `C:\WIN3`. Windows may update its settings on exit.

For a Windows installation configured with `CGA.DRV`, run the following command from inside the copied WIN3 directory. Adjust the path to your GUI executable.

```bat
F:\github\ntvdm\pc\pc.exe -r:.. -cga "-e:PATH=C:\WIN3;C:\WIN3\SYSTEM,TEMP=C:\WIN3" WIN.COM /R
```

On Linux, use uppercase DOS filenames and add `-u`.

```sh
~/github/ntvdm/pc/pc -u -r:.. -cga '-e:PATH=C:\WIN3;C:\WIN3\SYSTEM,TEMP=C:\WIN3' WIN.COM /R
```

For **640 × 480, 16-color VGA**, use a Windows 3.0 installation configured with Microsoft's `VGA.DRV` and matching VGA fonts. Run Windows Setup to change the display driver if necessary. The `-186` option enables the immediate shifts that VGA.DRV uses. Omit `-cga` so the emulator exposes VGA.

```bat
F:\github\ntvdm\pc\pc.exe -186 -r:.. "-e:PATH=C:\WIN3;C:\WIN3\SYSTEM,TEMP=C:\WIN3" WIN.COM /R
```

```sh
~/github/ntvdm/pc/pc -186 -u -r:.. '-e:PATH=C:\WIN3;C:\WIN3\SYSTEM,TEMP=C:\WIN3' WIN.COM /R
```

The parent directory becomes drive C. In Program Manager, choose **File → Run**, type **CALC**, then press Enter. Alt+F4 closes Calculator. Press Alt+F4 again and confirm to exit Windows.

Both CPU settings support real mode only. Standard and 386 enhanced modes require a newer CPU. While captured, the Windows mouse driver receives relative movement even when a drag would take the host pointer beyond the monitor edges.

## PC speaker

Sound is on by default. Use `-mute` to run silently. The GUI opens an SDL2 audio device when the first tone or bell is requested. If audio is unavailable, the DOS program continues to run.

Try the [GW-BASIC speaker test](../gwbasic/SPEAKER.BAS) from the `gwbasic` directory. It plays 440 Hz and 880 Hz using `SOUND` and `PLAY`.

* Windows — `..\pc\pc.exe -r:. GWBASIC.EXE SPEAKER.BAS`
* Linux and macOS — `../pc/pc -u -r:. GWBASIC.EXE SPEAKER.BAS`

The GUI supports BIOS and DOS bells and square-wave tones from timer channel 2, including Turbo Pascal’s `Sound` and `NoSound`. It also handles the faster channel 0 interrupts used by BASIC. Programs that time sounds with CPU loops may need `-s:4770000`. Audio plays in real time, so accelerated virtual time (`-x`) can shorten or skip tones. Direct speaker-bit sample playback and sound cards are unsupported.

## Linux, WSLg and macOS

On Ubuntu install the build tools with `sudo apt install build-essential pkg-config libsdl2-dev curl libdigest-sha-perl`. On a Mac with Xcode command line tools, run `brew install pkg-config sdl2`.

From the repository root, run

```sh
./pc/m.sh
./pc/pc -v
```

Start the app in the directory containing your DOS files. For example, if the repository is under `~/github` and the files have uppercase names, run

```sh
~/github/ntvdm/pc/pc -u -r:. TURBO.EXE HELLO.PAS
```

## Windows

With Visual Studio C++ tools and the Windows SDK installed, run `pc\m.bat` for MSVC or `pc\mclang.bat` for Clang from the repository root. The Clang build finds `clang++.exe` on `PATH`, in standard LLVM folders or in Visual Studio.

Both scripts download and verify the SDL2 development package on first use and copy `SDL2.dll` beside `pc\pc.exe`. To use an existing Visual C++ SDL2 SDK, set `SDL2_DIR` to its directory containing `include` and `lib`.

From your DOS program directory, run

```bat
F:\github\ntvdm\pc\pc.exe -r:. TURBO.EXE HELLO.PAS
```

Both builds download and verify [CGA.F08](https://github.com/viler-int10h/vga-text-mode-fonts/blob/master/FONTS/PC-IBM/CGA.F08) and embed it in the executable. For an offline build, put that file in `pc` and install SDL2 first.

## Smoke test

Run `./pc/smoke.sh` on Linux or macOS, or `powershell -NoProfile -ExecutionPolicy Bypass -File pc\smoke.ps1` on Windows. On headless Linux, use `SDL_VIDEODRIVER=dummy ./pc/smoke.sh`.

The temporary test build switches fullscreen on and off, ignores an F11 repeat, and hides and restores the keyboard. The DOS program in `smoke.hex` checks its argument, BIOS F10 and Shift+K input, and the corresponding press and release scan codes on port 60h. It exits with code 75 on success.

The smoke build also checks CGA scanlines and palette changes before the CRT effects. After building the regular GUI, run `python3 pc/test_cga.py` (Windows `python pc\test_cga.py`) to check BIOS services, direct video memory, text pages and mode switches using SDL’s dummy driver.

Run `python3 pc/test_vga.py` (Windows `python pc\test_vga.py`) to exercise BIOS modes 0Dh–13h, graphics memory windows, palette registers, retrace periods, DOS file transfers and Microsoft BASIC graphics. The SDL smoke test also checks scan timing, Mode X page flips, panning and split screens.

Run `python3 pc/test_mouse.py` (Windows `python pc\test_mouse.py`) to build a temporary GUI and test the PS/2 BIOS and INT 33h with simulated SDL input in text, CGA, EGA and VGA modes.

Run `python3 pc/test_speaker.py` (Windows `python pc\test_speaker.py`) to measure pitch, check speaker gating, and exercise the bell, GW-BASIC and mute paths. The test uses SDL's disk audio driver in a temporary directory. SDL logs the file output as a critical message even on success. The missing-device test deliberately prints an audio warning.
