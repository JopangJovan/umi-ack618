// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal Android 4.19 /dev/ion compatibility shim for ACK 6.18.
 * Allocates physically contiguous DMA-coherent memory and exports it as a
 * standard dma_buf fd so legacy API-30 Qualcomm userspace (qseecomd,
 * libQSEEComAPI.so, etc.) works without the deprecated ION framework.
 */
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#define ION_IOC_MAGIC 'I'

struct ion_allocation_data {
	__u64 len;
	__u32 heap_id_mask;
	__u32 flags;
	__u32 fd;
	__u32 unused;
};

#define MAX_HEAP_NAME 32

struct ion_heap_data {
	char name[MAX_HEAP_NAME];
	__u32 type;
	__u32 heap_id;
	__u32 reserved0;
	__u32 reserved1;
	__u32 reserved2;
};

struct ion_heap_query {
	__u32 cnt;
	__u32 reserved0;
	__u64 heaps;
	__u32 reserved1;
	__u32 reserved2;
};

#define ION_IOC_ALLOC      _IOWR(ION_IOC_MAGIC, 0, struct ion_allocation_data)
#define ION_IOC_HEAP_QUERY _IOWR(ION_IOC_MAGIC, 8, struct ion_heap_query)

struct ion_compat_buf {
	struct device *dev;
	void *vaddr;
	dma_addr_t daddr;
	size_t size;
};

static struct device *ion_compat_dev;

static struct sg_table *ion_compat_map_dma_buf(struct dma_buf_attachment *att,
					       enum dma_data_direction dir)
{
	struct ion_compat_buf *buf = att->dmabuf->priv;
	struct sg_table *sgt;
	int ret;

	sgt = kzalloc(sizeof(*sgt), GFP_KERNEL);
	if (!sgt)
		return ERR_PTR(-ENOMEM);

	ret = dma_get_sgtable(buf->dev, sgt, buf->vaddr, buf->daddr, buf->size);
	if (ret) {
		kfree(sgt);
		return ERR_PTR(ret);
	}

	sg_dma_address(sgt->sgl) = buf->daddr;
	sg_dma_len(sgt->sgl) = buf->size;
	return sgt;
}

static void ion_compat_unmap_dma_buf(struct dma_buf_attachment *att,
				     struct sg_table *sgt,
				     enum dma_data_direction dir)
{
	sg_free_table(sgt);
	kfree(sgt);
}

static void ion_compat_release(struct dma_buf *dmabuf)
{
	struct ion_compat_buf *buf = dmabuf->priv;

	dma_free_coherent(buf->dev, buf->size, buf->vaddr, buf->daddr);
	kfree(buf);
}

static int ion_compat_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	struct ion_compat_buf *buf = dmabuf->priv;

	return dma_mmap_coherent(buf->dev, vma, buf->vaddr, buf->daddr,
				 buf->size);
}

static int ion_compat_vmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct ion_compat_buf *buf = dmabuf->priv;

	iosys_map_set_vaddr(map, buf->vaddr);
	return 0;
}

static const struct dma_buf_ops ion_compat_dmabuf_ops = {
	.map_dma_buf   = ion_compat_map_dma_buf,
	.unmap_dma_buf = ion_compat_unmap_dma_buf,
	.release       = ion_compat_release,
	.mmap          = ion_compat_mmap,
	.vmap          = ion_compat_vmap,
};

static const struct ion_heap_data ion_compat_heaps[] = {
	{ .name = "system",     .type = 0, .heap_id = 25 },
	{ .name = "qseecom",    .type = 4, .heap_id = 27 },
	{ .name = "qseecom_ta", .type = 4, .heap_id = 19 },
	{ .name = "adsp",       .type = 4, .heap_id = 22 },
	{ .name = "secure_dsp", .type = 4, .heap_id = 21 },
	{ .name = "user_contig",.type = 4, .heap_id = 26 },
};

static long ion_compat_ioctl(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	switch (cmd) {
	case ION_IOC_ALLOC: {
		struct ion_allocation_data data;
		struct ion_compat_buf *buf;
		DEFINE_DMA_BUF_EXPORT_INFO(exp_info);
		struct dma_buf *dmabuf;
		int fd;

		if (copy_from_user(&data, (void __user *)arg, sizeof(data)))
			return -EFAULT;
		if (!data.len || data.len > (64 * 1024 * 1024))
			return -EINVAL;

		buf = kzalloc(sizeof(*buf), GFP_KERNEL);
		if (!buf)
			return -ENOMEM;

		buf->dev = ion_compat_dev;
		buf->size = PAGE_ALIGN(data.len);
		buf->vaddr = dma_alloc_coherent(buf->dev, buf->size,
						&buf->daddr, GFP_KERNEL);
		if (!buf->vaddr) {
			kfree(buf);
			return -ENOMEM;
		}

		exp_info.ops = &ion_compat_dmabuf_ops;
		exp_info.size = buf->size;
		exp_info.flags = O_RDWR | O_CLOEXEC;
		exp_info.priv = buf;

		dmabuf = dma_buf_export(&exp_info);
		if (IS_ERR(dmabuf)) {
			dma_free_coherent(buf->dev, buf->size,
					  buf->vaddr, buf->daddr);
			kfree(buf);
			return PTR_ERR(dmabuf);
		}

		fd = dma_buf_fd(dmabuf, O_CLOEXEC);
		if (fd < 0) {
			dma_buf_put(dmabuf);
			return fd;
		}

		data.fd = fd;
		if (copy_to_user((void __user *)arg, &data, sizeof(data))) {
			return -EFAULT;
		}
		return 0;
	}
	case ION_IOC_HEAP_QUERY: {
		struct ion_heap_query query;
		u32 cnt = ARRAY_SIZE(ion_compat_heaps);

		if (copy_from_user(&query, (void __user *)arg, sizeof(query)))
			return -EFAULT;

		if (!query.heaps) {
			query.cnt = cnt;
			if (copy_to_user((void __user *)arg, &query, sizeof(query)))
				return -EFAULT;
			return 0;
		}

		if (query.cnt < cnt)
			cnt = query.cnt;
		if (copy_to_user((void __user *)(uintptr_t)query.heaps,
				 ion_compat_heaps,
				 cnt * sizeof(struct ion_heap_data)))
			return -EFAULT;
		query.cnt = cnt;
		if (copy_to_user((void __user *)arg, &query, sizeof(query)))
			return -EFAULT;
		return 0;
	}
	default:
		return -ENOTTY;
	}
}

static const struct file_operations ion_compat_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = ion_compat_ioctl,
	.compat_ioctl   = ion_compat_ioctl,
};

static struct miscdevice ion_compat_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = "ion",
	.fops  = &ion_compat_fops,
	.mode  = 0666,
};

static int __init ion_compat_init(void)
{
	int ret;

	ret = misc_register(&ion_compat_misc);
	if (ret)
		return ret;

	ion_compat_dev = ion_compat_misc.this_device;
	dma_coerce_mask_and_coherent(ion_compat_dev, DMA_BIT_MASK(32));
	pr_info("ion_compat: registered /dev/ion shim for legacy userspace\n");
	return 0;
}

static void __exit ion_compat_exit(void)
{
	misc_deregister(&ion_compat_misc);
}

module_init(ion_compat_init);
module_exit(ion_compat_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Minimal Android 4.19 /dev/ion DMA-buf compatibility shim");
