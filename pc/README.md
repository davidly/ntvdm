# IBM PC text display for ntvdm

Run DOS text programs in a window styled after an IBM PC with a CGA card and an RGBI color monitor. The default 80 × 25 screen uses 8 × 8 ROM glyphs, a 640 × 200 raster, and a 4:3 picture. The renderer simulates curved glass, scanlines, light bleed, and a blinking underline cursor.

![Turbo Pascal 5.5 with its File menu open](turbo.jpg)

## Linux, WSLg and macOS

The SDL2 frontend uses the same CRT renderer and character ROM as the Windows version. It connects to ntvdm over a private pseudoterminal and uses libvterm to read the screen. F11 toggles borderless fullscreen. Quit inside the guest to save work. Closing the window terminates the emulator.

Install the build dependencies on Ubuntu with `sudo apt install build-essential pkg-config libsdl2-dev libvterm-dev curl libdigest-sha-perl`. On a Mac with the Xcode command line tools, use `brew install pkg-config sdl2 libvterm`. Linux was tested under WSLg.

From the repository root, build and check the version with

```sh
./pc/m.sh
./pc/pc -v
```

The build checks the ROM digest and embeds the ROM. To build offline, place `CGA.F08` in this directory. Keep `ntvdm` beside the frontend or one directory above it. Run the frontend from the directory containing your DOS files. For example, with the repository under `~/github`, run

```sh
~/github/ntvdm/pc/pc -u -r:. TURBO.EXE HELLO.PAS
```

Use the matching ntvdm build from this checkout. It reports row changes through the private terminal and accepts Kitty keyboard events from SDL, including modifier presses and releases. The initial size is 80 × 25. Use `-C:43` or `-C:50` for taller modes. The `-u` in the example selects uppercase DOS filenames on disk.

After building, run `./pc/smoke.sh` from the repository root on macOS or Linux. It builds a temporary frontend and sends synthetic F11 and K key events through SDL. It checks fullscreen entry and restoration, DOS arguments, BIOS keyboard input and the guest exit code. It needs a graphical session. On headless Linux with Xvfb and xauth installed, use `xvfb-run -a ./pc/smoke.sh`.

## Windows build

From the ntvdm repository root, with Visual Studio C++ tools and the Windows SDK installed, run

```bat
pc\m.bat
```

The script builds ntvdm.exe if missing. It downloads [CGA.F08 from the VGA text mode font collection](https://github.com/viler-int10h/vga-text-mode-fonts/blob/master/FONTS/PC-IBM/CGA.F08) on the first build, checks its SHA-256 digest, and embeds it in pc.exe. For an offline build, place the same 2,048-byte file in this directory first.

## Run on Windows

From the directory containing your DOS program, use the usual ntvdm arguments. For example,

```bat
C:\github\ntvdm\pc\pc.exe -r:. TURBO.EXE HELLO.PAS
```

* **F11** toggles borderless fullscreen on the current monitor.
* **Alt+F4** goes to DOS. Exit through the DOS program to save work. Clicking the window's **X** terminates the emulator immediately.
* The window closes when ntvdm exits and pc.exe returns its exit status.

The launcher finds ntvdm.exe alongside pc.exe or one directory above. It keeps the caller's working directory and passes the command line through, adding `-C` unless a console mode was supplied and `-d` to retain the final screen. Help and version requests go straight to ntvdm. Short runs (under 500 ms), errors, and performance requests also copy the final screen text to the calling console.

This frontend reads ntvdm's private Windows console and sends keyboard events back to it. It displays text cells only. It does not emulate CGA graphics modes or a programmable cursor shape.

## Windows smoke test

Close any existing IBM PC windows. From the repository root, run

```bat
powershell -NoProfile -ExecutionPolicy Bypass -File pc\smoke.ps1
```

The test creates a temporary DOS program and checks argument passing, F11 and key repeat, restored window bounds, BIOS keyboard input, exit status, and automatic window closure.
