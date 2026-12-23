# GSplus libretro core

Apple IIgs emulator [GSplus](https://github.com/digarok/gsplus) (KEGS 1.38 by Kent Dickey) as a libretro core. The emulator is unchanged; `gsplus/src/libretro/libretro.c` takes the place of the SDL driver. For the standalone GSplus see the [upstream repository](https://github.com/digarok/gsplus).

## Download

Test builds for Linux x86_64, Linux aarch64 and Windows x86_64, with `gsplus_libretro.info`, are on the [libretro-latest](https://github.com/WizzardSK/gsplus-libretro/releases/tag/libretro-latest) release. Put the core into RetroArch's `cores/` folder and the `.info` file into `info/`.

## Build

```
make -f Makefile.libretro                 # Linux, gsplus_libretro.so
make -f Makefile.libretro platform=win    # MSYS2/mingw, gsplus_libretro.dll
```

CI (`.github/workflows/libretro.yml`) builds Linux x86_64 and aarch64, Windows x86_64 and Android arm64-v8a on every push to `libretro`.

## ROM

Put an Apple IIgs ROM in RetroArch's `system/gsplus/` folder:

- `ROM.03` (256 KB). From MAME's `apple2gs` set: `341-0728`, then the second 64 KB of `341-0748`, then its first 64 KB:
  ```
  dd if=341-0748 of=tmp1 bs=64k skip=1
  dd if=341-0748 of=tmp2 bs=64k count=1
  cat 341-0728 tmp1 tmp2 > ROM.03
  ```
- `ROM.01` (128 KB): `342-0077-b` from MAME's `apple2gsr1` set.

`ROM`, `ROM3`, `APPLE2GS.ROM2` and the other names KEGS knows are found too, also directly in `system/`.

## Content

- An `.m3u` playlist lists the disks of a game, one per line; the first goes in.
- A disk image goes into the drive its size fits: 5.25" (slot 6) up to 140 KB and `.dsk/.do/.nib/.d13`, 3.5" (slot 5) up to 800 KB, a SmartPort hard disk (slot 7) above and `.hdv`. A `.woz` goes by its own disk type.
- A `config.kegs`-style file (`.kegs`, `.txt`, `.cfg`), such as the `config.txt` each eXoAppleIIGS game has, names the image in every drive (`s5d1 = Disk.2mg`, `s7d1 = game.po`). Relative names are taken from the file's own folder, without case. Its ROM path chooses ROM 01 (`ROM1`) or ROM 03; the other one is used if that one is missing.

The core writes the `config.kegs` KEGS runs with into `saves/gsplus/<content>.kegs`, anew at every start; the battery RAM (the Control Panel's settings) carries over from the last run.

## Disk control

On Android the content can be in a folder RetroArch opens through the storage access framework (saf://, such as an SD card): `.m3u` and `config.kegs` files are read through RetroArch's VFS, and each disk image is copied once into `saves/gsplus/`, where the core then reads and writes it (KEGS works on file descriptors, which such a path has none of).

RetroArch's Disc Control menu swaps the content's 3.5" and 5.25" disks (the drives of a `config.kegs`, the lines of an `.m3u`) in the drive the first one is in; Load New Disc adds any image.

## Core options

KEGS's F4 configuration panel is not in this core; its settings are core options instead:

- System: ROM version (Auto, ROM 03, ROM 01), expansion memory, CPU speed (1 MHz, 2.8 MHz, ZipGS, unlimited), ZipGS speed, text page 2 shadow
- Video: 3200 color mode, centering of the 8-bit video modes
- Input: Open-Apple key (Alt or Super), joystick source (RetroPad, mouse, keypad), swap and invert joystick

ROM version and expansion memory apply when the content is restarted, the rest at once. Content Default keeps what the content's own configuration sets.

## Input

- Keyboard: the IIgs keyboard (Alt = Open-Apple, Super = Option, or the other way round with the Open-Apple Key option).
- Mouse: the ADB mouse.
- RetroPad: the joystick (Joystick option), left stick or D-pad, A/Y button 0, B/X button 1.

## Savestates

Savestates hold the whole machine: CPU, memory, soft switches, sound, video, keyboard and mouse, and each drive's head. The disk images are not in them: KEGS writes to an image as the machine does, so loading a state does not undo what was written to a disk since. A state loads only into the same ROM version and memory size it was saved with.

## License

GPLv3, as GSplus and KEGS.
