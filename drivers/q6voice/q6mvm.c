// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2012-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2020, Stephan Gerhold

#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/dma-mapping.h>
#include <linux/gfp.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/soc/qcom/apr.h>
#include <linux/workqueue.h>
#include "q6mvm.h"
#include "q6voice-common.h"

extern struct device *mhi_sat_get_pcie_dev(void);
extern void mhi_sat_dump_rings(void);

#define VSS_IPKTEXG_CMD_SET_MAILBOX_MEMORY_CONFIG	0x0001333B
#define VOICE_MHI_MAILBOX_SIZE				0x20000
#define VOICE_MHI_MAILBOX_SRC_PORT			0x0103

struct vss_ipktexg_cmd_set_mailbox_memory_config {
	struct apr_hdr hdr;
	u64 mailbox_mem_address_adsp;
	u64 mailbox_mem_address_pcie;
	u32 mem_size;
} __packed;

static struct apr_device *q6mvm_adev;
static char q6mvm_override_name[20];
module_param_string(session_name, q6mvm_override_name,
		    sizeof(q6mvm_override_name), 0644);
static struct device *q6mvm_iommu_dev;
static struct page *q6mvm_mb_pages;
static dma_addr_t q6mvm_mb_adsp;
static dma_addr_t q6mvm_mb_pcie;
static bool q6mvm_mb_configured;
static struct completion q6mvm_mb_done;
static u32 q6mvm_mb_status;
static struct delayed_work q6mvm_mb_work;

void q6mvm_set_iommu_dev(struct device *dev)
{
	q6mvm_iommu_dev = dev;
}
EXPORT_SYMBOL_GPL(q6mvm_set_iommu_dev);

void q6mvm_dump_mailbox(void)
{
	const u32 *p;
	size_t i, nz = 0;
	u32 off[6] = {}, val[6] = {};

	if (!q6mvm_mb_pages || !q6mvm_iommu_dev)
		return;
	dma_sync_single_for_cpu(q6mvm_iommu_dev, q6mvm_mb_adsp,
				VOICE_MHI_MAILBOX_SIZE, DMA_FROM_DEVICE);
	p = page_address(q6mvm_mb_pages);
	for (i = 0; i < VOICE_MHI_MAILBOX_SIZE / sizeof(u32); i++) {
		if (p[i]) {
			if (nz < 6) {
				off[nz] = i * 4;
				val[nz] = p[i];
			}
			nz++;
		}
	}
	pr_info("voice_mhi: mailbox nz_words=%zu [0x%x]=%08x [0x%x]=%08x [0x%x]=%08x [0x%x]=%08x [0x%x]=%08x [0x%x]=%08x\n",
		nz, off[0], val[0], off[1], val[1], off[2], val[2],
		off[3], val[3], off[4], val[4], off[5], val[5]);
	mhi_sat_dump_rings();
}
EXPORT_SYMBOL_GPL(q6mvm_dump_mailbox);

#define VSS_IMVM_CMD_CREATE_PASSIVE_CONTROL_SESSION	0x000110FF

struct vss_imvm_cmd_create_control_session_cmd {
	struct apr_hdr hdr;

	/* A variable-sized stream name. */
	char name[20];
} __packed;

#define VSS_IMVM_CMD_SET_POLICY_DUAL_CONTROL		0x00011327

/* This command is required to let MVM know who is in control of session. */
struct vss_imvm_cmd_set_policy_dual_control_cmd {
	struct apr_hdr hdr;

	/* Set to TRUE to enable modem state machine control */
	bool enable;
} __packed;

#define VSS_IMVM_CMD_ATTACH_VOCPROC			0x0001123E
#define VSS_IMVM_CMD_DETACH_VOCPROC			0x0001123F

/*
 * Attach/detach a vocproc to the MVM.
 * The MVM will symmetrically connect/disconnect this vocproc
 * to/from all the streams currently attached to it.
 */
struct vss_imvm_cmd_attach_vocproc_cmd {
	struct apr_hdr hdr;

	/* Handle of vocproc being attached. */
	u16 handle;
} __packed;

#define VSS_IMVM_CMD_START_VOICE			0x00011190
#define VSS_IMVM_CMD_STOP_VOICE				0x00011192

static inline const char *q6mvm_session_name(enum q6voice_path_type path)
{
	switch (path) {
	case Q6VOICE_PATH_VOICE:
		return "default modem voice";
	case Q6VOICE_PATH_VOIP:
		return "10004000";
	case Q6VOICE_PATH_VOLTE:
		return "10C02000";
	case Q6VOICE_PATH_VOICE2:
		return "10DC1000";
	case Q6VOICE_PATH_QCHAT:
		return "10803000";
	case Q6VOICE_PATH_VOWLAN:
		return "10002000";
	case Q6VOICE_PATH_VOICEMMODE1:
		return "11C05000";
	case Q6VOICE_PATH_VOICEMMODE2:
		return "11DC5000";
	default:
		return NULL;
	}
}

