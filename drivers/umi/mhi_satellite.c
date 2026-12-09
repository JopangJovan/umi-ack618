// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019, The Linux Foundation. All rights reserved.
 * Ported to mainline ACK 6.18 MHI host for Xiaomi Mi 10 (umi) SM8250+SDX55M.
 */

#include <linux/async.h>
#include <linux/device.h>
#include <linux/dma-direction.h>
#include <linux/dma-mapping.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/mhi.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pci.h>
#include <linux/rpmsg.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/wait.h>

#define MHI_SAT_DRIVER_NAME "mhi_satellite"

#define MHI_SUBSYS_LOG(fmt, ...) \
	pr_info("mhi_sat[%s][%s]: " fmt, __func__, \
		subsys ? subsys->name : "?", ##__VA_ARGS__)

#define MHI_SAT_LOG(fmt, ...) \
	pr_info("mhi_sat[%s][%s][%x]: " fmt, __func__, \
		subsys ? subsys->name : "?", \
		sat_cntrl ? sat_cntrl->dev_id : 0, ##__VA_ARGS__)

#define MHI_SAT_ERR(fmt, ...) \
	pr_err("mhi_sat[%s][%s][%x]: " fmt, __func__, \
	       subsys ? subsys->name : "?", \
	       sat_cntrl ? sat_cntrl->dev_id : 0, ##__VA_ARGS__)

/* mhi sys error command */
#define MHI_TRE_CMD_SYS_ERR_PTR (0)
#define MHI_TRE_CMD_SYS_ERR_D0 (0)
#define MHI_TRE_CMD_SYS_ERR_D1 (MHI_PKT_TYPE_SYS_ERR_CMD << 16)

/* mhi state change event */
#define MHI_TRE_EVT_MHI_STATE_PTR (0)
#define MHI_TRE_EVT_MHI_STATE_D0(state) ((u32)(state) << 24)
#define MHI_TRE_EVT_MHI_STATE_D1 (MHI_PKT_TYPE_STATE_CHANGE_EVENT << 16)

/* mhi exec env change event */
#define MHI_TRE_EVT_EE_PTR (0)
#define MHI_TRE_EVT_EE_D0(ee) ((u32)(ee) << 24)
#define MHI_TRE_EVT_EE_D1 (MHI_PKT_TYPE_EE_EVENT << 16)

/* mhi config event */
#define MHI_TRE_EVT_CFG_PTR(base_addr) ((u64)(base_addr))
#define MHI_TRE_EVT_CFG_D0(er_base, num) (((u32)(er_base) << 16) | ((u32)(num) & 0xFFFF))
#define MHI_TRE_EVT_CFG_D1 (MHI_PKT_TYPE_CFG_EVENT << 16)

/* command completion event */
#define MHI_TRE_EVT_CMD_COMPLETION_PTR(ptr) ((u64)(ptr))
#define MHI_TRE_EVT_CMD_COMPLETION_D0(code) ((u32)(code) << 24)
#define MHI_TRE_EVT_CMD_COMPLETION_D1 (MHI_PKT_TYPE_CMD_COMPLETION_EVENT << 16)

/* packet parser macros */
#define MHI_TRE_GET_PTR(tre) ((tre)->ptr)
#define MHI_TRE_GET_SIZE(tre) ((tre)->dword[0])
#define MHI_TRE_GET_CCS(tre) (((tre)->dword[0] >> 24) & 0xFF)
#define MHI_TRE_GET_ID(tre) (((tre)->dword[1] >> 24) & 0xFF)
#define MHI_TRE_GET_TYPE(tre) (((tre)->dword[1] >> 16) & 0xFF)
#define MHI_TRE_IS_ER_CTXT_TYPE(tre) (((tre)->dword[1]) & 0x1)

/* creates unique device ID based on connection topology */
#define MHI_SAT_CREATE_DEVICE_ID(dev, domain, bus, slot) \
	(((dev) & 0xFFFF) << 16 | ((domain) & 0xF) << 12 | \
	 ((bus) & 0xFF) << 4 | ((slot) & 0xF))

/* mhi core definitions */
#define MHI_CTXT_TYPE_GENERIC (0xA)

struct __packed mhi_generic_ctxt {
	u32 reserved0;
	u32 type;
	u32 reserved1;
	u64 ctxt_base;
	u64 ctxt_size;
	u64 reserved[2];
};

enum mhi_sat_pkt_type {
	MHI_PKT_TYPE_INVALID = 0x0,
	MHI_PKT_TYPE_RESET_CHAN_CMD = 0x10,
	MHI_PKT_TYPE_STOP_CHAN_CMD = 0x11,
	MHI_PKT_TYPE_START_CHAN_CMD = 0x12,
	MHI_PKT_TYPE_STATE_CHANGE_EVENT = 0x20,
	MHI_PKT_TYPE_CMD_COMPLETION_EVENT = 0x21,
	MHI_PKT_TYPE_EE_EVENT = 0x40,
	MHI_PKT_TYPE_CTXT_UPDATE_CMD = 0x64,
	MHI_PKT_TYPE_IOMMU_MAP_CMD = 0x65,
	MHI_PKT_TYPE_CFG_EVENT = 0x6E,
	MHI_PKT_TYPE_SYS_ERR_CMD = 0xFF,
};

/* mhi event completion codes */
enum mhi_sat_ev_ccs {
	MHI_EV_CC_INVALID = 0x0,
	MHI_EV_CC_SUCCESS = 0x1,
	MHI_EV_CC_BAD_TRE = 0x11,
};

/* satellite subsystem definitions */
enum subsys_id {
	SUBSYS_ADSP,
	SUBSYS_SLPI,
	SUBSYS_MAX,
};

static const char * const subsys_names[SUBSYS_MAX] = {
	[SUBSYS_ADSP] = "adsp",
	[SUBSYS_SLPI] = "slpi",
};

struct mhi_sat_map {
	struct list_head node;
	phys_addr_t phys_addr;
	dma_addr_t dma_addr;
	size_t len;
};

struct mhi_sat_subsys {
	const char *name;
	struct rpmsg_device *rpdev;

	struct list_head cntrl_list;
	struct mutex cntrl_mutex;
	spinlock_t cntrl_lock;
};

/* satellite IPC definitions */
#define SAT_MAJOR_VERSION (1)
#define SAT_MINOR_VERSION (0)
#define SAT_RESERVED_SEQ_NUM (0xFFFF)
#define SAT_MSG_SIZE(n) (sizeof(struct sat_header) + ((n) * sizeof(struct sat_tre)))
#define SAT_TRE_SIZE(msg_size) ((msg_size) - sizeof(struct sat_header))
#define SAT_TRE_OFFSET(msg) ((void *)((u8 *)(msg) + sizeof(struct sat_header)))
#define SAT_TRE_NUM_PKTS(payload_size) ((payload_size) / sizeof(struct sat_tre))

enum sat_msg_id {
	SAT_MSG_ID_ACK = 0xA,
	SAT_MSG_ID_CMD = 0xC,
	SAT_MSG_ID_EVT = 0xE,
};

enum sat_ctxt_type {
	SAT_CTXT_TYPE_CHAN = 0x0,
	SAT_CTXT_TYPE_EVENT = 0x1,
	SAT_CTXT_TYPE_MAX,
};

#define TO_SAT_CTXT_TYPE_STR(type) \
	((type) >= SAT_CTXT_TYPE_MAX ? "INVALID" : sat_ctxt_str[type])

static const char * const sat_ctxt_str[SAT_CTXT_TYPE_MAX] = {
	[SAT_CTXT_TYPE_CHAN] = "CCA",
	[SAT_CTXT_TYPE_EVENT] = "ECA",
};

struct __packed sat_tre {
	u64 ptr;
	u32 dword[2];
};

struct __packed sat_header {
	u16 major_ver;
	u16 minor_ver;
	u16 msg_id;
	u16 seq;
	u16 reply_seq;
	u16 payload_size;
	u32 dev_id;
	u8 reserved[8];
};

struct mhi_sat_packet {
	struct list_head node;
	struct mhi_sat_cntrl *cntrl;
	void *msg;
};

enum mhi_sat_state {
	SAT_READY,
	SAT_RUNNING,
	SAT_DISCONNECTED,
	SAT_FATAL_DETECT,
	SAT_ERROR,
	SAT_DISABLED,
};

#define MHI_SAT_ACTIVE(cntrl) ((cntrl)->state == SAT_RUNNING)
#define MHI_SAT_IN_ERROR_STATE(cntrl) ((cntrl)->state >= SAT_FATAL_DETECT)
#define MHI_SAT_ALLOW_CONNECTION(cntrl) \
	((cntrl)->state == SAT_READY || (cntrl)->state == SAT_DISCONNECTED)
#define MHI_SAT_ALLOW_SYS_ERR(cntrl) \
	((cntrl)->state == SAT_RUNNING || (cntrl)->state == SAT_FATAL_DETECT)

struct mhi_sat_cntrl {
	struct list_head node;

	struct mhi_controller *mhi_cntrl;
	struct mhi_sat_subsys *subsys;

	struct list_head dev_list;
	struct list_head addr_map_list;
	struct mutex list_mutex;

	struct list_head packet_list;
	spinlock_t pkt_lock;

	struct work_struct connect_work;
	struct work_struct process_work;
	async_cookie_t error_cookie;

	u32 dev_id;
	phys_addr_t base_addr;
	int er_base;
	int er_max;
	int num_er;

	int num_devices;
	int max_devices;
	u16 seq;
	enum mhi_sat_state state;
	spinlock_t state_lock;

	u16 last_cmd_seq;
	enum mhi_sat_ev_ccs last_cmd_ccs;
	struct completion completion;
	struct mutex cmd_wait_mutex;
};

struct mhi_sat_device {
	struct list_head node;
	struct mhi_device *mhi_dev;
	struct mhi_sat_cntrl *cntrl;
	int er_id;
	bool chan_started;
};

struct mhi_sat_driver_state {
	struct mhi_sat_subsys *subsys;
	unsigned int num_subsys;
};

static struct mhi_sat_driver_state mhi_sat_drv;
static struct device *mhi_sat_adsp_pcie_dev;
static phys_addr_t mhi_sat_ring_phys;
static dma_addr_t mhi_sat_ring_iova;
static size_t mhi_sat_ring_len;
static phys_addr_t mhi_sat_buf_phys;
static dma_addr_t mhi_sat_buf_iova;
static size_t mhi_sat_buf_len;

static void mhi_sat_dump_chan_pkts(const char *tag, void __iomem *rbase_va,
				   void __iomem *buf_va, u32 rbase_iova,
				   u32 rlen, u32 wp_iova)
{
	u32 n = rlen / 16;
	u32 wp_idx, k;

	if (!n || wp_iova < rbase_iova || wp_iova >= rbase_iova + rlen)
		return;
	wp_idx = (wp_iova - rbase_iova) / 16;
	for (k = 1; k <= 4; k++) {
		u32 idx = (wp_idx + n - k) % n;
		u32 tre_off = (rbase_iova - (u32)mhi_sat_ring_iova) + idx * 16;
		u64 ptr;
		u32 d0, d1;

		if (tre_off + 16 > mhi_sat_ring_len)
			continue;
		ptr = readl(rbase_va + tre_off) |
		      ((u64)readl(rbase_va + tre_off + 4) << 32);
		d0 = readl(rbase_va + tre_off + 8);
		d1 = readl(rbase_va + tre_off + 12);
		if (buf_va && ptr >= mhi_sat_buf_iova &&
		    ptr + 32 <= mhi_sat_buf_iova + mhi_sat_buf_len) {
			u32 boff = (u32)(ptr - mhi_sat_buf_iova);
			u32 p0 = readl(buf_va + boff + 0);
			u32 p1 = readl(buf_va + boff + 4);
			u32 p2 = readl(buf_va + boff + 8);
			u32 p3 = readl(buf_va + boff + 12);
			u32 p4 = readl(buf_va + boff + 16);
			u32 p5 = readl(buf_va + boff + 20);
			u32 p6 = readl(buf_va + boff + 24);
			u32 p7 = readl(buf_va + boff + 28);

			pr_info("mhi_sat_pkt %s[%u] len=%u fl=%08x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
				tag, idx, d0 & 0xFFFF, d1,
				p0, p1, p2, p3, p4, p5, p6, p7);
		} else {
			pr_info("mhi_sat_pkt %s[%u] ptr=0x%llx d0=%08x d1=%08x\n",
				tag, idx, ptr, d0, d1);
		}
	}
}

void mhi_sat_dump_rings(void)
{
	void __iomem *base, *buf_va = NULL;
	u32 w[14], c50[11], c51[11];
	int i;

	if (!mhi_sat_ring_phys || mhi_sat_ring_len < 0x1000)
		return;

	base = ioremap_wc(mhi_sat_ring_phys, mhi_sat_ring_len);
	if (!base)
		return;

	if (mhi_sat_buf_phys && mhi_sat_buf_len >= 0x1000)
		buf_va = ioremap_wc(mhi_sat_buf_phys, mhi_sat_buf_len);

	for (i = 0; i < 14; i++)
		w[i] = readl(base + 0x10 + i * 4);
	pr_info("mhi_sat_dump ECA4@+0x10: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7],
		w[8], w[9], w[10], w[11], w[12], w[13]);

	for (i = 0; i < 11; i++)
		c50[i] = readl(base + 0x810 + i * 4);
	pr_info("mhi_sat_dump CCA50@+0x810: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		c50[0], c50[1], c50[2], c50[3], c50[4], c50[5], c50[6], c50[7],
		c50[8], c50[9], c50[10]);

	for (i = 0; i < 11; i++)
		c51[i] = readl(base + 0xc10 + i * 4);
	pr_info("mhi_sat_dump CCA51@+0xc10: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		c51[0], c51[1], c51[2], c51[3], c51[4], c51[5], c51[6], c51[7],
		c51[8], c51[9], c51[10]);

	mhi_sat_dump_chan_pkts("TX50", base, buf_va, c50[3], c50[5], c50[9]);
	mhi_sat_dump_chan_pkts("RX51", base, buf_va, c51[3], c51[5], c51[9]);

	if (buf_va) {
		u32 off, found = 0;

		for (off = 0; off + 40 <= mhi_sat_buf_len && found < 8; off += 4) {
			u32 op = readl(buf_va + off);

			if (op == 0x000110fe || op == 0x000110ff || op == 0x000110f7) {
				char name[21];
				int j;

				for (j = 0; j < 20; j++) {
					u8 c = readb(buf_va + off + 4 + j);
					name[j] = (c >= 0x20 && c < 0x7f) ? c : '.';
				}
				name[20] = '\0';
				pr_info("mhi_sat_scan @0x%x op=0x%08x name='%s' w0=%08x w1=%08x w2=%08x\n",
					off, op, name,
					off >= 16 ? readl(buf_va + off - 16) : 0,
					off >= 12 ? readl(buf_va + off - 12) : 0,
					off >= 8 ? readl(buf_va + off - 8) : 0);
				found++;
			}
		}
		iounmap(buf_va);
	}
	iounmap(base);
}
EXPORT_SYMBOL_GPL(mhi_sat_dump_rings);

struct device *mhi_sat_get_pcie_dev(void)
{
	return READ_ONCE(mhi_sat_adsp_pcie_dev);
}
EXPORT_SYMBOL_GPL(mhi_sat_get_pcie_dev);

static struct mhi_sat_subsys *find_subsys_by_name(const char *name)
{
	if (!strcmp(name, "adsp") || !strcmp(name, "lpass"))
		return &mhi_sat_drv.subsys[SUBSYS_ADSP];
	if (!strcmp(name, "slpi") || !strcmp(name, "dsps"))
		return &mhi_sat_drv.subsys[SUBSYS_SLPI];
	return NULL;
}

static struct mhi_sat_cntrl *find_sat_cntrl_by_id(struct mhi_sat_subsys *subsys,
						  u32 dev_id)
{
	struct mhi_sat_cntrl *sat_cntrl;
	unsigned long flags;

	spin_lock_irqsave(&subsys->cntrl_lock, flags);
	list_for_each_entry(sat_cntrl, &subsys->cntrl_list, node) {
		if (sat_cntrl->dev_id == dev_id) {
			spin_unlock_irqrestore(&subsys->cntrl_lock, flags);
			return sat_cntrl;
		}
	}
	spin_unlock_irqrestore(&subsys->cntrl_lock, flags);

	return NULL;
}

static struct mhi_sat_device *find_sat_dev_by_id(struct mhi_sat_cntrl *sat_cntrl,
						 int id, enum sat_ctxt_type evt)
{
	struct mhi_sat_device *sat_dev;
	int compare_id;

	mutex_lock(&sat_cntrl->list_mutex);
	list_for_each_entry(sat_dev, &sat_cntrl->dev_list, node) {
		compare_id = (evt == SAT_CTXT_TYPE_EVENT) ?
				sat_dev->er_id : sat_dev->mhi_dev->dl_chan_id;
		if (compare_id == id) {
			mutex_unlock(&sat_cntrl->list_mutex);
			return sat_dev;
		}
	}
	mutex_unlock(&sat_cntrl->list_mutex);

	return NULL;
}

static bool mhi_sat_isvalid_header(struct sat_header *hdr, int len)
{
	if (len < (int)sizeof(*hdr) || len != hdr->payload_size + (int)sizeof(*hdr))
		return false;

	if (hdr->major_ver != SAT_MAJOR_VERSION ||
	    hdr->minor_ver != SAT_MINOR_VERSION)
		return false;

	if (hdr->msg_id != SAT_MSG_ID_CMD && hdr->msg_id != SAT_MSG_ID_EVT)
		return false;

	return true;
}

static int mhi_sat_wait_cmd_completion(struct mhi_sat_cntrl *sat_cntrl)
{
	struct mhi_sat_subsys *subsys = sat_cntrl->subsys;
	int ret;

	reinit_completion(&sat_cntrl->completion);

	ret = wait_for_completion_timeout(&sat_cntrl->completion,
		msecs_to_jiffies(sat_cntrl->mhi_cntrl->timeout_ms ?
				 sat_cntrl->mhi_cntrl->timeout_ms : 8000));
	if (!ret || sat_cntrl->last_cmd_ccs != MHI_EV_CC_SUCCESS) {
		MHI_SAT_ERR("Command completion failure:seq:%u:ret:%d:ccs:%d\n",
			    sat_cntrl->last_cmd_seq, ret, sat_cntrl->last_cmd_ccs);
		return -EIO;
	}

	return 0;
}

static int mhi_sat_send_msg(struct mhi_sat_cntrl *sat_cntrl,
			    enum sat_msg_id type, u16 reply_seq,
			    void *msg, u16 msg_size)
{
	struct mhi_sat_subsys *subsys = sat_cntrl->subsys;
	struct sat_header *hdr = msg;

	if (!subsys->rpdev || !subsys->rpdev->ept)
		return -ENODEV;

	sat_cntrl->seq++;
	if (sat_cntrl->seq == SAT_RESERVED_SEQ_NUM)
		sat_cntrl->seq = 0;

	hdr->major_ver = SAT_MAJOR_VERSION;
	hdr->minor_ver = SAT_MINOR_VERSION;
	hdr->msg_id = type;
	hdr->seq = sat_cntrl->seq;
	hdr->reply_seq = reply_seq;
	hdr->payload_size = SAT_TRE_SIZE(msg_size);
	hdr->dev_id = sat_cntrl->dev_id;

	if (type == SAT_MSG_ID_CMD)
		sat_cntrl->last_cmd_seq = sat_cntrl->seq;

	return rpmsg_send(subsys->rpdev->ept, msg, msg_size);
}

static void mhi_sat_process_cmds(struct mhi_sat_cntrl *sat_cntrl,
				 struct sat_header *hdr, struct sat_tre *pkt)
{
	struct mhi_sat_subsys *subsys = sat_cntrl->subsys;
	int num_pkts = SAT_TRE_NUM_PKTS(hdr->payload_size), i;

	for (i = 0; i < num_pkts; i++, pkt++) {
		enum mhi_sat_ev_ccs code = MHI_EV_CC_INVALID;

		switch (MHI_TRE_GET_TYPE(pkt)) {
		case MHI_PKT_TYPE_IOMMU_MAP_CMD: {
			struct mhi_sat_map *map;
			struct device *dma_dev = sat_cntrl->mhi_cntrl->cntrl_dev;
			dma_addr_t iova = DMA_MAPPING_ERROR;

			map = kmalloc(sizeof(*map), GFP_KERNEL);
			if (!map)
				goto iommu_map_done;

			map->phys_addr = MHI_TRE_GET_PTR(pkt);
			map->len = MHI_TRE_GET_SIZE(pkt);

			iova = dma_map_resource(dma_dev, map->phys_addr,
						map->len, DMA_BIDIRECTIONAL, 0);
			if (dma_mapping_error(dma_dev, iova)) {
				kfree(map);
				goto iommu_map_done;
			}

			map->dma_addr = iova;
			if (!mhi_sat_ring_phys && map->len == 65536) {
				mhi_sat_ring_phys = map->phys_addr;
				mhi_sat_ring_iova = iova;
				mhi_sat_ring_len = map->len;
			} else if (!mhi_sat_buf_phys && map->len == 262144) {
				mhi_sat_buf_phys = map->phys_addr;
				mhi_sat_buf_iova = iova;
				mhi_sat_buf_len = map->len;
			}

			mutex_lock(&sat_cntrl->list_mutex);
			list_add_tail(&map->node, &sat_cntrl->addr_map_list);
			mutex_unlock(&sat_cntrl->list_mutex);

			code = MHI_EV_CC_SUCCESS;

iommu_map_done:
			MHI_SAT_LOG("IOMMU MAP 0x%llx len:%u %s -> iova:0x%llx\n",
				    MHI_TRE_GET_PTR(pkt), MHI_TRE_GET_SIZE(pkt),
				    (code == MHI_EV_CC_SUCCESS) ? "OK" : "FAIL",
				    (u64)iova);

			pkt->ptr = MHI_TRE_EVT_CMD_COMPLETION_PTR(iova);
			pkt->dword[0] = MHI_TRE_EVT_CMD_COMPLETION_D0(code);
			pkt->dword[1] = MHI_TRE_EVT_CMD_COMPLETION_D1;
			break;
		}
		case MHI_PKT_TYPE_CTXT_UPDATE_CMD: {
			u64 ctxt_ptr = MHI_TRE_GET_PTR(pkt);
			u64 ctxt_size = MHI_TRE_GET_SIZE(pkt);
			int id = MHI_TRE_GET_ID(pkt);
			enum sat_ctxt_type evt = MHI_TRE_IS_ER_CTXT_TYPE(pkt);
			struct mhi_generic_ctxt gen_ctxt;
			struct mhi_sat_device *sat_dev =
				find_sat_dev_by_id(sat_cntrl, id, evt);
			int ret;

			if (!sat_dev) {
				MHI_SAT_ERR("CTXT UPDATE: no dev for %s:%d\n",
					    TO_SAT_CTXT_TYPE_STR(evt), id);
				goto ctxt_done;
			}

			memset(&gen_ctxt, 0, sizeof(gen_ctxt));
			gen_ctxt.type = MHI_CTXT_TYPE_GENERIC;
			gen_ctxt.ctxt_base = ctxt_ptr;
			gen_ctxt.ctxt_size = ctxt_size;

			ret = mhi_sat_update_ctxt(sat_dev->mhi_dev,
						  evt == SAT_CTXT_TYPE_EVENT,
						  &gen_ctxt, sizeof(gen_ctxt));
			if (!ret)
				code = MHI_EV_CC_SUCCESS;

ctxt_done:
			MHI_SAT_LOG("CTXT UPDATE %s:%d base=0x%llx size=0x%llx %s\n",
				    TO_SAT_CTXT_TYPE_STR(evt), id,
				    ctxt_ptr, ctxt_size,
				    (code == MHI_EV_CC_SUCCESS) ? "OK" : "FAIL");

			pkt->ptr = MHI_TRE_EVT_CMD_COMPLETION_PTR(0);
			pkt->dword[0] = MHI_TRE_EVT_CMD_COMPLETION_D0(code);
			pkt->dword[1] = MHI_TRE_EVT_CMD_COMPLETION_D1;
			break;
		}
		case MHI_PKT_TYPE_START_CHAN_CMD: {
			int id = MHI_TRE_GET_ID(pkt);
			struct mhi_sat_device *sat_dev =
				find_sat_dev_by_id(sat_cntrl, id, SAT_CTXT_TYPE_CHAN);
			int ret;

			if (!sat_dev) {
				MHI_SAT_ERR("START CHAN: no dev for ch %d\n", id);
			} else if (sat_dev->chan_started) {
				code = MHI_EV_CC_SUCCESS;
			} else {
				ret = mhi_prepare_for_transfer(sat_dev->mhi_dev);
				if (!ret) {
					sat_dev->chan_started = true;
					code = MHI_EV_CC_SUCCESS;
				}
			}

			MHI_SAT_LOG("START CHANNEL %d %s\n", id,
				    (code == MHI_EV_CC_SUCCESS) ? "OK" : "FAIL");

			pkt->ptr = MHI_TRE_EVT_CMD_COMPLETION_PTR(0);
			pkt->dword[0] = MHI_TRE_EVT_CMD_COMPLETION_D0(code);
			pkt->dword[1] = MHI_TRE_EVT_CMD_COMPLETION_D1;
			break;
		}
		case MHI_PKT_TYPE_RESET_CHAN_CMD: {
			int id = MHI_TRE_GET_ID(pkt);
			struct mhi_sat_device *sat_dev =
				find_sat_dev_by_id(sat_cntrl, id, SAT_CTXT_TYPE_CHAN);

			if (sat_dev && sat_dev->chan_started) {
				mhi_unprepare_from_transfer(sat_dev->mhi_dev);
				sat_dev->chan_started = false;
			}

			MHI_SAT_LOG("RESET CHANNEL %d OK\n", id);

			pkt->ptr = MHI_TRE_EVT_CMD_COMPLETION_PTR(0);
			pkt->dword[0] = MHI_TRE_EVT_CMD_COMPLETION_D0(MHI_EV_CC_SUCCESS);
			pkt->dword[1] = MHI_TRE_EVT_CMD_COMPLETION_D1;
			break;
		}
		default:
			MHI_SAT_ERR("Unhandled sat cmd type 0x%x\n",
				    MHI_TRE_GET_TYPE(pkt));
			pkt->ptr = MHI_TRE_EVT_CMD_COMPLETION_PTR(0);
			pkt->dword[0] = MHI_TRE_EVT_CMD_COMPLETION_D0(MHI_EV_CC_BAD_TRE);
			pkt->dword[1] = MHI_TRE_EVT_CMD_COMPLETION_D1;
			break;
		}
	}
}

static void mhi_sat_send_sys_err(struct mhi_sat_cntrl *sat_cntrl)
{
	struct mhi_sat_subsys *subsys = sat_cntrl->subsys;
	struct sat_tre *pkt;
	void *msg;
	int ret;

	flush_work(&sat_cntrl->connect_work);
	flush_work(&sat_cntrl->process_work);

	msg = kzalloc(SAT_MSG_SIZE(1), GFP_KERNEL);
	if (!msg)
		return;

	pkt = SAT_TRE_OFFSET(msg);
	pkt->ptr = MHI_TRE_CMD_SYS_ERR_PTR;
	pkt->dword[0] = MHI_TRE_CMD_SYS_ERR_D0;
	pkt->dword[1] = MHI_TRE_CMD_SYS_ERR_D1;

	mutex_lock(&sat_cntrl->cmd_wait_mutex);
	ret = mhi_sat_send_msg(sat_cntrl, SAT_MSG_ID_CMD, SAT_RESERVED_SEQ_NUM,
			       msg, SAT_MSG_SIZE(1));
	kfree(msg);
	if (ret) {
		MHI_SAT_ERR("Failed to notify SYS_ERR cmd: %d\n", ret);
		mutex_unlock(&sat_cntrl->cmd_wait_mutex);
		return;
	}

	mhi_sat_wait_cmd_completion(sat_cntrl);
	mutex_unlock(&sat_cntrl->cmd_wait_mutex);
}

static void mhi_sat_error_worker(void *data, async_cookie_t cookie)
{
	struct mhi_sat_cntrl *sat_cntrl = data;
	struct mhi_sat_subsys *subsys = sat_cntrl->subsys;
	struct sat_tre *pkt;
	void *msg;
	int ret;

	flush_work(&sat_cntrl->connect_work);
	flush_work(&sat_cntrl->process_work);

	msg = kzalloc(SAT_MSG_SIZE(1), GFP_KERNEL);
	if (!msg)
		return;

	pkt = SAT_TRE_OFFSET(msg);
	pkt->ptr = MHI_TRE_EVT_MHI_STATE_PTR;
	pkt->dword[0] = MHI_TRE_EVT_MHI_STATE_D0(MHI_STATE_SYS_ERR);
	pkt->dword[1] = MHI_TRE_EVT_MHI_STATE_D1;

	ret = mhi_sat_send_msg(sat_cntrl, SAT_MSG_ID_EVT, SAT_RESERVED_SEQ_NUM,
			       msg, SAT_MSG_SIZE(1));
	kfree(msg);

	MHI_SAT_LOG("SYS_ERROR state event send %s\n", ret ? "FAIL" : "OK");
}

static void mhi_sat_process_worker(struct work_struct *work)
{
	struct mhi_sat_cntrl *sat_cntrl =
		container_of(work, struct mhi_sat_cntrl, process_work);
	struct mhi_sat_packet *packet, *tmp;
	struct sat_header *hdr;
	struct sat_tre *pkt;
	LIST_HEAD(head);

	spin_lock_irq(&sat_cntrl->pkt_lock);
	list_splice_tail_init(&sat_cntrl->packet_list, &head);
	spin_unlock_irq(&sat_cntrl->pkt_lock);

	list_for_each_entry_safe(packet, tmp, &head, node) {
		hdr = packet->msg;
		pkt = SAT_TRE_OFFSET(packet->msg);
		list_del(&packet->node);

		if (MHI_SAT_ACTIVE(sat_cntrl)) {
			mhi_sat_process_cmds(sat_cntrl, hdr, pkt);
			mhi_sat_send_msg(sat_cntrl, SAT_MSG_ID_EVT, hdr->seq,
					 packet->msg,
					 SAT_MSG_SIZE(SAT_TRE_NUM_PKTS(
						      hdr->payload_size)));
		}
		kfree(packet);
	}
}

static void mhi_sat_connect_worker(struct work_struct *work)
{
	struct mhi_sat_cntrl *sat_cntrl =
		container_of(work, struct mhi_sat_cntrl, connect_work);
	struct mhi_sat_subsys *subsys = sat_cntrl->subsys;
	enum mhi_sat_state prev_state;
	struct sat_tre *pkt;
	void *msg;
	int ret;

	spin_lock_irq(&sat_cntrl->state_lock);
	if (!subsys->rpdev || sat_cntrl->max_devices != sat_cntrl->num_devices ||
	    !MHI_SAT_ALLOW_CONNECTION(sat_cntrl)) {
		spin_unlock_irq(&sat_cntrl->state_lock);
		return;
	}
	prev_state = sat_cntrl->state;
	sat_cntrl->state = SAT_RUNNING;
	spin_unlock_irq(&sat_cntrl->state_lock);

	msg = kzalloc(SAT_MSG_SIZE(3), GFP_KERNEL);
	if (!msg)
		goto error_connect;

	pkt = SAT_TRE_OFFSET(msg);

	/* #1 MHI_CFG HELLO event */
	pkt->ptr = MHI_TRE_EVT_CFG_PTR(sat_cntrl->base_addr);
	pkt->dword[0] = MHI_TRE_EVT_CFG_D0(sat_cntrl->er_base, sat_cntrl->num_er);
	pkt->dword[1] = MHI_TRE_EVT_CFG_D1;
	pkt++;

	/* #2 M0 event */
	pkt->ptr = MHI_TRE_EVT_MHI_STATE_PTR;
	pkt->dword[0] = MHI_TRE_EVT_MHI_STATE_D0(MHI_STATE_M0);
	pkt->dword[1] = MHI_TRE_EVT_MHI_STATE_D1;
	pkt++;

	/* #3 AMSS event */
	pkt->ptr = MHI_TRE_EVT_EE_PTR;
	pkt->dword[0] = MHI_TRE_EVT_EE_D0(MHI_EE_AMSS);
	pkt->dword[1] = MHI_TRE_EVT_EE_D1;

	ret = mhi_sat_send_msg(sat_cntrl, SAT_MSG_ID_EVT, SAT_RESERVED_SEQ_NUM,
			       msg, SAT_MSG_SIZE(3));
	kfree(msg);
	if (ret) {
		MHI_SAT_ERR("Failed to send hello packet: %d\n", ret);
		goto error_connect;
	}

	MHI_SAT_LOG("Sent HELLO (base=0x%llx er_base=%d num_er=%d)\n",
		    (u64)sat_cntrl->base_addr, sat_cntrl->er_base,
		    sat_cntrl->num_er);
	return;

error_connect:
	spin_lock_irq(&sat_cntrl->state_lock);
	if (MHI_SAT_ACTIVE(sat_cntrl))
		sat_cntrl->state = prev_state;
	spin_unlock_irq(&sat_cntrl->state_lock);
}

static void mhi_sat_process_events(struct mhi_sat_cntrl *sat_cntrl,
				   struct sat_header *hdr, struct sat_tre *pkt)
{
	int num_pkts = SAT_TRE_NUM_PKTS(hdr->payload_size), i;

	for (i = 0; i < num_pkts; i++, pkt++) {
		if (MHI_TRE_GET_TYPE(pkt) == MHI_PKT_TYPE_CMD_COMPLETION_EVENT) {
			if (hdr->reply_seq != sat_cntrl->last_cmd_seq)
				continue;
			sat_cntrl->last_cmd_ccs = MHI_TRE_GET_CCS(pkt);
			complete(&sat_cntrl->completion);
		}
	}
}

static int mhi_sat_rpmsg_cb(struct rpmsg_device *rpdev, void *data, int len,
			    void *priv, u32 src)
{
	struct mhi_sat_subsys *subsys = dev_get_drvdata(&rpdev->dev);
	struct sat_header *hdr = data;
	struct sat_tre *pkt = SAT_TRE_OFFSET(data);
	struct mhi_sat_cntrl *sat_cntrl;
	struct mhi_sat_packet *packet;
	unsigned long flags;

	if (!mhi_sat_isvalid_header(hdr, len)) {
		MHI_SUBSYS_LOG("Invalid header len=%d\n", len);
		return 0;
	}

	sat_cntrl = find_sat_cntrl_by_id(subsys, hdr->dev_id);
	if (!sat_cntrl) {
		MHI_SUBSYS_LOG("Message for unknown dev_id=0x%x\n", hdr->dev_id);
		return 0;
	}

	if (hdr->msg_id == SAT_MSG_ID_EVT) {
		mhi_sat_process_events(sat_cntrl, hdr, pkt);
		return 0;
	}

	if (unlikely(!MHI_SAT_ACTIVE(sat_cntrl))) {
		MHI_SAT_ERR("Message for inactive controller\n");
		return 0;
	}

	packet = kmalloc(sizeof(*packet) + len, GFP_ATOMIC);
	if (!packet)
		return 0;

	packet->cntrl = sat_cntrl;
	packet->msg = packet + 1;
	memcpy(packet->msg, data, len);

	spin_lock_irqsave(&sat_cntrl->pkt_lock, flags);
	list_add_tail(&packet->node, &sat_cntrl->packet_list);
	spin_unlock_irqrestore(&sat_cntrl->pkt_lock, flags);

	schedule_work(&sat_cntrl->process_work);
	return 0;
}

static void mhi_sat_rpmsg_remove(struct rpmsg_device *rpdev)
{
	struct mhi_sat_subsys *subsys = dev_get_drvdata(&rpdev->dev);
	struct mhi_sat_cntrl *sat_cntrl;
	struct mhi_sat_device *sat_dev;
	struct mhi_sat_map *map, *tmp;

	MHI_SUBSYS_LOG("RPMSG removed\n");

	mutex_lock(&subsys->cntrl_mutex);
	list_for_each_entry(sat_cntrl, &subsys->cntrl_list, node) {
		async_synchronize_cookie(sat_cntrl->error_cookie + 1);

		spin_lock_irq(&sat_cntrl->state_lock);
		if (MHI_SAT_IN_ERROR_STATE(sat_cntrl)) {
			sat_cntrl->state = SAT_DISABLED;
			spin_unlock_irq(&sat_cntrl->state_lock);
			continue;
		}
		sat_cntrl->state = SAT_DISCONNECTED;
		spin_unlock_irq(&sat_cntrl->state_lock);

		flush_work(&sat_cntrl->connect_work);
		flush_work(&sat_cntrl->process_work);

		mutex_lock(&sat_cntrl->list_mutex);
		list_for_each_entry(sat_dev, &sat_cntrl->dev_list, node) {
			if (sat_dev->chan_started) {
				mhi_unprepare_from_transfer(sat_dev->mhi_dev);
				sat_dev->chan_started = false;
			}
		}
		list_for_each_entry_safe(map, tmp, &sat_cntrl->addr_map_list, node) {
			dma_unmap_resource(sat_cntrl->mhi_cntrl->cntrl_dev,
					   map->dma_addr, map->len,
					   DMA_BIDIRECTIONAL, 0);
			list_del(&map->node);
			kfree(map);
		}
		mutex_unlock(&sat_cntrl->list_mutex);
	}
	subsys->rpdev = NULL;
	mutex_unlock(&subsys->cntrl_mutex);
}

static int mhi_sat_rpmsg_probe(struct rpmsg_device *rpdev)
{
	struct mhi_sat_subsys *subsys;
	struct mhi_sat_cntrl *sat_cntrl;
	const char *subsys_name = NULL;
	int ret;

	if (rpdev->dev.parent && rpdev->dev.parent->of_node)
		ret = of_property_read_string(rpdev->dev.parent->of_node,
					      "label", &subsys_name);
	else
		ret = -EINVAL;
	if (ret || !subsys_name)
		return -EINVAL;

	subsys = find_subsys_by_name(subsys_name);
	if (!subsys)
		return -ENODEV;

	mutex_lock(&subsys->cntrl_mutex);
	MHI_SUBSYS_LOG("Received RPMSG probe (label=%s)\n", subsys_name);
	dev_set_drvdata(&rpdev->dev, subsys);
	subsys->rpdev = rpdev;

	spin_lock_irq(&subsys->cntrl_lock);
	list_for_each_entry(sat_cntrl, &subsys->cntrl_list, node)
		schedule_work(&sat_cntrl->connect_work);
	spin_unlock_irq(&subsys->cntrl_lock);
	mutex_unlock(&subsys->cntrl_mutex);

	return 0;
}

static struct rpmsg_device_id mhi_sat_rpmsg_match_table[] = {
	{ .name = "mhi_sat" },
	{ },
};

static struct rpmsg_driver mhi_sat_rpmsg_driver = {
	.id_table = mhi_sat_rpmsg_match_table,
	.probe = mhi_sat_rpmsg_probe,
	.remove = mhi_sat_rpmsg_remove,
	.callback = mhi_sat_rpmsg_cb,
	.drv = {
		.name = "mhi,sat_rpmsg",
	},
};

static void mhi_sat_dev_status_cb(struct mhi_device *mhi_dev,
				  enum mhi_callback mhi_cb)
{
	struct mhi_sat_device *sat_dev = dev_get_drvdata(&mhi_dev->dev);
	struct mhi_sat_cntrl *sat_cntrl;
	struct mhi_sat_subsys *subsys;
	unsigned long flags;

	if (!sat_dev || mhi_cb != MHI_CB_FATAL_ERROR)
		return;

	sat_cntrl = sat_dev->cntrl;
	subsys = sat_cntrl->subsys;
	MHI_SAT_LOG("Device fatal error detected\n");

	spin_lock_irqsave(&sat_cntrl->state_lock, flags);
	if (MHI_SAT_ACTIVE(sat_cntrl)) {
		sat_cntrl->error_cookie = async_schedule(mhi_sat_error_worker,
							 sat_cntrl);
		sat_cntrl->state = SAT_FATAL_DETECT;
	} else {
		sat_cntrl->state = SAT_DISABLED;
	}
	spin_unlock_irqrestore(&sat_cntrl->state_lock, flags);
}

static void mhi_sat_dev_remove(struct mhi_device *mhi_dev)
{
	struct mhi_sat_device *sat_dev = dev_get_drvdata(&mhi_dev->dev);
	struct mhi_sat_cntrl *sat_cntrl;
	struct mhi_sat_subsys *subsys;
	struct mhi_sat_map *map, *tmp;
	bool send_sys_err = false;

	if (!sat_dev)
		return;

	sat_cntrl = sat_dev->cntrl;
	subsys = sat_cntrl->subsys;

	mutex_lock(&sat_cntrl->list_mutex);
	list_del(&sat_dev->node);
	mutex_unlock(&sat_cntrl->list_mutex);

	sat_cntrl->num_devices--;

	mutex_lock(&subsys->cntrl_mutex);
	async_synchronize_cookie(sat_cntrl->error_cookie + 1);

	spin_lock_irq(&sat_cntrl->state_lock);
	if (MHI_SAT_ALLOW_SYS_ERR(sat_cntrl))
		send_sys_err = true;
	sat_cntrl->state = SAT_ERROR;
	spin_unlock_irq(&sat_cntrl->state_lock);

	if (send_sys_err)
		mhi_sat_send_sys_err(sat_cntrl);

	if (sat_cntrl->num_devices) {
		mutex_unlock(&subsys->cntrl_mutex);
		return;
	}

	cancel_work_sync(&sat_cntrl->connect_work);
	cancel_work_sync(&sat_cntrl->process_work);

	mutex_lock(&sat_cntrl->list_mutex);
	list_for_each_entry_safe(map, tmp, &sat_cntrl->addr_map_list, node) {
		dma_unmap_resource(sat_cntrl->mhi_cntrl->cntrl_dev,
				   map->dma_addr, map->len,
				   DMA_BIDIRECTIONAL, 0);
		list_del(&map->node);
		kfree(map);
	}
	mutex_unlock(&sat_cntrl->list_mutex);

	spin_lock_irq(&subsys->cntrl_lock);
	list_del(&sat_cntrl->node);
	spin_unlock_irq(&subsys->cntrl_lock);

	mutex_destroy(&sat_cntrl->cmd_wait_mutex);
	mutex_destroy(&sat_cntrl->list_mutex);
	MHI_SAT_LOG("Satellite controller removed\n");
	kfree(sat_cntrl);
	mutex_unlock(&subsys->cntrl_mutex);
}

static int mhi_sat_dev_probe(struct mhi_device *mhi_dev,
			     const struct mhi_device_id *id)
{
	struct mhi_sat_device *sat_dev;
	struct mhi_sat_cntrl *sat_cntrl;
	struct mhi_sat_subsys *subsys = &mhi_sat_drv.subsys[id->driver_data];
	struct pci_dev *pdev = to_pci_dev(mhi_dev->mhi_cntrl->cntrl_dev);
	u32 dev_id = MHI_SAT_CREATE_DEVICE_ID(pdev->device,
					      pci_domain_nr(pdev->bus),
					      pdev->bus->number,
					      PCI_SLOT(pdev->devfn));
	int er_id = mhi_device_get_er_index(mhi_dev);

	if (er_id < 0)
		return er_id;

	sat_cntrl = find_sat_cntrl_by_id(subsys, dev_id);
	if (!sat_cntrl) {
		sat_cntrl = kzalloc(sizeof(*sat_cntrl), GFP_KERNEL);
		if (!sat_cntrl)
			return -ENOMEM;

		sat_cntrl->max_devices = 4; /* ADSP_0..ADSP_3 */
		sat_cntrl->dev_id = dev_id;
		sat_cntrl->base_addr = pci_resource_start(pdev, 0);
		sat_cntrl->er_base = er_id;
		sat_cntrl->er_max = er_id;
		sat_cntrl->mhi_cntrl = mhi_dev->mhi_cntrl;
		sat_cntrl->last_cmd_seq = SAT_RESERVED_SEQ_NUM;
		sat_cntrl->subsys = subsys;
		init_completion(&sat_cntrl->completion);
		mutex_init(&sat_cntrl->list_mutex);
		mutex_init(&sat_cntrl->cmd_wait_mutex);
		spin_lock_init(&sat_cntrl->pkt_lock);
		spin_lock_init(&sat_cntrl->state_lock);
		INIT_WORK(&sat_cntrl->connect_work, mhi_sat_connect_worker);
		INIT_WORK(&sat_cntrl->process_work, mhi_sat_process_worker);
		INIT_LIST_HEAD(&sat_cntrl->dev_list);
		INIT_LIST_HEAD(&sat_cntrl->addr_map_list);
		INIT_LIST_HEAD(&sat_cntrl->packet_list);

		mutex_lock(&subsys->cntrl_mutex);
		spin_lock_irq(&subsys->cntrl_lock);
		list_add(&sat_cntrl->node, &subsys->cntrl_list);
		spin_unlock_irq(&subsys->cntrl_lock);
		mutex_unlock(&subsys->cntrl_mutex);

		MHI_SAT_LOG("Controller allocated dev_id=0x%x base=0x%llx er=%d\n",
			    dev_id, (u64)sat_cntrl->base_addr, er_id);
	}

	sat_cntrl->er_base = min(sat_cntrl->er_base, er_id);
	sat_cntrl->er_max = max(sat_cntrl->er_max, er_id);

	sat_dev = devm_kzalloc(&mhi_dev->dev, sizeof(*sat_dev), GFP_KERNEL);
	if (!sat_dev)
		return -ENOMEM;

	sat_dev->mhi_dev = mhi_dev;
	sat_dev->cntrl = sat_cntrl;
	sat_dev->er_id = er_id;

	mutex_lock(&sat_cntrl->list_mutex);
	list_add(&sat_dev->node, &sat_cntrl->dev_list);
	mutex_unlock(&sat_cntrl->list_mutex);

	dev_set_drvdata(&mhi_dev->dev, sat_dev);
	sat_cntrl->num_devices++;

	MHI_SAT_LOG("Probed %s (ch=%d er=%d %d/%d)\n", mhi_dev->name,
		    mhi_dev->dl_chan_id, er_id,
		    sat_cntrl->num_devices, sat_cntrl->max_devices);

	if (sat_cntrl->num_devices == sat_cntrl->max_devices) {
		sat_cntrl->num_er = (sat_cntrl->er_max - sat_cntrl->er_base) + 1;
		WRITE_ONCE(mhi_sat_adsp_pcie_dev, mhi_dev->mhi_cntrl->cntrl_dev);
		MHI_SAT_LOG("All satellite channels probed!\n");
		schedule_work(&sat_cntrl->connect_work);
	}

	return 0;
}

static const struct mhi_device_id mhi_sat_dev_match_table[] = {
	{ .chan = "ADSP_0", .driver_data = SUBSYS_ADSP },
	{ .chan = "ADSP_1", .driver_data = SUBSYS_ADSP },
	{ .chan = "ADSP_2", .driver_data = SUBSYS_ADSP },
	{ .chan = "ADSP_3", .driver_data = SUBSYS_ADSP },
	{},
};
MODULE_DEVICE_TABLE(mhi, mhi_sat_dev_match_table);

static struct mhi_driver mhi_sat_dev_driver = {
	.id_table = mhi_sat_dev_match_table,
	.probe = mhi_sat_dev_probe,
	.remove = mhi_sat_dev_remove,
	.status_cb = mhi_sat_dev_status_cb,
	.driver = {
		.name = MHI_SAT_DRIVER_NAME,
	},
};

static int __init mhi_sat_init(void)
{
	struct mhi_sat_subsys *subsys;
	int i, ret;

	subsys = kcalloc(SUBSYS_MAX, sizeof(*subsys), GFP_KERNEL);
	if (!subsys)
		return -ENOMEM;

	mhi_sat_drv.subsys = subsys;
	mhi_sat_drv.num_subsys = SUBSYS_MAX;

	for (i = 0; i < mhi_sat_drv.num_subsys; i++, subsys++) {
		subsys->name = subsys_names[i];
		mutex_init(&subsys->cntrl_mutex);
		spin_lock_init(&subsys->cntrl_lock);
		INIT_LIST_HEAD(&subsys->cntrl_list);
	}

	ret = register_rpmsg_driver(&mhi_sat_rpmsg_driver);
	if (ret)
		goto err_free;

	ret = mhi_driver_register(&mhi_sat_dev_driver);
	if (ret)
		goto err_rpmsg;

	return 0;

err_rpmsg:
	unregister_rpmsg_driver(&mhi_sat_rpmsg_driver);
err_free:
	for (i = 0; i < mhi_sat_drv.num_subsys; i++)
		mutex_destroy(&mhi_sat_drv.subsys[i].cntrl_mutex);
	kfree(mhi_sat_drv.subsys);
	mhi_sat_drv.subsys = NULL;
	return ret;
}

module_init(mhi_sat_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm MHI Satellite Driver (ACK 6.18 port)");
