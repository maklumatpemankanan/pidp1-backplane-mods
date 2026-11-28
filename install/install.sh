#!/bin/bash
#
#
# install script for PiDP-1
#
#PATH=/usr/sbin:/usr/bin:/sbin:/bin


# check this script is NOT run as root
if [ "$(whoami)" = "root" ]; then
    echo script must NOT be run as root
    exit 1
fi

# installation directory = parent of install/, wherever the repo was cloned
# (e.g. /opt/pidp1-backplane-mods next to an original /opt/pidp1)
PIDP1_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)"
if [ ! -f "$PIDP1_DIR/bin/pdp1control.sh" ]; then
    echo "can't find the PiDP-1 files around $PIDP1_DIR"
    exit 1
fi
# name used for desktop icons, so two installations don't overwrite each other
PIDP1_NAME="$(basename "$PIDP1_DIR")"
echo "Installing PiDP-1 from $PIDP1_DIR"

# copy a .desktop file with the paths of this installation; for any
# installation other than /opt/pidp1 the file and its title get its name
install_desktop() {   # <file in install/> <target dir>
    local src="$PIDP1_DIR/install/$1" dst="$2/$1"
    if [ "$PIDP1_DIR" != "/opt/pidp1" ]; then
        dst="$2/$PIDP1_NAME-$1"
    fi
    sed -e "s#/opt/pidp1#$PIDP1_DIR#g" "$src" > "$dst"
    if [ "$PIDP1_DIR" != "/opt/pidp1" ]; then
        sed -i "s#^Name=\(.*\)#Name=\1 ($PIDP1_NAME)#" "$dst"
    fi
    chmod +x "$dst"
}

# 20260927 --recompile: non-interactive rebuild of all binaries + privileges.
# Used by setup scripts (e.g. agent-pdp1) and for quick rebuilds after an
# update. Without the flag, this script behaves exactly as before.
# Exit status: 0 = all builds OK, 1 = one or more steps failed.
recompile_binaries() {
    local rc=0

    make -C $PIDP1_DIR/src/blincolnlights/pinctrl || rc=1  # pinctrl functions
    make -C $PIDP1_DIR/src/blincolnlights/panel_pidp1 || rc=1  # panel driver
    # ESP32 IoT backplane: copy backplane sources + patch into the simulator
    if ! $PIDP1_DIR/backplane/apply_backplane.sh; then
        echo "WARNING: backplane mod NOT applied - simulator is built without it" >&2
        rc=1
    fi
    make -C $PIDP1_DIR/src/blincolnlights/pdp1 || rc=1  # simulator
    make -C $PIDP1_DIR/src/p7sim || rc=1  # returns sense switches
    make -C $PIDP1_DIR/src/scanpf || rc=1  # returns sense switches
    make -C $PIDP1_DIR/src/blincolnlights/tapevis || rc=1  # returns sense switches
    make -C $PIDP1_DIR/src/pidp1_test || rc=1  # hardware test program
    make -C $PIDP1_DIR/src/pdp1_periph || rc=1  # hardware test program

    # this makes the virtual pdp-1 panel, used if no PiDP-1 hardware is attached:
    make -C $PIDP1_DIR/src/blincolnlights/vpanel_pdp1 || rc=1  # panel driver

    # the macro1_1 cross-compiler:
    gcc $PIDP1_DIR/src/macro/macro1_1.c -o $PIDP1_DIR/src/macro/macro1_1 || rc=1
    # monas cross assembler:
    make -C $PIDP1_DIR/src/monas || rc=1
    # the usb_paper_tape tool:
    make -C $PIDP1_DIR/src/usb_paper_tape || rc=1
    # Bill Ezell's tape disassembler:
    cc $PIDP1_DIR/src/disassembler/disassemble_tape.c -o $PIDP1_DIR/src/disassembler/disassemble_tape || rc=1

    echo Setting required access privileges to pidp1 simulator
    # make sure pidp1 panel driver has the right privileges
    #   to access GPIO with root privileges:
    sudo chmod +s $PIDP1_DIR/src/blincolnlights/panel_pidp1 || rc=1
    #   to run as a RT thread:
    sudo setcap cap_sys_nice+ep $PIDP1_DIR/src/blincolnlights/panel_pidp1/panel_pidp1 || rc=1

    return $rc
}

# --recompile: build everything and exit (no prompts, for setup scripts).
if [ "${1:-}" = "--recompile" ]; then
    echo
    echo Recompiling all required PiDP-1 binaries...
    if recompile_binaries; then
        echo Done.
    else
        echo "One or more steps failed - scroll up for details." >&2
        exit 1
    fi
    exit 0
fi

echo
echo
echo PiDP-1 install script
echo ======================
echo
echo The script can be re-run at any time to change things. Re-running the install
echo script and answering \'n\' to questions will leave those things unchanged.
echo You can recompile from source, but it is easier to just install the precompiled
echo binaries. 
echo
echo Too Long, Didn\'t Read?
echo Just say Yes to everything.
echo
echo

usr=$(whoami)
usrgroup=$(id -g -n)
cd "$PIDP1_DIR"

