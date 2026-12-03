#!/usr/bin/env bash
# Remove what install.sh wrote: the install directory (Wine prefix, converted
# CDs, saves) and the menu entry.
#
#   ./uninstall.sh [--dest DIR]
#
# The saves are in DIR/prefix/drive_c/Program Files/Devil's Thumb
# Entertainment/Tides of War/Save; copy them first to keep them.
set -euo pipefail

dest=${XDG_DATA_HOME:-$HOME/.local/share}/tides-of-war
case ${1:-} in
    --dest) dest=$2 ;;
    --dest=*) dest=${1#--dest=} ;;
    "") ;;
    *) sed -n '2,9p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 1 ;;
esac

[ -f "$dest/tow.sh" ] || { echo "no installation found in $dest" >&2; exit 1; }
WINEPREFIX="$dest/prefix" wineserver -k 2>/dev/null || true
rm -rf -- "$dest"
rm -f -- "${XDG_DATA_HOME:-$HOME/.local/share}/applications/tides-of-war.desktop"
echo "removed $dest and the menu entry"
