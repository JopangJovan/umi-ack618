#!/usr/bin/env python3
"""Add Qualcomm 4.19 downstream FastRPC ioctl compatibility to mainline drivers/misc/fastrpc.c.

Allows stock API 30 /vendor/bin/sscrpcd + /vendor/lib64/libsdsprpc.so (SLPI Sensors)
to talk directly to mainline /dev/fastrpc-sdsp (symlinked as /dev/sdsprpc-smd).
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

struct fastrpc_419_control {
	__u32 req;
	__u32 data[2];
};

#define FASTRPC_419_IOCTL_INVOKE	_IOWR('R', 1, struct fastrpc_419_invoke)
#define FASTRPC_419_IOCTL_MMAP		_IOWR('R', 2, struct fastrpc_req_mmap)
#define FASTRPC_419_IOCTL_MUNMAP	_IOWR('R', 3, struct fastrpc_req_munmap)
#define FASTRPC_419_IOCTL_SETMODE	_IOWR('R', 5, __u32)
#define FASTRPC_419_IOCTL_INIT		_IOWR('R', 6, struct fastrpc_419_init)
#define FASTRPC_419_IOCTL_GETINFO	_IOWR('R', 8, __u32)
#define FASTRPC_419_IOCTL_INVOKE_FD	_IOWR('R', 9, struct fastrpc_419_invoke_fd)
#define FASTRPC_419_IOCTL_CONTROL	_IOWR('R', 12, struct fastrpc_419_control)
#define FASTRPC_419_IOCTL_INVOKE_ATTRS	_IOWR('R', 13, struct fastrpc_419_invoke_attrs)
#define FASTRPC_419_IOCTL_INVOKE_ATTRS24 _IOWR('R', 13, struct fastrpc_419_invoke_fd)
#define FASTRPC_419_IOCTL_INVOKE_CRC24	_IOWR('R', 18, struct fastrpc_419_invoke_fd)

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
			args[i].fd = fds ? fds[i] : -1;
			args[i].attr = attrs ? attrs[i] : 0;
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

static long fastrpc_419_compat_ioctl(struct fastrpc_user *fl, unsigned int cmd,
				     unsigned long arg)
{
	char __user *argp = (char __user *)arg;

	switch (cmd) {
	case FASTRPC_419_IOCTL_SETMODE:
		return 0;
	case FASTRPC_419_IOCTL_GETINFO: {
		u32 val = fl->cctx ? fl->cctx->domain_id : 0;
		if (copy_to_user(argp, &val, sizeof(val)))
			return -EFAULT;
		return 0;
	}
	case FASTRPC_419_IOCTL_CONTROL: {
		struct fastrpc_419_control ctrl;
		if (copy_from_user(&ctrl, argp, sizeof(ctrl)))
			return -EFAULT;
		if (ctrl.req == 2) {
			ctrl.data[0] = 0;
			if (copy_to_user(argp, &ctrl, sizeof(ctrl)))
				return -EFAULT;
		}
		return 0;
	}
	case FASTRPC_419_IOCTL_INIT: {
		struct fastrpc_419_init init;
		if (copy_from_user(&init, argp, sizeof(init)))
			return -EFAULT;
		if (init.flags == 2 || init.flags == 3)
			return fastrpc_init_attach(fl, SENSORS_PD);
		return fastrpc_init_attach(fl, ROOT_PD);
	}
	case FASTRPC_419_IOCTL_INVOKE: {
		struct fastrpc_419_invoke inv;
		if (copy_from_user(&inv, argp, sizeof(inv)))
			return -EFAULT;
		return fastrpc_419_do_invoke(fl, inv.handle, inv.sc, inv.pra, 0, 0);
	}
	case FASTRPC_419_IOCTL_INVOKE_FD:
	case FASTRPC_419_IOCTL_INVOKE_ATTRS24:
	case FASTRPC_419_IOCTL_INVOKE_CRC24: {
		struct fastrpc_419_invoke_fd inv;
		if (copy_from_user(&inv, argp, sizeof(inv)))
			return -EFAULT;
		return fastrpc_419_do_invoke(fl, inv.inv.handle, inv.inv.sc,
					     inv.inv.pra, inv.fds, 0);
	}
	case FASTRPC_419_IOCTL_INVOKE_ATTRS: {
		struct fastrpc_419_invoke_attrs inv;
		if (copy_from_user(&inv, argp, sizeof(inv)))
			return -EFAULT;
		return fastrpc_419_do_invoke(fl, inv.inv.handle, inv.inv.sc,
					     inv.inv.pra, inv.fds, inv.attrs);
	}
	case FASTRPC_419_IOCTL_MMAP:
		return fastrpc_req_mmap(fl, argp);
	case FASTRPC_419_IOCTL_MUNMAP:
		return fastrpc_req_munmap(fl, argp);
	default:
		return -ENOTTY;
	}
}
"""

anchor = "static long fastrpc_device_ioctl(struct file *file, unsigned int cmd,"
if anchor not in s:
    raise SystemExit("Could not find fastrpc_device_ioctl anchor")

s = s.replace(anchor, COMPAT_CODE + "\n" + anchor, 1)

old_default = """\tdefault:
\t\terr = -ENOTTY;
\t\tbreak;"""
new_default = """\tdefault:
\t\terr = fastrpc_419_compat_ioctl(fl, cmd, arg);
\t\tbreak;"""

if old_default not in s:
    raise SystemExit("Could not find default: -ENOTTY in fastrpc_device_ioctl")

# Replace the occurrence inside fastrpc_device_ioctl (after anchor)
idx = s.index(anchor)
before, after = s[:idx], s[idx:]
after = after.replace(old_default, new_default, 1)
p.write_text(before + after)
print("Patched drivers/misc/fastrpc.c with Qualcomm 4.19 FastRPC ioctl compatibility")
