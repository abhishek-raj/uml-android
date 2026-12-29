#!/system/bin/sh
# Runs inside the guest. Installs the APKs of one app from the shared "install"
# folder, which the host renames into place once it is complete.
cd /mnt/uml-display || exit 1
grep -q ' /mnt/uml-display hostfs ' /proc/mounts || exit 1

install_app() {
    out=$(cmd package install-create -r 2>&1)
    session=${out##*'['}
    session=${session%%']'*}
    case $session in
        ''|*[!0-9]*) echo "$out"; return ;;
    esac
    for apk in install/*.apk; do
        # system_server cannot open files here, so stream them.
        out=$(cat "$apk" | cmd package install-write -S "$(stat -c %s "$apk")" "$session" "${apk##*/}" - 2>&1)
        case $out in
            Success*) rm -f "$apk" ;;
            *)
                cmd package install-abandon "$session" > /dev/null 2>&1
                echo "$out"
                return
                ;;
        esac
    done
    cmd package install-commit "$session" 2>&1
}

# Waiting on a pipe that never has data avoids starting a process every second.
rm -f /dev/uml-install
mkfifo -m 600 /dev/uml-install && exec 3<> /dev/uml-install || exit 1
while true; do
    read -r -t 1 -u3 line
    [ -d install ] || continue
    install_app > result.part
    echo "uml-android: install: $(head -n 1 result.part)" > /dev/kmsg
    rm -rf install
    mv -f result.part result
done
