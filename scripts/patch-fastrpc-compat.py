#!/usr/bin/env python3
"""Add Qualcomm 4.19 downstream FastRPC ioctl compatibility to mainline drivers/misc/fastrpc.c.

Dispatches Qualcomm 4.19 ABI ioctls FIRST in fastrpc_device_ioctl so 0xc0105201
(4.19 INVOKE vs mainline ALLOC_DMA_BUFF) and 0xc0105203 (4.19 MUNMAP vs mainline
INVOKE) never collide and cause DMA allocation panics.
"""
import sys
from pathlib import Path

p = Path(sys.argv[1])
s = p.read_text()

MARKER = "FASTRPC_419_IOCTL_INIT"
if MARKER in s:
    print("fastrpc.c already patched with 4.19 compat ioctls")
    sys.exit(0)

COMPAT_CODE = r"""
/* --- Qualcomm 4.19 downstream FastRPC ioctl compatibility (for libsdsprpc.so / sscrpcd) --- */
struct fastrpc_419_remote_arg {
	__u64 pv;
	__u64 len;
};

struct fastrpc_419_invoke {
	__u32 handle;
	__u32 sc;
	__u64 pra;
};

struct fastrpc_419_invoke_fd {
	struct fastrpc_419_invoke inv;
	__u64 fds;
};

struct fastrpc_419_invoke_attrs {
	struct fastrpc_419_invoke inv;
	__u64 fds;
	__u64 attrs;
};

struct fastrpc_419_invoke_crc {
	struct fastrpc_419_invoke inv;
	__u64 fds;
	__u64 attrs;
	__u64 crc;
};

struct fastrpc_419_invoke_perf {
	struct fastrpc_419_invoke inv;
	__u64 fds;
	__u64 attrs;
	__u64 crc;
	__u64 perf_kernel;
	__u64 perf_dsp;
};

struct fastrpc_419_init {
	__u32 flags;
	__u32 pad;
	__u64 file;
	__u32 filelen;
	__s32 filefd;
	__u64 mem;
	__u32 memlen;
	__s32 memfd;
};

struct fastrpc_419_init_attrs {
	struct fastrpc_419_init init;
	__u32 attrs;
	__u32 siglen;
};

struct fastrpc_419_control {
	__u32 req;
	__u32 data[2];
};

struct fastrpc_419_cap {
	__u32 domain;
	__u32 attribute_id;
	__u32 capability;
};

#define FASTRPC_419_IOCTL_INVOKE	_IOWR('R', 1, struct fastrpc_419_invoke)
#define FASTRPC_419_IOCTL_MMAP		_IOWR('R', 2, struct fastrpc_req_mmap)
#define FASTRPC_419_IOCTL_MUNMAP	_IOWR('R', 3, struct fastrpc_req_munmap)
#define FASTRPC_419_IOCTL_INVOKE_FD4	_IOWR('R', 4, struct fastrpc_419_invoke_fd)
#define FASTRPC_419_IOCTL_SETMODE	_IOWR('R', 5, __u32)
#define FASTRPC_419_IOCTL_INIT		_IOWR('R', 6, struct fastrpc_419_init)
#define FASTRPC_419_IOCTL_INVOKE_ATTRS7	_IOWR('R', 7, struct fastrpc_419_invoke_attrs)
#define FASTRPC_419_IOCTL_GETINFO	_IOWR('R', 8, __u32)
#define FASTRPC_419_IOCTL_INVOKE_FD	_IOWR('R', 9, struct fastrpc_419_invoke_fd)
#define FASTRPC_419_IOCTL_INIT_ATTRS	_IOWR('R', 10, struct fastrpc_419_init_attrs)
#define FASTRPC_419_IOCTL_INVOKE_CRC11	_IOWR('R', 11, struct fastrpc_419_invoke_crc)
#define FASTRPC_419_IOCTL_CONTROL	_IOWR('R', 12, struct fastrpc_419_control)
#define FASTRPC_419_IOCTL_INVOKE_ATTRS	_IOWR('R', 13, struct fastrpc_419_invoke_attrs)
#define FASTRPC_419_IOCTL_INVOKE_ATTRS24 _IOWR('R', 13, struct fastrpc_419_invoke_fd)
#define FASTRPC_419_IOCTL_MUNMAP_64	_IOWR('R', 16, struct fastrpc_req_munmap)
#define FASTRPC_419_IOCTL_GET_CAP	_IOWR('R', 17, struct fastrpc_419_cap)
#define FASTRPC_419_IOCTL_INVOKE_CRC24	_IOWR('R', 18, struct fastrpc_419_invoke_fd)
#define FASTRPC_419_IOCTL_INVOKE_PERF	_IOWR('R', 21, struct fastrpc_419_invoke_perf)

static int fastrpc_419_do_invoke(struct fastrpc_user *fl, u32 handle, u32 sc,
				 u64 pra_ptr, u64 fds_ptr, u64 attrs_ptr)
{
	struct fastrpc_invoke_args *args = NULL;
	struct fastrpc_419_remote_arg *ra = NULL;
	s32 *fds = NULL;
	u32 *attrs = NULL;
	u32 nscalars, i;
	int err;

	nscalars = REMOTE_SCALARS_LENGTH(sc);
	if (nscalars) {
		args = kcalloc(nscalars, sizeof(*args), GFP_KERNEL);
		ra = kcalloc(nscalars, sizeof(*ra), GFP_KERNEL);
		if (!args || !ra) {
			err = -ENOMEM;
			goto out;
		}
		if (copy_from_user(ra, (void __user *)(uintptr_t)pra_ptr,
				   nscalars * sizeof(*ra))) {
			err = -EFAULT;
			goto out;
		}
		if (fds_ptr) {
			fds = kcalloc(nscalars, sizeof(*fds), GFP_KERNEL);
			if (!fds) {
				err = -ENOMEM;
				goto out;
			}
			if (copy_from_user(fds, (void __user *)(uintptr_t)fds_ptr,
					   nscalars * sizeof(*fds))) {
				err = -EFAULT;
				goto out;
			}
		}
		if (attrs_ptr) {
			attrs = kcalloc(nscalars, sizeof(*attrs), GFP_KERNEL);
			if (!attrs) {
				err = -ENOMEM;
				goto out;
			}
			if (copy_from_user(attrs, (void __user *)(uintptr_t)attrs_ptr,
					   nscalars * sizeof(*attrs))) {
				err = -EFAULT;
				goto out;
			}
		}
		for (i = 0; i < nscalars; i++) {
			args[i].ptr = ra[i].pv;
			args[i].length = ra[i].len;
			args[i].fd = -1;
			args[i].attr = 0;
		}
	}

	err = fastrpc_internal_invoke(fl, false, handle, sc, args);
out:
	kfree(attrs);
	kfree(fds);
	kfree(ra);
	kfree(args);
	return err;
}

static int fastrpc_419_init_create_static(struct fastrpc_user *fl,
					  const struct fastrpc_419_init *init)
{
	struct fastrpc_invoke_args *args;
	struct fastrpc_phy_page pages[1] = { };
	char *name;
	int err;
	struct {
		int client_id;
		u32 namelen;
		u32 pageslen;
	} inbuf;
	u32 sc;

	if (!init->file || !init->filelen || init->filelen > INIT_FILE_NAMELEN_MAX)
		return fastrpc_init_attach(fl, SENSORS_PD);

	args = kcalloc(FASTRPC_CREATE_STATIC_PROCESS_NARGS, sizeof(*args), GFP_KERNEL);
	if (!args)
		return -ENOMEM;

	name = memdup_user((void __user *)(uintptr_t)init->file, init->filelen);
	if (IS_ERR(name)) {
		kfree(args);
		return PTR_ERR(name);
	}

	inbuf.client_id = fl->client_id;
	inbuf.namelen = init->filelen;
	inbuf.pageslen = 0;

	if (init->memlen && !fl->cctx->remote_heap) {
		err = fastrpc_remote_heap_alloc(fl, fl->sctx->dev, init->memlen,
						&fl->cctx->remote_heap);
		if (err) {
			kfree(name);
			kfree(args);
			return err;
		}
		inbuf.pageslen = 1;
	}

	fl->pd = USER_PD;
	args[0].ptr = (u64)(uintptr_t)&inbuf;
	args[0].length = sizeof(inbuf);
	args[0].fd = -1;

	args[1].ptr = (u64)(uintptr_t)name;
	args[1].length = inbuf.namelen;
	args[1].fd = -1;

	if (fl->cctx->remote_heap) {
		pages[0].addr = fl->cctx->remote_heap->dma_addr;
		pages[0].size = fl->cctx->remote_heap->size;
	}
	args[2].ptr = (u64)(uintptr_t)pages;
	args[2].length = sizeof(*pages);
	args[2].fd = -1;

	sc = FASTRPC_SCALARS(FASTRPC_RMID_INIT_CREATE_STATIC, 3, 0);
	err = fastrpc_internal_invoke(fl, true, FASTRPC_INIT_HANDLE, sc, args);
	kfree(name);
	kfree(args);
	return err;
}

static bool fastrpc_419_compat_ioctl(struct fastrpc_user *fl, unsigned int cmd,
				     unsigned long arg, long *out_err)
{
	char __user *argp = (char __user *)arg;

	switch (cmd) {
	case FASTRPC_419_IOCTL_SETMODE:
		*out_err = 0;
		return true;
	case FASTRPC_419_IOCTL_GETINFO: {
		u32 val = fl->cctx ? fl->cctx->domain_id : 0;
		*out_err = copy_to_user(argp, &val, sizeof(val)) ? -EFAULT : 0;
		return true;
	}
	case FASTRPC_419_IOCTL_CONTROL: {
		struct fastrpc_419_control ctrl;
		if (copy_from_user(&ctrl, argp, sizeof(ctrl))) {
			*out_err = -EFAULT;
			return true;
		}
		if (ctrl.req == 2) {
			ctrl.data[0] = 0;
			if (copy_to_user(argp, &ctrl, sizeof(ctrl))) {
				*out_err = -EFAULT;
				return true;
			}
		}
		*out_err = 0;
		return true;
	}
	case FASTRPC_419_IOCTL_INIT:
	case FASTRPC_419_IOCTL_INIT_ATTRS: {
		struct fastrpc_419_init init;
		if (copy_from_user(&init, argp, sizeof(init))) {
			*out_err = -EFAULT;
			return true;
		}
		if (init.flags == 2)
			*out_err = fastrpc_419_init_create_static(fl, &init);
		else if (init.flags == 3)
			*out_err = fastrpc_init_attach(fl, SENSORS_PD);
		else
			*out_err = fastrpc_init_attach(fl, ROOT_PD);
		return true;
	}
	case FASTRPC_419_IOCTL_INVOKE: {
		struct fastrpc_419_invoke inv;
		if (copy_from_user(&inv, argp, sizeof(inv))) {
			*out_err = -EFAULT;
			return true;
		}
		*out_err = fastrpc_419_do_invoke(fl, inv.handle, inv.sc, inv.pra, 0, 0);
		return true;
	}
	case FASTRPC_419_IOCTL_INVOKE_FD4:
	case FASTRPC_419_IOCTL_INVOKE_FD:
	case FASTRPC_419_IOCTL_INVOKE_ATTRS24:
	case FASTRPC_419_IOCTL_INVOKE_CRC24: {
		struct fastrpc_419_invoke_fd inv;
		if (copy_from_user(&inv, argp, sizeof(inv))) {
			*out_err = -EFAULT;
			return true;
		}
		*out_err = fastrpc_419_do_invoke(fl, inv.inv.handle, inv.inv.sc,
						 inv.inv.pra, inv.fds, 0);
		return true;
	}
	case FASTRPC_419_IOCTL_INVOKE_ATTRS7:
	case FASTRPC_419_IOCTL_INVOKE_ATTRS:
	case FASTRPC_419_IOCTL_INVOKE_CRC11:
	case FASTRPC_419_IOCTL_INVOKE_PERF: {
		struct fastrpc_419_invoke_attrs inv;
		if (copy_from_user(&inv, argp, sizeof(inv))) {
			*out_err = -EFAULT;
			return true;
		}
		*out_err = fastrpc_419_do_invoke(fl, inv.inv.handle, inv.inv.sc,
						 inv.inv.pra, inv.fds, inv.attrs);
		return true;
	}
	case FASTRPC_419_IOCTL_GET_CAP: {
		struct fastrpc_419_cap cap;
		if (copy_from_user(&cap, argp, sizeof(cap))) {
			*out_err = -EFAULT;
			return true;
		}
		cap.capability = 0;
		*out_err = copy_to_user(argp, &cap, sizeof(cap)) ? -EFAULT : 0;
		return true;
	}
	case FASTRPC_419_IOCTL_MMAP: {
		struct fastrpc_req_mmap req;
		if (copy_from_user(&req, argp, sizeof(req))) {
			*out_err = -EFAULT;
			return true;
		}
		if (!req.size || req.size > (64UL * 1024 * 1024)) {
			*out_err = -EINVAL;
			return true;
		}
		*out_err = fastrpc_req_mmap(fl, argp);
		return true;
	}
	case FASTRPC_419_IOCTL_MUNMAP:
	case FASTRPC_419_IOCTL_MUNMAP_64:
		*out_err = fastrpc_req_munmap(fl, argp);
		return true;
	default:
		return false;
	}
}
"""

