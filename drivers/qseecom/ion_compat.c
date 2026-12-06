// SPDX-License-Identifier: GPL-2.0-only
/*
 * Android 4.19 /dev/ion compatibility shim for ACK 6.18.
 *
 * - System heap (heap_id 25, mask 0x2000000): allocates non-contiguous pages
 *   via alloc_page() + sg_alloc_table_from_pages() + dma_map_sgtable() so
 *   gralloc / SurfaceFlinger / Mesa Turnip can allocate arbitrarily many large
 *   1080x2340+ framebuffers without exhausting CMA.
 * - Contiguous heaps (qseecom, qseecom_ta, adsp, secure_dsp, user_contig):
 *   allocates physically contiguous DMA-coherent memory for TZ/DSP userspace.
 */
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/qtee_shmbridge.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#define ION_IOC_MAGIC 'I'
#define ION_SYSTEM_HEAP_ID 25
#define ION_FLAG_CACHED    1U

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

struct ion_compat_attachment {
	struct device *dev;
	struct sg_table *table;
	struct list_head list;
	bool mapped;
};

struct ion_compat_buf {
	struct device *dev;
	void *vaddr;
	dma_addr_t daddr;
	struct qtee_shm tzshm;
	bool is_tzshm;
	bool cached;
	struct mutex lock;
	struct list_head attachments;
	struct page **pages;
	unsigned long nr_pages;
	size_t size;
};

static struct device *ion_compat_dev;
static struct device *ion_uncached_dev;

static int ion_compat_attach(struct dma_buf *dmabuf,
			     struct dma_buf_attachment *att)
{
	struct ion_compat_buf *buf = dmabuf->priv;
	struct ion_compat_attachment *a;

	a = kzalloc(sizeof(*a), GFP_KERNEL);
	if (!a)
		return -ENOMEM;

	a->dev = att->dev;
	INIT_LIST_HEAD(&a->list);
	att->priv = a;

	mutex_lock(&buf->lock);
	list_add(&a->list, &buf->attachments);
	mutex_unlock(&buf->lock);
	return 0;
}

static void ion_compat_detach(struct dma_buf *dmabuf,
			      struct dma_buf_attachment *att)
{
	struct ion_compat_buf *buf = dmabuf->priv;
	struct ion_compat_attachment *a = att->priv;

	if (!a)
		return;

	mutex_lock(&buf->lock);
	list_del(&a->list);
	mutex_unlock(&buf->lock);
	kfree(a);
	att->priv = NULL;
}

static struct sg_table *ion_compat_map_dma_buf(struct dma_buf_attachment *att,
					       enum dma_data_direction dir)
{
	struct ion_compat_buf *buf = att->dmabuf->priv;
	struct ion_compat_attachment *a = att->priv;
	struct sg_table *sgt;
	unsigned long attrs;
	int ret;

	sgt = kzalloc(sizeof(*sgt), GFP_KERNEL);
	if (!sgt)
		return ERR_PTR(-ENOMEM);

	if (buf->pages) {
		ret = sg_alloc_table_from_pages(sgt, buf->pages, buf->nr_pages,
						0, buf->size, GFP_KERNEL);
		if (ret) {
			kfree(sgt);
			return ERR_PTR(ret);
		}
		attrs = att->dma_map_attrs |
			(buf->cached ? 0 : DMA_ATTR_SKIP_CPU_SYNC);
		ret = dma_map_sgtable(att->dev, sgt, dir, attrs);
		if (ret) {
			sg_free_table(sgt);
			kfree(sgt);
			return ERR_PTR(ret);
		}
		if (a) {
			mutex_lock(&buf->lock);
			a->table = sgt;
			a->mapped = true;
			mutex_unlock(&buf->lock);
		}
		return sgt;
	}

	if (buf->is_tzshm) {
		ret = sg_alloc_table(sgt, 1, GFP_KERNEL);
		if (ret) {
			kfree(sgt);
			return ERR_PTR(ret);
		}
		sg_set_page(sgt->sgl, phys_to_page(buf->daddr), buf->size, 0);
		sg_dma_address(sgt->sgl) = buf->daddr;
		sg_dma_len(sgt->sgl) = buf->size;
		return sgt;
	}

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
	struct ion_compat_buf *buf = att->dmabuf->priv;
	struct ion_compat_attachment *a = att->priv;

