#!/bin/bash
# installation directory = parent of this script's bin/ (follows symlinks),
# so this works in /opt/pidp1, /opt/pidp1-backplane-mods or anywhere else
PIDP1_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)"

if [ $# -eq 0 ]; then

	procs=`screen -ls pidp1 | egrep '[0-9]+\.pidp1' | wc -l`
	echo $procs
	if [ $procs -ne 0 ]; then
		screen -Dr pidp1
	fi

else
	case $1 in
		con)
			//nohup ${PIDP1_DIR}0/bin/sty > /dev/null 2>&1 &
			nohup ${PIDP1_DIR}0/bin/sty -e telnet localhost 1025 > /dev/null 2>&1 &
			;;
		soroban)
			nohup lxterminal --command="telnet localhost 1041" > /dev/null 2>&1 &
			;;
		ptr)
			nohup ${PIDP1_DIR}/bin/load_ptr.sh > /dev/null 2>&1 &
			;;
		ptp)
			nohup ${PIDP1_DIR}/bin/save_ptp.sh > /dev/null 2>&1 &
			;;
		type30)
			nohup ${PIDP1_DIR}/bin/p7simES localhost > /dev/null 2>&1 &
			;;
		type30b)
			nohup ${PIDP1_DIR}/bin/p7simES -p 3401 localhost > /dev/null 2>&1 &
			;;
		tape)
			nohup ${PIDP1_DIR}/bin/tapevis > /dev/null 2>&1 &
			;;
		*)
			echo options are: 
			echo  [soroban ptr ptp type30 tape]
			echo when run without options, 
			echo  pdp1 brings you into the simulator - Ctrl-A d to leave
			;;
	esac
fi

