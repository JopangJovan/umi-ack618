# SPDX-License-Identifier: GPL-2.0-only
# Loadable kernel modules (.ko) ported from OnePlus 15 (sm8850) for ACK 6.18.

obj-m += oplus_hans.o
oplus_hans-y := hans/hans.o hans/hans_help.o hans/hans_netfilter.o
ccflags-y += -I$(srctree)

obj-m += oplus_proactive_compact.o
oplus_proactive_compact-y := mm/proactive_compact.o

obj-m += oplus_kswapd_opt.o
oplus_kswapd_opt-y := mm/kswapd_opt.o

obj-m += oplus_dynamic_readahead.o
oplus_dynamic_readahead-y := mm/dynamic_readahead.o
