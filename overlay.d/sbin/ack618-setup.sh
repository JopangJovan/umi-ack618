#!/system/bin/sh
LOG=/data/local/tmp/ack618_setup.log
if ! mkdir /dev/.ack618_setup_done 2>/dev/null; then
  echo "=== ack618-setup skipped (already ran) ===" >> "$LOG"
  exit 0
fi
echo "=== ack618-setup on $(uname -r) ===" > "$LOG"
/debug_ramdisk/resetprop ro.hardware.egl angle 2>>"$LOG"
/debug_ramdisk/resetprop ro.hwui.use_vulkan true 2>>"$LOG"
/debug_ramdisk/resetprop debug.hwui.renderer skiavk 2>>"$LOG"
/debug_ramdisk/resetprop ro.bluetooth.a2dp_offload.supported false 2>>"$LOG"
/debug_ramdisk/resetprop persist.bluetooth.a2dp_offload.disabled true 2>>"$LOG"
/debug_ramdisk/resetprop ro.boot.fpsensor goodix_fod 2>>"$LOG"
/debug_ramdisk/resetprop ro.product.vendor.device umi 2>>"$LOG"
/debug_ramdisk/resetprop ro.product.vendor.name umi 2>>"$LOG"
/debug_ramdisk/resetprop ro.vendor.qspm.enable false 2>>"$LOG"
/debug_ramdisk/resetprop sys.use_memfd false 2>>"$LOG"
/debug_ramdisk/resetprop persist.vendor.radio.hw_mbn_update 0 2>>"$LOG"
/debug_ramdisk/resetprop persist.vendor.radio.sw_mbn_update 0 2>>"$LOG"
/debug_ramdisk/resetprop persist.radio.modem_mbn_check 0 2>>"$LOG"
/debug_ramdisk/resetprop persist.radio.hw_mbn_name /data/vendor/modem_config/mcfg_hw/generic/common/SDX55/FUSION/LA/DSDS/mcfg_hw.mbn 2>>"$LOG"
if [ -d /data/adb/modules/umi_ril_fix/system/system_ext/priv-app ]; then
  mount -t overlay overlay -o ro,lowerdir=/data/adb/modules/umi_ril_fix/system/system_ext/priv-app:/system_ext/priv-app /system_ext/priv-app 2>>"$LOG"
fi

mkdir -p /data/vendor/firmware/update /data/vendor/firmware/update/cirrus
for pat in adsp slpi cdsp venus; do
  for f in /vendor/firmware_mnt/image/${pat}.*; do
    [ -f "$f" ] && ln -sf "$f" /data/vendor/firmware/update/$(basename "$f")
  done
