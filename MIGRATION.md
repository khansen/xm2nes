# Upgrading to version 7

## Existing NES projects

Keep using `xm2nes` with XORcyst. For example, this rule converts the
whole song and replaces the include only after conversion succeeds.

```make
song.inc: song.xm instruments.map
	xm2nes --instruments-map=instruments.map --output=$@ $<
```

A four-channel XM now gets a disabled fifth slot (`$FF`) for DMC.
Remove any manual padding before the instrument pointer. If you built
the converter into another program, `xm2nes.h` and `convert_xm_to_nes`
are gone. Use the command line or adapt your integration to `convert.h`.

## Check every project

- **Order ranges.** Both ends are inclusive and must exist. Use
  `--order-start=3` for order 3 through the end. Drop `--order-end=255`
  if you used it to mean the last order. Reversed ranges and
  out-of-range endpoints now fail.
- **Inputs.** Supply one XM per invocation. List each channel once.
  For filenames starting with a dash, use a path and a valid label,
  for example `xm2nes --label-prefix=intro ./-intro.xm`. Check numeric
  values and repeated map attributes if an existing map fails.
- **XM validation.** The reader checks header fields and packed pattern
  lengths. Re-export malformed modules. Use 1 to 32 channels, 1 to 256
  orders and 1 to 256 patterns. NES accepts initial speeds of 1 to 255.
  For the other players, use 1 to 253. They can interpret the highest
  accepted speed (254) as a disabled channel.
- **Output.** All converters now pad missing tracks with disabled slots.
  The GB, GG, SMS and GBA tools join `xm2nes` in refusing symbolic links
  and other non-regular destinations. Pass the actual file to `--output`.
- **Scripts.** `--verbose` prints the XM header to standard error.
  Standard output carries only assembly during conversion. `--usage`
  lists the same options as `--help`. Check exit status for failure.

## Other players

Choose the command by player even when projects share an assembler.

| Previous build or workflow | Version 7 command |
| --- | --- |
| Game Boy, `xm2gb` branch, RGBDS | `xm2gb` |
| Game Boy with WLA-DX, including scripts that rewrote RGBDS directives | `xm2gb --asm=wla-dx` |
| Game Gear, `xm2gb-wla-dx` branch | `xm2gg` |
| Master System with FM, `xm2gb-wla-dx-nextgen` branch | `xm2sms` |
| Game Boy Advance, `xm2gba` branch | `xm2gba` |

Both WLA-DX branches built a binary called `xm2gb`. Remove any copying
or renaming steps. Renaming an executable keeps its player. Replace the
WLA-GB directive rewrite with a direct conversion.

```make
XM2GB ?= xm2gb
song.inc: song.xm instruments.txt
	"$(XM2GB)" --asm=wla-dx --instruments-map=instruments.txt --output=$@ $<
```

Update build checks that look for `by xm2gb` in the first line. Game
Gear should check for `by xm2gg` and a shared pattern table. Master
System should check for `by xm2sms` and a pattern table per active track.

**Master System.** Each track now allows 128 patterns, down from 240.
The player loses the high bit when doubling the pattern index. The
256-byte order limit still applies separately to each track. Headers
have at least 13 slots and keep extra disabled slots. If an XM has
active channels above 12, exclude them explicitly.

```sh
xm2sms --channels=0,1,2,3,4,5,6,7,8,9,10,11,12 --instruments-map=instruments.txt --output=song.inc song.xm
```

## Installing and checking the upgrade

1. Try `make install prefix="$HOME/.local/xm7"` and put that prefix's
   `bin` directory first on `PATH`. Installing in an existing prefix
   replaces matching commands, including any older `xm2gb`. By default,
   `make uninstall` removes all five converters and their manuals.
   See [INSTALL](INSTALL) to select which tools to install or remove.
2. Manuals go in `prefix/share/man/man1`. Check `man -aw xm2nes` for a
   stale page because 6.0.3 picked a directory from `manpath`. If
   needed, uninstall 6.0.3 from its original build **before** reusing
   its prefix. Use `bindir` and `mandir` for custom locations in place
   of `exec_prefix` and `datarootdir`.
3. For automated builds, pin one release archive for all five commands
   and record the SHA-256 of that archive. Check both command name and
   version with `--version`. Allow the exact suffix when testing an
   alpha, such as `7.0.0-alpha.1`.
4. Regenerate includes from the original XMs and maps. Expect a new
   generator comment. Investigate other changes, especially header
   padding, then rebuild and compare playback with a known good build.
