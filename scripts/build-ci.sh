#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${SRC:?SRC must point to ACK 6.18 kernel tree}"
OUT="${OUT:-$REPO_ROOT/out-ci}"
DIST="${DIST:-$REPO_ROOT/dist}"
DTS_DIR="$SRC/arch/arm64/boot/dts/qcom"

export PATH="/usr/lib/ccache:$PATH"
export CCACHE_DIR="${CCACHE_DIR:-$HOME/.cache/ccache}"
export CCACHE_MAXSIZE="4G"
export CCACHE_BASEDIR="$(dirname "$SRC")"
export CCACHE_NOHASHDIR=1
export CCACHE_SLOPPINESS="file_macro,time_macros,include_file_mtime,include_file_ctime"
ccache -z || true

echo "=== Installing QSEECOM + shmbridge + /dev/ion shim ==="
SRC="$SRC" bash "$REPO_ROOT/scripts/install-qseecom.sh"

echo "=== Patching UFS legacy UFS_IOCTL_QUERY (0x5388) for librpmb.so ==="
python3 "$REPO_ROOT/scripts/patch-ufs-ioctl.py" "$SRC/drivers/ufs/core/ufshcd.c"

echo "=== Installing Phase 3 umi Panel, Touch (fts521), UBWC kona match, and SM8250 GPI DMA EE offset ==="
python3 "$REPO_ROOT/scripts/gpi-sm8250-ee-offset.py" "$SRC/drivers/dma/qcom/gpi.c"
python3 "$REPO_ROOT/scripts/patch-dsi-debug.py" "$SRC/drivers/gpu/drm/msm/dsi/dsi_host.c"
python3 "$REPO_ROOT/scripts/patch-dsi-seamless.py" "$SRC/drivers/gpu/drm/msm/dsi/dsi_manager.c"
python3 "$REPO_ROOT/scripts/patch-dpu-fastset.py" "$SRC/drivers/gpu/drm/msm/disp/dpu1/dpu_crtc.c"
python3 "$REPO_ROOT/scripts/patch-dpu-cursor.py" "$SRC/drivers/gpu/drm/msm/disp/dpu1/dpu_kms.c" "$SRC/drivers/gpu/drm/msm/disp/dpu1/dpu_plane.c"
python3 "$REPO_ROOT/scripts/patch-msm-vma-deadlock.py" "$SRC/drivers/gpu/drm/msm/msm_gem_vma.c"
python3 "$REPO_ROOT/scripts/patch-simpledrm-abgr.py" "$SRC"
python3 - "$SRC/drivers/soc/qcom/ubwc_config.c" << 'PYEOF'
import sys
from pathlib import Path
p = Path(sys.argv[1])
s = p.read_text()
if '"qcom,kona"' not in s:
    s = s.replace(
        '\t{ .compatible = "qcom,sm8250", .data = &sm8250_data, },\n',
        '\t{ .compatible = "qcom,sm8250", .data = &sm8250_data, },\n\t{ .compatible = "qcom,kona", .data = &sm8250_data, },\n',
        1,
    )
    p.write_text(s)
    print("Patched ubwc_config.c with qcom,kona -> sm8250_data")
PYEOF
cp "$REPO_ROOT/drivers/umi/panel-xiaomi-umi.c" "$SRC/drivers/gpu/drm/panel/"
cp "$REPO_ROOT/drivers/umi/pm8150b-battery.c" "$SRC/drivers/power/supply/"
cp "$REPO_ROOT/drivers/umi/qca6390-btpower.c" "$SRC/drivers/bluetooth/"
cp "$REPO_ROOT/drivers/umi/aw8697-haptic.c" "$SRC/drivers/input/misc/"
cp "$REPO_ROOT/drivers/umi/nq-nci.c" "$SRC/drivers/misc/"
cp "$REPO_ROOT/drivers/umi/goodix-fp.c" "$SRC/drivers/misc/"
cp "$REPO_ROOT/drivers/oplus/mm/ashmem_compat.c" "$SRC/drivers/misc/"
python3 "$REPO_ROOT/scripts/patch-fastrpc-compat.py" "$SRC/drivers/misc/fastrpc.c"
python3 "$REPO_ROOT/scripts/patch-mhi-sdx55.py" "$SRC"
cp "$REPO_ROOT/drivers/umi/mhi_satellite.c" "$SRC/drivers/bus/mhi/host/"
grep -q "mhi_satellite.o" "$SRC/drivers/bus/mhi/host/Makefile" || \
  echo 'obj-$(CONFIG_MHI_BUS) += mhi_satellite.o' >> "$SRC/drivers/bus/mhi/host/Makefile"