done
# AW8697 SRAM waveform firmware + CS35L41 DSP1 Speaker Protection + EQ firmware
[ -f /vendor/firmware/aw8697_haptic.bin ] && cp -f /vendor/firmware/aw8697_haptic.bin /data/vendor/firmware/update/aw8697_haptic.bin
if [ -f /vendor/firmware/cs35l41-dsp1-spk-prot-revb2.wmfw ]; then
  rm -f /data/vendor/firmware/update/cirrus/cs35l41-dsp1-spk-prot.wmfw /data/vendor/firmware/update/cirrus/cs35l41-dsp1-spk-prot.bin
  cp -f /vendor/firmware/cs35l41-dsp1-spk-prot-revb2.wmfw /data/vendor/firmware/update/cirrus/cs35l41-dsp1-spk-prot.wmfw
  cp -f /vendor/firmware/cs35l41-dsp1-spk-prot-revb2.bin /data/vendor/firmware/update/cirrus/cs35l41-dsp1-spk-prot.bin
  chmod 0644 /data/vendor/firmware/update/cirrus/* /data/vendor/firmware/update/aw8697_haptic.bin 2>/dev/null || true
fi

mkdir -p /data/vendor/firmware/update/qca /data/vendor/firmware/update/ath11k/QCA6390/hw2.0 /data/vendor/firmware/update/qcom
[ -d /vendor/firmware_mnt/image/sdx55m ] && ln -sfn /vendor/firmware_mnt/image/sdx55m /data/vendor/firmware/update/qcom/sdx55m
# Auto-populate Adreno a650 GPU + ath11k Wi-Fi firmware from /vendor/firmware on fresh /data or DSU
for f in /vendor/firmware/a650_zap.*; do
  [ -f "$f" ] && cp -f "$f" "/data/vendor/firmware/update/$(basename "$f")" && chmod 0644 "/data/vendor/firmware/update/$(basename "$f")"
done
for f in /vendor/firmware/qcom/a650_*; do
  [ -f "$f" ] && cp -f "$f" "/data/vendor/firmware/update/qcom/$(basename "$f")" && chmod 0644 "/data/vendor/firmware/update/qcom/$(basename "$f")"
done
for f in /vendor/firmware/ath11k/QCA6390/hw2.0/*; do
  [ -f "$f" ] && cp -f "$f" "/data/vendor/firmware/update/ath11k/QCA6390/hw2.0/$(basename "$f")" && chmod 0644 "/data/vendor/firmware/update/ath11k/QCA6390/hw2.0/$(basename "$f")"
done
# Use Mi 10 stock QCA6390 RF calibration BDF (bdwlan.elf -> board.bin) instead of generic board-2.bin
if [ -f /vendor/firmware_mnt/image/qca6390/bdwlan.elf ]; then
  cp -f /vendor/firmware_mnt/image/qca6390/bdwlan.elf /data/vendor/firmware/update/ath11k/QCA6390/hw2.0/board.bin
  chmod 0644 /data/vendor/firmware/update/ath11k/QCA6390/hw2.0/board.bin
  rm -f /data/vendor/firmware/update/ath11k/QCA6390/hw2.0/board-2.bin
fi
ln -sf /vendor/bt_firmware/image/htbtfw20.tlv /data/vendor/firmware/update/qca/htbtfw20.tlv
ln -sf /vendor/bt_firmware/image/htnv20.bin /data/vendor/firmware/update/qca/htnv20.bin
touch /dev/wlan && chmod 0666 /dev/wlan
setprop wlan.driver.status ok
# Load wireless-regdb so cfg80211 exits country 00 PASSIVE-SCAN on 5 GHz UNII-1 (ch 36-48)
for rf in regulatory.db regulatory.db.p7s; do
  [ -f "/vendor/firmware/$rf" ] && [ ! -f "/data/vendor/firmware/update/$rf" ] && cp -f "/vendor/firmware/$rf" "/data/vendor/firmware/update/$rf" && chmod 0644 "/data/vendor/firmware/update/$rf"
done
[ -f /data/vendor/firmware/update/regulatory.db ] && iw reg reload 2>>"$LOG" || true

# AW8697 haptic sysfs permissions for ColorOS 17 vibrator-service
for node in activate duration gain vmax state index ram_vbat_comp activate_mode effect_id auto_boost seq loop rtp; do
  chmod 0666 "/sys/bus/i2c/devices/2-005a/$node" 2>/dev/null || true
  chown system:system "/sys/bus/i2c/devices/2-005a/$node" 2>/dev/null || true
done

# Goodix Optical FOD + Xiaomi Touch + IR Blaster permissions (fodbridge/fod-touchcmd disabled)
chmod 0666 /dev/goodix_fp /dev/xiaomi-touch /dev/lirc0 2>/dev/null || true
chown system:system /dev/goodix_fp /dev/xiaomi-touch /dev/lirc0 2>/dev/null || true
echo 0 > /data/local/tmp/fod-display-ready 2>/dev/null || true
chmod 0666 /data/local/tmp/fod-display-ready 2>/dev/null || true
if [ -f /data/adb/modules/umi_disable_fodbridge/oplus.product.display_features.xml ] && \
   [ -f /my_product/etc/permissions/oplus.product.display_features.xml ]; then
  chcon --reference=/my_product/etc/permissions/oplus.product.display_features.xml \
        /data/adb/modules/umi_disable_fodbridge/oplus.product.display_features.xml 2>/dev/null || true
  mount --bind /data/adb/modules/umi_disable_fodbridge/oplus.product.display_features.xml \
               /my_product/etc/permissions/oplus.product.display_features.xml 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_disable_fodbridge/libfodui.so ] && \
   [ -f /vendor/lib64/hw/libfodui.so ]; then
  chcon --reference=/vendor/lib64/hw/libfodui.so \
        /data/adb/modules/umi_disable_fodbridge/libfodui.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_disable_fodbridge/libfodui.so \
               /vendor/lib64/hw/libfodui.so 2>>"$LOG"
fi

# Expose QCA6390 UART to Android Bluetooth HAL (/dev/ttyHS0)
for tty in /dev/ttyHS1 /dev/ttyHS0 /dev/ttyMSM1; do
  if [ -c "$tty" ]; then
    [ "$tty" != "/dev/ttyHS0" ] && ln -sf "$tty" /dev/ttyHS0
    chmod 0666 "$tty" /dev/btpower 2>/dev/null || true
    chown bluetooth:bluetooth "$tty" /dev/btpower 2>/dev/null || true
    break
  fi
done

# Auto-boot ADSP/SLPI/CDSP remoteprocs
for rp in /sys/class/remoteproc/remoteproc*; do
  if [ -w "$rp/state" ] && [ "$(cat "$rp/state" 2>/dev/null)" = "offline" ]; then
    echo start > "$rp/state" 2>>"$LOG" &
  fi
done
sleep 1
for pair in "adsprpc-smd:sdsprpc-smd" "fastrpc-cdsp:cdsprpc-smd"; do
  src="/dev/${pair%%:*}"
  dst="/dev/${pair##*:}"
  if [ -c "$src" ]; then
    ln -sf "$src" "$dst"
    chmod 0666 "$src" "$dst" 2>/dev/null || true
  fi
done

mkdir -p /data/vendor/firmware/update
for camfw in CAMERA_ICP.elf umi_ois.prog umi_ois.coeff; do
  [ -f "/vendor/firmware/$camfw" ] && ln -sf "/vendor/firmware/$camfw" "/data/vendor/firmware/update/$camfw"
done
if [ -f /data/adb/modules/umi_cam_fix/libsynx_stub.so ] && [ -f /vendor/lib64/libsynx.so ]; then
  chcon --reference=/vendor/lib64/libsynx.so /data/adb/modules/umi_cam_fix/libsynx_stub.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/libsynx_stub.so /vendor/lib64/libsynx.so 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_cam_fix/libcvp2_stub.so ] && [ -f /vendor/lib64/libcvp2.so ]; then
  chcon --reference=/vendor/lib64/libcvp2.so /data/adb/modules/umi_cam_fix/libcvp2_stub.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/libcvp2_stub.so /vendor/lib64/libcvp2.so 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_cam_fix/libgrallocutils_ubwcfix.so ] && [ -f /vendor/lib64/libgrallocutils.so ]; then
  chcon --reference=/vendor/lib64/libgrallocutils.so /data/adb/modules/umi_cam_fix/libgrallocutils_ubwcfix.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/libgrallocutils_ubwcfix.so /vendor/lib64/libgrallocutils.so 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_cam_fix/camera.qcom_capturefix.so ] && [ -f /vendor/lib64/hw/camera.qcom.so ]; then
  chcon --reference=/vendor/lib64/hw/camera.qcom.so /data/adb/modules/umi_cam_fix/camera.qcom_capturefix.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/camera.qcom_capturefix.so /vendor/lib64/hw/camera.qcom.so 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_cam_fix/libcdsprpc_noabort.so ] && [ -f /vendor/lib64/libcdsprpc.so ]; then
  chcon --reference=/vendor/lib64/libcdsprpc.so /data/adb/modules/umi_cam_fix/libcdsprpc_noabort.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/libcdsprpc_noabort.so /vendor/lib64/libcdsprpc.so 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_cam_fix/com.qti.node.gpu_bypass.so ] && [ -f /vendor/lib64/camera/components/com.qti.node.gpu.so ]; then
  chcon --reference=/vendor/lib64/camera/components/com.qti.node.gpu.so /data/adb/modules/umi_cam_fix/com.qti.node.gpu_bypass.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/com.qti.node.gpu_bypass.so /vendor/lib64/camera/components/com.qti.node.gpu.so 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_cam_fix/libumi_torch_compat_618.so ] && [ -f /system/lib64/libumi_torch_compat.so ]; then
  chcon --reference=/system/lib64/libumi_torch_compat.so /data/adb/modules/umi_cam_fix/libumi_torch_compat_618.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/libumi_torch_compat_618.so /system/lib64/libumi_torch_compat.so 2>>"$LOG"
fi
if [ -f /data/adb/modules/umi_cam_fix/sensors.antidizzy.so ] && [ -f /vendor/lib64/sensors.elliptic.so ]; then
  chcon u:object_r:vendor_file:s0 /data/adb/modules/umi_cam_fix/sensors.antidizzy.so 2>/dev/null || true
  mount --bind /data/adb/modules/umi_cam_fix/sensors.antidizzy.so /vendor/lib64/sensors.elliptic.so 2>>"$LOG"
fi
# Expose /sys/class/leds/flashlight/brightness to cameraserver (libumi_torch_compat.so)
# and attach switch2_trigger so cam_flash_off() turns it off cleanly
echo switch2_trigger > /sys/class/leds/flashlight/trigger 2>/dev/null || true
chmod 0666 /sys/class/leds/flashlight/brightness 2>/dev/null || true
chown cameraserver:camera /sys/class/leds/flashlight/brightness 2>/dev/null || true
if [ -f /vendor/etc/camera/camxoverridesettings.txt ]; then
  cp -f /vendor/etc/camera/camxoverridesettings.txt /data/local/tmp/camx_ack618.txt 2>/dev/null || true
  sed -i 's/^iseispreviewSupported=.*/iseispreviewSupported=FALSE/; s/^enableGPURotation=.*/enableGPURotation=FALSE/; s/^ismfnrbokehsupported=.*/ismfnrbokehsupported=FALSE/; s/^isVideoBokehSupported=.*/isVideoBokehSupported=FALSE/; s/^isFrontVideoBokehSupported=.*/isFrontVideoBokehSupported=FALSE/; s/^isSuperPortraitSupported=.*/isSuperPortraitSupported=FALSE/; s/^isBeautyMakeupSupported=.*/isBeautyMakeupSupported=FALSE/; s/^isVideoBeautifierSupported=.*/isVideoBeautifierSupported=FALSE/; s/^isVideoBeautyScreenshotSupported=.*/isVideoBeautyScreenshotSupported=FALSE/' /data/local/tmp/camx_ack618.txt 2>/dev/null || true
  grep -q '^disableCVPDriver=' /data/local/tmp/camx_ack618.txt 2>/dev/null || echo 'disableCVPDriver=TRUE' >> /data/local/tmp/camx_ack618.txt
  chcon --reference=/vendor/etc/camera/camxoverridesettings.txt /data/local/tmp/camx_ack618.txt 2>/dev/null || true
  mount --bind /data/local/tmp/camx_ack618.txt /vendor/etc/camera/camxoverridesettings.txt 2>>"$LOG"
