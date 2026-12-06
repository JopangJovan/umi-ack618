// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal C /dev/ashmem compatibility driver for ACK 6.18
 * (Replaces missing Rust CONFIG_ASHMEM misc device on legacy userspace/QCOM vendors)
 */

#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/shmem_fs.h>
#include <linux/uaccess.h>
#include <linux/file.h>
#include <linux/compat.h>
#include <linux/sched.h>
#include <linux/ioctl.h>

#define ASHMEM_NAME_LEN		256
#define ASHMEM_NAME_DEF		"dev/ashmem"

#define ASHMEM_NOT_PURGED	0
#define ASHMEM_WAS_PURGED	1
#define ASHMEM_IS_UNPINNED	0
#define ASHMEM_IS_PINNED	1

struct ashmem_pin {
	__u32 offset;
	__u32 len;
};

#define __ASHMEMIOC		0x77
#define ASHMEM_SET_NAME		_IOW(__ASHMEMIOC, 1, char[ASHMEM_NAME_LEN])
#define ASHMEM_GET_NAME		_IOR(__ASHMEMIOC, 2, char[ASHMEM_NAME_LEN])
#define ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, size_t)
#define ASHMEM_GET_SIZE		_IO(__ASHMEMIOC, 4)
#define ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, unsigned long)
#define ASHMEM_GET_PROT_MASK	_IO(__ASHMEMIOC, 6)
#define ASHMEM_PIN		_IOW(__ASHMEMIOC, 7, struct ashmem_pin)
#define ASHMEM_UNPIN		_IOW(__ASHMEMIOC, 8, struct ashmem_pin)
#define ASHMEM_GET_PIN_STATUS	_IO(__ASHMEMIOC, 9)
#define ASHMEM_PURGE_ALL_CACHES	_IO(__ASHMEMIOC, 10)
#define ASHMEM_GET_FILE_ID	_IOR(__ASHMEMIOC, 11, unsigned long)

#ifdef CONFIG_COMPAT
#define COMPAT_ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, compat_size_t)
#define COMPAT_ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, compat_ulong_t)
#define COMPAT_ASHMEM_GET_FILE_ID	_IOR(__ASHMEMIOC, 11, compat_ulong_t)
#endif

#define ASHMEM_NAME_PREFIX	"dev/ashmem/"
#define ASHMEM_NAME_PREFIX_LEN	(sizeof(ASHMEM_NAME_PREFIX) - 1)
#define ASHMEM_FULL_NAME_LEN	(ASHMEM_NAME_LEN + ASHMEM_NAME_PREFIX_LEN)

struct ashmem_area {
	char name[ASHMEM_FULL_NAME_LEN];
	struct list_head unpinned_list;
	struct file *file;
	size_t size;
	unsigned long prot_mask;
};

struct ashmem_range {
	struct list_head lru;
	struct list_head unpinned;
	struct ashmem_area *asma;
	size_t pgstart;
	size_t pgend;
	unsigned int purged;
};

static LIST_HEAD(ashmem_lru_list);
static DEFINE_MUTEX(ashmem_mutex);
static struct kmem_cache *ashmem_area_cachep;
static struct kmem_cache *ashmem_range_cachep;

static inline unsigned long range_size(struct ashmem_range *range)
{
	return range->pgend - range->pgstart + 1;
}

static inline bool range_on_lru(struct ashmem_range *range)
{
	return range->purged == ASHMEM_NOT_PURGED;
}

static void range_del(struct ashmem_range *range)
{
	list_del(&range->unpinned);
	if (range_on_lru(range))
		list_del(&range->lru);
	kmem_cache_free(ashmem_range_cachep, range);
}

static int ashmem_open(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma;

	asma = kmem_cache_zalloc(ashmem_area_cachep, GFP_KERNEL);
	if (!asma)
		return -ENOMEM;

	INIT_LIST_HEAD(&asma->unpinned_list);
	memcpy(asma->name, ASHMEM_NAME_PREFIX, ASHMEM_NAME_PREFIX_LEN);
	asma->prot_mask = PROT_READ | PROT_WRITE | PROT_EXEC;
	file->private_data = asma;

	return 0;
}

static int ashmem_release(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma = file->private_data;
	struct ashmem_range *range, *next;

	mutex_lock(&ashmem_mutex);
	list_for_each_entry_safe(range, next, &asma->unpinned_list, unpinned)
		range_del(range);
	mutex_unlock(&ashmem_mutex);

	if (asma->file)
		fput(asma->file);
	kmem_cache_free(ashmem_area_cachep, asma);

	return 0;
}