python3 "$REPO_ROOT/scripts/patch-sm8250-cs35l41.py" "$SRC/sound/soc/qcom/sm8250.c"
python3 "$REPO_ROOT/scripts/patch-q6asm-period.py" "$SRC/sound/soc/qcom/qdsp6/q6asm-dai.c"
python3 "$REPO_ROOT/scripts/patch-ath11k-regd.py" "$SRC/drivers/net/wireless/ath/ath11k/wmi.c"
echo "=== Installing Q6Voice (MVM/CVS/CVP/DAI) for cellular voice calls ==="
cp "$REPO_ROOT/drivers/q6voice/qcom,q6voice.h" "$SRC/include/dt-bindings/sound/"
cp "$REPO_ROOT/drivers/q6voice/"q6*.c "$REPO_ROOT/drivers/q6voice/"q6*.h "$SRC/sound/soc/qcom/qdsp6/"
grep -q "SND_SOC_QDSP6_Q6VOICE" "$SRC/sound/soc/qcom/Kconfig" || cat >> "$SRC/sound/soc/qcom/Kconfig" << 'KCEOF'

config SND_SOC_QDSP6_Q6VOICE_DAI
	tristate

config SND_SOC_QDSP6_Q6VOICE
	tristate "QDSP6 Q6Voice audio driver"
	depends on SND_SOC_QDSP6
	select SND_SOC_QDSP6_Q6VOICE_DAI
	help
	  Support for Qualcomm Q6Voice (MVM/CVS/CVP/DAI) cellular call audio.
KCEOF
grep -q "q6voice-dai.o" "$SRC/sound/soc/qcom/qdsp6/Makefile" || cat >> "$SRC/sound/soc/qcom/qdsp6/Makefile" << 'MKEOF'
obj-$(CONFIG_SND_SOC_QDSP6_Q6VOICE) += q6cvp.o q6cvs.o q6mvm.o q6voice-common.o q6voice.o
obj-$(CONFIG_SND_SOC_QDSP6_Q6VOICE_DAI) += q6voice-dai.o
MKEOF
rm -rf "$SRC/drivers/input/touchscreen/fts521"
cp -r "$REPO_ROOT/drivers/umi/fts521" "$SRC/drivers/input/touchscreen/fts521"
grep -q "panel-xiaomi-umi.o" "$SRC/drivers/gpu/drm/panel/Makefile" || \
  echo 'obj-$(CONFIG_DRM_MIPI_DSI) += panel-xiaomi-umi.o' >> "$SRC/drivers/gpu/drm/panel/Makefile"
grep -q "pm8150b-battery.o" "$SRC/drivers/power/supply/Makefile" || \
  echo 'obj-$(CONFIG_POWER_SUPPLY) += pm8150b-battery.o' >> "$SRC/drivers/power/supply/Makefile"
grep -q "qca6390-btpower.o" "$SRC/drivers/bluetooth/Makefile" || \
  echo 'obj-$(CONFIG_POWER_SEQUENCING_QCOM_WCN) += qca6390-btpower.o' >> "$SRC/drivers/bluetooth/Makefile"
grep -q "aw8697-haptic.o" "$SRC/drivers/input/misc/Makefile" || \
  echo 'obj-$(CONFIG_INPUT_FF_MEMLESS) += aw8697-haptic.o' >> "$SRC/drivers/input/misc/Makefile"
grep -q "nq-nci.o" "$SRC/drivers/misc/Makefile" || \
  echo 'obj-y += nq-nci.o' >> "$SRC/drivers/misc/Makefile"