fi
if [ -f /data/vendor/firmware/update/ath11k/QCA6390/hw2.0/amss.bin ] && [ ! -e /sys/class/net/wlan0 ]; then
  echo 0000:01:00.0 > /sys/bus/pci/drivers/ath11k_pci/bind 2>/dev/null || true
fi
if [ -f /data/vendor/firmware/update/qcom/sdx55m/sbl1.mbn ] && [ -e /sys/bus/pci/devices/0002:01:00.0 ]; then
  # Disable PCIe2 ASPM L0s/L1 (stock DTB sets qcom,no-l0s-supported; L0s/L1 causes SDES)
  for f in l0s_aspm l1_aspm l1_1_aspm l1_2_aspm l1_1_pcipm l1_2_pcipm; do
    echo 0 > "/sys/bus/pci/devices/0002:01:00.0/link/$f" 2>/dev/null || true
  done
  echo on > /sys/bus/pci/devices/0002:01:00.0/power/control 2>/dev/null || true
  echo on > /sys/bus/pci/devices/0002:00:00.0/power/control 2>/dev/null || true
  echo 0002:01:00.0 > /sys/bus/pci/drivers/mhi-pci-generic/unbind 2>/dev/null || true
  sleep 1
  echo 0002:01:00.0 > /sys/bus/pci/drivers/mhi-pci-generic/bind 2>/dev/null || true
  i=0
  while [ "$i" -lt 20 ] && [ ! -c /dev/wwan0firehose0 ]; do
    sleep 0.5
    i=$((i + 1))
  done
  if [ -c /dev/wwan0firehose0 ]; then
    ln -sf /dev/wwan0firehose0 /dev/mhi_pipe_2
    mkdir -p /data/vendor/tombstones/rfs/mdm
    timeout 20 /vendor/bin/ks \
      -p /dev/mhi_pipe_2 \
      -b /vendor/firmware_mnt/image/sdx55m/ \
      -u /dev/block/bootdevice/by-name/ \
      -w /data/vendor/tombstones/rfs/mdm/ \
      -s 6:/vendor/firmware_mnt/image/sdx55m/apps.mbn \
      -s 8:/vendor/firmware_mnt/image/sdx55m/qdsp6sw.mbn \
      -s 16:/dev/block/bootdevice/by-name/mdm1m9kefs1 \
      -s 17:/dev/block/bootdevice/by-name/mdm1m9kefs2 \
      -s 20:/dev/block/bootdevice/by-name/mdm1m9kefs3 \
      -s 21:/vendor/firmware_mnt/image/sdx55m/sbl1.mbn \
      -s 23:/vendor/firmware_mnt/image/sdx55m/aop.mbn \
      -s 25:/vendor/firmware_mnt/image/sdx55m/tz.mbn \
      -s 29:/vendor/firmware_mnt/image/sdx55m/acdb.mbn \
      -s 33:/vendor/firmware_mnt/image/sdx55m/hyp.mbn \
      -s 34:/dev/block/bootdevice/by-name/mdmddr \
      -s 36:/vendor/firmware_mnt/image/sdx55m/multi_image_qti.mbn \
      -s 37:/vendor/firmware_mnt/image/sdx55m/multi_image.mbn \
      -s 38:/vendor/firmware_mnt/image/sdx55m/xbl_cfg.elf \
      -s 40:/vendor/firmware_mnt/image/sdx55m/apdp.mbn \
      -s 41:/vendor/firmware_mnt/image/sdx55m/devcfg.mbn \
      -s 42:/vendor/firmware_mnt/image/sdx55m/sec.elf >> "$LOG" 2>&1
    echo "SDX55M ks exit=$?" >> "$LOG"
    # Hold MHI0 device_wake via "get" (keep SDX55M locked in M0 so it never drops into M1/M2/L1ss)
    mount -t debugfs none /sys/kernel/debug 2>/dev/null || true
    sleep 1
    echo get > /sys/kernel/debug/mhi/mhi0/device_wake 2>/dev/null || true
    echo on > /sys/bus/pci/devices/0002:01:00.0/power/control 2>/dev/null || true
    echo on > /sys/bus/pci/devices/0002:00:00.0/power/control 2>/dev/null || true
    [ -c /dev/wwan0firehose0 ] && ln -sf /dev/wwan0firehose0 /dev/mhi_pipe_10
    # Patch fusion_sda865_sdx55 in netmgr_config.xml to mainline-compatible QMAPv1 (protocol=5,
    # no downstream RSC/RSB/MHIP/KFC/DL_MARKER/rmnet_perf/rmnet_shs) so SDX55M MPSS never hits
    # ds_rmnet_meta_sm.c:5363 assertion on LTE/5G attach.
    if [ -f /vendor/etc/data/netmgr_config.xml ] && ! grep -q "netmgr_config.xml" /proc/mounts; then
      cp -f /vendor/etc/data/netmgr_config.xml /data/local/tmp/netmgr_config.xml 2>>"$LOG"
      sed -i '/name = "fusion_sda865_sdx55"/,/<\/listitem>/{
        s/\(name="kfc_mode"[^>]*>\)[^<]*/\1 0 /
        s/\(name="kfc_qmap"[^>]*>\)[^<]*/\1 0 /
        s/\(name="dataformat_agg_dl_pkt"[^>]*>\)[^<]*/\1 1 /
        s/\(name="dataformat_agg_dl_size"[^>]*>\)[^<]*/\1 4096 /
        s/\(name="dataformat_agg_ul_pkt"[^>]*>\)[^<]*/\1 0 /
        s/\(name="dataformat_agg_ul_size"[^>]*>\)[^<]*/\1 0 /
        s/\(name="dataformat_agg_ul_time"[^>]*>\)[^<]*/\1 0 /
        s/\(name="dataformat_agg_ul_features"[^>]*>\)[^<]*/\1 0 /
        s/\(name="dataformat_dl_data_aggregation_protocol"[^>]*>\)[^<]*/\1 5 /
        s/\(name="dataformat_ul_data_aggregation_protocol"[^>]*>\)[^<]*/\1 5 /
        s/\(name="dataformat_dl_gro_enabled"[^>]*>\)[^<]*/\1 0 /
        s/\(name="dataformat_ul_gso_enabled"[^>]*>\)[^<]*/\1 0 /
        s/\(name="rsc"[^>]*>\)[^<]*/\1 0 /
        s/\(name="rsb"[^>]*>\)[^<]*/\1 0 /
        s/\(name="mhip"[^>]*>\)[^<]*/\1 0 /
        s/\(name="rmnet_perf"[^>]*>\)[^<]*/\1 0 /
        s/\(name="rmnet_shs"[^>]*>\)[^<]*/\1 0 /
        s/\(name="dl_marker_enabled"[^>]*>\)[^<]*/\1 0 /
        s/\(name="low_latency_filters"[^>]*>\)[^<]*/\1 0 /
        s/\(name="qos_via_idl"[^>]*>\)[^<]*/\1 0 /
      }' /data/local/tmp/netmgr_config.xml 2>>"$LOG"
      chmod 0644 /data/local/tmp/netmgr_config.xml 2>/dev/null || true
      chcon u:object_r:vendor_configs_file:s0 /data/local/tmp/netmgr_config.xml 2>/dev/null || true
      mount --bind /data/local/tmp/netmgr_config.xml /vendor/etc/data/netmgr_config.xml 2>>"$LOG" || true
      echo "Bind-mounted mainline QMAPv1 netmgr_config.xml" >> "$LOG"
    fi
    # Rename mainline mhi_net IP_HW0 (mhi_hwip0) -> rmnet_mhi0, disable raw IPv6 on the
    # physical QMAP device, and bring UP before netmgrd starts.
    j=0
    while [ "$j" -lt 20 ] && [ ! -d /sys/class/net/mhi_hwip0 ]; do
      sleep 0.2
      j=$((j + 1))
    done
    if [ -d /sys/class/net/mhi_hwip0 ]; then
      ip link set mhi_hwip0 down 2>>"$LOG" || true
      ip link set mhi_hwip0 name rmnet_mhi0 2>>"$LOG" || true
      echo 1 > /proc/sys/net/ipv6/conf/rmnet_mhi0/disable_ipv6 2>>"$LOG" || true
      ip link set rmnet_mhi0 up 2>>"$LOG" || true
      echo "Renamed mhi_hwip0 -> rmnet_mhi0 UP (ipv6=off)" >> "$LOG"
    fi
    # Start persistent Qualcomm ks EFS sync daemon on mhi0_EFS (/dev/mhi_pipe_10 -> /dev/wwan0firehose0)
    # so SDX55M remotefs_sahara EFS syncs (m9kefs1/2/3) complete cleanly instead of asserting.
    if [ -c /dev/wwan0firehose0 ]; then
      setsid sh -c 'while [ -c /dev/wwan0firehose0 ]; do ln -sf /dev/wwan0firehose0 /dev/mhi_pipe_10; /vendor/bin/ks -m -l -p /dev/mhi_pipe_10 -w /dev/block/bootdevice/by-name/ -t -1 -g mdm1; sleep 1; done' >/dev/null 2>&1 < /dev/null &
      echo "Started persistent SDX55M ks EFS sync loop" >> "$LOG"
    fi
  fi
