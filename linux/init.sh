#!/bin/sh
# PID 1 of the app's Alpine Linux guest. The first start installs the desktop.
# Lines that begin with "uml-android:" on the console tell the app what happens.
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin HOME=/root LANG=C.UTF-8
packages="phosh phoc squeekboard firefox mobile-config-firefox gnome-console doas dbus dbus-x11 eudev seatd linux-pam
    mesa-dri-gallium mesa-gles mesa-egl adwaita-icon-theme gsettings-desktop-schemas
    font-dejavu font-noto-devanagari font-noto-emoji tzdata
    pulseaudio pulseaudio-alsa pulseaudio-utils alsa-utils wl-clipboard"
ready=/var/lib/uml-desktop

say() { echo "uml-android: $*"; }
halt() {
    trap '' INT
    # Programs first: they cannot save anything once the desktop is gone.
    for try in 1 2 3 4 5 6 7 8 9 10; do
        programs=$(ps -o pid,ppid,user,comm | awk '$3 == "user" &&
            $4 !~ /^(su|sh|phoc|phosh|squeekboard|dbus-.*|dconf-service|pulseaudio|gsettings-helper|at-spi.*|feedbackd|gvfs.*|goa-.*|xdg-.*|gnome-keyring.*|evolution.*)$/ { parent[$1] = $2 }
            END { for (p in parent) if (!(parent[p] in parent)) print p }')
        [ -n "$programs" ] || break
        # shellcheck disable=SC2086
        [ $try = 1 ] && kill -15 $programs
        sleep 0.5
    done
    killall5 -15
    sleep 0.5
    killall5 -9
    sync
    # Closed programs can keep the disk busy a little longer. If it stays busy, leave it
    # to the app's SysRq fallback.
    for try in 1 2 3 4 5 6 7 8 9 10; do
        mount -o remount,ro / 2> /dev/null && poweroff -f
        sleep 0.3
    done
    while :; do sleep 60; done
}

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mountpoint -q /dev || mount -t devtmpfs dev /dev
mkdir -p /dev/pts /dev/shm
mount -t devpts devpts /dev/pts
mount -t tmpfs -o mode=1777 shm /dev/shm
mount -t tmpfs -o mode=755 run /run
mount -t tmpfs -o mode=1777 tmp /tmp
say "persistent /data mounted"
# The app asks for a shutdown with Ctrl+Alt+Del, which signals this script. If that
# fails, it uses SysRq's sync (16) and remount-ro (32).
echo 0 > /proc/sys/kernel/ctrl-alt-del
echo 48 > /proc/sys/kernel/sysrq
hostname alpine

ip link set lo up
ip link set vec0 name eth0
ip addr add 10.0.2.15/24 dev eth0
ip link set eth0 up
ip route add default via 10.0.2.2
: > /etc/resolv.conf
for option in "$@"; do
    case $option in
        dns=*) echo "nameserver ${option#dns=}" >> /etc/resolv.conf ;;
        zone=*) zone=${option#zone=} ;;
        zram=256|zram=384|zram=512) zram=${option#zram=} ;;
    esac
done

# This is the guest's in-memory block device, never a host file or swap partition.
if [ -n "$zram" ]; then
    if [ -b /dev/zram0 ] && [ "$(cat /sys/block/zram0/disksize)" = 0 ] &&
        echo lz4 > /sys/block/zram0/comp_algorithm &&
        echo "$((zram * 1048576))" > /sys/block/zram0/disksize &&
        mkswap /dev/zram0 >/dev/null && swapon /dev/zram0; then
        say "zram $zram MiB ready"
    else
        say "zram unavailable"
    fi
fi

# Also adds what a newer version of the app needs. Compare words, not line breaks.
# shellcheck disable=SC2086
packages=$(echo $packages)
if [ "$(cat $ready 2> /dev/null)" != "$packages" ]; then
    say "step Downloading the package list"
    mkfifo /tmp/progress
    (
        last=
        while IFS="/ " read -r done total _; do
            [ "${total:-0}" -gt 0 ] 2>/dev/null || continue
            now=$((done * 100 / total))
            [ "$now" = "$last" ] || say "step Installing the desktop $now%"
            last=$now
        done < /tmp/progress
    ) &
    # shellcheck disable=SC2086
    if ! { apk update --no-progress && apk add --no-cache --progress-fd 3 $packages 3> /tmp/progress; } \
            > /tmp/install.log 2>&1; then
        tail -n 20 /tmp/install.log
        if [ ! -e $ready ]; then
            say "failed: Alpine could not download its desktop. Check the internet connection and start it again."
            halt
        fi
        packages= # It worked before, so start anyway and try again next time.
    fi
    id user > /dev/null 2>&1 || adduser -D -g User user
    for group in wheel video input audio seat; do addgroup user $group 2> /dev/null; done
    [ -e $ready ] || echo user:1234 | chpasswd 2> /dev/null
    mkdir -p /etc/doas.d
    echo 'permit persist :wheel' > /etc/doas.d/wheel.conf
    dbus-uuidgen --ensure
    mkdir -p "${ready%/*}"
    [ -z "$packages" ] || echo "$packages" > $ready
    sync
fi
[ -n "$zone" ] && [ -e "/usr/share/zoneinfo/$zone" ] && ln -sf "/usr/share/zoneinfo/$zone" /etc/localtime

# Firefox's own CPU renderer is much faster than its GPU one on Mesa's software GPU.
cpu=true
[ -e /dev/dri/renderD128 ] && cpu=false
[ -d /usr/lib/firefox/defaults/pref ] &&
    echo "pref(\"gfx.webrender.software\", $cpu);" > /usr/lib/firefox/defaults/pref/uml.js

say "step Starting the desktop"
mkdir -p /run/user/1000 /run/dbus
chown user:user /run/user/1000
chmod 700 /run/user/1000
dbus-daemon --system --fork
udevd --daemon
udevadm trigger --type=subsystems --action=add
udevadm trigger --type=devices --action=add
udevadm settle
SEATD_VTBOUND=0 seatd -g video > /tmp/seatd.log 2>&1 &

# Phosh's own file sets another size for the GPU's monitor.
printf '[output:Virtual-1]\nscale = 1\n' > /run/phoc.ini

if [ -c /dev/ttyS0 ]; then
    chown user /dev/ttyS0
    chmod 600 /dev/ttyS0
fi
cat > /run/clipboard <<'CLIP'
# The helper outlives its desktop, and two of them split each other's input.
mine=$XDG_RUNTIME_DIR/clipboard.pid
old=$(cat "$mine" 2>/dev/null)
[ -n "$old" ] && grep -qs /run/clipboard "/proc/$old/cmdline" && kill "$old"
echo $$ > "$mine"
exec 3<>/dev/ttyS0
stty raw -echo <&3 || exit
while IFS=' ' read -r id action content <&3; do
    result=error
    case "$action" in
        put)
            if [ -n "$content" ] && [ "${#content}" -le 2732 ] &&
                printf '%s' "$content" | base64 -d | wl-copy --type 'text/plain;charset=utf-8' 3>&-; then
                result=ok
            fi ;;
        get)
            text=$(timeout 3 wl-paste --no-newline --type text 3>&- | head -c 2049 | base64 -w 0)
            if [ "${#text}" -eq 2732 ] && [ "${text%=}" = "$text" ]; then result=large
            elif [ -n "$text" ]; then result="text $text"; fi ;;
    esac
    printf '%s %s\n' "$id" "$result" >&3
