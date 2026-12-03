// SPDX-License-Identifier: GPL-2.0-only
/*
 * qtee_shmbridge shim for ACK 6.18 built on a single static SHM bridge pool.
 *
 * Allocates one contiguous 16 MiB (fallback 8 MiB) DMA-coherent pool from CMA
 * and registers it ONCE with TrustZone via qcom_tzmem_shm_bridge_create().
 * Both QSEECOM internal allocations and /dev/ion contiguous heap allocations
 * sub-allocate from this single gen_pool, so the entire TZ/QSEECOM stack
 * consumes only ONE TrustZone SHM bridge slot and never hits SM8250's SHM
 * bridge table limit (ret 74) or overlapping bridge errors (ret 15).
 */
#include <linux/dma-mapping.h>
#include <linux/export.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/firmware/qcom/qcom_tzmem.h>
#include <linux/genalloc.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/qtee_shmbridge.h>
#include <linux/sizes.h>

extern struct device *qcom_scm_get_device(void);

static DEFINE_MUTEX(qtee_pool_lock);
static struct gen_pool *qtee_gen_pool;
static void *qtee_pool_vaddr;
static dma_addr_t qtee_pool_paddr;
static size_t qtee_pool_size;
static u64 qtee_pool_bridge_handle;

static struct gen_pool *qtee_get_pool(void)
{
	struct device *dev;
	struct gen_pool *pool;
	size_t try_sizes[] = { SZ_32M, SZ_16M, SZ_8M, SZ_4M };
	int i, ret;

	if (likely(READ_ONCE(qtee_gen_pool)))
		return READ_ONCE(qtee_gen_pool);

	mutex_lock(&qtee_pool_lock);
	if (qtee_gen_pool) {
		pool = qtee_gen_pool;
		mutex_unlock(&qtee_pool_lock);
		return pool;
	}

	if (!qcom_scm_is_available()) {
		mutex_unlock(&qtee_pool_lock);
		return NULL;
	}

	dev = qcom_scm_get_device();
	if (!dev) {
		mutex_unlock(&qtee_pool_lock);
		return NULL;
	}

	for (i = 0; i < ARRAY_SIZE(try_sizes); i++) {
		qtee_pool_vaddr = dma_alloc_coherent(dev, try_sizes[i],
						     &qtee_pool_paddr,
						     GFP_KERNEL | __GFP_NOWARN);
		if (qtee_pool_vaddr) {
			qtee_pool_size = try_sizes[i];
			break;
		}
	}

	if (!qtee_pool_vaddr) {
		pr_err("qtee_shmbridge: failed to allocate static CMA pool\n");
		mutex_unlock(&qtee_pool_lock);
		return NULL;
	}

	ret = qcom_tzmem_shm_bridge_create(qtee_pool_paddr, qtee_pool_size,
					   &qtee_pool_bridge_handle);
	if (ret) {
		pr_err("qtee_shmbridge: shm_bridge_create(%pa, %zu) failed: %d\n",
		       &qtee_pool_paddr, qtee_pool_size, ret);
		dma_free_coherent(dev, qtee_pool_size, qtee_pool_vaddr,
				  qtee_pool_paddr);
		qtee_pool_vaddr = NULL;
		qtee_pool_paddr = 0;
		qtee_pool_size = 0;
		mutex_unlock(&qtee_pool_lock);
		return NULL;
	}

	pool = gen_pool_create(PAGE_SHIFT, -1);
	if (!pool) {
		qcom_tzmem_shm_bridge_delete(qtee_pool_bridge_handle);
		dma_free_coherent(dev, qtee_pool_size, qtee_pool_vaddr,
				  qtee_pool_paddr);
		qtee_pool_vaddr = NULL;
		qtee_pool_paddr = 0;
		qtee_pool_size = 0;
		qtee_pool_bridge_handle = 0;
		mutex_unlock(&qtee_pool_lock);
		return NULL;
	}

	ret = gen_pool_add_virt(pool, (unsigned long)qtee_pool_vaddr,
				qtee_pool_paddr, qtee_pool_size, -1);
	if (ret) {
		gen_pool_destroy(pool);
		qcom_tzmem_shm_bridge_delete(qtee_pool_bridge_handle);
		dma_free_coherent(dev, qtee_pool_size, qtee_pool_vaddr,
				  qtee_pool_paddr);
		qtee_pool_vaddr = NULL;
		qtee_pool_paddr = 0;
		qtee_pool_size = 0;
		qtee_pool_bridge_handle = 0;
		mutex_unlock(&qtee_pool_lock);
		return NULL;
	}