fi

# Point hwc3-drm at native msm_dpu DSI-1 DRM card (e.g. /dev/dri/card2) for 1080x2340@90Hz
for dsi_conn in /sys/class/drm/card*-DSI-1; do
  if [ -e "$dsi_conn" ]; then
    card_name=$(basename "$dsi_conn" | sed 's/-DSI-1$//')
    setprop vendor.hwc.drm.device "/dev/dri/$card_name"
    echo "HWC3 DRM device: /dev/dri/$card_name" >> "$LOG"
    break
  fi
done
chmod 0666 /sys/class/backlight/panel0-backlight/brightness \
           /sys/class/backlight/panel0-backlight/bl_power \
           /sys/class/drm/card0-DSI-1/fod_ui_ready \
           /sys/devices/platform/soc/ae00000.display-subsystem/ae94000.dsi/ae94000.dsi.0/fod_hbm \
           /sys/devices/platform/soc/ae00000.display-subsystem/ae94000.dsi/ae94000.dsi.0/aod_keep_on 2>/dev/null || true

MODDIR=/data/adb/modules/umi_ack618_gfx
mkdir -p /data/vendor/display/hwc3
if [ -f /vendor/bin/ack618-setup.sh ] && [ "$0" != "/vendor/bin/ack618-setup.sh" ]; then
  printf '#!/system/bin/sh\nexit 0\n' > /data/vendor/display/hwc3/noop-setup.sh
  chmod 0755 /data/vendor/display/hwc3/noop-setup.sh
  chcon --reference=/vendor/bin/ack618-setup.sh /data/vendor/display/hwc3/noop-setup.sh 2>/dev/null || true
  mount --bind /data/vendor/display/hwc3/noop-setup.sh /vendor/bin/ack618-setup.sh 2>>"$LOG"