static int q6mvm_set_dual_control(struct q6voice_session *mvm)
{
	struct vss_imvm_cmd_set_policy_dual_control_cmd cmd = {};

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IMVM_CMD_SET_POLICY_DUAL_CONTROL;

	cmd.enable = true;

	return q6voice_common_send(mvm, &cmd.hdr);
}

static void q6mvm_setup_mailbox(void)
{
	struct apr_device *adev = q6mvm_adev;
	struct device *adsp_dev = q6mvm_iommu_dev;
	struct device *pcie_dev;
	struct vss_ipktexg_cmd_set_mailbox_memory_config cmd = {};
	phys_addr_t phys;
	int ret;

	if (!adev || !adsp_dev || q6mvm_mb_configured)
		return;

	pcie_dev = mhi_sat_get_pcie_dev();
	if (!pcie_dev)
		return;

	if (!q6mvm_mb_pages) {
		dma_coerce_mask_and_coherent(adsp_dev, DMA_BIT_MASK(32));
		q6mvm_mb_pages = alloc_pages(GFP_KERNEL | GFP_DMA32 | __GFP_ZERO,
					     get_order(VOICE_MHI_MAILBOX_SIZE));
		if (!q6mvm_mb_pages) {
			dev_err(&adev->dev, "voice_mhi: alloc_pages failed\n");
			return;
		}
		phys = page_to_phys(q6mvm_mb_pages);
		q6mvm_mb_adsp = dma_map_page(adsp_dev, q6mvm_mb_pages, 0,
					     VOICE_MHI_MAILBOX_SIZE,
					     DMA_BIDIRECTIONAL);
		if (dma_mapping_error(adsp_dev, q6mvm_mb_adsp)) {
			dev_err(&adev->dev, "voice_mhi: ADSP dma_map_page failed\n");
			__free_pages(q6mvm_mb_pages, get_order(VOICE_MHI_MAILBOX_SIZE));
			q6mvm_mb_pages = NULL;
			return;
		}
		q6mvm_mb_pcie = dma_map_resource(pcie_dev, phys,
						 VOICE_MHI_MAILBOX_SIZE,
						 DMA_BIDIRECTIONAL, 0);
		if (dma_mapping_error(pcie_dev, q6mvm_mb_pcie)) {
			dev_err(&adev->dev, "voice_mhi: PCIe dma_map_resource failed\n");
			dma_unmap_page(adsp_dev, q6mvm_mb_adsp,
				       VOICE_MHI_MAILBOX_SIZE, DMA_BIDIRECTIONAL);
			__free_pages(q6mvm_mb_pages, get_order(VOICE_MHI_MAILBOX_SIZE));
			q6mvm_mb_pages = NULL;
			return;
		}
	}

	cmd.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					  APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.src_port = VOICE_MHI_MAILBOX_SRC_PORT;
	cmd.hdr.dest_port = 0;
	cmd.hdr.token = 0;
	cmd.hdr.opcode = VSS_IPKTEXG_CMD_SET_MAILBOX_MEMORY_CONFIG;
	/* SM8250 ADSP apps_smmu SID 0x1801 encodes (sid & 0x0f) = 1 in bits[35:32] */
	cmd.mailbox_mem_address_adsp = (u64)q6mvm_mb_adsp | (1ULL << 32);
	cmd.mailbox_mem_address_pcie = q6mvm_mb_pcie;
	cmd.mem_size = VOICE_MHI_MAILBOX_SIZE;

	reinit_completion(&q6mvm_mb_done);
	q6mvm_mb_status = 0xFFFFFFFF;
	ret = apr_send_pkt(adev, (struct apr_pkt *)&cmd);
	if (ret < 0) {
		dev_err(&adev->dev, "voice_mhi: apr_send_pkt failed: %d\n", ret);
		return;
	}

	if (!wait_for_completion_timeout(&q6mvm_mb_done, msecs_to_jiffies(1000))) {
		dev_err(&adev->dev, "voice_mhi: mailbox config timed out\n");
		return;
	}

	dev_info(&adev->dev,
		 "voice_mhi: mailbox config adsp=0x%llx pcie=0x%llx size=0x%x status=0x%x\n",
		 (u64)cmd.mailbox_mem_address_adsp, (u64)q6mvm_mb_pcie,
		 VOICE_MHI_MAILBOX_SIZE, q6mvm_mb_status);
	if (q6mvm_mb_status == 0) {
		q6mvm_mb_configured = true;
		mhi_sat_dump_rings();
	}
}