	if (buf->pages) {
		unsigned long attrs = att->dma_map_attrs |
			(buf->cached ? 0 : DMA_ATTR_SKIP_CPU_SYNC);
		if (a) {
			mutex_lock(&buf->lock);
			a->mapped = false;
			a->table = NULL;
			mutex_unlock(&buf->lock);
		}
		dma_unmap_sgtable(att->dev, sgt, dir, attrs);
	}
	sg_free_table(sgt);
	kfree(sgt);
}

static void ion_compat_release(struct dma_buf *dmabuf)
{
	struct ion_compat_buf *buf = dmabuf->priv;
	unsigned long i;

	if (buf->pages) {
		for (i = 0; i < buf->nr_pages; i++) {
			if (buf->pages[i])
				__free_page(buf->pages[i]);
		}
		kvfree(buf->pages);
	} else if (buf->is_tzshm) {
		qtee_shmbridge_free_shm(&buf->tzshm);
	} else {
		dma_free_coherent(buf->dev, buf->size, buf->vaddr, buf->daddr);
	}
	kfree(buf);
}

static int ion_compat_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	struct ion_compat_buf *buf = dmabuf->priv;
	pgprot_t prot;
	unsigned long addr, i;
	int ret;

	if (buf->pages) {
		prot = buf->cached ? vma->vm_page_prot :
				     pgprot_writecombine(vma->vm_page_prot);
		addr = vma->vm_start;
		i = vma->vm_pgoff;
		while (addr < vma->vm_end && i < buf->nr_pages) {
			ret = remap_pfn_range(vma, addr,
					      page_to_pfn(buf->pages[i]),
					      PAGE_SIZE, prot);
			if (ret)
				return ret;
			addr += PAGE_SIZE;
			i++;
		}
		return 0;
	}

	if (buf->is_tzshm)
		return qtee_shmbridge_mmap_shm(&buf->tzshm, vma);

	return dma_mmap_coherent(buf->dev, vma, buf->vaddr, buf->daddr,
				 buf->size);
}

static int ion_compat_vmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct ion_compat_buf *buf = dmabuf->priv;

	if (buf->pages) {
		pgprot_t prot = buf->cached ? PAGE_KERNEL :
					      pgprot_writecombine(PAGE_KERNEL);
		void *vaddr = vmap(buf->pages, buf->nr_pages, VM_MAP, prot);
		if (!vaddr)
			return -ENOMEM;
		iosys_map_set_vaddr(map, vaddr);
		return 0;
	}

	iosys_map_set_vaddr(map, buf->vaddr);
	return 0;
}

static void ion_compat_vunmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct ion_compat_buf *buf = dmabuf->priv;

	if (buf->pages && map->vaddr)
		vunmap(map->vaddr);
}

static int ion_compat_begin_cpu_access(struct dma_buf *dmabuf,
				       enum dma_data_direction dir)
{
	struct ion_compat_buf *buf = dmabuf->priv;
	struct ion_compat_attachment *a;

	if (!buf->pages || !buf->cached)
		return 0;

	mutex_lock(&buf->lock);
	list_for_each_entry(a, &buf->attachments, list) {
		if (!a->mapped || !a->table)
			continue;
		dma_sync_sgtable_for_cpu(a->dev, a->table, dir);
	}
	mutex_unlock(&buf->lock);
	return 0;
}

static int ion_compat_end_cpu_access(struct dma_buf *dmabuf,
				     enum dma_data_direction dir)
{
	struct ion_compat_buf *buf = dmabuf->priv;
	struct ion_compat_attachment *a;

	if (!buf->pages || !buf->cached)
		return 0;

	mutex_lock(&buf->lock);
	list_for_each_entry(a, &buf->attachments, list) {
		if (!a->mapped || !a->table)
			continue;
		dma_sync_sgtable_for_device(a->dev, a->table, dir);
	}
	mutex_unlock(&buf->lock);
	return 0;
}

