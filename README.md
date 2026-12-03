# Tides of War on Linux (Wine)

An installer that makes **Tides of War** (Devil's Thumb Entertainment / GT
Interactive, 1998), a naval strategy game for Windows 95/98, playable under
Wine: full screen, textured ships, CD music from both CDs, and saved campaign
progress.

You need your own copy of the game; nothing of the game is included here. See
[Your copy of the game](#your-copy-of-the-game) for the images `install.sh`
accepts. About the game: [MobyGames](https://www.mobygames.com/game/42138/tides-of-war/),
[PCGamingWiki](https://www.pcgamingwiki.com/wiki/Tides_of_War).

## Usage

```sh
git clone https://github.com/EmilJacobs/TidesOfWar
cd TidesOfWar
./install.sh ~/Downloads/"Tides of War ISO"     # a directory with both images, or the image files
```

Then start **Tides of War** from the applications menu, or run
`~/.local/share/tides-of-war/tow.sh`.

- `--dest DIR` installs somewhere else than `~/.local/share/tides-of-war`
  (no spaces in the path).
- `./uninstall.sh` removes the installation and the menu entry, saves included.

The game saves your progress by itself when you finish a mission (profile and
campaign in `Save` in the game folder); there is no saving during a mission.

## Your copy of the game

The game came on two CDs; `install.sh` needs both, as images of the **English
release** (CD 1 has the volume label `TOW_ANGLISH`, CD 2 `TOW_DARN`; `install.sh`
tells them apart by that label, so the file names do not matter):

- **Alcohol 120% images** (`.mds` with its `.mdf`): the two images are
  `TOW_ANGLISH.mds`/`.mdf` (about 813 MB) and `TOW_DARN.mds`/`.mdf`
  (about 796 MB). This is the form `install.sh` was tested with.
- **CUE sheets** (`.cue` with one `.bin`, or one `.bin` per track), as a CD
  ripper writes them with raw sectors (`MODE1/2352` and `AUDIO` tracks). Tested
  only with synthetic images (`tests/`).
- **Plain ISO images** (`.iso`): the data track only, so the game runs without
  its music.

The CD music is part of the images (eight audio tracks on CD 1, nine on CD 2),
so an `.iso` has no music. A "rip" of the installed game folder is not a CD
image and is not accepted: the game reads its missions and videos from the CDs.
`install.sh` checks `TOW.exe` against the English release (SHA-256
`4cd1a3dd…`), the only version tow_fix supports.

## Requirements

- Wine with 32-bit support (a WoW64 build or a multilib build). Tested with Wine
  11.0 (WoW64) on Gentoo, GNOME on Wayland.
- `winetricks` and `cabextract`, `python3`, `curl`, `sha256sum`.
- A MinGW-w64 cross compiler for 32-bit Windows, `i686-w64-mingw32-gcc`, to build
  the music driver (Gentoo: `dev-util/mingw64-toolchain`; Debian/Ubuntu:
  `gcc-mingw-w64-i686`; Fedora: `mingw32-gcc`; Arch: `mingw-w64-gcc`). Or put a
  `towcda.dll` from the CI build in `towcda/`.

`install.sh` downloads:

- through `winetricks mfc40`: Windows 7 SP1 and Windows XP SP3 update packages
  from Microsoft (about 870 MB, kept in `~/.cache/winetricks`), for `mfc40.dll`
  and `msvcrt40.dll`;
- [tow_fix](https://github.com/vdergachev/tides-of-war-fix) v0.20.0 (MIT), checked
  against its SHA-256.

## What it does, and why

The game's own InstallShield setup only copies files; `install.sh` does the same
without it. Each other step works around one problem:

| Problem under Wine | What install.sh does |
|---|---|
| The CD images are not usable as a CD by Wine, and `bsdtar` stumbles over the lower-case ISO 9660 names on these CDs | `tools/cdimage.py` extracts the file system of each CD and its audio tracks as WAV files |
| The game finds its own folder through the process list (`Process32First`), which gives the full path only on Windows 9x; elsewhere it looks for `TOW.exeBaggage` and then `\Baggage`, finds nothing, and hangs on exit | Drive **T:** is the game folder; the launcher starts the game from `T:\`, so `\Baggage` is found |
| The ActiveX controls `Anibtn32.ocx` and `Threed32.ocx` (needed at the port screen) need `MFC40.DLL`, which Windows 95/98 shipped and Wine does not have | `winetricks mfc40`, then `regsvr32` of both controls |
| The CD check walks all CD drives from Z: down to B: and keeps only the result of the **last** drive: one "not found" after a "found" resets it. Wine maps the real (empty) drive as D: | The game CD is **B:**, the lowest drive: one directory with CD 1 plus `BaggX_2` and `DirectX6` of CD 2, so every mission finds its data without swapping |
| The save path is fixed to `C:\Program Files\Devil's Thumb Entertainment\Tides of War\Save` | The game is installed in exactly that folder |
| On Wayland the game stays a small window (Xwayland cannot switch to 640x480) | In a Wayland session the launcher runs Wine's Wayland driver, which scales the mode to the full screen (`TOW_X11=1` keeps X11) |
| Ships are drawn black (red on Windows 10/11): the game uses the Direct3D 5 Ramp device | tow_fix with only its `rgb_device` and `white_diffuse` fixes and its exit fixes (`files/tow_fix.ini`) |
| No CD music: the game plays the CD's audio tracks through MCI `cdaudio`, which Wine can only do from a real drive | `towcda.dll`, an MCI `cdaudio` driver that plays the WAV tracks; it picks the CD from the game's last successful look for `BaggX_1`/`BaggX_2` |

### towcda

`towcda/towcda.c` is a small MCI driver (open, set time format, status, seek,
play, pause, resume, stop, close) registered as
`HKLM\Software\Microsoft\Windows NT\CurrentVersion\MCI` `CDAudio=T:\towcda.dll`.
Wine's winmm reads MCI drivers from the section `MCI` (registry, then
`system.ini`), not `MCI32`, and cuts the driver name at the first space. The two
CDs have different music under the same track numbers, so the driver hooks
`FindFirstFileA` in the game's import table and follows which CD the game last
found. `log=1` in `towcda.ini` (game folder) writes `towcda.log`.

## Tests

```sh
python3 tests/test_cdimage.py
```

Synthetic `.iso`, `.cue`/`.bin` and `.mds`/`.mdf` images (no game files). The
conversion of the real images was checked on the release's `.mds`/`.mdf` images.

## Known limits

- English release only (`TOW.exe` SHA-256 `4cd1a3dd…`; tow_fix refuses others).
- Tested only on Wine 11.0 (WoW64), GNOME on Wayland, amd64. X11 sessions and
  non-WoW64 Wine are untested.
- tow_fix's other features (integer scaling, Direct3D 11 output, smooth motion)
  are off: untested under Wine.

## How this was made

This project was written with [Claude Code](https://claude.com/claude-code), an
AI coding agent by Anthropic: the analysis of why the game fails under Wine
(traces, disassembly of `TOW.exe`), the scripts, the `towcda` driver and this
README. A human maintainer directed the work, tested the game at every step, and
reviews and signs the commits.

## Licence

MIT (see `LICENSE`) for the code in this repository. Tides of War and its files
belong to their owners; tow_fix is © 2026 Vladimir Dergachev, MIT licence.
