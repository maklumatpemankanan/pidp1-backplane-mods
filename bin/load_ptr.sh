#!/bin/bash
# installation directory = parent of this script's bin/ (follows symlinks),
# so this works in /opt/pidp1, /opt/pidp1-backplane-mods or anywhere else
PIDP1_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)"

BASE_DIR="${PIDP1_DIR}"

# Launch zenity from the base dir
ABS_FILE=$(zenity --file-selection --title="Choose a file" --filename="${BASE_DIR}/tapes/")

if [ $? -ne 0 ]; then
    echo "Cancelled."
    exit 1
fi

# Get relative path
REL_FILE="${ABS_FILE#$BASE_DIR/}"

echo "Relative path: $REL_FILE"

echo "r $REL_FILE" | ncat -w 1 localhost 1050