static ssize_t ashmem_read_iter(struct kiocb *iocb, struct iov_iter *iter)
{
	struct ashmem_area *asma = iocb->ki_filp->private_data;
	struct file *vmfile = NULL;
	ssize_t ret = 0;

	mutex_lock(&ashmem_mutex);
	if (!asma->file || !iov_iter_count(iter)) {
		mutex_unlock(&ashmem_mutex);
		return 0;
	}
	vmfile = get_file(asma->file);
	mutex_unlock(&ashmem_mutex);

	/* Unlock ashmem_mutex before vfs_iter_read to avoid ashmem_mutex <-> mmap_lock deadlock. */
	ret = vfs_iter_read(vmfile, iter, &iocb->ki_pos, 0);
	fput(vmfile);
	return ret;
}

static loff_t ashmem_llseek(struct file *file, loff_t offset, int origin)
{
	struct ashmem_area *asma = file->private_data;
	struct file *vmfile = NULL;
	loff_t ret;

	mutex_lock(&ashmem_mutex);
	if (!asma->file || asma->size == 0) {
		mutex_unlock(&ashmem_mutex);
		return -EINVAL;
	}
	vmfile = get_file(asma->file);
	mutex_unlock(&ashmem_mutex);

	ret = vfs_llseek(vmfile, offset, origin);
	if (ret >= 0)
		file->f_pos = vmfile->f_pos;
	fput(vmfile);
	return ret;
}

static inline vm_flags_t calc_vm_may_flags(unsigned long prot)
{
	return (prot & PROT_READ ? VM_MAYREAD : 0) |
	       (prot & PROT_WRITE ? VM_MAYWRITE : 0) |
	       (prot & PROT_EXEC ? VM_MAYEXEC : 0);
}

static int ashmem_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct ashmem_area *asma = file->private_data;
	int ret = 0;

	mutex_lock(&ashmem_mutex);
	if (!asma->size) {
		ret = -EINVAL;
		goto out;
	}

	if (vma->vm_end - vma->vm_start > PAGE_ALIGN(asma->size)) {
		ret = -EINVAL;
		goto out;
	}

	if ((vma->vm_flags & ~calc_vm_prot_bits(asma->prot_mask, 0)) &
	    calc_vm_prot_bits(PROT_READ | PROT_WRITE | PROT_EXEC, 0)) {
		ret = -EPERM;
		goto out;
	}
	vm_flags_clear(vma, calc_vm_may_flags(~asma->prot_mask));

	if (!asma->file) {
		char *name = ASHMEM_NAME_DEF;
		struct file *vmfile;

		if (asma->name[ASHMEM_NAME_PREFIX_LEN] != '\0')
			name = asma->name;

		vmfile = shmem_file_setup(name, asma->size, vma->vm_flags);
		if (IS_ERR(vmfile)) {
			ret = PTR_ERR(vmfile);
			goto out;
		}
		vmfile->f_mode |= FMODE_LSEEK;
		asma->file = vmfile;
	}

	vma_set_file(vma, asma->file);
	if (asma->file->f_op && asma->file->f_op->mmap)
		ret = asma->file->f_op->mmap(asma->file, vma);

out:
	mutex_unlock(&ashmem_mutex);
	return ret;
}

static int ashmem_pin(struct ashmem_area *asma, size_t pgstart, size_t pgend)
{
	struct ashmem_range *range, *next;
	int ret = ASHMEM_NOT_PURGED;

	list_for_each_entry_safe(range, next, &asma->unpinned_list, unpinned) {
		if (range->pgstart > pgend)
			break;
		if (range->pgend >= pgstart) {
			if (range->purged == ASHMEM_WAS_PURGED)
				ret = ASHMEM_WAS_PURGED;
			if (pgstart <= range->pgstart && pgend >= range->pgend) {
				range_del(range);
			} else if (pgstart <= range->pgstart) {
				range->pgstart = pgend + 1;
			} else if (pgend >= range->pgend) {
				range->pgend = pgstart - 1;
			} else {
				struct ashmem_range *split =
					kmem_cache_alloc(ashmem_range_cachep, GFP_KERNEL);
				if (!split)
					return -ENOMEM;
				split->asma = asma;
				split->pgstart = pgend + 1;
				split->pgend = range->pgend;
				split->purged = range->purged;
				range->pgend = pgstart - 1;
				list_add(&split->unpinned, &range->unpinned);
				if (range_on_lru(split))
					list_add_tail(&split->lru, &ashmem_lru_list);
			}
		}
	}
	return ret;
}