fi
if [ -f "$MODDIR/files/android.hardware.composer.hwc3-service.drm" ]; then
  cp "$MODDIR/files/android.hardware.composer.hwc3-service.drm" /data/vendor/display/hwc3/hwc3-drm
  chmod 0755 /data/vendor/display /data/vendor/display/hwc3 /data/vendor/display/hwc3/hwc3-drm
  chown system:graphics /data/vendor/display/hwc3 /data/vendor/display/hwc3/hwc3-drm
  chcon u:object_r:hal_graphics_composer_default_exec:s0 /data/vendor/display/hwc3/hwc3-drm
fi
if [ -x /data/vendor/display/hwc3/hwc3-drm ]; then
  cp /debug_ramdisk/run-hwc3.sh /data/vendor/display/hwc3/run-hwc3.sh 2>>"$LOG"
  chmod 0755 /data/vendor/display/hwc3/run-hwc3.sh 2>>"$LOG"
  chown system:graphics /data/vendor/display/hwc3/run-hwc3.sh 2>>"$LOG"
  chcon u:object_r:hal_graphics_composer_default_exec:s0 /data/vendor/display/hwc3/run-hwc3.sh 2>>"$LOG"
  mount --bind /data/vendor/display/hwc3/run-hwc3.sh /vendor/bin/hw/vendor.qti.hardware.display.composer-service 2>>"$LOG"
fi

cp /debug_ramdisk/sound_trigger.primary.kona.so /data/vendor/display/hwc3/sound_trigger.primary.kona.so 2>>"$LOG"
chmod 0644 /data/vendor/display/hwc3/sound_trigger.primary.kona.so 2>>"$LOG"
chcon u:object_r:vendor_file:s0 /data/vendor/display/hwc3/sound_trigger.primary.kona.so 2>>"$LOG"
mount --bind /data/vendor/display/hwc3/sound_trigger.primary.kona.so /vendor/lib/hw/sound_trigger.primary.kona.so 2>>"$LOG"
if [ -f /data/vendor/display/hwc3/libacdbloader.so ]; then
  mount --bind /data/vendor/display/hwc3/libacdbloader.so /vendor/lib/libacdbloader.so 2>>"$LOG"
fi
if [ -f /data/vendor/display/hwc3/audio_policy_configuration.xml ]; then
  sed -i 's|sink="primary input" sources="Wired Headset Mic|sink="primary input" sources="Built-In Mic,Built-In Back Mic,Wired Headset Mic|g' /data/vendor/display/hwc3/audio_policy_configuration.xml 2>>"$LOG"
  mount --bind /data/vendor/display/hwc3/audio_policy_configuration.xml /vendor/etc/audio/audio_policy_configuration.xml 2>>"$LOG"
  mount --bind /data/vendor/display/hwc3/audio_policy_configuration.xml /vendor/etc/audio_policy_configuration.xml 2>>"$LOG"
fi
if [ -f /data/vendor/display/hwc3/mixer_paths_overlay_static.xml ]; then
  sed -i 's/TX_CDC_DMA_TX_/TX_CODEC_DMA_TX_/g; s/TERT_MI2S_RX_Voice Mixer VoiceMMode1/TERT_MI2S_RX Voice Mixer VoiceMMode1/g; s/RX_CDC_DMA_RX_0_Voice Mixer VoiceMMode1/TERT_MI2S_RX Voice Mixer VoiceMMode1/g; s/WSA_CDC_DMA_RX_0_Voice Mixer VoiceMMode1/TERT_MI2S_RX Voice Mixer VoiceMMode1/g; s/VoiceMMode1_Tx Mixer TX_CODEC_DMA_TX_3_MMode1/VoiceMMode1 Capture Mixer TX_CODEC_DMA_TX_3/g; s/VoiceMMode1_Tx Mixer TX_CODEC_DMA_TX_4_MMode1/VoiceMMode1 Capture Mixer TX_CODEC_DMA_TX_4/g; s/name="ADC1 Volume" value="6"/name="ADC1 Volume" value="18"/g; s/name="ADC4 Volume" value="6"/name="ADC4 Volume" value="18"/g; s|<ctl name="RX_EAR Mode" value="ON" />|<ctl name="RCV Digital PCM Volume" value="0" />\n        <ctl name="LCV Digital PCM Volume" value="700" />\n        <ctl name="RCV Analog PCM Volume" value="0" />\n        <ctl name="LCV Analog PCM Volume" value="4" />\n        <ctl name="RCV DSP RX1 Source" value="Zero" />\n        <ctl name="RCV DSP RX2 Source" value="Zero" />|g' /data/vendor/display/hwc3/mixer_paths_overlay_static.xml 2>>"$LOG"
  mount --bind /data/vendor/display/hwc3/mixer_paths_overlay_static.xml /vendor/etc/mixer_paths_overlay_static.xml 2>>"$LOG"