anchor = "static long fastrpc_device_ioctl(struct file *file, unsigned int cmd,"
if anchor not in s:
    raise SystemExit("Could not find fastrpc_device_ioctl anchor")

s = s.replace(anchor, COMPAT_CODE + "\n" + anchor, 1)

old_switch = """\tswitch (cmd) {
\tcase FASTRPC_IOCTL_INVOKE:"""
new_switch = """\t{
\t\tlong compat_err = 0;
\t\tif (fastrpc_419_compat_ioctl(fl, cmd, arg, &compat_err))
\t\t\treturn compat_err;
\t}

\tswitch (cmd) {
\tcase FASTRPC_IOCTL_INVOKE:"""

idx = s.index(anchor)
before, after = s[:idx], s[idx:]
if old_switch not in after:
    raise SystemExit("Could not find switch (cmd) in fastrpc_device_ioctl")
after = after.replace(old_switch, new_switch, 1)
old_name = """\tfdev->miscdev.name = devm_kasprintf(dev, GFP_KERNEL, "fastrpc-%s%s",
\t\t\t\t\t    domain, is_secured ? "-secure" : "");"""
new_name = """\tif (!is_secured && !strcmp(domain, "sdsp"))
\t\tfdev->miscdev.name = "adsprpc-smd";
\telse
\t\tfdev->miscdev.name = devm_kasprintf(dev, GFP_KERNEL, "fastrpc-%s%s",
\t\t\t\t\t\t    domain, is_secured ? "-secure" : "");"""
if old_name in after:
    after = after.replace(old_name, new_name, 1)