static int ashmem_unpin(struct ashmem_area *asma, size_t pgstart, size_t pgend)
{
	struct ashmem_range *range, *next;

	list_for_each_entry_safe(range, next, &asma->unpinned_list, unpinned) {
		if (range->pgstart > pgend + 1)
			break;
		if (range->pgend + 1 >= pgstart && range->purged == ASHMEM_NOT_PURGED) {
			if (range->pgstart <= pgstart && range->pgend >= pgend)
				return 0;
			pgstart = min(pgstart, range->pgstart);
			pgend = max(pgend, range->pgend);
			range_del(range);
		}
	}

	range = kmem_cache_alloc(ashmem_range_cachep, GFP_KERNEL);
	if (!range)
		return -ENOMEM;
	range->asma = asma;
	range->pgstart = pgstart;
	range->pgend = pgend;
	range->purged = ASHMEM_NOT_PURGED;
	list_add_tail(&range->unpinned, &asma->unpinned_list);
	list_add_tail(&range->lru, &ashmem_lru_list);
	return 0;
}

static int ashmem_pin_unpin(struct ashmem_area *asma, unsigned long cmd, void __user *p)
{
	struct ashmem_pin pin;
	size_t pgstart, pgend;
	int ret = -EINVAL;

	if (copy_from_user(&pin, p, sizeof(pin)))
		return -EFAULT;

	mutex_lock(&ashmem_mutex);
	if (!asma->file)
		goto out;

	if (!pin.len)
		pin.len = PAGE_ALIGN(asma->size) - pin.offset;

	if ((pin.offset | pin.len) & ~PAGE_MASK)
		goto out;
	if (((__u32)-1) - pin.offset < pin.len)
		goto out;
	if (PAGE_ALIGN(asma->size) < pin.offset + pin.len)
		goto out;

	pgstart = pin.offset / PAGE_SIZE;
	pgend = pgstart + (pin.len / PAGE_SIZE) - 1;

	switch (cmd) {
	case ASHMEM_PIN:
		ret = ashmem_pin(asma, pgstart, pgend);
		break;
	case ASHMEM_UNPIN:
		ret = ashmem_unpin(asma, pgstart, pgend);
		break;
	case ASHMEM_GET_PIN_STATUS: {
		struct ashmem_range *range;
		ret = ASHMEM_IS_PINNED;
		list_for_each_entry(range, &asma->unpinned_list, unpinned) {
			if (pgstart <= range->pgend && pgend >= range->pgstart) {
				ret = ASHMEM_IS_UNPINNED;
				break;
			}
		}
		break;
	}
	}
out:
	mutex_unlock(&ashmem_mutex);
	return ret;
}

