// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal qtee_shmbridge shim for ACK 6.18 built on mainline qcom_tzmem.
 *
 * Uses a dedicated static 2 MiB qcom_tzmem pool (one single TrustZone SHM
 * bridge slot) so frequent 4 KiB QSEECOM SCM calls never exhaust SM8250's
 * TrustZone SHM bridge table (-EBUSY / -16).
 */
#include <linux/dma-mapping.h>
#include <linux/export.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/firmware/qcom/qcom_tzmem.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/qtee_shmbridge.h>
#include <linux/sizes.h>

extern struct qcom_tzmem_pool *qcom_scm_get_qseecom_tzmem_pool(void);
extern struct device *qcom_scm_get_device(void);

static DEFINE_MUTEX(qtee_pool_lock);
static struct qcom_tzmem_pool *qtee_static_pool;

static struct qcom_tzmem_pool *qtee_get_pool(void)
{
	struct qcom_tzmem_pool *pool;

	if (likely(READ_ONCE(qtee_static_pool)))
		return READ_ONCE(qtee_static_pool);

	mutex_lock(&qtee_pool_lock);
	if (!qtee_static_pool && qcom_scm_is_available()) {
		struct qcom_tzmem_pool_config cfg = {
			.initial_size = SZ_2M,
			.policy = QCOM_TZMEM_POLICY_STATIC,
		};
		pool = qcom_tzmem_pool_new(&cfg);
		if (!IS_ERR(pool)) {
			WRITE_ONCE(qtee_static_pool, pool);
			pr_info("qtee_shmbridge: created 2 MiB static tzmem pool\n");
		} else {
			pr_warn("qtee_shmbridge: static pool failed (%ld), falling back to scm pool\n",
				PTR_ERR(pool));
		}
	}
	pool = qtee_static_pool;
	mutex_unlock(&qtee_pool_lock);

	return pool ? pool : qcom_scm_get_qseecom_tzmem_pool();
}

bool qtee_shmbridge_is_enabled(void)
{
	return qcom_scm_is_available();
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_is_enabled);

int32_t qtee_shmbridge_query(phys_addr_t paddr)
{
	return 0;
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
	struct qcom_tzmem_pool *pool = qtee_get_pool();
	void *vaddr;

	if (!shm || !size)
		return -EINVAL;
	if (!pool)
		return -EPROBE_DEFER;

	size = PAGE_ALIGN(size);
	vaddr = qcom_tzmem_alloc(pool, size, GFP_KERNEL);
	if (!vaddr)
		return -ENOMEM;

	shm->vaddr = vaddr;
	shm->paddr = qcom_tzmem_to_phys(vaddr);
	shm->size = size;
	return 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_allocate_shm);

void qtee_shmbridge_free_shm(struct qtee_shm *shm)
{
	if (!shm || !shm->vaddr)
		return;
	qcom_tzmem_free(shm->vaddr);
	shm->vaddr = NULL;
	shm->paddr = 0;
	shm->size = 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_free_shm);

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
