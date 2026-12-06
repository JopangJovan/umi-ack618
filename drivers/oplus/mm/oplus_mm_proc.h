/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _OPLUS_MM_PROC_H_
#define _OPLUS_MM_PROC_H_

#include <linux/fs.h>
#include <linux/proc_fs.h>

/* Create /proc/oplus_mem only if it does not already exist, avoiding duplicate WARN traces. */
static inline void oplus_ensure_proc_mem_dir(void)
{
	struct file *f = filp_open("/proc/oplus_mem", O_RDONLY | O_DIRECTORY, 0);

	if (!IS_ERR(f)) {
		filp_close(f, NULL);
		return;
	}
	proc_mkdir("oplus_mem", NULL);
}

#endif /* _OPLUS_MM_PROC_H_ */