static long ashmem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ashmem_area *asma = file->private_data;
	long ret = -ENOTTY;

	switch (cmd) {
	case ASHMEM_SET_NAME: {
		char local_name[ASHMEM_NAME_LEN];
		if (copy_from_user(local_name, (void __user *)arg, ASHMEM_NAME_LEN))
			return -EFAULT;
		local_name[ASHMEM_NAME_LEN - 1] = '\0';
		mutex_lock(&ashmem_mutex);
		if (asma->file) {
			mutex_unlock(&ashmem_mutex);
			return -EINVAL;
		}
		strscpy(asma->name + ASHMEM_NAME_PREFIX_LEN, local_name, ASHMEM_NAME_LEN);
		mutex_unlock(&ashmem_mutex);
		ret = 0;
		break;
	}
	case ASHMEM_GET_NAME: {
		char local_name[ASHMEM_NAME_LEN];
		mutex_lock(&ashmem_mutex);
		if (asma->name[ASHMEM_NAME_PREFIX_LEN] != '\0')
			strscpy(local_name, asma->name + ASHMEM_NAME_PREFIX_LEN, ASHMEM_NAME_LEN);
		else
			strscpy(local_name, ASHMEM_NAME_DEF, ASHMEM_NAME_LEN);
		mutex_unlock(&ashmem_mutex);
		if (copy_to_user((void __user *)arg, local_name, ASHMEM_NAME_LEN))
			return -EFAULT;
		ret = 0;
		break;
	}
	case ASHMEM_SET_SIZE:
		mutex_lock(&ashmem_mutex);
		if (asma->file)
			ret = -EINVAL;
		else {
			asma->size = (size_t)arg;
			ret = 0;
		}
		mutex_unlock(&ashmem_mutex);
		break;
	case ASHMEM_GET_SIZE:
		ret = asma->size;
		break;
	case ASHMEM_SET_PROT_MASK:
		mutex_lock(&ashmem_mutex);
		if ((asma->prot_mask & arg) != arg)
			ret = -EINVAL;
		else {
			asma->prot_mask = arg;
			ret = 0;
		}
		mutex_unlock(&ashmem_mutex);
		break;
	case ASHMEM_GET_PROT_MASK:
		ret = asma->prot_mask;
		break;
	case ASHMEM_PIN:
	case ASHMEM_UNPIN:
	case ASHMEM_GET_PIN_STATUS:
		ret = ashmem_pin_unpin(asma, cmd, (void __user *)arg);
		break;
	case ASHMEM_PURGE_ALL_CACHES:
		ret = 0;
		break;
	case ASHMEM_GET_FILE_ID:
		if (!asma->file)
			ret = -EINVAL;
		else {
			unsigned long id = (unsigned long)file_inode(asma->file)->i_ino;
			ret = put_user(id, (unsigned long __user *)arg);
		}
		break;
	}

	return ret;
}

#ifdef CONFIG_COMPAT
static long ashmem_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ashmem_area *asma = file->private_data;

	switch (cmd) {
	case COMPAT_ASHMEM_SET_SIZE:
		return ashmem_ioctl(file, ASHMEM_SET_SIZE, (unsigned long)(u32)arg);
	case COMPAT_ASHMEM_SET_PROT_MASK:
		return ashmem_ioctl(file, ASHMEM_SET_PROT_MASK, (unsigned long)(u32)arg);
	case COMPAT_ASHMEM_GET_FILE_ID:
		if (!asma->file)
			return -EINVAL;
		else {
			compat_ulong_t id = (compat_ulong_t)file_inode(asma->file)->i_ino;
			return put_user(id, (compat_ulong_t __user *)compat_ptr(arg));
		}
	case ASHMEM_SET_NAME:
	case ASHMEM_GET_NAME:
	case ASHMEM_PIN:
	case ASHMEM_UNPIN:
	case ASHMEM_GET_PIN_STATUS:
		return ashmem_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
	default:
		return ashmem_ioctl(file, cmd, arg);
	}
}
#endif

static const struct file_operations ashmem_fops = {
	.owner		= THIS_MODULE,
	.open		= ashmem_open,
	.release	= ashmem_release,
	.read_iter	= ashmem_read_iter,
	.llseek		= ashmem_llseek,
	.mmap		= ashmem_mmap,
	.unlocked_ioctl	= ashmem_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl	= ashmem_compat_ioctl,
#else
	.compat_ioctl	= compat_ptr_ioctl,
#endif
};

static struct miscdevice ashmem_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "ashmem",
	.fops	= &ashmem_fops,
	.mode	= 0666,
};

static int __init ashmem_compat_init(void)
{
	int ret;

	ashmem_area_cachep = kmem_cache_create("ashmem_area_cache",
					       sizeof(struct ashmem_area),
					       0, 0, NULL);
	if (!ashmem_area_cachep)
		return -ENOMEM;

	ashmem_range_cachep = kmem_cache_create("ashmem_range_cache",
						sizeof(struct ashmem_range),
						0, 0, NULL);
	if (!ashmem_range_cachep) {
		kmem_cache_destroy(ashmem_area_cachep);
		return -ENOMEM;
	}

	ret = misc_register(&ashmem_misc);
	if (ret) {
		kmem_cache_destroy(ashmem_range_cachep);
		kmem_cache_destroy(ashmem_area_cachep);
		return ret;
	}

	pr_info("ashmem_compat: registered /dev/ashmem\n");
	return 0;
}

static void __exit ashmem_compat_exit(void)
{
	misc_deregister(&ashmem_misc);
	kmem_cache_destroy(ashmem_range_cachep);
	kmem_cache_destroy(ashmem_area_cachep);
}

module_init(ashmem_compat_init);
module_exit(ashmem_compat_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("C /dev/ashmem compatibility driver for ACK 6.18");