# give pidp1 user owner after the sudo git clone command
# =============================================================================

while true; do
    echo
    read -p "Set owner of PiDP-1 directory? " yn
    case $yn in
        [Yy]* )
            # make sure that the directory does not have root ownership
            sudo chown -R $usr:$usrgroup "$PIDP1_DIR"
	    break
	    ;;
        [Nn]* ) 
            echo Left ownership of PiDP directory unchanged
	    break
            ;;
        * ) echo "Please answer yes or no.";;
    esac
done


# pull in git submodules (for pdp1 sim itself, and the p7sim Type 30 display)
# =============================================================================


while true; do
    echo
    read -p "Update git submodules (required for first install)? " yn
    case $yn in
        [Yy]* )
		# remove the backplane patch first, so a newer submodule
		# commit can be checked out cleanly (re-applied before compiling)
		test -f src/blincolnlights/pdp1/pdp1.c && backplane/apply_backplane.sh --revert
		git submodule init
		git submodule update --init --recursive
		#git submodule update --remote --force
		#git submodule update --init --remote --recursive --force
		break
		;;
        [Nn]* ) 
            echo Skipped updating submodules from github
	    break
            ;;
        * ) echo "Please answer yes or no.";;
    esac
done


# Install required dependencies
# =============================================================================
while true; do
    echo
    read -p "Install the required dependencies? " prxn
    case $prxn in
        [Yy]* ) 
            sudo apt update
            #Install SDL2, optionally used for PDP-11 graphics terminal emulation
            sudo apt install -y libsdl2-dev
	    sudo apt install -y libsdl2-ttf-dev
            #Install SDL2-image. Strictly speaking, only needed for virtual panel, not PiDP-1
	    sudo apt install -y libsdl2-image-dev
            #Install ncat
            sudo apt install -y ncat
            #Install readline, used for command-line editing in simh
            #sudo apt install -y libreadline-dev
            # Install screen
            sudo apt install -y screen

	    # not needed for Pi OS but for generic Linux
	    sudo apt install -y lxterminal

	    # telnet is no longer part of standard linux...
	    sudo apt install -y telnet

	    # file selector used in GUI setup
	    sudo apt install -y python3-tk

	    break
	    ;;
        [Nn]* ) 
            echo Skipped install of dependencies - OK if you installed them already
            break
	    ;;
        * ) echo "Please answer Y or N.";;
    esac
done

while true; do
    echo
    read -p "Install required dependencies for the web server? " prxn
    case $prxn in
        [Yy]* ) 
            sudo apt update
            sudo apt install golang
	    break
	    ;;
        [Nn]* ) 
            echo Skipped install of web server dependencies
            break
	    ;;
        * ) echo "Please answer Y or N.";;
    esac
done


# make required binaries
# =============================================================================

while true; do
    echo
    read -p "Make required PiDP-1 binaries? " yn
    case $yn in
        [Yy]* )
		recompile_binaries
		echo Done.
		break
		;;
        [Nn]* ) 
            echo Did not compile PiDP-1 programs.
	    break
            ;;
        * ) echo "Please answer yes or no.";;
    esac
done

# Install pidp1 commands
# =============================================================================
# The commands in /usr/local/bin (pdp1, pdp1control, monas, ...) belong to
# one installation, the active one. Switch any time with: pidp1-select
while true; do
    echo
    "$PIDP1_DIR/bin/pidp1-select.sh"
    read -p "Make $PIDP1_DIR the active PiDP-1 (commands pdp1, pdp1control, ...)? " prxn
    case $prxn in
        [Yy]* ) 
            "$PIDP1_DIR/bin/pidp1-select.sh" "$PIDP1_DIR"
	    break
	    ;;
        [Nn]* ) 
            echo Skipped. Switch later with: $PIDP1_DIR/bin/pidp1-select.sh $PIDP1_DIR
            # keep the switch command available anyway
            sudo ln -sfn "$PIDP1_DIR/bin/pidp1-select.sh" /usr/local/bin/pidp1-select
            break
	    ;;
        * ) echo "Please answer Y or N.";;
    esac
done


# Use virtual panel or PiDP hardware panel
# =============================================================================

while true; do
    echo
    read -p "Use PiDP hardware front panel (Y) or on-screen virtual panel (V)? " yv
    case $yv in
        [Yy]* )
	    echo Activated PiDP hardware front panel
	    $PIDP1_DIR/bin/pdp1control.sh panel pidp
	    break
            ;;
        [Vv]* ) 
            echo Activated virtual front panel - PiDP hardware deactivated
	    $PIDP1_DIR/bin/pdp1control.sh panel virtual
	    break
            ;;
        * ) echo "Please answer yes or no.";;
    esac
done
echo
echo "NOTE - change this choice anytime through the 'pdp1control panel' command"


# Use GUI or Web user interface
# =============================================================================

