# SPDX-License-Identifier: GPL-2.0-only
# Loadable kernel modules (.ko) ported from OnePlus 15 (sm8850) for ACK 6.18.

ccflags-y += -I$(srctree)

# Power & Freezer
obj-m += oplus_hans.o
oplus_hans-y := hans/hans.o hans/hans_help.o hans/hans_netfilter.o

obj-m += oplus_procs_load.o
oplus_procs_load-y := power/oplus_procs_load.o

obj-m += oplus_freeze_process_hook.o
oplus_freeze_process_hook-y := power/oplus_freeze_process_hook.o

obj-m += oplus_standby_netlink.o
oplus_standby_netlink-y := power/standby_netlink/standby_netlink.o \
	power/standby_netlink/netlink_handler.o \
	power/standby_netlink/standby_netlink_deps.o

# Memory Management
obj-m += oplus_proactive_compact.o
oplus_proactive_compact-y := mm/proactive_compact.o

obj-m += oplus_kswapd_opt.o
oplus_kswapd_opt-y := mm/kswapd_opt.o

obj-m += oplus_dynamic_readahead.o
oplus_dynamic_readahead-y := mm/dynamic_readahead.o

obj-m += oplus_mglru_opt.o
oplus_mglru_opt-y := mm/mglru_opt.o

obj-m += oplus_kshrink_slabd.o
oplus_kshrink_slabd-y := mm/kshrink_slabd.o

obj-m += oplus_pcppages_opt.o
oplus_pcppages_opt-y := mm/pcppages_opt.o

obj-m += oplus_sigkill_diagnosis.o
oplus_sigkill_diagnosis-y := mm/sigkill_diagnosis.o

# Network
obj-m += oplus_game_first.o
oplus_game_first-y := network/oplus_game_first.o
