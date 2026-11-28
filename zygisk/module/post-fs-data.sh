#!/system/bin/sh
# SPDX-License-Identifier: Apache-2.0
MODDIR=${0%/*}
[ -e "$MODDIR/disable" ] && exit 0
[ -e "$MODDIR/remove" ] && exit 0
umask 077
[ -L /data/adb/storage-isolation ] && exit 1
mkdir -p /data/adb/storage-isolation
"$MODDIR/bin/daemon" --restore --early --worker-path "$MODDIR/bin/mount-worker" >>/data/adb/storage-isolation/boot.log 2>&1 &