while true; do
    echo
    read -p "Use the Pi's GUI (Y), the Web (W) or the Apps (A)? " ywa
    case $ywa in
        [Yy]* )
	    echo Activated GUI user interface
	    $PIDP1_DIR/bin/pdp1control.sh set gui
	    break
            ;;
        [Ww]* ) 
            echo Activated Web interface
	    $PIDP1_DIR/bin/pdp1control.sh set web
	    break
            ;;
        [Aa]* ) 
            echo Activated Apps interface
	    $PIDP1_DIR/bin/pdp1control.sh set apps
	    break
            ;;
        * ) echo "Please answer Y, W, or A.";;
    esac
done
echo
echo "NOTE - change this choice anytime through the 'pdp1control set' command"


# Use USB paper tape feature?
# =============================================================================

while true; do
    echo
    read -p "Use USB sticks as paper tapes (Y/N)? " yn
    case $yn in
        [Yy]* )
	    echo Activated USB paper tape option
	    $PIDP1_DIR/bin/pdp1control.sh usbtape y


	    # Disable annoying popup when USB stick is inserted:
	    CONFU="$HOME/.config/pcmanfm/default/pcmanfm.conf"
	    # disable removable-media popup
	    mkdir -p "$(dirname "$CONFU")"
	    if grep -q '^autorun=' "$CONFU"; then
	        sed -i 's/^autorun=.*/autorun=0/' "$CONFU"
	    else
	        echo 'autorun=0' >> "$CONFU"
	    fi


	    break
            ;;
        [Nn]* ) 
            echo USB paper tape option NOT activated
	    $PIDP1_DIR/bin/pdp1control.sh usbtape n
	    break
            ;;
        * ) echo "Please answer Y or N.";;
    esac
done
echo
echo "NOTE - change this choice anytime through the 'pdp1control usbtape' command"


# Install autostart at boot
# =============================================================================
if [ "$ARCH" = "amd64" ]; then
	echo skipping autostart, because this is not a Raspberry Pi
	echo start manually by typing 
	echo pdp1control start x
	echo ...where x is the tape number normally set on the front panel.
	echo 
	echo "But that is all in the manual..."
	echo
else
	while true; do
	    echo
	    echo 
		read -p "Autostart the PDP-1 using the GUI(Y), or using .profile for (H)eadless Pis, or (N)ot at all?" yhn
		case $yhn in
		      [Yy]* ) 
			mkdir -p ~/.config/autostart
			# one autostart for all installations: it runs "pdp1control start",
			# i.e. whichever installation is active (pidp1-select)
			sed -e "s#/opt/pidp1#$PIDP1_DIR#g" $PIDP1_DIR/install/pdp1startup.desktop > ~/.config/autostart/pdp1startup.desktop
			echo
			echo Autostart via .desktop file for GUI setup
			break
			;;
		      [Hh]* ) 
			# add pdp11 to the end of pi's .profile to let a new login 
			# grab the terminal automatically
			#   first, make backup .foo copy...
			test ! -f /home/$usr/profile.foo && cp -p /home/$usr/.profile /home/$usr/profile.foo
			#   add the line to .profile if not there yet
			if grep -xq "pdp11 # autostart" /home/$usr/.profile
			then
			    echo .profile already contains pdp11 for autostart, OK.
			else
			    sed -e "\$apdp1control start # autostart" -i /home/$usr/.profile
			fi
			echo
			echo autostart via .profile for headless use without GUI
			break
			;;
		      [Nn]* ) 
			echo No autostart
			break
			;;
		      * ) echo "Please answer Y, H or N.";;
	    esac
	done	
fi

# 20241126 Add desktop icons etc
# =============================================================================
while true; do
    echo
    read -p "Add desktop icons and desktop settings? " prxn
    case $prxn in
        [Yy]* ) 
            install_desktop tty.desktop /home/$usr/Desktop
            install_desktop pdp1control.desktop /home/$usr/Desktop
            install_desktop type30.desktop /home/$usr/Desktop
            install_desktop ptr.desktop /home/$usr/Desktop
            install_desktop ptp.desktop /home/$usr/Desktop

            #make pcmanf run on double click, change its config file
            config_file="/home/$usr/.config/libfm/libfm.conf"
            # Create the directory if it doesn't exist
            mkdir -p "$(dirname "$config_file")"
            # Add or update the quick_exec setting
            if grep -q "^\s*quick_exec=" "$config_file" 2>/dev/null; then
                echo ...Update existing setting...
                sed -i 's/^\s*quick_exec=.*/quick_exec=1/' "$config_file"
            else
                echo ...Adding the config file, it does not exist yet
                echo -e "[config]\nquick_exec=1" >> "$config_file"
            fi
        
            # wallpaper
            pcmanfm --set-wallpaper $PIDP1_DIR/install/wallpaper.png --wallpaper-mode=fit

            #echo
            #echo "Installing Teletype font..."
            #echo
            #mkdir ~/.fonts
            #    cp $PIDP1_DIR/install/TTY33MAlc-Book.ttf ~/.fonts/
            #fc-cache -v -f


            echo "Desktop updated."
            break
	    ;;

        [Nn]* ) 
            echo Skipped. You can do it later by re-running this install script.
            break
	    ;;
        * ) echo "Please answer Y or N.";;
    esac
done


echo
echo Done. Please do a sudo reboot and the front panel will come to life.
echo Rerun this script if you want to do any install modifications.

