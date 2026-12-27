#!/system/bin/sh
# Runs inside the disposable ReDroid guest, never in the host Android shell.
cd /mnt/uml-display || exit 1
grep -q ' /mnt/uml-display hostfs ' /proc/mounts || exit 1
echo "uml-android: viewer connected" > /dev/kmsg
settings put system screen_off_timeout 1800000
cmd input keyevent WAKEUP
cmd window dismiss-keyguard
cmd input keyevent HOME
while true; do
    if [ -f event ]; then
        read -r kind x y x2 y2 duration < event
        rm -f event
        case "$kind" in
            tap) cmd input tap "$x" "$y" ;;
            swipe) cmd input swipe "$x" "$y" "$x2" "$y2" "$duration" ;;
            HOME|BACK|APP_SWITCH|WAKEUP) cmd input keyevent "$kind" ;;
        esac
    fi
    if [ -f active ]; then
        rm -f active
        if screencap -p > next.png && [ -s next.png ]; then
            mv -f next.png frame.png
        fi
    else
        sleep 0.2
    fi
done
