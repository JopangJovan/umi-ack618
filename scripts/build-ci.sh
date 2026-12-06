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

echo "=== Patching simpledrm ABGR + installing Huaxing NT36672C panel driver ==="
python3 "$REPO_ROOT/scripts/patch-simpledrm-abgr.py" "$SRC"
cp "$REPO_ROOT/drivers/surya/panel-huaxing-nt36672c.c" "$SRC/drivers/gpu/drm/panel/"
grep -q "panel-huaxing-nt36672c.o" "$SRC/drivers/gpu/drm/panel/Makefile" || \
  echo 'obj-$(CONFIG_DRM_MIPI_DSI) += panel-huaxing-nt36672c.o' >> "$SRC/drivers/gpu/drm/panel/Makefile"

echo "=== Installing surya Android DTS (/soc + dwc3@a600000 + QSEECOM + simpledrm + ramoops) ==="
echo "ACK 6.18 7150 files:"
ls "$DTS_DIR"/*7150* "$DTS_DIR"/*6150* "$SRC/drivers/clk/qcom"/*7150* "$SRC/drivers/pinctrl/qcom"/*7150* "$SRC/drivers/interconnect/qcom"/*7150* 2>/dev/null || true
cp "$REPO_ROOT/dts/sm7150.dtsi" "$DTS_DIR/sm7150-android-soc.dtsi"
[ -f "$DTS_DIR/pm6150.dtsi" ] || cp "$REPO_ROOT/dts/pm6150.dtsi" "$DTS_DIR/"
[ -f "$DTS_DIR/pm6150l.dtsi" ] || cp "$REPO_ROOT/dts/pm6150l.dtsi" "$DTS_DIR/"
sed -i 's/^	soc: soc@0 {/	soc: soc {/' "$DTS_DIR/sm7150-android-soc.dtsi"
sed -i 's/usb_1_dwc3: usb@a600000 {/usb_1_dwc3: dwc3@a600000 {/' "$DTS_DIR/sm7150-android-soc.dtsi"
cp "$REPO_ROOT/dts/surya-dtbo-stubs.dtsi" "$DTS_DIR/"
cp "$REPO_ROOT/dts/sm7150-xiaomi-surya-ack618.dts" "$DTS_DIR/"

if ! grep -q "sm7150-xiaomi-surya-ack618.dtb" "$DTS_DIR/Makefile"; then
  echo 'dtb-$(CONFIG_ARCH_QCOM) += sm7150-xiaomi-surya-ack618.dtb' >> "$DTS_DIR/Makefile"
fi

echo "=== Configuring ACK 6.18 (gki_defconfig + surya-ack618.fragment) ==="
mkdir -p "$OUT" "$DIST"
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 gki_defconfig
"$SRC/scripts/kconfig/merge_config.sh" -m -O "$OUT" "$OUT/.config" "$REPO_ROOT/surya-ack618.fragment"
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 olddefconfig

echo "=== Verifying key configs are built-in (=y) ==="
grep -E "^CONFIG_(DEVTMPFS|USB_DWC3_GADGET|USB_CONFIGFS_F_FS|SCSI_UFS_QCOM|QCOM_INLINE_CRYPTO_ENGINE|QCOM_TZMEM|DRM_SIMPLEDRM|PSTORE_RAM|PINCTRL_SM7150|SM_GCC_7150|INTERCONNECT_QCOM_SM7150|ATH10K_SNOC|BT_HCIUART_QCA)=" "$OUT/.config" | sort
for sym in CONFIG_DEVTMPFS CONFIG_USB_DWC3_GADGET CONFIG_USB_CONFIGFS_F_FS CONFIG_SCSI_UFS_QCOM CONFIG_QCOM_INLINE_CRYPTO_ENGINE CONFIG_DRM_SIMPLEDRM CONFIG_PSTORE_RAM CONFIG_PINCTRL_SM7150 CONFIG_SM_GCC_7150; do
  if ! grep -q "^${sym}=y$" "$OUT/.config"; then
    echo "ERROR: ${sym} is NOT =y in .config! Got: $(grep "^${sym}=" "$OUT/.config" || echo unset)"
    exit 1
  fi
done

echo "=== Building DTB (with -@ for __symbols__ so ABL dtbo applies) ==="
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 DTC_FLAGS="-@" \
  qcom/sm7150-xiaomi-surya-ack618.dtb

cp "$OUT/arch/arm64/boot/dts/qcom/sm7150-xiaomi-surya-ack618.dtb" "$DIST/"
cp "$OUT/.config" "$DIST/effective.config"

if [ "${DTB_ONLY:-0}" != "1" ]; then
  echo "=== Building Image.gz (-j$(nproc)) ==="
  make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    CC="ccache clang" HOSTCC="ccache clang" \
    -j"$(nproc)" Image.gz
  cp "$OUT/arch/arm64/boot/Image.gz" "$DIST/Image.gz"
fi

ccache -s || true
ls -lh "$DIST"