static const struct dma_buf_ops ion_compat_dmabuf_ops = {
	.attach           = ion_compat_attach,
	.detach           = ion_compat_detach,
	.map_dma_buf      = ion_compat_map_dma_buf,
	.unmap_dma_buf    = ion_compat_unmap_dma_buf,
	.release          = ion_compat_release,
	.mmap             = ion_compat_mmap,
	.vmap             = ion_compat_vmap,
	.vunmap           = ion_compat_vunmap,
	.begin_cpu_access = ion_compat_begin_cpu_access,
	.end_cpu_access   = ion_compat_end_cpu_access,
};

static const struct ion_heap_data ion_compat_heaps[] = {
	{ .name = "system",     .type = 0, .heap_id = 25 },
	{ .name = "qseecom",    .type = 4, .heap_id = 27 },
	{ .name = "qseecom_ta", .type = 4, .heap_id = 19 },
	{ .name = "adsp",       .type = 4, .heap_id = 22 },
	{ .name = "secure_dsp", .type = 4, .heap_id = 21 },
	{ .name = "user_contig",.type = 4, .heap_id = 26 },
};

static int ion_compat_alloc_pages(struct ion_compat_buf *buf)
{
	unsigned long i;

	buf->nr_pages = buf->size >> PAGE_SHIFT;
	buf->pages = kvmalloc_array(buf->nr_pages, sizeof(struct page *),
				    GFP_KERNEL | __GFP_ZERO);
	if (!buf->pages)
		return -ENOMEM;

	for (i = 0; i < buf->nr_pages; i++) {
		buf->pages[i] = alloc_page(GFP_HIGHUSER | __GFP_ZERO);
		if (!buf->pages[i]) {
			while (i--)
				__free_page(buf->pages[i]);
			kvfree(buf->pages);
			buf->pages = NULL;
			return -ENOMEM;
		}
	}

	/*
	 * Flush initial __GFP_ZERO CPU cachelines to RAM for uncached buffers
	 * before non-coherent DMA (e.g. CamX IFE/IPE) or write-combine mappings
	 * access the pages, matching drivers/dma-buf/heaps/system_heap.c.
	 */
	if (!buf->cached && ion_uncached_dev) {
		struct sg_table sgt;

		if (!sg_alloc_table_from_pages(&sgt, buf->pages, buf->nr_pages,
					       0, buf->size, GFP_KERNEL)) {
			if (!dma_map_sgtable(ion_uncached_dev, &sgt,
					     DMA_BIDIRECTIONAL, 0))
				dma_unmap_sgtable(ion_uncached_dev, &sgt,
						  DMA_BIDIRECTIONAL, 0);
			sg_free_table(&sgt);
		}
	}
	return 0;
}