fi
if [ -s /vendor/etc/mixer_paths.xml ] && ! grep -q " /vendor/etc/mixer_paths.xml " /proc/mounts 2>/dev/null; then
  sed 's/TX_CDC_DMA_TX_/TX_CODEC_DMA_TX_/g; s/TERT_MI2S_RX_Voice Mixer VoiceMMode1/TERT_MI2S_RX Voice Mixer VoiceMMode1/g; s/RX_CDC_DMA_RX_0_Voice Mixer VoiceMMode1/TERT_MI2S_RX Voice Mixer VoiceMMode1/g; s/WSA_CDC_DMA_RX_0_Voice Mixer VoiceMMode1/TERT_MI2S_RX Voice Mixer VoiceMMode1/g; s/VoiceMMode1_Tx Mixer TX_CODEC_DMA_TX_3_MMode1/VoiceMMode1 Capture Mixer TX_CODEC_DMA_TX_3/g; s/VoiceMMode1_Tx Mixer TX_CODEC_DMA_TX_4_MMode1/VoiceMMode1 Capture Mixer TX_CODEC_DMA_TX_4/g; s/RX_CDC_DMA_RX_0 Audio Mixer MultiMedia1/TERT_MI2S_RX Audio Mixer MultiMedia1/g; s/RX_CDC_DMA_RX_0 Audio Mixer MultiMedia5/TERT_MI2S_RX Audio Mixer MultiMedia5/g; s|<mixer>|<mixer>\n    <ctl name="LCV Digital PCM Volume" value="817" />\n    <ctl name="RCV Digital PCM Volume" value="817" />\n    <ctl name="LCV Analog PCM Volume" value="12" />\n    <ctl name="RCV Analog PCM Volume" value="12" />\n    <ctl name="LCV DSP RX1 Source" value="ASPRX1" />\n    <ctl name="LCV DSP RX2 Source" value="ASPRX2" />\n    <ctl name="RCV DSP RX1 Source" value="ASPRX1" />\n    <ctl name="RCV DSP RX2 Source" value="ASPRX2" />|; s/name="ADC1 Volume" value="6"/name="ADC1 Volume" value="18"/g; s/name="ADC4 Volume" value="6"/name="ADC4 Volume" value="18"/g; s/name="TX_DEC0 Volume" value="84"/name="TX_DEC0 Volume" value="102"/g; s/name="TX_DEC1 Volume" value="84"/name="TX_DEC1 Volume" value="102"/g' /vendor/etc/mixer_paths.xml > /data/vendor/display/hwc3/mixer_paths.xml.tmp 2>>"$LOG"
  if [ -s /data/vendor/display/hwc3/mixer_paths.xml.tmp ]; then
    mv -f /data/vendor/display/hwc3/mixer_paths.xml.tmp /data/vendor/display/hwc3/mixer_paths.xml
    chmod 0644 /data/vendor/display/hwc3/mixer_paths.xml
    chcon u:object_r:vendor_configs_file:s0 /data/vendor/display/hwc3/mixer_paths.xml 2>/dev/null || chcon u:object_r:vendor_file:s0 /data/vendor/display/hwc3/mixer_paths.xml 2>/dev/null || true
    mount --bind /data/vendor/display/hwc3/mixer_paths.xml /vendor/etc/mixer_paths.xml 2>>"$LOG"
  fi
fi
if [ -s /vendor/etc/audio_platform_info_intcodec.xml ] && ! grep -q " /vendor/etc/audio_platform_info_intcodec.xml " /proc/mounts 2>/dev/null; then
  sed 's/name="USECASE_VOICEMMODE1_CALL" type="in" id="2"/name="USECASE_VOICEMMODE1_CALL" type="in" id="8"/g; s/name="USECASE_VOICEMMODE1_CALL" type="out" id="2"/name="USECASE_VOICEMMODE1_CALL" type="out" id="8"/g; s/name="SND_DEVICE_OUT_HANDSET" backend="handset" interface="RX_CDC_DMA_RX_0"/name="SND_DEVICE_OUT_HANDSET" backend="handset" interface="TERT_MI2S_RX"/g; s/name="SND_DEVICE_OUT_VOICE_HANDSET" backend="handset" interface="RX_CDC_DMA_RX_0"/name="SND_DEVICE_OUT_VOICE_HANDSET" backend="handset" interface="TERT_MI2S_RX"/g' /vendor/etc/audio_platform_info_intcodec.xml > /data/vendor/display/hwc3/audio_platform_info_intcodec.xml.tmp 2>>"$LOG"
  if [ -s /data/vendor/display/hwc3/audio_platform_info_intcodec.xml.tmp ]; then
    mv -f /data/vendor/display/hwc3/audio_platform_info_intcodec.xml.tmp /data/vendor/display/hwc3/audio_platform_info_intcodec.xml
    chmod 0644 /data/vendor/display/hwc3/audio_platform_info_intcodec.xml
    chcon --reference=/vendor/etc/audio_platform_info_intcodec.xml /data/vendor/display/hwc3/audio_platform_info_intcodec.xml 2>/dev/null || true
    mount --bind /data/vendor/display/hwc3/audio_platform_info_intcodec.xml /vendor/etc/audio_platform_info_intcodec.xml 2>>"$LOG"
  fi
fi

if [ -s /vendor/etc/wifi/wpa_supplicant_overlay.conf ] && ! grep -q " /vendor/etc/wifi/wpa_supplicant_overlay.conf " /proc/mounts 2>/dev/null; then
  sed '/^p2p_disabled=/d' /vendor/etc/wifi/wpa_supplicant_overlay.conf > /data/vendor/display/hwc3/wpa_supplicant_overlay.conf.tmp
  printf '\np2p_device_random_mac_addr=0\np2p_interface_random_mac_addr=0\np2p_no_group_iface=0\n' >> /data/vendor/display/hwc3/wpa_supplicant_overlay.conf.tmp
  if [ -s /data/vendor/display/hwc3/wpa_supplicant_overlay.conf.tmp ]; then
    mv -f /data/vendor/display/hwc3/wpa_supplicant_overlay.conf.tmp /data/vendor/display/hwc3/wpa_supplicant_overlay.conf
    chmod 0644 /data/vendor/display/hwc3/wpa_supplicant_overlay.conf
    chcon --reference=/vendor/etc/wifi/wpa_supplicant_overlay.conf /data/vendor/display/hwc3/wpa_supplicant_overlay.conf 2>/dev/null || true
    mount --bind /data/vendor/display/hwc3/wpa_supplicant_overlay.conf /vendor/etc/wifi/wpa_supplicant_overlay.conf 2>>"$LOG"
  fi
