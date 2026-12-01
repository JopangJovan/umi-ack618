#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${SRC:?SRC must point to ACK 6.18 kernel tree}"
OUT="${OUT:-$REPO_ROOT/out-ci}"
DIST="${DIST:-$REPO_ROOT/dist}"
DTS_DIR="$SRC/arch/arm64/boot/dts/qcom"
USB_G_SERIAL="${USB_G_SERIAL:-1}"

export PATH="/usr/lib/ccache:$PATH"
export CCACHE_DIR="${CCACHE_DIR:-$HOME/.cache/ccache}"
export CCACHE_MAXSIZE="4G"
ccache -z || true

echo "=== Installing umi DTS + DTBO stubs ==="
cp "$REPO_ROOT/dts/sm8250-xiaomi-umi-min-common.dtsi" "$DTS_DIR/"
cp "$REPO_ROOT/dts/umi-dtbo-stubs.dtsi" "$DTS_DIR/"
cp "$REPO_ROOT/dts/sm8250-xiaomi-umi-ack618.dts" "$DTS_DIR/"
cp "$REPO_ROOT/dts/sm8250-xiaomi-umi-ack618-noufs.dts" "$DTS_DIR/"

for dtb in sm8250-xiaomi-umi-ack618.dtb sm8250-xiaomi-umi-ack618-noufs.dtb; do
  if ! grep -q "$dtb" "$DTS_DIR/Makefile"; then
    echo "dtb-\$(CONFIG_ARCH_QCOM) += $dtb" >> "$DTS_DIR/Makefile"
  fi
done

echo "=== Configuring ACK 6.18 (gki_defconfig + umi-ack618.fragment) ==="
mkdir -p "$OUT" "$DIST"
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 gki_defconfig
"$SRC/scripts/kconfig/merge_config.sh" -m -O "$OUT" "$OUT/.config" "$REPO_ROOT/umi-ack618.fragment"

if [ "$USB_G_SERIAL" = "1" ]; then
  cat << 'EOF' > /tmp/ci-usb-serial.fragment
CONFIG_DEVTMPFS=y
CONFIG_DEVTMPFS_MOUNT=y
CONFIG_USB_DWC3_GADGET=y
# CONFIG_USB_DWC3_DUAL_ROLE is not set
# CONFIG_USB_DWC3_HOST is not set
CONFIG_USB_G_SERIAL=y
# CONFIG_QCOM_CPR is not set
# CONFIG_ARM_QCOM_CPUFREQ_HW is not set
EOF
  "$SRC/scripts/kconfig/merge_config.sh" -m -O "$OUT" "$OUT/.config" /tmp/ci-usb-serial.fragment
fi

make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 olddefconfig

echo "=== Building DTBs (with -@ for __symbols__ so ABL dtbo applies) ==="
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 DTC_FLAGS="-@" \
  qcom/sm8250-xiaomi-umi-ack618.dtb \
  qcom/sm8250-xiaomi-umi-ack618-noufs.dtb

echo "=== Building Image.gz (-j$(nproc)) ==="
make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
  CC="ccache clang" HOSTCC="ccache clang" \
  -j"$(nproc)" Image.gz

cp "$OUT/arch/arm64/boot/Image.gz" "$DIST/Image.gz"
cp "$OUT/arch/arm64/boot/dts/qcom/sm8250-xiaomi-umi-ack618.dtb" "$DIST/"
cp "$OUT/arch/arm64/boot/dts/qcom/sm8250-xiaomi-umi-ack618-noufs.dtb" "$DIST/"
cp "$OUT/.config" "$DIST/effective.config"

ccache -s || true
ls -lh "$DIST"