static void q6mvm_mb_work_fn(struct work_struct *work)
{
	q6mvm_setup_mailbox();
	if (!q6mvm_mb_configured && q6mvm_adev)
		schedule_delayed_work(&q6mvm_mb_work, msecs_to_jiffies(2000));
}

static int q6mvm_callback(struct apr_device *adev, struct apr_resp_pkt *data)
{
	if (data->hdr.dest_port == VOICE_MHI_MAILBOX_SRC_PORT &&
	    data->hdr.opcode == APR_BASIC_RSP_RESULT) {
		struct aprv2_ibasic_rsp_result_t *res = data->payload;

		if (res && res->opcode == VSS_IPKTEXG_CMD_SET_MAILBOX_MEMORY_CONFIG) {
			q6mvm_mb_status = res->status;
			complete(&q6mvm_mb_done);
			return 0;
		}
	}
	return q6voice_common_callback(adev, data);
}

struct q6voice_session *q6mvm_session_create(enum q6voice_path_type path)
{
	struct vss_imvm_cmd_create_control_session_cmd cmd = {};
	struct q6voice_session *mvm;
	const char *session_name;
	int ret;

	q6mvm_setup_mailbox();

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IMVM_CMD_CREATE_PASSIVE_CONTROL_SESSION;

	session_name = q6mvm_override_name[0] ? q6mvm_override_name
					      : q6mvm_session_name(path);
	if (session_name) {
		strscpy(cmd.name, session_name, sizeof(cmd.name));
		pr_info("q6mvm: create passive session name='%s'\n", cmd.name);
	}

	mvm = q6voice_session_create(Q6VOICE_SERVICE_MVM, path, &cmd.hdr);
	if (IS_ERR(mvm))
		return mvm;

	ret = q6mvm_set_dual_control(mvm);
	if (ret) {
		dev_err(mvm->dev, "failed to set dual control: %d\n", ret);
		q6voice_session_release(mvm);
		return ERR_PTR(ret);
	}

	return mvm;
}
EXPORT_SYMBOL_GPL(q6mvm_session_create);

int q6mvm_attach(struct q6voice_session *mvm, struct q6voice_session *cvp,
		 bool state)
{
	struct vss_imvm_cmd_attach_vocproc_cmd cmd;

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = state ? VSS_IMVM_CMD_ATTACH_VOCPROC : VSS_IMVM_CMD_DETACH_VOCPROC;

	cmd.handle = cvp->handle;

	return q6voice_common_send(mvm, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6mvm_attach);

int q6mvm_start(struct q6voice_session *mvm, bool state)
{
	struct apr_pkt cmd;

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = state ? VSS_IMVM_CMD_START_VOICE : VSS_IMVM_CMD_STOP_VOICE;

	return q6voice_common_send(mvm, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6mvm_start);

static struct dentry *q6mvm_dbgfs;

static int q6mvm_dbg_dump_get(void *data, u64 *val)
{
	q6mvm_dump_mailbox();
	*val = q6mvm_mb_configured ? 1 : 0;
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(q6mvm_dbg_dump_fops, q6mvm_dbg_dump_get, NULL, "%llu\n");

static int q6mvm_probe(struct apr_device *adev)
{
	int ret;

	ret = q6voice_common_probe(adev, Q6VOICE_SERVICE_MVM);
	if (ret)
		return ret;

	q6mvm_adev = adev;
	init_completion(&q6mvm_mb_done);
	INIT_DELAYED_WORK(&q6mvm_mb_work, q6mvm_mb_work_fn);
	schedule_delayed_work(&q6mvm_mb_work, msecs_to_jiffies(2000));
	q6mvm_dbgfs = debugfs_create_file("voice_mhi_dump", 0444, NULL, NULL,
					  &q6mvm_dbg_dump_fops);

	return of_platform_populate(adev->dev.of_node, NULL, NULL, &adev->dev);
}

static void q6mvm_remove(struct apr_device *adev)
{
	debugfs_remove(q6mvm_dbgfs);
	q6mvm_dbgfs = NULL;
	cancel_delayed_work_sync(&q6mvm_mb_work);
	q6mvm_adev = NULL;
	of_platform_depopulate(&adev->dev);
	q6voice_common_remove(adev);
}

static const struct of_device_id q6mvm_device_id[]  = {
	{ .compatible = "qcom,q6mvm" },
	{},
};
MODULE_DEVICE_TABLE(of, q6mvm_device_id);

static struct apr_driver qcom_q6mvm_driver = {
	.probe = q6mvm_probe,
	.remove = q6mvm_remove,
	.callback = q6mvm_callback,
	.driver = {
		.name = "qcom-q6mvm",
		.of_match_table = of_match_ptr(q6mvm_device_id),
	},
};

module_apr_driver(qcom_q6mvm_driver);
MODULE_DESCRIPTION("Q6 Multimode Voice Manager");
MODULE_LICENSE("GPL");
