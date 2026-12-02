#!/usr/bin/env python3
"""Inject Qualcomm legacy UFS_IOCTL_QUERY (0x5388) support into ACK 6.18 ufshcd.c.

API-30 Qualcomm vendor userspace (librpmb.so / vendor.qseecomd) opens /dev/sg*
on the UFS RPMB well-known LUN and issues ioctl(fd, UFS_IOCTL_QUERY, ...) to
read the device descriptor and RPMB unit descriptor.
"""
import sys
from pathlib import Path

UFS_IOCTL_CODE = """
/* Qualcomm legacy UFS_IOCTL_QUERY (0x5388) compatibility for API-30 librpmb.so */
#ifndef UFS_IOCTL_QUERY
#define UFS_IOCTL_QUERY 0x5388
struct ufs_ioctl_query_data {
\t__u32 opcode;
\t__u8 idn;
\t__u16 buf_size;
\t__u8 buffer[];
};
#endif

static int ufshcd_query_ioctl(struct ufs_hba *hba, u8 lun, void __user *buffer)
{
\tstruct ufs_ioctl_query_data *ioctl_data;
\tint err = 0;
\tint length = 0;
\tvoid *data_ptr;
\tbool flag;
\tu32 att;
\tu8 index = 0;
\tu8 *desc = NULL;

\tioctl_data = kzalloc(sizeof(*ioctl_data), GFP_KERNEL);
\tif (!ioctl_data)
\t\treturn -ENOMEM;

\tif (copy_from_user(ioctl_data, buffer, sizeof(*ioctl_data))) {
\t\terr = -EFAULT;
\t\tgoto out_release_mem;
\t}

\tswitch (ioctl_data->opcode) {
\tcase UPIU_QUERY_OPCODE_READ_DESC:
\t\tswitch (ioctl_data->idn) {
\t\tcase QUERY_DESC_IDN_DEVICE:
\t\tcase QUERY_DESC_IDN_CONFIGURATION:
\t\tcase QUERY_DESC_IDN_INTERCONNECT:
\t\tcase QUERY_DESC_IDN_GEOMETRY:
\t\tcase QUERY_DESC_IDN_POWER:
\t\tcase QUERY_DESC_IDN_HEALTH:
\t\t\tindex = 0;
\t\t\tbreak;
\t\tcase QUERY_DESC_IDN_UNIT:
\t\t\tif (!ufs_is_valid_unit_desc_lun(&hba->dev_info, lun)) {
\t\t\t\tdev_err(hba->dev, "%s: No unit descriptor for lun 0x%x\\n",
\t\t\t\t\t__func__, lun);
\t\t\t\terr = -EINVAL;
\t\t\t\tgoto out_release_mem;
\t\t\t}
\t\t\tindex = lun;
\t\t\tbreak;
\t\tdefault:
\t\t\tgoto out_einval;
\t\t}
\t\tlength = min_t(int, QUERY_DESC_MAX_SIZE, ioctl_data->buf_size);
\t\tif (length <= 0)
\t\t\tgoto out_einval;
\t\tdesc = kzalloc(length, GFP_KERNEL);
\t\tif (!desc) {
\t\t\terr = -ENOMEM;
\t\t\tgoto out_release_mem;
\t\t}
\t\terr = ufshcd_query_descriptor_retry(hba, ioctl_data->opcode,
\t\t\t\t\t\t    ioctl_data->idn, index, 0,
\t\t\t\t\t\t    desc, &length);
\t\tbreak;
\tcase UPIU_QUERY_OPCODE_READ_ATTR:
\t\tswitch (ioctl_data->idn) {
\t\tcase QUERY_ATTR_IDN_BOOT_LU_EN:
\t\tcase QUERY_ATTR_IDN_POWER_MODE:
\t\tcase QUERY_ATTR_IDN_ACTIVE_ICC_LVL:
\t\tcase QUERY_ATTR_IDN_OOO_DATA_EN:
\t\tcase QUERY_ATTR_IDN_BKOPS_STATUS:
\t\tcase QUERY_ATTR_IDN_PURGE_STATUS:
\t\tcase QUERY_ATTR_IDN_MAX_DATA_IN:
\t\tcase QUERY_ATTR_IDN_MAX_DATA_OUT:
\t\tcase QUERY_ATTR_IDN_REF_CLK_FREQ:
\t\tcase QUERY_ATTR_IDN_CONF_DESC_LOCK:
\t\tcase QUERY_ATTR_IDN_MAX_NUM_OF_RTT:
\t\tcase QUERY_ATTR_IDN_EE_CONTROL:
\t\tcase QUERY_ATTR_IDN_EE_STATUS:
\t\tcase QUERY_ATTR_IDN_SECONDS_PASSED:
\t\t\tindex = 0;
\t\t\tbreak;
\t\tcase QUERY_ATTR_IDN_DYN_CAP_NEEDED:
\t\tcase QUERY_ATTR_IDN_CORR_PRG_BLK_NUM:
\t\t\tindex = lun;
\t\t\tbreak;
\t\tdefault:
\t\t\tgoto out_einval;
\t\t}
\t\terr = ufshcd_query_attr(hba, ioctl_data->opcode,
\t\t\t\t\tioctl_data->idn, index, 0, &att);
\t\tbreak;
\tcase UPIU_QUERY_OPCODE_READ_FLAG:
\t\tswitch (ioctl_data->idn) {
\t\tcase QUERY_FLAG_IDN_FDEVICEINIT:
\t\tcase QUERY_FLAG_IDN_PERMANENT_WPE:
\t\tcase QUERY_FLAG_IDN_PWR_ON_WPE:
\t\tcase QUERY_FLAG_IDN_BKOPS_EN:
\t\tcase QUERY_FLAG_IDN_PURGE_ENABLE:
\t\tcase QUERY_FLAG_IDN_FPHYRESOURCEREMOVAL:
\t\tcase QUERY_FLAG_IDN_BUSY_RTC:
\t\t\tindex = 0;
\t\t\tbreak;
\t\tdefault:
\t\t\tgoto out_einval;
\t\t}
\t\terr = ufshcd_query_flag_retry(hba, ioctl_data->opcode,
\t\t\t\t\t      ioctl_data->idn, index, &flag);
\t\tbreak;
\tdefault:
\t\tgoto out_einval;
\t}

\tif (err) {
\t\tdev_err(hba->dev, "%s: Query for idn %d failed (%d)\\n",
\t\t\t__func__, ioctl_data->idn, err);
\t\tgoto out_release_mem;
\t}

\tswitch (ioctl_data->opcode) {
\tcase UPIU_QUERY_OPCODE_READ_DESC:
\t\tioctl_data->buf_size = min_t(int, ioctl_data->buf_size, length);
\t\tdata_ptr = desc;
\t\tbreak;
\tcase UPIU_QUERY_OPCODE_READ_ATTR:
\t\tioctl_data->buf_size = sizeof(u32);
\t\tdata_ptr = &att;
\t\tbreak;
\tcase UPIU_QUERY_OPCODE_READ_FLAG:
\t\tioctl_data->buf_size = 1;
\t\tdata_ptr = &flag;
\t\tbreak;
\tdefault:
\t\tgoto out_einval;
\t}

\tif (copy_to_user(buffer, ioctl_data, sizeof(*ioctl_data)) ||
\t    copy_to_user(buffer + sizeof(*ioctl_data), data_ptr,
\t\t\t ioctl_data->buf_size))
\t\terr = -EFAULT;
\tgoto out_release_mem;

out_einval:
\terr = -EINVAL;
out_release_mem:
\tkfree(ioctl_data);
\tkfree(desc);
\treturn err;
}

static int ufshcd_ioctl(struct scsi_device *dev, unsigned int cmd,
\t\t\tvoid __user *buffer)
{
\tstruct ufs_hba *hba = shost_priv(dev->host);
\tint err;

\tif (!hba)
\t\treturn -ENODEV;

\tswitch (cmd) {
\tcase UFS_IOCTL_QUERY:
\t\tif (!buffer)
\t\t\treturn -EINVAL;
\t\tufshcd_rpm_get_sync(hba);
\t\terr = ufshcd_query_ioctl(hba, ufshcd_scsi_to_upiu_lun(dev->lun),
\t\t\t\t\t buffer);
\t\tufshcd_rpm_put_sync(hba);
\t\tbreak;
\tdefault:
\t\terr = -ENOIOCTLCMD;
\t\tbreak;
\t}

\treturn err;
}
"""

def main():
    ufshcd_path = Path(sys.argv[1])
    src = ufshcd_path.read_text()
    if "UFS_IOCTL_QUERY" in src:
        print(f"{ufshcd_path}: UFS_IOCTL_QUERY already present")
        return

    anchor = "static const struct scsi_host_template ufshcd_driver_template = {"
    if anchor not in src:
        sys.exit(f"Anchor not found in {ufshcd_path}")

    src = src.replace(anchor, UFS_IOCTL_CODE + "\n" + anchor, 1)

    hook_anchor = "\t.queuecommand\t\t= ufshcd_queuecommand,\n"
    if hook_anchor not in src:
        sys.exit(f"Hook anchor not found in {ufshcd_path}")

    src = src.replace(
        hook_anchor,
        hook_anchor + "\t.ioctl\t\t\t= ufshcd_ioctl,\n",
        1,
    )
    ufshcd_path.write_text(src)
    print(f"Patched {ufshcd_path} with UFS_IOCTL_QUERY support")

if __name__ == "__main__":
    main()