fi
if [ -s /vendor/etc/wifi/p2p_supplicant_overlay.conf ] && ! grep -q " /vendor/etc/wifi/p2p_supplicant_overlay.conf " /proc/mounts 2>/dev/null; then
  sed 's/^p2p_no_group_iface=1/p2p_no_group_iface=0/' /vendor/etc/wifi/p2p_supplicant_overlay.conf > /data/vendor/display/hwc3/p2p_supplicant_overlay.conf.tmp
  printf '\np2p_device_random_mac_addr=0\np2p_interface_random_mac_addr=0\n' >> /data/vendor/display/hwc3/p2p_supplicant_overlay.conf.tmp
  if [ -s /data/vendor/display/hwc3/p2p_supplicant_overlay.conf.tmp ]; then
    mv -f /data/vendor/display/hwc3/p2p_supplicant_overlay.conf.tmp /data/vendor/display/hwc3/p2p_supplicant_overlay.conf
    chmod 0644 /data/vendor/display/hwc3/p2p_supplicant_overlay.conf
    chcon --reference=/vendor/etc/wifi/p2p_supplicant_overlay.conf /data/vendor/display/hwc3/p2p_supplicant_overlay.conf 2>/dev/null || true
    mount --bind /data/vendor/display/hwc3/p2p_supplicant_overlay.conf /vendor/etc/wifi/p2p_supplicant_overlay.conf 2>>"$LOG"
  fi
fi
if [ -f /data/vendor/wifi/wpa/p2p_supplicant.conf ]; then
  sed -i 's/^p2p_no_group_iface=1/p2p_no_group_iface=0/; s/^p2p_device_random_mac_addr=1/p2p_device_random_mac_addr=0/; s/^p2p_interface_random_mac_addr=1/p2p_interface_random_mac_addr=0/; /^p2p_device_persistent_mac_addr=/d' /data/vendor/wifi/wpa/p2p_supplicant.conf 2>/dev/null || true
fi

if [ -s /vendor/etc/service-bluetooth.jar ]; then
  cp -f /vendor/etc/service-bluetooth.jar /data/vendor/display/hwc3/service-bluetooth.jar 2>>"$LOG"
  chmod 0644 /data/vendor/display/hwc3/service-bluetooth.jar 2>/dev/null || true
  chcon u:object_r:system_file:s0 /data/vendor/display/hwc3/service-bluetooth.jar 2>/dev/null || true
  for btjar in /apex/com.android.bt/javalib/service-bluetooth.jar /apex/com.android.bt@*/javalib/service-bluetooth.jar; do
    [ -f "$btjar" ] && mount --bind /data/vendor/display/hwc3/service-bluetooth.jar "$btjar" 2>>"$LOG"
  done
fi
if [ "$(getprop ro.product.system.brand)" = "samsung" ] && [ -s /vendor/etc/bluetooth_qti_audio_policy_configuration.xml ] && ! grep -q " /vendor/etc/bluetooth_qti_audio_policy_configuration.xml " /proc/mounts 2>/dev/null; then
  sed 's|<module name="bluetooth_qti"|<module name="bluetooth"|' /vendor/etc/bluetooth_qti_audio_policy_configuration.xml > /data/vendor/display/hwc3/bluetooth_audio_policy_configuration.xml.tmp 2>>"$LOG"
  if [ -s /data/vendor/display/hwc3/bluetooth_audio_policy_configuration.xml.tmp ]; then
    mv -f /data/vendor/display/hwc3/bluetooth_audio_policy_configuration.xml.tmp /data/vendor/display/hwc3/bluetooth_audio_policy_configuration.xml
    chmod 0644 /data/vendor/display/hwc3/bluetooth_audio_policy_configuration.xml
    chcon u:object_r:vendor_configs_file:s0 /data/vendor/display/hwc3/bluetooth_audio_policy_configuration.xml 2>/dev/null || true
    mount --bind /data/vendor/display/hwc3/bluetooth_audio_policy_configuration.xml /vendor/etc/bluetooth_qti_audio_policy_configuration.xml 2>>"$LOG"
  fi
fi

if [ -f /data/adb/modules/umi_cam_fix/vulkan.adreno_yuvfix.so ]; then
  cp /data/adb/modules/umi_cam_fix/vulkan.adreno_yuvfix.so /data/vendor/display/hwc3/vulkan.freedreno.so 2>>"$LOG"
  chmod 0644 /data/vendor/display/hwc3/vulkan.freedreno.so 2>>"$LOG"
  chcon u:object_r:same_process_hal_file:s0 /data/vendor/display/hwc3/vulkan.freedreno.so 2>>"$LOG"
  mount --bind /data/vendor/display/hwc3/vulkan.freedreno.so /vendor/lib64/hw/vulkan.adreno.so 2>>"$LOG"
elif [ -f "$MODDIR/files/vulkan.freedreno.so" ]; then
  cp "$MODDIR/files/vulkan.freedreno.so" /data/vendor/display/hwc3/vulkan.freedreno.so 2>>"$LOG"
  chmod 0644 /data/vendor/display/hwc3/vulkan.freedreno.so 2>>"$LOG"
  chcon u:object_r:same_process_hal_file:s0 /data/vendor/display/hwc3/vulkan.freedreno.so 2>>"$LOG"
  mount --bind /data/vendor/display/hwc3/vulkan.freedreno.so /vendor/lib64/hw/vulkan.adreno.so 2>>"$LOG"
fi

# Silence crash-looping vendor HALs that depend on not-yet-ported drivers (sscrpcd, tftp_server, fingerprint, camera & cit sensor HAL now ENABLED!)
for bin in /vendor/bin/hw/android.hardware.thermal@2.0-service.qti \
           /vendor/bin/feature_enabler_client \
           /vendor/bin/hw/vendor.display.color@1.0-service \
           /vendor/bin/adsprpcd /vendor/bin/cdsprpcd /vendor/bin/qrtr-ns \
           /vendor/bin/msm_irqbalance /vendor/bin/pm-service /vendor/bin/pm-proxy \
           /vendor/bin/adpl /vendor/bin/ATFWD-daemon \
           /vendor/bin/fodbridge /vendor/bin/fod-touchcmd; do
  if [ -f "$bin" ]; then
    base=$(basename "$bin")
    cp /debug_ramdisk/sleep-stub.sh "/data/vendor/display/hwc3/stub_$base"
    chmod 0755 "/data/vendor/display/hwc3/stub_$base"
    chcon --reference="$bin" "/data/vendor/display/hwc3/stub_$base" 2>/dev/null || chcon u:object_r:vendor_file:s0 "/data/vendor/display/hwc3/stub_$base"
    mount --bind "/data/vendor/display/hwc3/stub_$base" "$bin" 2>>"$LOG"
  fi
done

