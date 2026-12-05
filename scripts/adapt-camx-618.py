#!/usr/bin/env python3
"""
Adapt Qualcomm Kona (SM8250) techpack/camera-dxo (Spectra 480 / CamX)
to Android Common Kernel 6.18 (Linux 6.18.65, LLVM/Clang).
"""
import os
import re
import sys

COMPAT_HEADERS = {
    "cam_compat_618.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _CAM_COMPAT_618_H
#define _CAM_COMPAT_618_H

#include <linux/version.h>
#include <linux/types.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/pinctrl/consumer.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/err.h>
#include <linux/timer.h>
#include <linux/debugfs.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/iommu.h>
#include <linux/clk.h>
#include <linux/io.h>
#include <media/v4l2-dev.h>

#ifndef CONFIG_SPECTRA_CAMERA
#define CONFIG_SPECTRA_CAMERA 1
#endif
#ifndef CONFIG_SPECTRA_ISP
#define CONFIG_SPECTRA_ISP 1
#endif
#ifndef CONFIG_SPECTRA_SENSOR
#define CONFIG_SPECTRA_SENSOR 1
#endif
#ifndef CONFIG_SPECTRA_ICP
#define CONFIG_SPECTRA_ICP 1
#endif
#ifndef CONFIG_SPECTRA_JPEG
#define CONFIG_SPECTRA_JPEG 1
#endif
#ifndef CONFIG_SPECTRA_FD
#define CONFIG_SPECTRA_FD 1
#endif
#ifndef CONFIG_SPECTRA_LRME
#define CONFIG_SPECTRA_LRME 1
#endif
#ifndef CONFIG_SPECTRA_CUSTOM
#define CONFIG_SPECTRA_CUSTOM 1
#endif

/* 4.19 -> 6.18 string/timer/V4L2/IO helpers */
#ifndef strlcpy
#define strlcpy strscpy
#endif

#ifndef kzfree
#define kzfree kfree_sensitive
#endif

static inline int of_fdt_get_ddrtype(void)
{
	return 8; /* LPDDR5 on SM8250 umi */
}

#ifndef del_timer_sync
#define del_timer_sync timer_delete_sync
#endif

#ifndef VFL_TYPE_GRABBER
#define VFL_TYPE_GRABBER VFL_TYPE_VIDEO
#endif

#ifndef writel_relaxed_no_log
#define writel_relaxed_no_log writel_relaxed
#endif
#ifndef readl_relaxed_no_log
#define readl_relaxed_no_log readl_relaxed
#endif

#ifndef ioremap_nocache
#define ioremap_nocache ioremap
#endif

#ifndef DMA_ATTR_DELAYED_UNMAP
#define DMA_ATTR_DELAYED_UNMAP 0
#endif

#ifndef IOMMU_PRIV
#define IOMMU_PRIV 0
#endif

/* 4.19 struct timeval & timespec */
#ifndef _CAM_COMPAT_TIMEVAL_DEFINED
#define _CAM_COMPAT_TIMEVAL_DEFINED
struct timeval {
	long tv_sec;
	long tv_usec;
};
#endif

#ifndef timespec
#define timespec timespec64
#endif

static inline void get_monotonic_boottime(struct timespec64 *ts)
{
	ktime_get_boottime_ts64(ts);
}
static inline void get_monotonic_boottime64(struct timespec64 *ts)
{
	ktime_get_boottime_ts64(ts);
}
static inline void getrawmonotonic(struct timespec64 *ts)
{
	ktime_get_raw_ts64(ts);
}
static inline void getnstimeofday(struct timespec64 *ts)
{
	ktime_get_real_ts64(ts);
}
static inline void getnstimeofday64(struct timespec64 *ts)
{
	ktime_get_real_ts64(ts);
}
static inline void do_gettimeofday(struct timeval *tv)
{
	struct timespec64 ts;
	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
}

/* 4.19 clk_set_flags */
#ifndef CLKFLAG_NORETAIN_PERIPH
#define CLKFLAG_NORETAIN_PERIPH 0
#define CLKFLAG_RETAIN_PERIPH   0
#define CLKFLAG_NORETAIN_MEM    0
#define CLKFLAG_RETAIN_MEM      0
#define CLKFLAG_NO_RATE_CACHE   0
#endif
static inline int cam_qcom_clk_set_flags(struct clk *clk, unsigned long flags)
{
	return 0;
}
#ifndef clk_set_flags
#define clk_set_flags cam_qcom_clk_set_flags
#endif

/* 4.19 debugfs_create_* returned struct dentry*, 6.18 returns void */
#define debugfs_create_bool(n, m, p, v) ({ (debugfs_create_bool)(n, m, p, v); (struct dentry *)1; })
#define debugfs_create_u32(n, m, p, v)  ({ (debugfs_create_u32)(n, m, p, v);  (struct dentry *)1; })
#define debugfs_create_u64(n, m, p, v)  ({ (debugfs_create_u64)(n, m, p, v);  (struct dentry *)1; })
#define debugfs_create_x32(n, m, p, v)  ({ (debugfs_create_x32)(n, m, p, v);  (struct dentry *)1; })
#define debugfs_create_x64(n, m, p, v)  ({ (debugfs_create_x64)(n, m, p, v);  (struct dentry *)1; })

/* 4.19 legacy struct gpio & of_gpio_count/of_get_gpio helpers removed in 6.3+ */
#ifndef GPIOF_DIR_OUT
#define GPIOF_DIR_OUT   (0 << 0)
#define GPIOF_DIR_IN    (1 << 0)
#define GPIOF_INIT_LOW  (0 << 1)
#define GPIOF_INIT_HIGH (1 << 1)
#define GPIOF_IN        (GPIOF_DIR_IN)
#define GPIOF_OUT_INIT_LOW  (GPIOF_DIR_OUT | GPIOF_INIT_LOW)
#define GPIOF_OUT_INIT_HIGH (GPIOF_DIR_OUT | GPIOF_INIT_HIGH)
#endif

struct gpio {
	unsigned int gpio;
	unsigned long flags;
	const char *label;
};

static inline int of_gpio_named_count(const struct device_node *np, const char *propname)
{
	int cnt = of_count_phandle_with_args(np, propname, "#gpio-cells");
	return cnt < 0 ? 0 : cnt;
}
static inline int of_gpio_count(const struct device_node *np)
{
	return of_gpio_named_count(np, "gpios");
}
static inline int of_get_gpio(const struct device_node *np, int index)
{
	return of_get_named_gpio(np, "gpios", index);
}
static inline int gpio_request_array(const struct gpio *array, size_t num)
{
	int i, err;
	for (i = 0; i < (int)num; i++) {
		err = gpio_request_one(array[i].gpio, array[i].flags, array[i].label);
		if (err) {
			while (--i >= 0)
				gpio_free(array[i].gpio);
			return err;
		}
	}
	return 0;
}
static inline void gpio_free_array(const struct gpio *array, size_t num)
{
	while (num--)
		gpio_free((array++)->gpio);
}

/* 4.19 QTI IOMMU helpers */
static inline int iommu_dma_enable_best_fit_algo(struct device *dev)
{
	return 0;
}
static inline int iommu_dma_reserve_iova(struct device *dev, dma_addr_t base, u64 size)
{
	return 0;
}

/* 4.19 dma_buf_kmap / kunmap removed in 5.x/6.x */
static inline void *dma_buf_kmap(struct dma_buf *dmabuf, unsigned long pg)
{
	return NULL;
}
static inline void dma_buf_kunmap(struct dma_buf *dmabuf, unsigned long pg, void *vaddr)
{
}

/* 4.19 -> 6.18: platform_get_resource_byname(IORESOURCE_IRQ) removed for DT devs */
static inline struct resource *cam_platform_get_irq_res_byname(
	struct platform_device *pdev, const char *name)
{
	int irq = platform_get_irq_byname(pdev, name);
	struct resource *res;
	if (irq < 0)
		return NULL;
	res = devm_kzalloc(&pdev->dev, sizeof(*res), GFP_KERNEL);
	if (!res)
		return NULL;
	res->start = irq;
	res->end = irq;
	res->flags = IORESOURCE_IRQ;
	res->name = name;
	return res;
}

/* 4.19 MSM_BUS_FAB_* */
#ifndef MSM_BUS_MASTER_CAMSS_TOP
#define MSM_BUS_MASTER_CAMSS_TOP 0
#endif

#endif /* _CAM_COMPAT_618_H */
""",
    "linux/clk/qcom.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_CLK_QCOM_H
#define _COMPAT_LINUX_CLK_QCOM_H
#include <linux/clk.h>
#endif
""",
    "linux/dma-contiguous.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_DMA_CONTIGUOUS_H
#define _COMPAT_LINUX_DMA_CONTIGUOUS_H
#include <linux/dma-map-ops.h>
#endif
""",
    "linux/dma-iommu.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_DMA_IOMMU_H
#define _COMPAT_LINUX_DMA_IOMMU_H
#include <linux/iommu.h>
#include <linux/dma-mapping.h>
#endif
""",
    "linux/ion.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_ION_H
#define _COMPAT_LINUX_ION_H
#include <linux/dma-buf.h>
#define ION_FLAG_CACHED         1
#define ION_FLAG_SECURE         (1 << 31)
#define ION_FLAG_CP_CAMERA      (1 << 20)
#define ION_FLAG_CP_CAMERA_PREVIEW (1 << 21)
#define ION_FLAG_CP_CDSP        (1 << 29)
#define ION_HEAP(bit)           (1U << (bit))
#define ION_SYSTEM_HEAP_ID      25
#define ION_SECURE_HEAP_ID      9
#define ION_SECURE_DISPLAY_HEAP_ID 10
#define ION_CAMERA_HEAP_ID      20
#define ION_QSECOM_HEAP_ID      7
#define ION_AUDIO_HEAP_ID       28
#endif
""",
    "linux/ion_kernel.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_ION_KERNEL_H
#define _COMPAT_LINUX_ION_KERNEL_H
#include <linux/ion.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
static inline struct dma_buf *ion_alloc(size_t len, unsigned int heap_id_mask,
					unsigned int flags)
{
	struct dma_heap *heap = NULL;
	struct dma_buf *buf;
	if (!(flags & ION_FLAG_CACHED))
		heap = dma_heap_find("system-uncached");
	if (!heap)
		heap = dma_heap_find("qcom,system");
	if (!heap)
		heap = dma_heap_find("system");
	if (!heap)
		return ERR_PTR(-ENODEV);
	buf = dma_heap_buffer_alloc(heap, len, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	return buf;
}
#endif
""",
    "linux/msm_ion.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_MSM_ION_H
#define _COMPAT_LINUX_MSM_ION_H
#include <linux/ion.h>
#include <linux/ion_kernel.h>
#endif
""",
    "linux/leds-qpnp-flash.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_LEDS_QPNP_FLASH_H
#define _COMPAT_LINUX_LEDS_QPNP_FLASH_H
#include <linux/leds.h>
static inline int qpnp_flash_led_prepare(struct led_trigger *trig, int options,
					 int *max_current)
{
	if (max_current)
		*max_current = 1000;
	return 0;
}
static inline int wled_flash_led_prepare(struct led_trigger *trig, int options,
					 int *max_current)
{
	if (max_current)
		*max_current = 1000;
	return 0;
}
#define ENABLE_REGULATOR         1
#define DISABLE_REGULATOR        2
#define QUERY_MAX_CURRENT        4
#define QUERY_MAX_AVAIL_CURRENT  4
#endif
""",
    "linux/msm-bus.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_MSM_BUS_H
#define _COMPAT_LINUX_MSM_BUS_H
#include <linux/types.h>
#include <linux/platform_device.h>
struct msm_bus_vectors {
	int src;
	int dst;
	uint64_t ab;
	uint64_t ib;
};
struct msm_bus_paths {
	int num_paths;
	struct msm_bus_vectors *vectors;
};
struct msm_bus_scale_pdata {
	struct msm_bus_paths *usecase;
	int num_usecases;
	const char *name;
	unsigned int active_only;
};
static inline struct msm_bus_scale_pdata *msm_bus_cl_get_pdata(struct platform_device *pdev)
{
	return NULL;
}
static inline struct msm_bus_scale_pdata *msm_bus_pdata_from_node(struct platform_device *pdev,
								  struct device_node *of_node)
{
	struct msm_bus_scale_pdata *pdata;
	struct msm_bus_paths *paths;
	struct msm_bus_vectors *vecs;
	bool dyn;
	int n_uc, i;

	if (!pdev)
		return NULL;
	dyn = of_node && of_property_read_bool(of_node, "qcom,msm-bus-vector-dyn-vote");
	n_uc = dyn ? 2 : 8;
	pdata = devm_kzalloc(&pdev->dev, sizeof(*pdata), GFP_KERNEL);
	paths = devm_kcalloc(&pdev->dev, n_uc, sizeof(*paths), GFP_KERNEL);
	vecs = devm_kcalloc(&pdev->dev, n_uc, sizeof(*vecs), GFP_KERNEL);
	if (!pdata || !paths || !vecs)
		return NULL;
	for (i = 0; i < n_uc; i++) {
		paths[i].num_paths = 1;
		paths[i].vectors = &vecs[i];
	}
	pdata->usecase = paths;
	pdata->num_usecases = n_uc;
	pdata->name = (of_node && of_node->name) ? of_node->name : "cam_bus";
	return pdata;
}
static inline uint32_t msm_bus_scale_register_client(struct msm_bus_scale_pdata *pdata)
{
	return 1;
}
static inline void msm_bus_scale_unregister_client(uint32_t cl) {}
static inline int msm_bus_scale_client_update_request(uint32_t cl, unsigned int index)
{
	return 0;
}
static inline int msm_bus_scale_update_bw(uint32_t cl, u64 ab, u64 ib)
{
	return 0;
}
#endif
""",
    "linux/msm_dma_iommu_mapping.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_MSM_DMA_IOMMU_MAPPING_H
#define _COMPAT_LINUX_MSM_DMA_IOMMU_MAPPING_H
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/iommu.h>
static inline int msm_dma_map_sg_attrs(struct device *dev, struct scatterlist *sg,
				       int nents, enum dma_data_direction dir,
				       struct dma_buf *dmabuf, unsigned long attrs)
{
	return dma_map_sg_attrs(dev, sg, nents, dir, attrs);
}
static inline void msm_dma_unmap_sg(struct device *dev, struct scatterlist *sg,
				    int nents, enum dma_data_direction dir,
				    struct dma_buf *dmabuf)
{
	dma_unmap_sg(dev, sg, nents, dir);
}
static inline int msm_dma_unmap_all_for_dev(struct device *dev)
{
	return 0;
}
#endif
""",
    "linux/slub_def.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_LINUX_SLUB_DEF_H
#define _COMPAT_LINUX_SLUB_DEF_H
#include <linux/slab.h>
#endif
""",
    "soc/qcom/cx_ipeak.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_SOC_QCOM_CX_IPEAK_H
#define _COMPAT_SOC_QCOM_CX_IPEAK_H
#include <linux/device.h>
struct cx_ipeak_client;
static inline struct cx_ipeak_client *cx_ipeak_register(struct device_node *np,
							const char *name)
{
	return NULL;
}
static inline void cx_ipeak_unregister(struct cx_ipeak_client *client) {}
static inline int cx_ipeak_update(struct cx_ipeak_client *client, bool vote)
{
	return 0;
}
static inline int cx_ipeak_passive_update(struct cx_ipeak_client *client, bool vote)
{
	return 0;
}
#endif
""",
    "soc/qcom/scm.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_SOC_QCOM_SCM_H
#define _COMPAT_SOC_QCOM_SCM_H
#include <linux/firmware/qcom/qcom_scm.h>
#ifndef SCM_SVC_MP
#define SCM_SVC_MP 0xC
#endif
#ifndef IOMMU_SECURE_CFG_V2
#define IOMMU_SECURE_CFG_V2 0x15
#endif
#ifndef SCM_VAL
#define SCM_VAL 0
#define SCM_RO  1
#define SCM_RW  2
#define SCM_BUFVAL 3
#define SCM_ARGS(num, ...) (num)
#define SCM_SIP_FNID(s, c) (((s) << 8) | (c))
#endif
struct scm_desc {
	u32 arginfo;
	u64 args[10];
	u64 ret[3];
};
static inline int scm_call2(u32 fn_id, struct scm_desc *desc)
{
	return 0;
}
static inline int scm_is_call_available(u32 svc_id, u32 cmd_id)
{
	return 0;
}
static inline u32 scm_io_read(phys_addr_t addr)
{
	u32 val = 0;
	qcom_scm_io_readl(addr, &val);
	return val;
}
static inline int scm_io_write(phys_addr_t addr, u32 val)
{
	return qcom_scm_io_writel(addr, val);
}
#endif
""",
    "synx_api.h": r"""/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _COMPAT_SYNX_API_H
#define _COMPAT_SYNX_API_H
#include <linux/types.h>
#define SYNX_STATE_ACTIVE           1
#define SYNX_STATE_SIGNALED_SUCCESS 2
#define SYNX_STATE_SIGNALED_ERROR   3
#define SYNX_FLAG_GLOBAL_FENCE      0x1
struct synx_callback_info {
	s32 h_synx;
	u32 status;
	void *data;
};
typedef void (*synx_callback)(s32 h_synx, int status, void *data);
struct synx_register_params {
	const char *name;
	struct synx_register_ops *ops;
};
static inline int synx_create(s32 *h_synx, const char *name) { return -ENODEV; }
static inline int synx_release(s32 h_synx) { return 0; }
static inline int synx_signal(s32 h_synx, u32 status) { return 0; }
static inline int synx_merge(s32 *h_synxs, u32 num_objs, s32 *h_synx_merged) { return -ENODEV; }
static inline int synx_register_callback(s32 h_synx, void *userdata, synx_callback cb) { return -ENODEV; }
static inline int synx_deregister_callback(s32 h_synx, void *userdata, synx_callback cb) { return 0; }
static inline int synx_get_status(s32 h_synx) { return 0; }
#endif
""",
}

TOP_MAKEFILE = r"""# SPDX-License-Identifier: GPL-2.0-only
CAMX_ROOT := $(srctree)/drivers/media/platform/qcom/camx

subdir-ccflags-y += \
	-I$(CAMX_ROOT)/compat_include \
	-I$(CAMX_ROOT)/include/uapi \
	-I$(CAMX_ROOT)/include \
	-include $(CAMX_ROOT)/compat_include/cam_compat_618.h \
	-Wno-unused-function -Wno-unused-variable -Wno-missing-prototypes \
	-Wno-declaration-after-statement -Wno-implicit-fallthrough \
	-Wno-format -Wno-pointer-sign -Wno-enum-conversion \
	-Wno-parentheses-equality -Wno-tautological-compare \
	-Wno-sometimes-uninitialized -Wno-uninitialized \
	-fno-sanitize=bounds,array-bounds,local-bounds -fstrict-flex-arrays=0

obj-y += drivers/
"""


def fix_iommu_map_calls(src: str) -> str:
    """Add GFP_KERNEL 6th arg to 5-arg iommu_map / iommu_map_sg calls."""
    out = []
    i = 0
    pat = re.compile(r"\biommu_map(?:_sg)?\s*\(")
    while True:
        m = pat.search(src, i)
        if not m:
            out.append(src[i:])
            break
        out.append(src[i : m.end()])
        j = m.end()
        depth = 1
        commas = 0
        while j < len(src) and depth > 0:
            ch = src[j]
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    break
            elif ch == "," and depth == 1:
                commas += 1
            j += 1
        args = src[m.end() : j]
        if commas == 4 and "GFP_" not in args:
            out.append(args + ", GFP_KERNEL)")
        else:
            out.append(args + ")")
        i = j + 1
    return "".join(out)


def convert_remove_fn_in_text(src: str, fn: str, arg_type: str) -> str:
    """Convert int/int32_t fn(struct <arg_type> *...) { ... } to void."""
    pat = re.compile(
        r"((?:static\s+)?)\b(?:int|int32_t)\s+("
        + re.escape(fn)
        + r"\s*\(\s*struct\s+"
        + re.escape(arg_type)
        + r"\s*\*[a-zA-Z0-9_]+\s*\)\s*\{)"
    )
    m = pat.search(src)
    if not m:
        return src
    start = m.start()
    brace_start = m.end() - 1
    depth = 0
    end = brace_start
    for i in range(brace_start, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                end = i + 1
                break
    body = src[brace_start:end]
    body_new = re.sub(r"\breturn\s+[^;]+;", "return;", body)
    header_new = m.group(1) + "void " + m.group(2)
    return src[:start] + header_new[:-1] + body_new + src[end:]


def convert_i2c_probe_in_text(src: str, fn: str) -> str:
    """Convert 2-arg i2c_driver .probe(client, id) to 1-arg .probe(client) for Linux 6.3+."""
    pat = re.compile(
        r"((?:static\s+)?\b(?:int|int32_t)\s+"
        + re.escape(fn)
        + r"\s*\(\s*struct\s+i2c_client\s*\*[a-zA-Z0-9_]+)\s*,\s*const\s+struct\s+i2c_device_id\s*\*[a-zA-Z0-9_]+\s*(\)\s*\{)"
    )
    m = pat.search(src)
    if not m:
        return src
    # Check if the 2nd param name is used inside body? Usually only `id` or unused; define dummy local if needed
    id_m = re.search(
        re.escape(fn) + r"\s*\([^,]+,\s*const\s+struct\s+i2c_device_id\s*\*([a-zA-Z0-9_]+)",
        src[m.start() : m.end()],
    )
    id_name = id_m.group(1) if id_m else "id"
    repl = (
        m.group(1)
        + m.group(2)
        + f"\n\tconst struct i2c_device_id *{id_name} = i2c_client_get_device_id(client);\n"
    )
    # Grab exact client parameter name
    cl_m = re.search(r"struct\s+i2c_client\s*\*([a-zA-Z0-9_]+)", m.group(1))
    cl_name = cl_m.group(1) if cl_m else "client"
    repl = (
        m.group(1)
        + m.group(2)
        + f"\n\tconst struct i2c_device_id *{id_name} = i2c_client_get_device_id({cl_name});\n\t(void){id_name};\n"
    )
    return src[: m.start()] + repl + src[m.end() :]


def convert_driver_callbacks(src: str) -> str:
    """Convert platform/i2c/spi .remove and i2c .probe callbacks for Linux 6.18."""
    # Find all .remove = fn
    for fn in set(re.findall(r"\.remove\s*=\s*([a-zA-Z0-9_]+)\s*,", src)):
        for arg_t in ("platform_device", "i2c_client", "spi_device"):
            src = convert_remove_fn_in_text(src, fn, arg_t)
    # Find i2c_driver blocks and convert their .probe
    for m in re.finditer(r"struct\s+i2c_driver\s+[a-zA-Z0-9_]+\s*=\s*\{([^}]+)\}", src, re.DOTALL):
        pm = re.search(r"\.probe\s*=\s*([a-zA-Z0-9_]+)\s*,", m.group(1))
        if pm:
            src = convert_i2c_probe_in_text(src, pm.group(1))
    return src


def adapt_camx(camx_dir: str):
    compat_dir = os.path.join(camx_dir, "compat_include")
    for rel, content in COMPAT_HEADERS.items():
        path = os.path.join(compat_dir, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(content)

    with open(os.path.join(camx_dir, "Makefile"), "w") as f:
        f.write(TOP_MAKEFILE)

    # First pass: collect cross-file .remove function names (e.g. cam_ife_csid_remove, cam_vfe_remove)
    cross_remove_fns = set()
    for root, _, files in os.walk(os.path.join(camx_dir, "drivers")):
        for fn in files:
            if fn.endswith(".c"):
                with open(os.path.join(root, fn), "r", errors="replace") as f:
                    s = f.read()
                cross_remove_fns.update(re.findall(r"\.remove\s*=\s*([a-zA-Z0-9_]+)\s*,", s))

    for root, _, files in os.walk(os.path.join(camx_dir, "drivers")):
        for fn in files:
            p = os.path.join(root, fn)
            if fn in ("Makefile", "Kbuild"):
                with open(p, "r") as f:
                    s = f.read()
                s2 = s.replace("techpack/camera/", "drivers/media/platform/qcom/camx/")
                for cfg in (
                    "CONFIG_SPECTRA_CAMERA", "CONFIG_SPECTRA_ISP", "CONFIG_SPECTRA_SENSOR",
                    "CONFIG_SPECTRA_ICP", "CONFIG_SPECTRA_JPEG", "CONFIG_SPECTRA_FD",
                    "CONFIG_SPECTRA_LRME", "CONFIG_SPECTRA_CUSTOM",
                ):
                    s2 = s2.replace(f"$({cfg})", "y")
                if s2 != s:
                    with open(p, "w") as f:
                        f.write(s2)
            elif fn.endswith((".c", ".h")):
                with open(p, "r", errors="replace") as f:
                    s = f.read()
                s2 = s
                s2 = s2.replace("../../techpack/camera/", "../../drivers/media/platform/qcom/camx/")
                if fn == "cam_trace.h":
                    s2 = re.sub(r"__assign_str\s*\(\s*([^,()]+)\s*,\s*[^)]+\)", r"__assign_str(\1)", s2)
                if fn == "cam_req_mgr_dev.c":
                    s2 = s2.replace("g_cam_req_mgr_timer_cachep->name", '"crm_timer"')
                    s2 = s2.replace("MODULE_DEVICE_TABLE(of, cam_dt_match);", "MODULE_DEVICE_TABLE(of, cam_req_mgr_dt_match);")
                    s2 = s2.replace(
                        "g_dev.video->vfl_type = VFL_TYPE_GRABBER;",
                        "g_dev.video->vfl_type = VFL_TYPE_GRABBER;\n\tg_dev.video->device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;",
                    )
                if fn == "cam_sync.c":
                    s2 = s2.replace(
                        "sync_dev->vdev->vfl_type  = VFL_TYPE_GRABBER;",
                        "sync_dev->vdev->vfl_type  = VFL_TYPE_GRABBER;\n\tsync_dev->vdev->device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;",
                    )
                if fn == "cam_req_mgr_util.c":
                    s2 = s2.replace("static hdl_count = 0;", "static int hdl_count = 0;")
                if fn == "cam_smmu_api.c":
                    s2 = fix_iommu_map_calls(s2)
                if fn == "cam_soc_util.c":
                    s2 = "#include <linux/pm_runtime.h>\n" + s2
                    s2 = re.sub(
                        r"platform_get_resource_byname\s*\(\s*soc_info->pdev\s*,\s*IORESOURCE_IRQ\s*,\s*soc_info->irq_name\s*\)",
                        "cam_platform_get_irq_res_byname(soc_info->pdev, soc_info->irq_name)",
                        s2,
                    )
                    s2 = s2.replace(
                        "\tif (soc_info->clk_control_enable)\n\t\tcam_soc_util_create_clk_lvl_debugfs(soc_info);\n\n\treturn rc;",
                        "\tif (soc_info->clk_control_enable)\n\t\tcam_soc_util_create_clk_lvl_debugfs(soc_info);\n\n\tif (soc_info->dev && soc_info->dev->pm_domain && !pm_runtime_enabled(soc_info->dev))\n\t\tpm_runtime_enable(soc_info->dev);\n\n\treturn rc;",
                    )
                    s2 = s2.replace(
                        "\trc = cam_soc_util_regulator_enable_default(soc_info);",
                        "\tif (soc_info->dev && soc_info->dev->pm_domain && pm_runtime_enabled(soc_info->dev))\n\t\tpm_runtime_resume_and_get(soc_info->dev);\n\n\trc = cam_soc_util_regulator_enable_default(soc_info);",
                    )
                    s2 = s2.replace(
                        "\tcam_soc_util_regulator_disable_default(soc_info);",
                        "\tcam_soc_util_regulator_disable_default(soc_info);\n\tif (soc_info->dev && soc_info->dev->pm_domain && pm_runtime_enabled(soc_info->dev))\n\t\tpm_runtime_put_sync(soc_info->dev);",
                    )
                if fn == "cam_sensor_util.c":
                    s2 = "#include <linux/pm_runtime.h>\n" + s2
                    s2 = s2.replace(
                        '\tgpio_num_info = ctrl->gpio_num_info;\n\tnum_vreg = soc_info->num_rgltr;',
                        '\tif (soc_info->dev && soc_info->dev->pm_domain) {\n'
                        '\t\tif (!pm_runtime_enabled(soc_info->dev))\n'
                        '\t\t\tpm_runtime_enable(soc_info->dev);\n'
                        '\t\tpm_runtime_resume_and_get(soc_info->dev);\n'
                        '\t}\n'
                        '\tgpio_num_info = ctrl->gpio_num_info;\n\tnum_vreg = soc_info->num_rgltr;',
                        1,
                    )
                    s2 = s2.replace(
                        '\tcam_sensor_util_request_gpio_table(soc_info, 0);\n\n\treturn 0;',
                        '\tcam_sensor_util_request_gpio_table(soc_info, 0);\n'
                        '\tif (soc_info->dev && soc_info->dev->pm_domain && pm_runtime_enabled(soc_info->dev))\n'
                        '\t\tpm_runtime_put_sync(soc_info->dev);\n\n\treturn 0;',
                    )
                if fn == "cam_res_mgr.c":
                    s2 = s2.replace(
                        '#include "cam_res_mgr_private.h"\n',
                        '#include "cam_res_mgr_private.h"\n'
                        'static atomic_t cam_gpio_refcnt[1024];\n'
                        'static int cam_safe_gpio_request_one(unsigned int gpio, unsigned long flags, const char *label)\n'
                        '{\n'
                        '\tint rc;\n'
                        '\tif (!gpio_is_valid(gpio) || gpio >= ARRAY_SIZE(cam_gpio_refcnt))\n'
                        '\t\treturn -EINVAL;\n'
                        '\tif (atomic_inc_return(&cam_gpio_refcnt[gpio]) > 1)\n'
                        '\t\treturn 0;\n'
                        '\trc = gpio_request_one(gpio, flags, label);\n'
                        '\tif (rc)\n'
                        '\t\tatomic_dec(&cam_gpio_refcnt[gpio]);\n'
                        '\treturn rc;\n'
                        '}\n'
                        'static void cam_safe_gpio_free(unsigned int gpio)\n'
                        '{\n'
                        '\tif (!gpio_is_valid(gpio) || gpio >= ARRAY_SIZE(cam_gpio_refcnt))\n'
                        '\t\treturn;\n'
                        '\tif (atomic_dec_if_positive(&cam_gpio_refcnt[gpio]) == 0)\n'
                        '\t\tgpio_free(gpio);\n'
                        '}\n',
                    )
                    s2 = s2.replace(
                        "\tstruct cam_gpio_res *gpio_res = NULL;\n\n\tmutex_lock(&cam_res->gpio_res_lock);",
                        "\tstruct cam_gpio_res *gpio_res = NULL;\n\n\tif (!cam_res)\n\t\treturn -ENODEV;\n\tmutex_lock(&cam_res->gpio_res_lock);",
                    )
                    s2 = s2.replace(
                        "\t\trc = gpio_request_one(gpio, flags, label);\n\t\tif (rc) {\n\t\t\tCAM_ERR(CAM_RES, \"gpio %d:%s request fails\",\n\t\t\t\tgpio, label);\n\t\t\treturn rc;\n\t\t}",
                        "\t\trc = cam_safe_gpio_request_one(gpio, flags, label);\n\t\tif (rc) {\n\t\t\tCAM_ERR(CAM_RES, \"gpio %d:%s request fails\",\n\t\t\t\tgpio, label);\n\t\t\tmutex_unlock(&cam_res->gpio_res_lock);\n\t\t\treturn rc;\n\t\t}",
                    )
                    s2 = s2.replace(
                        "\tif (need_free)\n\t\tgpio_free(gpio);",
                        "\tif (need_free)\n\t\tcam_safe_gpio_free(gpio);",
                    )
                if fn == "cam_smmu_api.c":
                    # Linux 6.18 dma_buf_map_attachment coalesces table->nents to 1 via iommu_dma_map_sg,
                    # whereas iommu_map_sg iterates sg->length over physical entries (table->orig_nents).
                    s2 = s2.replace(
                        "secheap_buf->table->sgl,\n\t\tsecheap_buf->table->nents,",
                        "secheap_buf->table->sgl,\n\t\tsecheap_buf->table->orig_nents,",
                    )
                    s2 = s2.replace(
                        "iommu_map_sg(domain, iova, table->sgl, table->nents,",
                        "iommu_map_sg(domain, iova, table->sgl, table->orig_nents,",
                    )
                    s2 = s2.replace(
                        "table->sgl,\n\t\ttable->nents,\n\t\tiommu_dir,",
                        "table->sgl,\n\t\ttable->orig_nents,\n\t\tiommu_dir,",
                    )
                if fn == "cam_flash_dev.c":
                    s2 = s2.replace(
                        '\t\tCAM_DBG(CAM_FLASH, "CAM_QUERY_CAP");\n\t\tflash_cap.slot_info = fctrl->soc_info.index;',
                        '\t\tflash_cap.slot_info = fctrl->soc_info.index;\n\t\tCAM_INFO(CAM_FLASH, "CAM_QUERY_CAP slot=%u flash=%u/%u dur=%u torch=%u/%u", flash_cap.slot_info, soc_private->flash_max_current[0], soc_private->flash_max_current[1], soc_private->flash_max_duration[0], soc_private->torch_max_current[0], soc_private->torch_max_current[1]);',
                    )
                if fn == "cam_icp_hw_mgr.c":
                    # Signed path_index can be negative when path_data_type < CAM_AXI_PATH_DATA_IPE_START_OFFSET,
                    # bypassing `path_index >= MAX` and triggering Linux 6.18 UBSAN_BOUNDS trap.
                    s2 = s2.replace(
                        "if (path_index >= CAM_ICP_MAX_PER_PATH_VOTES) {",
                        "if (path_index < 0 || path_index >= CAM_ICP_MAX_PER_PATH_VOTES) {",
                    )
                if fn == "cam_ois_core.c":
                    s2 = s2.replace(
                        "\ti2c_reg_setting.addr_type = o_ctrl->opcode.fw_addr_type;",
                        "\ti2c_reg_setting.addr_type = (o_ctrl->opcode.fw_addr_type > CAMERA_SENSOR_I2C_TYPE_INVALID && o_ctrl->opcode.fw_addr_type < CAMERA_SENSOR_I2C_TYPE_MAX) ? o_ctrl->opcode.fw_addr_type : CAMERA_SENSOR_I2C_TYPE_WORD;",
                    )
                    s2 = s2.replace(
                        '\trc = request_firmware(&fw, fw_name_prog, dev);',
                        '\tCAM_INFO(CAM_OIS, "OIS FW download: name=%s fw_addr_type=%u prog=0x%x coeff=0x%x inc=%u indata=%u", o_ctrl->ois_name, o_ctrl->opcode.fw_addr_type, o_ctrl->opcode.prog, o_ctrl->opcode.coeff, o_ctrl->opcode.is_addr_increase, o_ctrl->opcode.is_addr_indata);\n\trc = request_firmware(&fw, fw_name_prog, dev);',
                        1,
                    )
                    s2 = s2.replace(
                        "pwr_dwn:\n\tcam_ois_power_down(o_ctrl);\n\treturn rc;",
                        "pwr_dwn:\n\tcam_ois_power_down(o_ctrl);\n\to_ctrl->cam_ois_state = CAM_OIS_ACQUIRE;\n\treturn rc;",
                    )
                if fn == "cam_cpas_soc.c":
                    s2 = s2.replace(
                        "int cam_cpas_node_tree_cleanup(struct cam_cpas *cpas_core,\n\tstruct cam_cpas_private_soc *soc_private)\n{",
                        "int cam_cpas_node_tree_cleanup(struct cam_cpas *cpas_core,\n\tstruct cam_cpas_private_soc *soc_private)\n{\n\tif (!cpas_core || !soc_private)\n\t\treturn 0;",
                    )
                if fn == "cam_cci_dev.c":
                    s2 = s2.replace(
                        '\t\tCAM_ERR(CAM_CCI, "CPAS registration failed");\n\t\tgoto cci_no_resource;',
                        '\t\tCAM_ERR(CAM_CCI, "CPAS registration failed");\n\t\tcam_unregister_subdev(&(new_cci_dev->v4l2_dev_str));\n\t\tgoto cci_no_resource;',
                    )
                if fn == "cam_csiphy_dev.c":
                    s2 = s2.replace(
                        '\t\tCAM_ERR(CAM_CSIPHY, "CPAS registration failed rc: %d", rc);\n\t\tgoto csiphy_no_resource;',
                        '\t\tCAM_ERR(CAM_CSIPHY, "CPAS registration failed rc: %d", rc);\n\t\tcam_unregister_subdev(&(new_csiphy_dev->v4l2_dev_str));\n\t\tgoto csiphy_no_resource;',
                    )
                if fn == "cam_mem_mgr.c":
                    s2 = re.sub(
                        r"static int cam_mem_util_map_cpu_va\(struct dma_buf \*dmabuf,\s*uintptr_t \*vaddr,\s*size_t \*len\)\s*\{.*?\n\}\nstatic int cam_mem_util_unmap_cpu_va\(struct dma_buf \*dmabuf,\s*uint64_t vaddr\)\s*\{.*?\n\}",
                        r"""static int cam_mem_util_map_cpu_va(struct dma_buf *dmabuf,
	uintptr_t *vaddr,
	size_t *len)
{
	struct iosys_map map = IOSYS_MAP_INIT_VADDR(NULL);
	int rc;

	rc = dma_buf_begin_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
	if (rc) {
		CAM_ERR(CAM_MEM, "dma begin access failed rc=%d", rc);
		return rc;
	}

	rc = dma_buf_vmap_unlocked(dmabuf, &map);
	if (rc || iosys_map_is_null(&map)) {
		CAM_ERR(CAM_MEM, "kernel map fail rc=%d", rc);
		*vaddr = 0;
		*len = 0;
		dma_buf_end_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
		return rc ? rc : -ENOSPC;
	}

	*vaddr = (uintptr_t)map.vaddr;
	*len = dmabuf->size;
	get_dma_buf(dmabuf);
	return 0;
}

static int cam_mem_util_unmap_cpu_va(struct dma_buf *dmabuf,
	uint64_t vaddr)
{
	struct iosys_map map = IOSYS_MAP_INIT_VADDR((void *)(uintptr_t)vaddr);
	int rc = 0;

	if (!dmabuf || !vaddr) {
		CAM_ERR(CAM_MEM, "Invalid input args %pK %llX", dmabuf, vaddr);
		return -EINVAL;
	}

	dma_buf_vunmap_unlocked(dmabuf, &map);

	rc = dma_buf_end_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
	if (rc) {
		CAM_ERR(CAM_MEM, "Failed in end cpu access, dmabuf=%pK",
			dmabuf);
	}

	dma_buf_put(dmabuf);
	return rc;
}""",
                        s2,
                        count=1,
                        flags=re.DOTALL,
                    )
                # Linux 6.18 modpost rejects EXPORT_SYMBOL on static (local) symbols
                s2 = re.sub(
                    r"^\s*EXPORT_SYMBOL(?:_GPL)?\s*\(\s*(?:cam_ipe_hw_info|cam_bps_hw_info|cam_jpeg_dma_hw_info)\s*\)\s*;\s*$",
                    "",
                    s2,
                    flags=re.MULTILINE,
                )
                # ACK 6.18 system dma_heap does not implement .get_flags, so dma_buf_get_flags()
                # always leaves dmabuf_flag=0 and cam_mem_mgr_cache_ops() skips all cache
                # clean/invalidate ops (corrupting small HW JPEG buffers that fit in L3 cache).
                if fn == "cam_mem_mgr.c" and "ACK618_CACHE_OPS_FIX" not in s2:
                    s2 = s2.replace(
                        """\trc = dma_buf_get_flags(tbl.bufq[idx].dma_buf, &dmabuf_flag);
\tif (rc) {
\t\tCAM_ERR(CAM_MEM, "cache get flags failed %d", rc);
\t\tgoto end;
\t}

\tif (dmabuf_flag & ION_FLAG_CACHED) {
\t\tswitch (cmd->mem_cache_ops) {
\t\tcase CAM_MEM_CLEAN_CACHE:
\t\t\tcache_dir = DMA_TO_DEVICE;
\t\t\tbreak;
\t\tcase CAM_MEM_INV_CACHE:
\t\t\tcache_dir = DMA_FROM_DEVICE;
\t\t\tbreak;
\t\tcase CAM_MEM_CLEAN_INV_CACHE:
\t\t\tcache_dir = DMA_BIDIRECTIONAL;
\t\t\tbreak;
\t\tdefault:
\t\t\tCAM_ERR(CAM_MEM,
\t\t\t\t"invalid cache ops :%d", cmd->mem_cache_ops);
\t\t\trc = -EINVAL;
\t\t\tgoto end;
\t\t}
\t} else {
\t\tCAM_DBG(CAM_MEM, "BUF is not cached");
\t\tgoto end;
\t}

\trc = dma_buf_begin_cpu_access(tbl.bufq[idx].dma_buf,
\t\t(cmd->mem_cache_ops == CAM_MEM_CLEAN_INV_CACHE) ?
\t\tDMA_BIDIRECTIONAL : DMA_TO_DEVICE);
\tif (rc) {
\t\tCAM_ERR(CAM_MEM, "dma begin access failed rc=%d", rc);
\t\tgoto end;
\t}

\trc = dma_buf_end_cpu_access(tbl.bufq[idx].dma_buf,
\t\tcache_dir);""",
                        """\t/* ACK618_CACHE_OPS_FIX: system dma-heap has no .get_flags; sync directly */
\t(void)dmabuf_flag;
\tswitch (cmd->mem_cache_ops) {
\tcase CAM_MEM_CLEAN_CACHE:
\t\tcache_dir = DMA_TO_DEVICE;
\t\trc = dma_buf_end_cpu_access(tbl.bufq[idx].dma_buf, cache_dir);
\t\tbreak;
\tcase CAM_MEM_INV_CACHE:
\t\tcache_dir = DMA_FROM_DEVICE;
\t\trc = dma_buf_begin_cpu_access(tbl.bufq[idx].dma_buf, cache_dir);
\t\tbreak;
\tcase CAM_MEM_CLEAN_INV_CACHE:
\t\tcache_dir = DMA_BIDIRECTIONAL;
\t\trc = dma_buf_begin_cpu_access(tbl.bufq[idx].dma_buf, cache_dir);
\t\tif (!rc)
\t\t\trc = dma_buf_end_cpu_access(tbl.bufq[idx].dma_buf, cache_dir);
\t\tbreak;
\tdefault:
\t\tCAM_ERR(CAM_MEM, "invalid cache ops :%d", cmd->mem_cache_ops);
\t\trc = -EINVAL;
\t\tgoto end;
\t}""",
                    )
                # Give camera EEPROMs (especially GT24P64B on cci1/master 1 for ov13b10)
                # time to finish POR after cam_vio enable and retry transient cold-boot NACKs.
                if fn == "cam_eeprom_core.c" and "cam_eeprom_read_memory retry" not in s2:
                    s2 = s2.replace(
                        """\t\te_ctrl->cam_eeprom_state = CAM_EEPROM_CONFIG;
\t\trc = cam_eeprom_read_memory(e_ctrl, &e_ctrl->cal_data);
\t\tif (rc) {
\t\t\tCAM_ERR(CAM_EEPROM,
\t\t\t\t"read_eeprom_memory failed");
\t\t\tgoto power_down;
\t\t}""",
                        """\t\te_ctrl->cam_eeprom_state = CAM_EEPROM_CONFIG;
\t\t/* cam_eeprom_read_memory retry: allow EEPROM POR after cam_vio ramp */
\t\tusleep_range(5000, 6000);
\t\t{
\t\t\tint retry;

\t\t\tfor (retry = 0; retry < 3; retry++) {
\t\t\t\trc = cam_eeprom_read_memory(e_ctrl, &e_ctrl->cal_data);
\t\t\t\tif (!rc)
\t\t\t\t\tbreak;
\t\t\t\tusleep_range(5000, 6000);
\t\t\t}
\t\t}
\t\tif (rc) {
\t\t\tCAM_ERR(CAM_EEPROM,
\t\t\t\t"read_eeprom_memory failed");
\t\t\tgoto power_down;
\t\t}""",
                    )
                if fn.endswith(".c"):
                    s2 = convert_driver_callbacks(s2)
                    for rfn in cross_remove_fns:
                        if rfn in s2:
                            s2 = convert_remove_fn_in_text(s2, rfn, "platform_device")
                elif fn.endswith(".h"):
                    for rfn in cross_remove_fns:
                        if rfn in s2:
                            s2 = re.sub(
                                r"\b(?:int|int32_t)\s+(" + re.escape(rfn) + r"\s*\(\s*struct\s+platform_device\s*\*[a-zA-Z0-9_]+\s*\)\s*;)",
                                r"void \1",
                                s2,
                            )
                if s2 != s:
                    with open(p, "w") as f:
                        f.write(s2)

    print(f"Adapted {camx_dir}: pass 3 complete")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <path/to/camx>")
        sys.exit(1)
    adapt_camx(sys.argv[1])
