#!/bin/bash
# installation directory = parent of this script's bin/ (follows symlinks),
# so this works in /opt/pidp1, /opt/pidp1-backplane-mods or anywhere else
PIDP1_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)"

BASE_DIR="${PIDP1_DIR}"
DEFAULT_NAME="new_tape"

# Launch zenity save dialog, starting in ${PIDP1_DIR}
ABS_FILE=$(zenity --file-selection --save --confirm-overwrite \
                  --title="Save As" \
                  --filename="${BASE_DIR}/tapes/${DEFAULT_NAME}")

# Handle cancel
if [ $? -ne 0 ]; then
    echo "User cancelled."
    exit 1
fi

# Convert absolute path to relative (from BASE_DIR)
REL_FILE="${ABS_FILE#$BASE_DIR/}"

echo "Relative path: $REL_FILE"
    echo "p $REL_FILE" | ncat -w 1 localhost 1050

