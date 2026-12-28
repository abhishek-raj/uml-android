#!/system/bin/sh
# Runs inside the disposable ReDroid guest, never in the host Android shell.
cd /mnt/uml-display || exit 1
grep -q ' /mnt/uml-display hostfs ' /proc/mounts || exit 1
if [ "$(getprop ro.boot.uml_input)" = 1 ]; then
    if [ ! -c /dev/uml-input ]; then
        echo "uml-android: shared display failed" > /dev/kmsg
        exit 1
    fi
else
    echo "uml-android: viewer connected" > /dev/kmsg
fi
settings put system screen_off_timeout 1800000
cmd input keyevent WAKEUP
cmd window dismiss-keyguard
cmd input keyevent HOME
if [ "$(getprop ro.boot.uml_mirror)" = 1 ]; then
    echo "uml-android: refresh period ns $(dumpsys SurfaceFlinger --latency | head -n 1)" > /dev/kmsg
    shm=$(getprop ro.boot.uml_shm)
    CLASSPATH=/system/framework/uml-display.jar app_process /system/bin GuestDisplay "$shm"
    if [ "$shm" != 0 ]; then
        echo "uml-android: shared display failed" > /dev/kmsg
        exit 1
    fi
    echo "uml-android: mirror exited, using screencap" > /dev/kmsg
    rm -f frame.jpg frame.rgba
fi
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
