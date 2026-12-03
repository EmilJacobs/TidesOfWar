#!/usr/bin/env bash
# Install Tides of War (Devil's Thumb Entertainment, 1998; English release) into a
# Wine prefix of its own, from the user's own CD images.
#
#   ./install.sh [--dest DIR] [--force] IMAGE-OR-DIR...
#
# IMAGE-OR-DIR: the images of CD 1 and CD 2 (.mds/.mdf, .cue/.bin or .iso), or a
# directory that holds them (searched recursively). See README.md for what each
# step does and why.
set -euo pipefail

TOW_FIX_VERSION=v0.20.0
TOW_FIX_URL=https://github.com/vdergachev/tides-of-war-fix/releases/download/$TOW_FIX_VERSION/tow_fix-$TOW_FIX_VERSION.zip
TOW_FIX_SHA256=8a1fff699cb1a656264e0153b48c4c22403e20f7ff749642a4f87098b826c2d3
# TOW.exe of the English release (the version tow_fix accepts)
TOW_EXE_SHA256=4cd1a3ddad2007e5c09fd55b02922ff59fdd20434d95e433e6e85ce7cb327967

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
dest=${XDG_DATA_HOME:-$HOME/.local/share}/tides-of-war
force=0
inputs=()

usage() {
    sed -n '2,10p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    exit "${1:-0}"
}

while [ $# -gt 0 ]; do
    case $1 in
        --dest) dest=$2; shift 2 ;;
        --dest=*) dest=${1#--dest=}; shift ;;
        --force) force=1; shift ;;
        -h|--help) usage 0 ;;
        -*) echo "unknown option: $1" >&2; usage 1 ;;
        *) inputs+=("$1"); shift ;;
    esac