grep -q "goodix-fp.o" "$SRC/drivers/misc/Makefile" || \
  echo 'obj-y += goodix-fp.o' >> "$SRC/drivers/misc/Makefile"
grep -q "ashmem_compat.o" "$SRC/drivers/misc/Makefile" || \
  echo 'obj-y += ashmem_compat.o' >> "$SRC/drivers/misc/Makefile"
grep -q "fts521/" "$SRC/drivers/input/touchscreen/Makefile" || \
  echo 'obj-$(CONFIG_INPUT_TOUCHSCREEN) += fts521/' >> "$SRC/drivers/input/touchscreen/Makefile"

echo "=== Installing Qualcomm CamX (Spectra 480 techpack/camera-dxo) for SM8250 umi ==="
CAM_CACHE="${CAM_CACHE:-$HOME/.cache/cmi-r-oss-cam}"
if [ ! -d "$CAM_CACHE/techpack/camera-dxo" ]; then
  rm -rf "$CAM_CACHE"
  git clone --depth 1 --filter=blob:none --sparse -b cmi-r-oss \
    https://github.com/MiCode/Xiaomi_Kernel_OpenSource.git "$CAM_CACHE"
  git -C "$CAM_CACHE" sparse-checkout set techpack/camera-dxo include/uapi/media
fi
rm -rf "$SRC/drivers/media/platform/qcom/camx"
cp -a "$CAM_CACHE/techpack/camera-dxo" "$SRC/drivers/media/platform/qcom/camx"
mkdir -p "$SRC/drivers/media/platform/qcom/camx/compat_include/dt-bindings/msm"
git -C "$CAM_CACHE" show HEAD:include/dt-bindings/msm/msm-camera.h \
  > "$SRC/drivers/media/platform/qcom/camx/compat_include/dt-bindings/msm/msm-camera.h"
python3 "$REPO_ROOT/scripts/adapt-camx-618.py" "$SRC/drivers/media/platform/qcom/camx"
grep -q "camx/" "$SRC/drivers/media/platform/qcom/Makefile" || \
  echo 'obj-y += camx/' >> "$SRC/drivers/media/platform/qcom/Makefile"
python3 - "$SRC/drivers/clk/qcom/dispcc-sm8250.c" << 'PYEOF'
import sys
from pathlib import Path
p = Path(sys.argv[1])
s = p.read_text()
for clk in ("disp_cc_mdss_byte0_clk_src", "disp_cc_mdss_pclk0_clk_src"):
    old = f'\t\t.name = "{clk}",\n\t\t.parent_data = disp_cc_parent_data_2,\n\t\t.num_parents = ARRAY_SIZE(disp_cc_parent_data_2),\n\t\t.flags = CLK_SET_RATE_PARENT,'
    new = f'\t\t.name = "{clk}",\n\t\t.parent_data = disp_cc_parent_data_2,\n\t\t.num_parents = ARRAY_SIZE(disp_cc_parent_data_2),\n\t\t.flags = CLK_SET_RATE_PARENT | CLK_OPS_PARENT_ENABLE,'
    if old in s:
        s = s.replace(old, new, 1)
        print(f"Patched dispcc-sm8250.c: {clk} CLK_OPS_PARENT_ENABLE")
p.write_text(s)
PYEOF

echo "=== Installing umi Android DTS (/soc + ICE + QSEECOM + DRM + GPU + Touch) ==="
cp "$DTS_DIR/sm8250.dtsi" "$DTS_DIR/sm8250-android-soc.dtsi"
sed -i 's/^	soc: soc@0 {/	soc: soc {/' "$DTS_DIR/sm8250-android-soc.dtsi"
sed -i 's/usb_1_dwc3: usb@a600000 {/usb_1_dwc3: dwc3@a600000 {/' "$DTS_DIR/sm8250-android-soc.dtsi"
sed 's|#include "sm8250.dtsi"|#include "sm8250-android-soc.dtsi"|' \
  "$REPO_ROOT/dts/sm8250-xiaomi-umi-min-common.dtsi" > "$DTS_DIR/sm8250-xiaomi-umi-android-common.dtsi"
