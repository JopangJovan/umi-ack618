#!/usr/bin/env python3
"""Patch mainline MHI PCI generic & WWAN ctrl for Xiaomi Mi 10 (umi) SDX55M 5G modem.

1. Map PCI 17cb:0306 (subsys 17cb:010c) to mhi_qcom_sdx55_info (with
   fw="qcom/sdx55m/sbl1.mbn") instead of mhi_foxconn_sdx55_info (which has no fw).
2. Add MHI SBL SAHARA channels (2/3, 128 descriptors) to modem_qcom_v1_mhi_channels[]
   and bind "SAHARA" in mhi_wwan_ctrl_match_table[] as WWAN_PORT_FIREHOSE so userspace
   Qualcomm kickstart (/vendor/bin/ks) can stream qdsp6sw.mbn/apps.mbn/etc.
3. Support >32KB Sahara writes in mhi_wwan_ctrl.c by passing frag_len=MHI_WWAN_MAX_MTU
   to wwan_create_port() and chaining frag_list skbs with MHI_CHAIN + MHI_EOT.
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
old_ch_32 = """static const struct mhi_channel_config modem_qcom_v1_mhi_channels[] = {
\tMHI_CHANNEL_CONFIG_UL_SBL(2, "SAHARA", 32, 0),
\tMHI_CHANNEL_CONFIG_DL_SBL(3, "SAHARA", 32, 0),
\tMHI_CHANNEL_CONFIG_UL(4, "DIAG", 16, 1),"""
new_ch = """static const struct mhi_channel_config modem_qcom_v1_mhi_channels[] = {
\tMHI_CHANNEL_CONFIG_UL_SBL(2, "SAHARA", 128, 0),
\tMHI_CHANNEL_CONFIG_DL_SBL(3, "SAHARA", 128, 0),
\tMHI_CHANNEL_CONFIG_UL(4, "DIAG", 16, 1),
\tMHI_CHANNEL_CONFIG_DL(5, "DIAG", 16, 1),"""
old_ch_full = """static const struct mhi_channel_config modem_qcom_v1_mhi_channels[] = {
\tMHI_CHANNEL_CONFIG_UL(4, "DIAG", 16, 1),
\tMHI_CHANNEL_CONFIG_DL(5, "DIAG", 16, 1),"""
if old_ch_full in s:
    s = s.replace(old_ch_full, new_ch, 1)
    print("Added SAHARA (2/3, 128 desc) to modem_qcom_v1_mhi_channels")
elif 'MHI_CHANNEL_CONFIG_UL_SBL(2, "SAHARA", 128, 0)' in s:
    print("SAHARA channels already present in modem_qcom_v1_mhi_channels")
else:
    raise SystemExit("Could not find modem_qcom_v1_mhi_channels in pci_generic.c")

old_ipcr = """\tMHI_CHANNEL_CONFIG_UL(20, "IPCR", 8, 0),
\tMHI_CHANNEL_CONFIG_DL(21, "IPCR", 8, 0),"""
new_ipcr = """\tMHI_CHANNEL_CONFIG_UL(10, "EFS", 64, 0),
\tMHI_CHANNEL_CONFIG_DL(11, "EFS", 64, 0),
\tMHI_CHANNEL_CONFIG_UL(20, "IPCR", 64, 2),
\tMHI_CHANNEL_CONFIG_DL(21, "IPCR", 64, 3),"""
if old_ipcr in s:
    s = s.replace(old_ipcr, new_ipcr, 1)
    print("Added EFS (10/11) and moved IPCR (20/21) to SW event rings 2/3 (64 desc)")

old_hwip = """\tMHI_CHANNEL_CONFIG_HW_UL(100, "IP_HW0", 128, 4),
\tMHI_CHANNEL_CONFIG_HW_DL(101, "IP_HW0", 128, 5),"""
new_hwip = """\tMHI_CHANNEL_CONFIG_HW_UL(100, "IP_HW0", 512, 4),
\tMHI_CHANNEL_CONFIG_HW_DL(101, "IP_HW0", 512, 5),"""
if old_hwip in s:
    s = s.replace(old_hwip, new_hwip, 1)
    print("Increased IP_HW0 (100/101) descriptors 128 -> 512 (stock umi parity)")

old_died = '\t\tdev_err(mhi_cntrl->cntrl_dev, "Device died\\n");'
new_died = '\t\tdev_err(mhi_cntrl->cntrl_dev, "Device died (ee=%d state=%d)\\n", mhi_get_exec_env(mhi_cntrl), mhi_get_mhi_state(mhi_cntrl));'
if old_died in s:
    s = s.replace(old_died, new_died, 1)
    print("Added EE/state diagnostics to mhi_pci_health_check Device died log")

old_pm = """\tcase MHI_CB_EE_MISSION_MODE:
\t\tpm_runtime_allow(&pdev->dev);
\t\tbreak;"""
new_pm = """\tcase MHI_CB_EE_MISSION_MODE:
\t\t/* Keep SDX55M awake in M0; M3 runtime autosuspend resets the modem */
\t\tbreak;"""
if old_pm in s:
    s = s.replace(old_pm, new_pm, 1)
    print("Disabled M3 runtime autosuspend on MHI_CB_EE_MISSION_MODE")

old_d3 = "\tpci_set_power_state(pdev, PCI_D3hot);"
if "pci_d3cold_disable(pdev);" not in s:
    old_probe = "\tpci_set_master(pdev);"
    if old_probe in s:
        s = s.replace(old_probe, old_probe + "\n\tpci_d3cold_disable(pdev);", 1)
        print("Added pci_d3cold_disable(pdev) in mhi_pci_probe")

old_dis = "\tpci_disable_device(pdev);"
new_dis = "\tif (pci_is_enabled(pdev))\n\t\tpci_disable_device(pdev);"
if old_dis in s and "if (pci_is_enabled(pdev))" not in s:
    s = s.replace(old_dis, new_dis)
    print("Guarded pci_disable_device(pdev) with pci_is_enabled()")

# On umi SDX55M (17cb:0306), M3/D3cold resets the modem and blasts NETLINK wakeups
# that abort s2idle deep sleep, leaving 0002:01:00.0 stuck in D3cold. Keep it in D0/M0
# across system s2idle suspend/resume.
old_susp = """static int  __maybe_unused mhi_pci_suspend(struct device *dev)
{
\tpm_runtime_disable(dev);
\treturn mhi_pci_runtime_suspend(dev);
}"""
new_susp = """static int  __maybe_unused mhi_pci_suspend(struct device *dev)
{
\tstruct pci_dev *pdev = to_pci_dev(dev);

\tif (pdev->vendor == PCI_VENDOR_ID_QCOM && pdev->device == 0x0306) {
\t\t/* Save state so pci_pm_suspend_noirq() skips pci_prepare_to_sleep()
\t\t * and keeps both SDX55M (0002:01:00.0) and its root port in D0. */
\t\tpci_save_state(pdev);
\t\treturn 0;
\t}
\tpm_runtime_disable(dev);
\treturn mhi_pci_runtime_suspend(dev);
}"""
if old_susp in s:
    s = s.replace(old_susp, new_susp, 1)
    print("Patched mhi_pci_suspend to keep SDX55M in M0/D0 across s2idle")
elif "pdev->device == 0x0306" in s and "mhi_pci_suspend" in s:
    print("mhi_pci_suspend already patched for SDX55M s2idle")
else:
    raise SystemExit("Could not find mhi_pci_suspend in pci_generic.c")

old_res = """static int __maybe_unused mhi_pci_resume(struct device *dev)
{
\tint ret;"""
new_res = """static int __maybe_unused mhi_pci_resume(struct device *dev)
{
\tstruct pci_dev *pdev = to_pci_dev(dev);
\tint ret;

\tif (pdev->vendor == PCI_VENDOR_ID_QCOM && pdev->device == 0x0306)
\t\treturn 0;"""
if old_res in s:
    s = s.replace(old_res, new_res, 1)
    print("Patched mhi_pci_resume to keep SDX55M in M0/D0 across s2idle")
elif s.count("pdev->device == 0x0306") >= 2:
    print("mhi_pci_resume already patched for SDX55M s2idle")
else:
    raise SystemExit("Could not find mhi_pci_resume in pci_generic.c")

pci_p.write_text(s)

wwan_p = src_root / "drivers/net/wwan/mhi_wwan_ctrl.c"
w = wwan_p.read_text()

if "#include <linux/delay.h>" not in w:
    w = w.replace("#include <linux/kernel.h>", "#include <linux/delay.h>\n#include <linux/kernel.h>", 1)

old_w = '\t{ .chan = "FIREHOSE", .driver_data = WWAN_PORT_FIREHOSE },'
new_w = '\t{ .chan = "SAHARA", .driver_data = WWAN_PORT_FIREHOSE },\n\t{ .chan = "EFS", .driver_data = WWAN_PORT_FIREHOSE },\n\t{ .chan = "FIREHOSE", .driver_data = WWAN_PORT_FIREHOSE },'
if '"SAHARA"' not in w:
    if old_w not in w:
        raise SystemExit("Could not find FIREHOSE in mhi_wwan_ctrl.c")
    w = w.replace(old_w, new_w, 1)
    print("Added SAHARA channel to mhi_wwan_ctrl.c")
else:
    print("SAHARA already present in mhi_wwan_ctrl.c")

old_tx = """static int mhi_wwan_ctrl_tx(struct wwan_port *port, struct sk_buff *skb)
{
\tstruct mhi_wwan_dev *mhiwwan = wwan_port_get_drvdata(port);
\tint ret;

\tif (skb->len > mhiwwan->mtu)
\t\treturn -EMSGSIZE;

\tif (!test_bit(MHI_WWAN_UL_CAP, &mhiwwan->flags))
\t\treturn -EOPNOTSUPP;

\t/* Queue the packet for MHI transfer and check fullness of the queue */
\tspin_lock_bh(&mhiwwan->tx_lock);
\tret = mhi_queue_skb(mhiwwan->mhi_dev, DMA_TO_DEVICE, skb, skb->len, MHI_EOT);
\tif (mhi_queue_is_full(mhiwwan->mhi_dev, DMA_TO_DEVICE))
\t\twwan_port_txoff(port);
\tspin_unlock_bh(&mhiwwan->tx_lock);

\treturn ret;
}"""

new_tx = """static int mhi_wwan_ctrl_tx(struct wwan_port *port, struct sk_buff *skb)
{
\tstruct mhi_wwan_dev *mhiwwan = wwan_port_get_drvdata(port);
\tstruct sk_buff *frag, *cur, *next;
\tint nfrags = 1, ret = 0;

\tif (!test_bit(MHI_WWAN_UL_CAP, &mhiwwan->flags))
\t\treturn -EOPNOTSUPP;

\tfrag = skb_shinfo(skb)->frag_list;
\tif (!frag) {
\t\tif (skb->len > mhiwwan->mtu)
\t\t\treturn -EMSGSIZE;
\t\tspin_lock_bh(&mhiwwan->tx_lock);
\t\tret = mhi_queue_skb(mhiwwan->mhi_dev, DMA_TO_DEVICE, skb, skb->len, MHI_EOT);
\t\tif (mhi_queue_is_full(mhiwwan->mhi_dev, DMA_TO_DEVICE))
\t\t\twwan_port_txoff(port);
\t\tspin_unlock_bh(&mhiwwan->tx_lock);
\t\treturn ret;
\t}

\tfor (cur = frag; cur; cur = cur->next)
\t\tnfrags++;

\t{
\t\tunsigned long deadline = jiffies + msecs_to_jiffies(5000);

\t\tspin_lock_bh(&mhiwwan->tx_lock);
\t\twhile (mhi_get_free_desc_count(mhiwwan->mhi_dev, DMA_TO_DEVICE) < nfrags) {
\t\t\tspin_unlock_bh(&mhiwwan->tx_lock);
\t\t\tif (time_after(jiffies, deadline))
\t\t\t\treturn -EAGAIN;
\t\t\tusleep_range(200, 500);
\t\t\tspin_lock_bh(&mhiwwan->tx_lock);
\t\t}
\t}

\t/* Detach frag_list into standalone skbs and chain via MHI_CHAIN -> MHI_EOT */
\tskb->len = skb_headlen(skb);
\tskb->data_len = 0;
\tskb_shinfo(skb)->frag_list = NULL;
\tskb->next = frag;

\tfor (cur = skb; cur; cur = next) {
\t\tnext = cur->next;
\t\tcur->next = NULL;
\t\tret = mhi_queue_skb(mhiwwan->mhi_dev, DMA_TO_DEVICE, cur, cur->len,
\t\t\t\t    next ? MHI_CHAIN : MHI_EOT);
\t\tif (ret) {
\t\t\twhile (cur) {
\t\t\t\tnext = cur->next;
\t\t\t\tconsume_skb(cur);
\t\t\t\tcur = next;
\t\t\t}
\t\t\tbreak;
\t\t}
\t}

\tif (mhi_queue_is_full(mhiwwan->mhi_dev, DMA_TO_DEVICE))
\t\twwan_port_txoff(port);
\tspin_unlock_bh(&mhiwwan->tx_lock);

\treturn ret;
}"""

if "MHI_CHAIN : MHI_EOT" not in w:
    if old_tx not in w:
        raise SystemExit("Could not find mhi_wwan_ctrl_tx in mhi_wwan_ctrl.c")
    w = w.replace(old_tx, new_tx, 1)
    print("Patched mhi_wwan_ctrl_tx with MHI_CHAIN multi-TRB support")

old_create = """\tport = wwan_create_port(&cntrl->mhi_dev->dev, id->driver_data,
\t\t\t\t&wwan_pops, NULL, mhiwwan);"""
new_create = """\t{
\t\tstruct wwan_port_caps caps = { .frag_len = MHI_WWAN_MAX_MTU };

\t\tport = wwan_create_port(&cntrl->mhi_dev->dev, id->driver_data,
\t\t\t\t\t&wwan_pops, &caps, mhiwwan);
\t}"""
if ".frag_len = MHI_WWAN_MAX_MTU" not in w:
    if old_create not in w:
        raise SystemExit("Could not find wwan_create_port in mhi_wwan_ctrl.c")
    w = w.replace(old_create, new_create, 1)
    print("Patched wwan_create_port with frag_len = MHI_WWAN_MAX_MTU")

wwan_p.write_text(w)
