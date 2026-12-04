#!/usr/bin/env python3
"""Patch mainline MHI PCI generic & WWAN ctrl for Xiaomi Mi 10 (umi) SDX55M 5G modem.

1. Map PCI 17cb:0306 (subsys 17cb:010c) to mhi_qcom_sdx55_info (with
   fw="qcom/sdx55m/sbl1.mbn") instead of mhi_foxconn_sdx55_info (which has no fw).
2. Add MHI SBL SAHARA channels (2/3) to modem_qcom_v1_mhi_channels[] and bind
   "SAHARA" in mhi_wwan_ctrl_match_table[] as WWAN_PORT_FIREHOSE so userspace
   Qualcomm kickstart (/vendor/bin/ks) can stream qdsp6sw.mbn/apps.mbn/etc.
"""
import sys
from pathlib import Path

src_root = Path(sys.argv[1])

pci_p = src_root / "drivers/bus/mhi/host/pci_generic.c"
s = pci_p.read_text()

old_id = """\t{ PCI_DEVICE_SUB(PCI_VENDOR_ID_QCOM, 0x0306, PCI_VENDOR_ID_QCOM, 0x010c),
\t\t.driver_data = (kernel_ulong_t) &mhi_foxconn_sdx55_info },"""
new_id = """\t{ PCI_DEVICE_SUB(PCI_VENDOR_ID_QCOM, 0x0306, PCI_VENDOR_ID_QCOM, 0x010c),
\t\t.driver_data = (kernel_ulong_t) &mhi_qcom_sdx55_info },"""
if old_id in s:
    s = s.replace(old_id, new_id, 1)
    print("Patched 17cb:0306 (010c) -> mhi_qcom_sdx55_info")
elif new_id in s:
    print("17cb:0306 (010c) already mapped to mhi_qcom_sdx55_info")
else:
    raise SystemExit("Could not find 17cb:0306 (010c) in pci_generic.c")

old_ch = """static const struct mhi_channel_config modem_qcom_v1_mhi_channels[] = {
\tMHI_CHANNEL_CONFIG_UL(4, "DIAG", 16, 1),"""
new_ch = """static const struct mhi_channel_config modem_qcom_v1_mhi_channels[] = {
\tMHI_CHANNEL_CONFIG_UL_SBL(2, "SAHARA", 32, 0),
\tMHI_CHANNEL_CONFIG_DL_SBL(3, "SAHARA", 32, 0),
\tMHI_CHANNEL_CONFIG_UL(4, "DIAG", 16, 1),"""
if old_ch in s:
    s = s.replace(old_ch, new_ch, 1)
    print("Added SAHARA channels (2/3) to modem_qcom_v1_mhi_channels")
elif 'MHI_CHANNEL_CONFIG_UL_SBL(2, "SAHARA"' in s:
    print("SAHARA channels already present in modem_qcom_v1_mhi_channels")
else:
    raise SystemExit("Could not find modem_qcom_v1_mhi_channels in pci_generic.c")

pci_p.write_text(s)

wwan_p = src_root / "drivers/net/wwan/mhi_wwan_ctrl.c"
w = wwan_p.read_text()
old_w = '\t{ .chan = "FIREHOSE", .driver_data = WWAN_PORT_FIREHOSE },'
new_w = '\t{ .chan = "SAHARA", .driver_data = WWAN_PORT_FIREHOSE },\n\t{ .chan = "FIREHOSE", .driver_data = WWAN_PORT_FIREHOSE },'
if '"SAHARA"' not in w:
    if old_w not in w:
        raise SystemExit("Could not find FIREHOSE in mhi_wwan_ctrl.c")
    w = w.replace(old_w, new_w, 1)
    wwan_p.write_text(w)
    print("Added SAHARA channel to mhi_wwan_ctrl.c")
else:
    print("SAHARA already present in mhi_wwan_ctrl.c")