	pr_info("qtee_shmbridge: created %zu MiB single SHM bridge pool at %pa (handle=%llu)\n",
		qtee_pool_size >> 20, &qtee_pool_paddr,
		qtee_pool_bridge_handle);

	WRITE_ONCE(qtee_gen_pool, pool);
	mutex_unlock(&qtee_pool_lock);
	return pool;
}

static bool qtee_addr_in_pool(phys_addr_t paddr, size_t size)
{
	if (!READ_ONCE(qtee_gen_pool) || !qtee_pool_size)
		return false;
	if (paddr < qtee_pool_paddr)
		return false;
	if (size > qtee_pool_size)
		return false;
	return (paddr - qtee_pool_paddr) <= (qtee_pool_size - size);
}

bool qtee_shmbridge_is_enabled(void)
{
	return qcom_scm_is_available();
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_is_enabled);

int32_t qtee_shmbridge_query(phys_addr_t paddr)
{
	return qtee_addr_in_pool(paddr, 1) ? -EEXIST : 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_query);

int32_t qtee_shmbridge_register(phys_addr_t paddr, size_t size,
				uint32_t *ns_vmid_list,
				uint32_t *ns_vm_perm_list,
				uint32_t ns_vmid_num,
				uint32_t tz_perm,
				uint64_t *handle)
{
	int ret;

	if (!handle)
		return -EINVAL;
	*handle = 0;
	if (qtee_addr_in_pool(paddr, size))
		return 0;
	ret = qcom_tzmem_shm_bridge_create(paddr, size, handle);
	if (ret == -EEXIST || ret == -EBUSY || ret == 15) {
		*handle = 0;
		return 0;
	}
	return ret;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_register);

int32_t qtee_shmbridge_deregister(uint64_t handle)
{
	if (!handle)
		return 0;
	qcom_tzmem_shm_bridge_delete(handle);
	return 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_deregister);

int32_t qtee_shmbridge_allocate_shm(size_t size, struct qtee_shm *shm)
{
	struct gen_pool *pool = qtee_get_pool();
	unsigned long vaddr;

	if (!shm || !size)
		return -EINVAL;
	if (!pool)
		return -EPROBE_DEFER;

	size = PAGE_ALIGN(size);
	vaddr = gen_pool_alloc(pool, size);
	if (!vaddr)
		return -ENOMEM;

	memset((void *)vaddr, 0, size);
	shm->vaddr = (void *)vaddr;
	shm->paddr = gen_pool_virt_to_phys(pool, vaddr);
	shm->size = size;
	return 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_allocate_shm);

void qtee_shmbridge_free_shm(struct qtee_shm *shm)
{
	struct gen_pool *pool = READ_ONCE(qtee_gen_pool);

	if (!pool || !shm || !shm->vaddr || !shm->size)
		return;
	gen_pool_free(pool, (unsigned long)shm->vaddr, shm->size);
	shm->vaddr = NULL;
	shm->paddr = 0;
	shm->size = 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_free_shm);

int qtee_shmbridge_mmap_shm(struct qtee_shm *shm, struct vm_area_struct *vma)
{
	struct device *dev = qcom_scm_get_device();

	if (!dev || !shm || !shm->vaddr)
		return -EINVAL;
	return dma_mmap_coherent(dev, vma, shm->vaddr, shm->paddr, shm->size);
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_mmap_shm);

void qtee_shmbridge_flush_shm_buf(struct qtee_shm *shm)
{
	struct device *dev = qcom_scm_get_device();

	if (dev && shm && shm->paddr && shm->size)
		dma_sync_single_for_device(dev, shm->paddr, shm->size,
					   DMA_TO_DEVICE);
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_flush_shm_buf);

void qtee_shmbridge_inv_shm_buf(struct qtee_shm *shm)
{
	struct device *dev = qcom_scm_get_device();

	if (dev && shm && shm->paddr && shm->size)
		dma_sync_single_for_cpu(dev, shm->paddr, shm->size,
					DMA_FROM_DEVICE);
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_inv_shm_buf);
