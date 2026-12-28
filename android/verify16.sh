#!/system/bin/sh
# Only installed on the disposable Android 16 guest.
log() { echo "uml-android: $*" > /dev/kmsg; }
fail() { log "Android 16 check failed: $*"; exit 1; }

[ "$(getprop ro.build.version.sdk)" = 36 ] || fail "unexpected SDK"
[ -e /sys/fs/bpf/netd_shared/prog_netd_skfilter_allowlist_xtbpf ] || fail "netd filter missing"
for service in netd surfaceflinger; do
    [ "$(getprop "init.svc.$service")" = running ] || fail "$service not running"
done
log "SDK 36, netd and SurfaceFlinger running"
if [ "$(getprop ro.boot.uml_net)" = 1 ]; then
    ip -4 addr show eth0 | grep -q 'inet 10\.0\.2\.15/' || fail "no guest Ethernet address"
fi
log "Android 16 services passed"