cp "$REPO_ROOT/dts/umi-dtbo-stubs.dtsi" "$DTS_DIR/"
cp "$REPO_ROOT/dts/xiaomi-umi-panels.dtsi" "$DTS_DIR/"
cp "$REPO_ROOT/dts/sm8250-xiaomi-umi-touch.dtsi" "$DTS_DIR/"
cp "$REPO_ROOT/dts/sm8250-xiaomi-umi-camera.dtsi" "$DTS_DIR/"
cp "$REPO_ROOT/dts/sm8250-xiaomi-umi-ack618.dts" "$DTS_DIR/"

if ! grep -q "sm8250-xiaomi-umi-ack618.dtb" "$DTS_DIR/Makefile"; then
  echo 'dtb-$(CONFIG_ARCH_QCOM) += sm8250-xiaomi-umi-ack618.dtb' >> "$DTS_DIR/Makefile"
fi

echo "=== Configuring ACK 6.18 (gki_defconfig + umi-ack618.fragment) ==="
mkdir -p "$OUT" "$DIST"
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 gki_defconfig
"$SRC/scripts/kconfig/merge_config.sh" -m -O "$OUT" "$OUT/.config" "$REPO_ROOT/umi-ack618.fragment"
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 olddefconfig

echo "=== Verifying key configs are built-in (=y) ==="
grep -E "^CONFIG_(DEVTMPFS|USB_DWC3_GADGET|USB_CONFIGFS_F_FS|SCSI_UFS_QCOM|CHR_DEV_SG|QCOM_INLINE_CRYPTO_ENGINE|QCOM_TZMEM|DRM_SIMPLEDRM|QCOM_WDT|RFKILL|QRTR|QRTR_SMD|QRTR_MHI|QCOM_IPCC|PCI_PWRCTRL_PWRSEQ|ATH11K_PCI|BT_HCIUART)=" "$OUT/.config" | sort
for sym in CONFIG_RFKILL CONFIG_QRTR CONFIG_QRTR_SMD CONFIG_QRTR_MHI CONFIG_QCOM_IPCC CONFIG_PCI_PWRCTRL_PWRSEQ CONFIG_ATH11K_PCI CONFIG_BT_HCIUART CONFIG_RPMSG_QCOM_GLINK_SMEM CONFIG_PINCTRL_LPASS_LPI CONFIG_PINCTRL_SM8250_LPASS_LPI CONFIG_SND_SOC_QDSP6_Q6VOICE CONFIG_SND_SOC_QDSP6_Q6VOICE_DAI; do
  if ! grep -q "^${sym}=y$" "$OUT/.config"; then
    echo "ERROR: ${sym} is NOT =y in .config! Got: $(grep "^${sym}=" "$OUT/.config" || echo unset)"
    exit 1
  fi
done

echo "=== Building DTB (with -@ for __symbols__ so ABL dtbo applies) ==="
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 DTC_FLAGS="-@" \
  qcom/sm8250-xiaomi-umi-ack618.dtb

cp "$OUT/arch/arm64/boot/dts/qcom/sm8250-xiaomi-umi-ack618.dtb" "$DIST/"
cp "$OUT/.config" "$DIST/effective.config"

if [ "${DTB_ONLY:-0}" != "1" ]; then
  echo "=== Building Image.gz + in-tree modules (-j$(nproc)) ==="
  make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    CC="ccache clang" HOSTCC="ccache clang" \
    -j"$(nproc)" Image.gz modules
  cp "$OUT/arch/arm64/boot/Image.gz" "$DIST/Image.gz"
  [ -f "$OUT/Module.symvers" ] && cp "$OUT/Module.symvers" "$DIST/Module.symvers"

  echo "=== Building OnePlus 15 loadable .ko modules (drivers/oplus) ==="
  make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    CC="ccache clang" HOSTCC="ccache clang" \
    M="$REPO_ROOT/drivers/oplus" -j"$(nproc)" modules
  mkdir -p "$DIST/modules"
  find "$REPO_ROOT/drivers/oplus" -name '*.ko' -exec cp {} "$DIST/modules/" \;
  ls -lh "$DIST/modules"
fi

ccache -s || true
ls -lh "$DIST"
