// SPDX-License-Identifier: GPL-2.0-only
/*
 * Zero-hook procfs compatibility stub for /proc/oplus_scheduler/sched_assist/*.
 * Satisfies PerformanceService & SchedAssist userspace opens without attaching
 * EEVDF scheduler or page-allocator hotpath hooks.
 */

#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>

#define SA_PROC_BUF_SIZE 128

struct sa_proc_entry_state {
	const char *name;
	struct proc_dir_entry *pde;
	struct mutex lock;
	char buf[SA_PROC_BUF_SIZE];
	size_t len;
};

static struct sa_proc_entry_state sa_entries[] = {
	{ .name = "sched_assist_enabled" },
	{ .name = "sched_assist_scene" },
	{ .name = "sched_impt_task" },
	{ .name = "im_flag_app" },
	{ .name = "ux_task" },
	{ .name = "ux_state" },
	{ .name = "debug_enabled" },
	{ .name = "tids" },
};

static struct proc_dir_entry *root_dir;
static struct proc_dir_entry *sa_dir;
static bool created_root_dir;

static ssize_t sa_stub_read(struct file *file, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	struct sa_proc_entry_state *st = pde_data(file_inode(file));
	char local[SA_PROC_BUF_SIZE];
	size_t len;

	if (!st)
		return -EINVAL;

	mutex_lock(&st->lock);
	len = st->len;
	memcpy(local, st->buf, len);
	mutex_unlock(&st->lock);

	return simple_read_from_buffer(ubuf, count, ppos, local, len);
}

static ssize_t sa_stub_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	struct sa_proc_entry_state *st = pde_data(file_inode(file));
	size_t copy_len;

	if (!st)
		return -EINVAL;

	copy_len = min_t(size_t, count, SA_PROC_BUF_SIZE - 1);
	mutex_lock(&st->lock);
	if (copy_from_user(st->buf, ubuf, copy_len)) {
		mutex_unlock(&st->lock);
		return -EFAULT;
	}
	st->buf[copy_len] = '\0';
	st->len = copy_len;
	mutex_unlock(&st->lock);

	return count;
}

static const struct proc_ops sa_stub_proc_ops = {
	.proc_read = sa_stub_read,
	.proc_write = sa_stub_write,
	.proc_lseek = default_llseek,
};

static int __init oplus_sched_assist_proc_init(void)
{
	struct file *f;
	size_t i;

	f = filp_open("/proc/oplus_scheduler", O_RDONLY | O_DIRECTORY, 0);
	if (!IS_ERR(f)) {
		filp_close(f, NULL);
		sa_dir = proc_mkdir("oplus_scheduler/sched_assist", NULL);
	} else {
		root_dir = proc_mkdir("oplus_scheduler", NULL);
		if (root_dir) {
			created_root_dir = true;
			sa_dir = proc_mkdir("sched_assist", root_dir);
		} else {
			sa_dir = proc_mkdir("oplus_scheduler/sched_assist", NULL);
		}
	}

	if (!sa_dir) {
		pr_err("oplus_sched_assist_proc: failed to create proc dir\n");
		return -ENOMEM;
	}

	for (i = 0; i < ARRAY_SIZE(sa_entries); i++) {
		mutex_init(&sa_entries[i].lock);
		sa_entries[i].buf[0] = '0';
		sa_entries[i].buf[1] = '\n';
		sa_entries[i].buf[2] = '\0';
		sa_entries[i].len = 2;
		sa_entries[i].pde = proc_create_data(sa_entries[i].name, 0666,
						     sa_dir, &sa_stub_proc_ops,
						     &sa_entries[i]);
	}

	pr_info("oplus_sched_assist_proc: created /proc/oplus_scheduler/sched_assist stub\n");
	return 0;
}

static void __exit oplus_sched_assist_proc_exit(void)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(sa_entries); i++) {
		if (sa_entries[i].pde)
			proc_remove(sa_entries[i].pde);
	}
	if (sa_dir)
		proc_remove(sa_dir);
	if (created_root_dir && root_dir)
		proc_remove(root_dir);
}

module_init(oplus_sched_assist_proc_init);
module_exit(oplus_sched_assist_proc_exit);
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("Oplus sched_assist procfs compatibility stub");
MODULE_IMPORT_NS("ANDROID_GKI_VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver");
