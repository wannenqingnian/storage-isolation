#!/system/bin/sh
# SPDX-License-Identifier: Apache-2.0
MODDIR=${0%/*}
[ -e "$MODDIR/disable" ] && exit 0
[ -e "$MODDIR/remove" ] && exit 0
(
    umask 077
    while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 2; done
    [ -L /data/adb/storage-isolation ] && exit 1
    mkdir -p /data/adb/storage-isolation
    if [ -f /data/adb/storage-isolation/boot.log ] && [ "$(wc -c < /data/adb/storage-isolation/boot.log)" -gt 262144 ]; then
        tail -c 131072 /data/adb/storage-isolation/boot.log > /data/adb/storage-isolation/boot.log.tmp &&
            mv /data/adb/storage-isolation/boot.log.tmp /data/adb/storage-isolation/boot.log
    fi
    exec "$MODDIR/bin/daemon" --restore --worker-path "$MODDIR/bin/mount-worker" >>/data/adb/storage-isolation/boot.log 2>&1
) </dev/null >/dev/null 2>&1 &
