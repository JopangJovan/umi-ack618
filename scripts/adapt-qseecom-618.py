#!/usr/bin/env python3
"""Adapt OnePlus sm8450 qseecom.c & compat_qseecom.c to ACK 6.18."""
import re
import sys

def adapt_qseecom(path):
    with open(path, "r") as f:
        src = f.read()

    # 1. Remove unavailable legacy downstream includes
    drop_includes = [
        "#include <linux/ion.h>",
        "#include <linux/msm_ion.h>",
        "#include <soc/qcom/subsystem_restart.h>",
        "#include <crypto/ice.h>",
        "#include <linux/pfk.h>",
        "#include <linux/mem-buf.h>",
    ]
    for inc in drop_includes:
        src = src.replace(inc, f"/* removed for ACK 6.18: {inc} */")

    # 2. Add minimal compatibility shims right after #include <linux/qtee_shmbridge.h>
    shim = """#include <linux/qtee_shmbridge.h>
#include <linux/iosys-map.h>
#include <linux/mm.h>

/* ACK 6.18 compatibility shims */
#ifndef VMID_HLOS
#define VMID_HLOS 0x3
#define PERM_READ 0x4
#define PERM_WRITE 0x2
#endif
#ifndef QSEECOM_KERNEL_SHIMS
#define QSEECOM_KERNEL_SHIMS
static inline int pfk_load_key_start(const unsigned char *key, size_t key_size,
	const unsigned char *salt, size_t salt_size, u32 *key_index,
	bool async, unsigned int data_unit) { return -EOPNOTSUPP; }
static inline int pfk_load_key_end(const unsigned char *key, size_t key_size,
	const unsigned char *salt, size_t salt_size) { return 0; }
static inline int pfk_remove_key(const unsigned char *key, size_t key_size,
	const unsigned char *salt, size_t salt_size) { return 0; }
static inline int pfk_fbe_clear_key(const unsigned char *key, size_t key_size,
	const unsigned char *salt, size_t salt_size) { return 0; }
static inline int qcom_ice_setup_ice_hw(const char *storage_type, int enable) { return 0; }
static inline void qcom_ice_set_fde_flag(int flag) {}
static inline void *subsys_get(const char *name) { return NULL; }
static inline void subsys_put(void *handle) {}
static inline bool mem_buf_dma_buf_exclusive_owner(struct dma_buf *dmabuf) { return false; }
static inline int mem_buf_dma_buf_copy_vmperm(struct dma_buf *dmabuf, int **vmids,
	int **perms, int *nr)
{
	int *v = kzalloc(sizeof(int), GFP_KERNEL);
	int *p = kzalloc(sizeof(int), GFP_KERNEL);
	if (!v || !p) { kfree(v); kfree(p); return -ENOMEM; }
	v[0] = VMID_HLOS;
	p[0] = PERM_READ | PERM_WRITE;
	*vmids = v;
	*perms = p;
	*nr = 1;
	return 0;
}
static inline int mem_buf_dma_buf_set_destructor(struct dma_buf *dmabuf,
	int (*cb)(void *), void *data) { return 0; }
static inline void *qseecom_dmabuf_vmap(struct dma_buf *dmabuf)
{
	struct iosys_map map = IOSYS_MAP_INIT_VADDR(NULL);
	if (dma_buf_vmap_unlocked(dmabuf, &map))
		return NULL;
	return map.vaddr;
}
static inline void qseecom_dmabuf_vunmap(struct dma_buf *dmabuf, void *vaddr)
{
	struct iosys_map map = IOSYS_MAP_INIT_VADDR(vaddr);
	if (vaddr)
		dma_buf_vunmap_unlocked(dmabuf, &map);
}
#endif
"""
    src = src.replace("#include <linux/qtee_shmbridge.h>", shim, 1)

    # 3. API renames for 6.18
    src = src.replace('class_create(THIS_MODULE, "qseecom")', 'class_create("qseecom")')
    src = src.replace("class_create(THIS_MODULE, ", "class_create(")
    src = re.sub(r'\bstrlcpy\b', 'strscpy', src)
    src = re.sub(r'\bdel_timer_sync\b', 'timer_delete_sync', src)
    src = re.sub(r'\bdel_timer\b', 'timer_delete', src)
    src = re.sub(r'\bdma_buf_vmap\(', 'qseecom_dmabuf_vmap(', src)
    src = re.sub(r'\bdma_buf_vunmap\(', 'qseecom_dmabuf_vunmap(', src)
    src = re.sub(r'vma->vm_flags\s*\|=\s*([^;]+);', r'vm_flags_set(vma, \1);', src)

    # 4. platform_driver .remove returns void in 6.18
    src = re.sub(
        r'static int qseecom_remove\(struct platform_device \*pdev\)',
        'static void qseecom_remove(struct platform_device *pdev)',
        src
    )
    idx = src.find("static void qseecom_remove(struct platform_device *pdev)")
    if idx != -1:
        end_idx = src.find("\n}", idx)
        if end_idx != -1:
            body = src[idx:end_idx]
            body = re.sub(r'\breturn\s+[^;]+;', 'return;', body)
            src = src[:idx] + body + src[end_idx:]

    # 5. Fix atomic_t format warning
    src = src.replace(
        'pr_err("cleanup app failed, pending ioctl:%d\\n", data->ioctl_count);',
        'pr_err("cleanup app failed, pending ioctl:%d\\n", atomic_read(&data->ioctl_count));'
    )

    with open(path, "w") as f:
        f.write(src)
    print(f"Adapted {path}")

if __name__ == "__main__":
    adapt_qseecom(sys.argv[1])
