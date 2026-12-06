# GSplus libretro core

Apple IIgs emulator [GSplus](https://github.com/digarok/gsplus) (KEGS 1.38 by Kent Dickey) as a libretro core. The emulator is unchanged; `gsplus/src/libretro/libretro.c` takes the place of the SDL driver. For the standalone GSplus see the [upstream repository](https://github.com/digarok/gsplus).

## Download

Test builds for Linux x86_64, Linux aarch64 and Windows x86_64, with `gsplus_libretro.info`, are on the [libretro-latest](https://github.com/WizzardSK/gsplus-libretro/releases/tag/libretro-latest) release. Put the core into RetroArch's `cores/` folder and the `.info` file into `info/`.

## Build

```
make -f Makefile.libretro                 # Linux, gsplus_libretro.so
make -f Makefile.libretro platform=win    # MSYS2/mingw, gsplus_libretro.dll
```

CI (`.github/workflows/libretro.yml`) builds Linux x86_64 and aarch64 and Windows x86_64 on every push to `libretro`.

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

- A disk image goes into the drive its size fits: 5.25" (slot 6) up to 140 KB and `.dsk/.do/.nib/.d13`, 3.5" (slot 5) up to 800 KB, a SmartPort hard disk (slot 7) above and `.hdv`. A `.woz` goes by its own disk type.
- A `config.kegs`-style file (`.kegs`, `.txt`, `.cfg`), such as the `config.txt` each eXoAppleIIGS game has, names the image in every drive (`s5d1 = Disk.2mg`, `s7d1 = game.po`). Relative names are taken from the file's own folder, without case. Its ROM path chooses ROM 01 (`ROM1`) or ROM 03; the other one is used if that one is missing.

The core writes the `config.kegs` KEGS runs with into `saves/gsplus/<content>.kegs`; settings changed in the F4 menu are kept there.

## Input

- Keyboard: the IIgs keyboard (Alt = Option, Super = Open-Apple). F4 opens KEGS's configuration menu.
- Mouse: the ADB mouse.
- RetroPad: the joystick, left stick or D-pad, A/Y button 0, B/X button 1.

## Not done yet

- Savestates
- Disk control (swapping disks from RetroArch's menu; use F4 for now)

## License

GPLv3, as GSplus and KEGS.