done
[ ${#inputs[@]} -gt 0 ] || usage 1

say() { printf '\n==> %s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

case $dest in
    *' '*) die "--dest must not contain spaces (Wine's MCI cuts driver paths at a space): $dest" ;;
    /*) ;;
    *) dest=$PWD/$dest ;;
esac

# ---- requirements ----
missing=()
for tool in wine wineserver winetricks cabextract python3 curl sha256sum; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
cc=${CC:-i686-w64-mingw32-gcc}
if [ ! -f "$here/towcda/towcda.dll" ] && ! command -v "$cc" >/dev/null; then
    missing+=("$cc (or a prebuilt towcda/towcda.dll)")
fi
[ ${#missing[@]} -eq 0 ] || die "missing: ${missing[*]} (see README.md, Requirements)"

prefix=$dest/prefix
if [ -e "$dest" ] && [ "$force" != 1 ]; then
    die "$dest exists; remove it first, or pass --force to install over it"
fi

# ---- find and convert the CD images ----
images=()
for input in "${inputs[@]}"; do
    if [ -d "$input" ]; then
        while IFS= read -r -d '' f; do images+=("$f"); done < <(
            find "$input" -type f \( -iname '*.mds' -o -iname '*.cue' -o -iname '*.iso' \) -print0 | sort -z)
    elif [ -f "$input" ]; then
        images+=("$input")
    else
        die "not found: $input"
    fi
done
[ ${#images[@]} -gt 0 ] || die "no .mds, .cue or .iso image found in: ${inputs[*]}"

mkdir -p "$dest"
work=$dest/convert
rm -rf "$work"
mkdir -p "$work"
say "Converting the CD images"
n=0
for image in "${images[@]}"; do
    n=$((n + 1))
    python3 -I "$here/tools/cdimage.py" "$image" "$work/$n"
    label=$(sed -n 's/^label=//p' "$work/$n/info")
    case $label in
        TOW_ANGLISH) disc=1 ;;
        TOW_DARN) disc=2 ;;
        *) die "$image: volume label '$label' is not a Tides of War CD (want TOW_ANGLISH or TOW_DARN)" ;;
    esac
    rm -rf "$dest/cd$disc"
    mv "$work/$n" "$dest/cd$disc"
done
rmdir "$work"
for disc in 1 2; do
    [ -d "$dest/cd$disc" ] || die "CD $disc not found among: ${images[*]}"
    ls "$dest/cd$disc"/track*.wav >/dev/null 2>&1 ||
        echo "warning: CD $disc has no audio tracks (an .iso holds data only): no music from this CD"
done
exe_sum=$(sha256sum "$dest/cd1/files/TOW.exe" | cut -d' ' -f1)
[ "$exe_sum" = "$TOW_EXE_SHA256" ] ||
    die "TOW.exe on CD 1 is not the English release tow_fix supports (sha256 $exe_sum)"

# The game's CD check walks every CD drive from Z: down to B: and keeps only the
# result of the last one, so the game CD must be the lowest CD drive, and one
# drive must hold the data of both CDs: B: is the directory "cd", CD 1 with
# BaggX_2 and DirectX6 of CD 2 added.
rm -rf "$dest/cd"
mkdir "$dest/cd"
for f in "$dest/cd1/files"/*; do ln -s "../cd1/files/${f##*/}" "$dest/cd/"; done
for f in "$dest/cd2/files"/*; do
    [ -e "$dest/cd/${f##*/}" ] || ln -s "../cd2/files/${f##*/}" "$dest/cd/"
done
printf 'TOW_ANGLISH\n' > "$dest/cd/.windows-label"

# ---- Wine prefix ----
export WINEPREFIX="$prefix" WINEDEBUG=-all
unset WINEARCH
say "Creating the Wine prefix $prefix"
wineboot -i >/dev/null 2>&1 || true
wineserver -w
win=$prefix/drive_c/windows
if [ -d "$win/syswow64" ]; then sys32=$win/syswow64; sysdir='C:\windows\syswow64'; else sys32=$win/system32; sysdir='C:\windows\system32'; fi
wine reg add 'HKCU\Software\Wine' /v Version /t REG_SZ /d win98 /f >/dev/null

say "Installing mfc40 with winetricks (needed by Anibtn32.ocx and Threed32.ocx; downloads from Microsoft)"
winetricks -q mfc40

say "Copying the game"
# What the game's InstallShield setup does: the files of CD 1 into its folder,
# its runtime DLLs and ActiveX controls into the system folder. The game uses a
# fixed save path, C:\Program Files\Devil's Thumb Entertainment\Tides of War\Save,
# so it goes there (also in a 64-bit prefix).
game="$prefix/drive_c/Program Files/Devil's Thumb Entertainment/Tides of War"
mkdir -p "$game/Save"
cp "$dest/cd1/files/TOW.exe" "$dest/cd1/files/dte.htm" "$dest/cd1/files/gti.htm" \
    "$dest/cd1/files/readme.txt" "$game/"
cp -r "$dest/cd1/files/baggage" "$game/Baggage"
chmod -R u+w "$game"
cp "$dest/cd1/files/setup/OCX/Anibtn32.ocx" "$dest/cd1/files/setup/OCX/Threed32.ocx" \
    "$dest/cd1/files/setup/runtime/Mfc42.dll" "$dest/cd1/files/setup/runtime/Ir50_32.dll" "$sys32/"
for ocx in Anibtn32.ocx Threed32.ocx; do
    wine "$sysdir\\regsvr32.exe" /s "$sysdir\\$ocx" || die "registering $ocx failed"
done

# Drives: T: is the game folder (the game finds its folder through the process
# list, which gives the full path only on Windows 9x, and falls back to "\" of
# the current drive, so it starts from T:\); B: is the CD.
ln -sfn "../drive_c/Program Files/Devil's Thumb Entertainment/Tides of War" "$prefix/dosdevices/t:"
ln -sfn "$dest/cd" "$prefix/dosdevices/b:"
wine reg add 'HKLM\Software\Wine\Drives' /v b: /t REG_SZ /d cdrom /f >/dev/null

# ---- tow_fix: textured ships, exit hang ----
say "Installing tow_fix $TOW_FIX_VERSION (github.com/vdergachev/tides-of-war-fix)"
zip=$dest/tow_fix-$TOW_FIX_VERSION.zip
curl -fsSL -o "$zip" "$TOW_FIX_URL"
sum=$(sha256sum "$zip" | cut -d' ' -f1)
[ "$sum" = "$TOW_FIX_SHA256" ] || die "tow_fix zip: sha256 $sum, expected $TOW_FIX_SHA256"
python3 -I -c 'import sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
for name in ("tow_fix.dll", "tow_patch.exe", "LICENSE", "README.md"):
    open(sys.argv[2] + "/" + ("tow_fix-" + name if name in ("LICENSE", "README.md") else name), "wb").write(z.read(name))
' "$zip" "$game"
cp "$here/files/tow_fix.ini" "$game/tow_fix.ini"
(cd "$game" && wine tow_patch.exe 'T:\TOW.exe') || die "tow_patch.exe failed"

# ---- towcda: CD music ----
say "Installing towcda (CD music from the WAV tracks)"
if [ -f "$here/towcda/towcda.dll" ]; then
    cp "$here/towcda/towcda.dll" "$game/"
else
    make -s -C "$here/towcda" CC="$cc" towcda.dll
    cp "$here/towcda/towcda.dll" "$game/"
fi
{
    printf '[towcda]\r\n'
    for disc in 1 2; do
        printf 'disc%s=%s\r\n' "$disc" "$(winepath -w "$dest/cd$disc")"
        printf 'data%s=%s\r\n' "$disc" "$(sed -n 's/^data_frames=//p' "$dest/cd$disc/info")"
    done
    printf 'log=0\r\n'
} > "$game/towcda.ini"
for view in 32 64; do
    wine reg add 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\MCI' /v CDAudio /t REG_SZ \
        /d 'T:\towcda.dll' /f "/reg:$view" >/dev/null 2>&1 || true
done
wineserver -w

# ---- launcher and menu entry ----
say "Writing the launcher and the menu entry"
sed "s|@PREFIX@|$prefix|" "$here/files/tow.sh.in" > "$dest/tow.sh"
chmod +x "$dest/tow.sh"
python3 -I "$here/tools/peicon.py" "$game/TOW.exe.bak" "$dest/tow.ico" || true
apps=${XDG_DATA_HOME:-$HOME/.local/share}/applications
mkdir -p "$apps"
sed -e "s|@DEST@|$dest|g" "$here/files/tides-of-war.desktop.in" > "$apps/tides-of-war.desktop"
if command -v update-desktop-database >/dev/null; then
    update-desktop-database "$apps" 2>/dev/null || true
fi

say "Done"
echo "Start the game from the menu (Tides of War) or with: $dest/tow.sh"
echo "Saves: $game/Save"