static long ion_compat_ioctl(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	switch (cmd) {
	case ION_IOC_ALLOC: {
		struct ion_allocation_data data;
		struct ion_compat_buf *buf;
		DEFINE_DMA_BUF_EXPORT_INFO(exp_info);
		struct dma_buf *dmabuf;
		bool use_system_heap;
		int fd, ret;

		if (copy_from_user(&data, (void __user *)arg, sizeof(data)))
			return -EFAULT;
		if (!data.len || data.len > (256 * 1024 * 1024))
			return -EINVAL;

		buf = kzalloc(sizeof(*buf), GFP_KERNEL);
		if (!buf)
			return -ENOMEM;

		buf->dev = ion_compat_dev;
		buf->size = PAGE_ALIGN(data.len);
		buf->cached = !!(data.flags & ION_FLAG_CACHED);
		mutex_init(&buf->lock);
		INIT_LIST_HEAD(&buf->attachments);

		use_system_heap = (data.heap_id_mask == 0) ||
				  (data.heap_id_mask & (1U << ION_SYSTEM_HEAP_ID));

		if (use_system_heap) {
			ret = ion_compat_alloc_pages(buf);
			if (ret) {
				kfree(buf);
				return ret;
			}
		} else {
			if (qtee_shmbridge_allocate_shm(buf->size, &buf->tzshm) == 0) {
				buf->is_tzshm = true;
				buf->vaddr = buf->tzshm.vaddr;
				buf->daddr = buf->tzshm.paddr;
			} else {
				buf->vaddr = dma_alloc_coherent(buf->dev, buf->size,
								&buf->daddr, GFP_KERNEL);
				if (!buf->vaddr) {
					kfree(buf);
					return -ENOMEM;
				}
			}
		}

		exp_info.ops = &ion_compat_dmabuf_ops;
		exp_info.size = buf->size;
		exp_info.flags = O_RDWR | O_CLOEXEC;
		exp_info.priv = buf;

		dmabuf = dma_buf_export(&exp_info);
		if (IS_ERR(dmabuf)) {
			if (buf->pages) {
				unsigned long i;
				for (i = 0; i < buf->nr_pages; i++)
					__free_page(buf->pages[i]);
				kvfree(buf->pages);
			} else if (buf->is_tzshm) {
				qtee_shmbridge_free_shm(&buf->tzshm);
			} else {
				dma_free_coherent(buf->dev, buf->size,
						  buf->vaddr, buf->daddr);
			}
			kfree(buf);
			return PTR_ERR(dmabuf);
		}

		fd = dma_buf_fd(dmabuf, O_CLOEXEC);
		if (fd < 0) {
			dma_buf_put(dmabuf);
			return fd;
		}

		data.fd = fd;
		if (copy_to_user((void __user *)arg, &data, sizeof(data)))
			return -EFAULT;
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

/*
 * Expose /sys/class/kgsl/kgsl-3d0/gpu_model so Qualcomm vendor libadreno_utils
 * (used by qdgralloc) identifies Adreno 650v2 without /dev/kgsl-3d0.
 */
static struct class *kgsl_compat_class;
static struct device *kgsl_compat_dev;

static ssize_t gpu_model_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "Adreno650v2\n");
}
static DEVICE_ATTR_RO(gpu_model);

static int __init ion_compat_init(void)
{
	int ret;

	ret = misc_register(&ion_compat_misc);
	if (ret)
		return ret;

	ion_compat_dev = ion_compat_misc.this_device;
	dma_coerce_mask_and_coherent(ion_compat_dev, DMA_BIT_MASK(32));

	ion_uncached_dev = root_device_register("ion_uncached");
	if (IS_ERR(ion_uncached_dev)) {
		pr_warn("ion_compat: failed to register ion_uncached dev: %ld\n",
			PTR_ERR(ion_uncached_dev));
		ion_uncached_dev = NULL;
	} else {
		dma_coerce_mask_and_coherent(ion_uncached_dev, DMA_BIT_MASK(64));
	}

	kgsl_compat_class = class_create("kgsl");
	if (!IS_ERR(kgsl_compat_class)) {
		kgsl_compat_dev = device_create(kgsl_compat_class, NULL,
						MKDEV(0, 0), NULL, "kgsl-3d0");
		if (!IS_ERR(kgsl_compat_dev)) {
			if (device_create_file(kgsl_compat_dev, &dev_attr_gpu_model))
				pr_warn("ion_compat: failed to create kgsl-3d0/gpu_model\n");
		}
	}

	pr_info("ion_compat: registered /dev/ion shim + /sys/class/kgsl/kgsl-3d0/gpu_model\n");
	return 0;
}

static void __exit ion_compat_exit(void)
{
	if (!IS_ERR_OR_NULL(kgsl_compat_dev)) {
		device_remove_file(kgsl_compat_dev, &dev_attr_gpu_model);
		device_destroy(kgsl_compat_class, MKDEV(0, 0));
	}
	if (!IS_ERR_OR_NULL(kgsl_compat_class))
		class_destroy(kgsl_compat_class);
	if (ion_uncached_dev)
		root_device_unregister(ion_uncached_dev);
	misc_deregister(&ion_compat_misc);
}

module_init(ion_compat_init);
module_exit(ion_compat_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Android 4.19 /dev/ion DMA-buf compatibility shim");
