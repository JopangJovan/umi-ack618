/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _DEVICE_INFO_COMPAT_H_
#define _DEVICE_INFO_COMPAT_H_

/* Minimal compatibility stubs when SM8250 ACK 6.18 builds without Oplus boot/cdt drivers */
static inline int get_project(void) { return 0; }
static inline int get_PCB_Version(void) { return 0; }
static inline int get_Modem_Version(void) { return 0; }
static inline int get_Operator_Version(void) { return 0; }
static inline int of_fdt_get_ddrtype(void) { return -1; }

#endif /* _DEVICE_INFO_COMPAT_H_ */