done
CLIP

cat > /run/session <<'E2'
export XDG_RUNTIME_DIR=/run/user/1000 LIBSEAT_BACKEND=seatd
export XDG_CURRENT_DESKTOP=Phosh:GNOME XDG_SESSION_TYPE=wayland XDG_SESSION_DESKTOP=phosh
export MOZ_ENABLE_WAYLAND=1
# Without a GPU, Mesa draws in threads and the compositor shows the frame before they are
# done, which leaves black squares. Zero threads means that it draws before it returns.
[ -e /dev/dri/renderD128 ] ||
    export LP_NUM_THREADS=0 GSK_RENDERER=cairo WLR_RENDERER_ALLOW_SOFTWARE=1
cd || exit
gsettings set org.gnome.desktop.screensaver lock-enabled false
gsettings set org.gnome.desktop.session idle-delay 0
gsettings set org.gnome.desktop.a11y.applications screen-keyboard-enabled true
gsettings set mobi.phosh.shell app-filter-mode "[]"
# D-Bus starts most apps, and it was running before there was a screen to tell them about.
exec phoc -S -C /run/phoc.ini -E 'sh -c "dbus-update-activation-environment --all
    sh /run/clipboard &
    squeekboard & exec /usr/libexec/phosh --unlocked"'
E2
(
    tries=0
    until [ -S /run/user/1000/wayland-0 ] || [ $tries = 120 ]; do sleep 1; tries=$((tries + 1)); done
    [ $tries = 120 ] || { say "sys.boot_completed=1"; say "viewer connected"; }
) &
trap halt INT
failures=0
while [ $failures -lt 3 ]; do
    started=$(cut -d. -f1 /proc/uptime)
    # killall5 spares this script's own session, so the desktop needs another.
    setsid su user -c 'dbus-run-session -- sh /run/session' > /tmp/session.log 2>&1 &
    wait $! # Unlike a foreground command, this lets the trap run at once.
    tail -n 20 /tmp/session.log
    [ $(($(cut -d. -f1 /proc/uptime) - started)) -gt 60 ] && failures=0
    failures=$((failures + 1))
done
say "shared display failed"
halt