old_enotty = "\tdefault:\n\t\terr = -ENOTTY;"
new_enotty = "\tdefault:\n\t\tpr_warn_ratelimited(\"fastrpc: unhandled ioctl 0x%x (nr=%u size=%u)\\n\", cmd, _IOC_NR(cmd), _IOC_SIZE(cmd));\n\t\terr = -ENOTTY;"
if old_enotty in after:
    after = after.replace(old_enotty, new_enotty, 1)
old_alloc = "\tfl->sctx = fastrpc_session_alloc(fl);\n\tif (!fl->sctx) {"
new_alloc = "\tfl->sctx = fastrpc_session_alloc(fl);\n\tif (!fl->sctx) {\n\t\tint __tries;\n\t\tfor (__tries = 0; __tries < 50 && !fl->sctx; __tries++) {\n\t\t\tschedule_timeout_interruptible(msecs_to_jiffies(20));\n\t\t\tfl->sctx = fastrpc_session_alloc(fl);\n\t\t}\n\t}\n\tif (!fl->sctx) {"
if old_alloc in before:
    before = before.replace(old_alloc, new_alloc, 1)
old_wait = "\t\terr = wait_for_completion_interruptible(&ctx->work);"
new_wait = "\t\terr = wait_for_completion_state(&ctx->work, TASK_INTERRUPTIBLE | TASK_FREEZABLE);"
if old_wait in before:
    before = before.replace(old_wait, new_wait, 1)
    print("Patched fastrpc_internal_invoke to use TASK_FREEZABLE across s2idle")
old_misc = "\terr = misc_register(&fdev->miscdev);"
new_misc = "\tfdev->miscdev.mode = 0666;\n\terr = misc_register(&fdev->miscdev);"
if old_misc in after:
    after = after.replace(old_misc, new_misc, 1)
p.write_text(before + after)
print("Patched drivers/misc/fastrpc.c with Qualcomm 4.19 FastRPC ioctl compatibility + adsprpc-smd name")