# Load ashmem compat + 44 safe OnePlus 15 CPU, MM, stability, devinfo, network, & HANS .ko modules
for ko in \
    ashmem_compat.ko \
    oplus_proactive_compact.ko \
    oplus_bsp_mm_osvelte.ko \
    oplus_freq_qos_arbiter.ko \
    oplus_bsp_waker_identify.ko \
    horae_shell_temp.ko \
    oplus_devinfo.ko \
    oplus_sched_assist_proc.ko \
    oplus_bsp_lz4k.ko \
    oplus_bsp_hybridswap.ko \
    oplus_kswapd_opt.ko \
    oplus_mglru_opt.ko \
    oplus_dynamic_readahead.ko \
    oplus_kshrink_slabd.ko \
    oplus_pcppages_opt.ko \
    oplus_sigkill_diagnosis.ko \
    oplus_bsp_file_read_record.ko \
    oplus_bsp_dump_tasks_mem.ko \
    oplus_bsp_look_around.ko \
    oplus_bsp_process_reclaim.ko \
    oplus_bsp_afs_config.ko \
    oplus_freqqos_monitor.ko \
    oplus_bsp_task_cpustats.ko \
    oplus_bsp_omrg.ko \
    oplus_bsp_smart_freq.ko \
    oplus_bsp_task_sched.ko \
    oplus_bsp_atd.ko \
    oplus_bsp_freq_tune_policy.ko \
    oplus_bsp_midas.ko \
    oplus_bsp_game_opt.ko \
    oplus_procs_load.ko \
    oplus_freeze_process_hook.ko \
    oplus_hans.ko \
    oplus_sys_stability_helper.ko \
    oplus_game_first.ko \
    oplus_network_app_monitor.ko \
    oplus_network_data_module.ko \
    oplus_network_dns_hook.ko \
    oplus_network_linkpower_module.ko \
    oplus_network_qr_scan.ko \
    oplus_network_score.ko \
    oplus_network_stats_calc.ko \
    oplus_network_tuning.ko \
    oplus_network_vnet.ko \
    oplus_socket_stats_report.ko; do
  for dir in /data/adb/modules/umi_oplus_ko /vendor/lib/modules; do
    if [ -f "$dir/$ko" ]; then
      insmod "$dir/$ko" >>"$LOG" 2>&1 && echo "loaded $dir/$ko" >>"$LOG"
      break
    fi
  done
done
chmod 0666 /dev/ashmem /dev/binder_stats /dev/midas_dev 2>/dev/null || true
setprop sys.use_memfd false

# Bind-mount OPlus feature overlay (e.g. GT Mode / High-Performance Mode)
if [ -f /data/adb/modules/umi_perf_battery/com.oplus.oplus-feature.xml ] && \
   [ -f /my_product/etc/extension/com.oplus.oplus-feature.xml ]; then
  chcon --reference=/my_product/etc/extension/com.oplus.oplus-feature.xml \
        /data/adb/modules/umi_perf_battery/com.oplus.oplus-feature.xml 2>/dev/null || true
  mount --bind /data/adb/modules/umi_perf_battery/com.oplus.oplus-feature.xml \
               /my_product/etc/extension/com.oplus.oplus-feature.xml 2>>"$LOG"
fi

# Performance tuning: MGLRU, uclamp, GPU 5ms devfreq polling, 500us schedutil ramp, UFS 3.0, VM, BBR, OPlus game_opt
echo y > /sys/kernel/mm/lru_gen/enabled 2>/dev/null || true
echo 5 > /sys/class/devfreq/3d00000.gpu/polling_interval 2>/dev/null || true
for g in /sys/devices/system/cpu/cpufreq/policy*/schedutil/rate_limit_us; do
  echo 500 > "$g" 2>/dev/null || true
done
echo 25 > /dev/cpuctl/top-app/cpu.uclamp.min 2>/dev/null || true
echo 1 > /dev/cpuctl/top-app/cpu.uclamp.latency_sensitive 2>/dev/null || true
echo 10 > /dev/cpuctl/foreground/cpu.uclamp.min 2>/dev/null || true
echo 1 > /dev/cpuctl/foreground/cpu.uclamp.latency_sensitive 2>/dev/null || true
echo 40 > /dev/cpuctl/background/cpu.uclamp.max 2>/dev/null || true
echo 50 > /dev/cpuctl/system-background/cpu.uclamp.max 2>/dev/null || true
for b in /sys/block/sd*; do
  [ -d "$b/queue" ] || continue
  echo none > "$b/queue/scheduler" 2>/dev/null || true
  echo 256 > "$b/queue/read_ahead_kb" 2>/dev/null || true
  echo 0 > "$b/queue/iostats" 2>/dev/null || true
  echo 0 > "$b/queue/add_random" 2>/dev/null || true
done
echo 60 > /proc/sys/vm/swappiness 2>/dev/null || true
echo 60 > /proc/sys/vm/vfs_cache_pressure 2>/dev/null || true
echo 0 > /proc/sys/vm/page-cluster 2>/dev/null || true
echo 10 > /proc/sys/vm/stat_interval 2>/dev/null || true
echo 10 > /proc/sys/vm/watermark_scale_factor 2>/dev/null || true
echo bbr > /proc/sys/net/ipv4/tcp_congestion_control 2>/dev/null || true
echo 1 > /proc/oplus_mem/process_reclaim_enable 2>/dev/null || true
echo "1 90 10" > /proc/game_opt/yield_opt 2>/dev/null || true

# Fix MediaProvider LevelDB ownership & corrupted backup cache (prevents FUSE crash-loop on Nekogram/media deletes)
if [ -d /data/user/0/com.android.providers.media.module ]; then
  MP_UID=$(stat -c %u /data/user/0/com.android.providers.media.module 2>/dev/null)
  if [ -n "$MP_UID" ] && [ -d /data/media/0/.transforms/recovery ]; then
    chown -R "$MP_UID:media_rw" /data/media/0/.transforms/recovery 2>/dev/null || true
  fi
  if [ -f /data/user/0/com.android.providers.media.module/files/backup/external_primary/LOG ] && \
     [ ! -s /data/user/0/com.android.providers.media.module/files/backup/external_primary/LOG ]; then
    rm -rf /data/user/0/com.android.providers.media.module/files/backup/* 2>/dev/null || true
  fi
fi

echo "DONE ro.hardware.egl=$(getprop ro.hardware.egl)" >> "$LOG"
