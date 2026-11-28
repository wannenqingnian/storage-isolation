#!/system/bin/sh
# SPDX-License-Identifier: Apache-2.0
if [ "$KSU" = true ]; then
  [ "${KSU_VER_CODE:-0}" -ge 11425 ] && [ "${KSU_KERNEL_VER_CODE:-0}" -ge 10940 ] || abort "KernelSU/ksud too old for NyaZygisk"
  NYA=/data/adb/modules/zygisksu
  [ -f "$NYA/module.prop" ] && [ ! -e "$NYA/disable" ] && [ ! -e "$NYA/remove" ] || abort "Install and enable NyaZygisk v2.5 (364)+, then reboot first"
  grep -q '^name=NyaZygisk' "$NYA/module.prop" || abort "KernelSU requires NyaZygisk v2.5 (364)+ for this build"
  NYA_CODE=$(sed -n 's/^versionCode=//p' "$NYA/module.prop")
  case "$NYA_CODE" in ''|*[!0-9]*) abort "Cannot read NyaZygisk versionCode" ;; esac
  [ "$NYA_CODE" -ge 364 ] || abort "NyaZygisk v2.5 (364)+ required (Zygisk API 5)"
  ui_print "KernelSU + NyaZygisk detected; Zygisk API 5 module."
else
  [ "${MAGISK_VER_CODE:-0}" -ge 31000 ] || abort "Magisk 31.0+ or KernelSU + NyaZygisk v2.5 (364)+ required"
fi
[ "${API:-0}" -ge 30 ] || abort "Android 11 (API 30)+ required"
case "$ARCH" in
  x64) ABI=x86_64 ;;
  arm64) ABI=arm64-v8a ;;
  *) abort "Only x86_64 and arm64-v8a are included" ;;
esac
cp "$MODPATH/bin/$ABI/mount-worker" "$MODPATH/bin/mount-worker" || abort "Missing mount worker"
cp "$MODPATH/bin/$ABI/daemon" "$MODPATH/bin/daemon" || abort "Missing daemon"
set_perm_recursive "$MODPATH" 0 0 0755 0644 u:object_r:system_file:s0
set_perm "$MODPATH/bin/mount-worker" 0 0 0755 u:object_r:system_file:s0
set_perm "$MODPATH/bin/daemon" 0 0 0755 u:object_r:system_file:s0
set_perm "$MODPATH/service.sh" 0 0 0755 u:object_r:system_file:s0
set_perm "$MODPATH/post-fs-data.sh" 0 0 0755 u:object_r:system_file:s0
ui_print "Configure /data/adb/storage-isolation/zygisk.rules separately."
ui_print "No applications are enabled automatically."
ui_print "Grant the manager root access. Keep target apps out of the NyaZygisk exclusion list."
