#!/bin/bash
#
# pidp1-select: choose which PiDP-1 installation is the active one.
#
# Several installations can live side by side, e.g. the original in
# /opt/pidp1 and this mod in /opt/pidp1-backplane-mods. Only one can run
# at a time (same TCP ports, same front panel), and the commands in
# /usr/local/bin (pdp1, pdp1control, monas, ...) and the autostart point to
# exactly one of them: the active installation.
#
#   pidp1-select                  show the installations and which is active
#   pidp1-select <name|dir>       make it active, e.g.
#                                   pidp1-select pidp1
#                                   pidp1-select pidp1-backplane-mods
#                                   pidp1-select /home/pi/my-pidp1

# commands installed into /usr/local/bin: name -> file in <installation>/bin
COMMANDS="
pdp1:pdp1.sh
pdp1control:pdp1control.sh
encode_fiodec:encode_fiodec
decode_fiodec:decode_fiodec
tape_visualizer:tape_visualizer
monas:monas
macro1_1:macro1_1
macro1:macro1_1
disassemble_tape:disassemble_tape
tkaskopenfile:tkaskopenfile
tkaskopenfilewrite:tkaskopenfilewrite
"

BINDIR=/usr/local/bin
self="$(readlink -f "${BASH_SOURCE[0]}")"

active_dir() {
	local t
	t="$(readlink -f "$BINDIR/pdp1control" 2>/dev/null)" || return
	[ -n "$t" ] && dirname "$(dirname "$t")"
}

list() {
	local act d
	act="$(active_dir)"
	echo "PiDP-1 installations:"
	for d in /opt/*/; do
		d="${d%/}"
		[ -f "$d/bin/pdp1control.sh" ] || continue
		if [ "$d" = "$act" ]; then
			echo "  * $d   (active)"
		else
			echo "    $d"
		fi
	done
	if [ -n "$act" ] && [ "${act#/opt/}" = "$act" ]; then
		echo "  * $act   (active)"
	fi
	[ -z "$act" ] && echo "  (none active - run pidp1-select <name>)"
	if screen -ls pidp1 2>/dev/null | grep -Eq '[0-9]+\.pidp1'; then
		echo "A PiDP-1 is running right now."
	fi
}

if [ $# -eq 0 ]; then
	list
	exit 0
fi

case "$1" in
	-h|--help) sed -n '3,17p' "$self" | sed 's/^# \{0,1\}//'; exit 0 ;;
	/*) target="$1" ;;
	*)  target="/opt/$1" ;;
esac
target="$(readlink -f "$target")"

if [ ! -f "$target/bin/pdp1control.sh" ]; then
	echo "$target is no PiDP-1 installation (no bin/pdp1control.sh)" >&2
	exit 1
fi

if [ "$target" = "$(active_dir)" ]; then
	echo "$target is already active."
	exit 0
fi

# a running simulator belongs to the old installation: stop it first
if screen -ls pidp1 2>/dev/null | grep -Eq '[0-9]+\.pidp1'; then
	echo "Stopping the running PiDP-1 ..."
	# (the subshell swallows the "Terminated" from pdp1control killing itself)
	( "$BINDIR/pdp1control" stop ) >/dev/null 2>&1
	sleep 1
fi

echo "Making $target the active PiDP-1 installation"
for c in $COMMANDS; do
	name="${c%%:*}"
	file="$target/bin/${c#*:}"
	if [ -e "$file" ] || [ -L "$file" ]; then	# also when not built yet
		sudo ln -sfn "$file" "$BINDIR/$name"
	else
		sudo rm -f "$BINDIR/$name"
	fi
done
# this command stays available whichever installation is active
sudo ln -sfn "$self" "$BINDIR/pidp1-select"

echo "Done. Start it with:  pdp1control start"
