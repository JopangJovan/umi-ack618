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

# Memory Management (ashmem_compat.c is compiled built-in via drivers/misc/Makefile)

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

ccflags-y += -I$(src)/mm/mm_osvelte -I$(src)/mm/zstdn/include \
	-I$(src)/compat_inc -I$(src)/cpu/sched_assist -I$(src)/cpu \
	-I$(srctree)/kernel/sched \
	-DCONFIG_OPLUS_VENDOR_QCOM -DCONFIG_OPLUS_FEATURE_MM_OSVELTE=1 \
	-DCONFIG_OPLUS_FEATURE_POWERMODEL -DCONFIG_OPLUS_SYSTEM_KERNEL_QCOM \
	-DCONFIG_OPLUS_SCHED_GROUP_OPT=1 -DCONFIG_OPLUS_CPU_AUDIO_PERF=1 \
	-DCONFIG_DYNAMIC_TUNING_SWAPPINESS -DCONFIG_OPLUS_BALANCE_ANON_FILE_RECLAIM \
	-DCONFIG_OPLUS_EXTRA_FREE_KBYTES -DCONFIG_OPLUS_FEATURE_UXMEM_OPT \
	-DCONFIG_OPLUS_OMRG=1

obj-m += oplus_bsp_mm_osvelte.o
oplus_bsp_mm_osvelte-y := mm/mm_osvelte/common.o \
	mm/mm_osvelte/hooks.o \
	mm/mm_osvelte/logger.o \
	mm/mm_osvelte/lowmem-dbg.o \
	mm/mm_osvelte/mm-config.o \
	mm/mm_osvelte/proc-memstat.o \
	mm/mm_osvelte/sys-ashmem.o \
	mm/mm_osvelte/sys-dmabuf.o \
	mm/mm_osvelte/sys-memstat.o \
	mm/mm_osvelte/vsprintf-dup.o

obj-m += oplus_bsp_file_read_record.o
oplus_bsp_file_read_record-y := mm/file_read_record/file_read_record.o

obj-m += oplus_bsp_look_around.o
oplus_bsp_look_around-y := mm/look_around/look_around.o

obj-m += oplus_bsp_dump_tasks_mem.o
oplus_bsp_dump_tasks_mem-y := mm/dump_tasks_mem/tasks_memory.o

obj-m += oplus_bsp_zram_opt.o
oplus_bsp_zram_opt-y := mm/zram_opt/zram_opt.o

obj-m += oplus_bsp_uxmem_opt.o
oplus_bsp_uxmem_opt-y := mm/uxmem_opt/uxmem_opt.o

obj-m += oplus_bsp_process_reclaim.o
oplus_bsp_process_reclaim-y := mm/process_reclaim/process_reclaim.o

obj-m += oplus_bsp_lz4k.o
oplus_bsp_lz4k-y := mm/hybridswap_zram/lz4k/lz4k.o \
	mm/hybridswap_zram/lz4k/lz4k_compress.o \
	mm/hybridswap_zram/lz4k/lz4k_decompress.o

ccflags-y += -DCONFIG_HYBRIDSWAP -DCONFIG_HYBRIDSWAP_SWAPD -DCONFIG_HYBRIDSWAP_OPLUS_ZRAM -I$(src)/mm/hybridswap_zram -I$(src)/mm/hybridswap_zram/hybridswap
obj-m += oplus_bsp_hybridswap.o
oplus_bsp_hybridswap-y := mm/hybridswap_zram/hybridswap/hybridmain.o \
	mm/hybridswap_zram/hybridswap/hybridswapd.o \
	mm/hybridswap_zram/hybridswap/display.o

# CPU & Scheduler
ccflags-y += -I$(src)/cpu/oplus_omrg -I$(src)/cpu/smart_freq -I$(src)/cpu/power_diag -I$(src)/cpu/thermal -I$(src)/cpu/frame_boost

obj-m += oplus_bsp_sched_assist.o
oplus_bsp_sched_assist-y := cpu/sched_assist/sched_assist.o \
	cpu/sched_assist/sa_common.o \
	cpu/sched_assist/sa_sysfs.o \
	cpu/sched_assist/sa_exec.o \
	cpu/sched_assist/sa_fair.o \
	cpu/sched_assist/sa_jankinfo.o \
	cpu/sched_assist/sa_oemdata.o \
	cpu/sched_assist/sa_priority.o \
	cpu/sched_assist/sa_hmbird.o \
	cpu/sched_assist/sa_group.o \
	cpu/sched_assist/sa_audio.o

obj-m += oplus_bsp_afs_config.o
oplus_bsp_afs_config-y := cpu/afs_config/afs_config.o

obj-m += oplus_freq_qos_arbiter.o
oplus_freq_qos_arbiter-y := cpu/freq_qos_arbiter/qos_arbiter.o

obj-m += oplus_freqqos_monitor.o
oplus_freqqos_monitor-y := cpu/freqqos_monitor/fqm_main.o cpu/freqqos_monitor/fqm_sysfs.o

obj-m += oplus_bsp_waker_identify.o
oplus_bsp_waker_identify-y := cpu/waker_identify/waker_identify.o

obj-m += oplus_bsp_task_cpustats.o
oplus_bsp_task_cpustats-y := cpu/task_cpustats/task_cpustats.o

obj-m += oplus_bsp_omrg.o
oplus_bsp_omrg-y := cpu/oplus_omrg/oplus_omrg.o

obj-m += oplus_bsp_smart_freq.o
oplus_bsp_smart_freq-y := cpu/smart_freq/smart_freq.o

obj-m += oplus_bsp_task_sched.o
oplus_bsp_task_sched-y := cpu/task_sched/task_sched_info.o

obj-m += oplus_bsp_atd.o
oplus_bsp_atd-y := cpu/detection/task_overtime.o

obj-m += oplus_bsp_freq_tune_policy.o
oplus_bsp_freq_tune_policy-y := cpu/freq_tune_policy/oplus_freq_tune_policy.o

obj-m += horae_shell_temp.o
horae_shell_temp-y := cpu/thermal/horae_shell_temp.o

obj-m += oplus_bsp_frame_boost.o
oplus_bsp_frame_boost-y := cpu/frame_boost/cluster_boost.o \
	cpu/frame_boost/frame_boost.o \
	cpu/frame_boost/frame_debug.o \
	cpu/frame_boost/frame_group.o \
	cpu/frame_boost/frame_info.o \
	cpu/frame_boost/frame_sysctl.o \
	cpu/frame_boost/frame_timer.o

obj-m += oplus_bsp_midas.o
oplus_bsp_midas-y := cpu/midas/binder_stats_dev.o \
	cpu/midas/midas_dev.o \
	cpu/midas/midas_ioctl.o \
	cpu/midas/midas_cpu.o \
	cpu/midas/midas_mem.o \
	cpu/midas/midas_module.o

ccflags-y += -I$(src)/cpu/game_opt -DCONFIG_OPLUS_FEATURE_GEAS -DCONFIG_OPLUS_FEATURE_BINDER_STATS_ENABLE
obj-m += oplus_sched_assist_proc.o
oplus_sched_assist_proc-y := cpu/oplus_sched_assist_proc.o
obj-m += oplus_bsp_game_opt.o
oplus_bsp_game_opt-y := cpu/game_opt/cpu_load.o \
	cpu/game_opt/cpufreq_limits.o \
	cpu/game_opt/debug.o \
	cpu/game_opt/early_detect.o \
	cpu/game_opt/game_ctrl.o \
	cpu/game_opt/rt_info.o \
	cpu/game_opt/task_load_track.o \
	cpu/game_opt/task_util.o \
	cpu/game_opt/multi_task_util.o \
	cpu/game_opt/multi_rt_info.o \
	cpu/game_opt/yield_opt.o \
	cpu/game_opt/frame_load.o \
	cpu/game_opt/frame_sync.o \
	cpu/game_opt/task_boost/heavy_task_boost.o \
	cpu/game_opt/task_boost/boost_proc.o \
	cpu/game_opt/frame_detect/frame_detect.o \
	cpu/game_opt/oem_data/game_oem_data.o \
	cpu/game_opt/critical_task_boost.o \
	cpu/game_opt/geas_ctrl.o \
	cpu/game_opt/hybrid_frame_sync.o \
	cpu/game_opt/game_sysctl.o \
	cpu/game_opt/rwsem_opt.o

# Network
ccflags-y += -DQCOM_PLATFORM
ccflags-y += -I$(src)/network/data_module/include
ccflags-y += -I$(src)/network/data_module
ccflags-y += -I$(src)/network/linkpower_module
ccflags-y += -I$(src)/network/oplus_network_tuning

obj-m += oplus_game_first.o
oplus_game_first-y := network/oplus_game_first.o

obj-m += oplus_network_app_monitor.o
oplus_network_app_monitor-y := network/oplus_apps_monitor/oplus_apps_monitor.o \
	network/oplus_apps_monitor/oplus_apps_power_monitor.o

obj-m += oplus_network_dns_hook.o
oplus_network_dns_hook-y := network/oplus_dns_hook/oplus_dns_hook.o

obj-m += oplus_network_qr_scan.o
oplus_network_qr_scan-y := network/oplus_qr_scan/oplus_qr_scan.o

obj-m += oplus_network_score.o
oplus_network_score-y := network/oplus_score/oplus_score.o

obj-m += oplus_network_stats_calc.o
oplus_network_stats_calc-y := network/oplus_stats_calc/oplus_stats_calc.o

obj-m += oplus_network_vnet.o
oplus_network_vnet-y := network/oplus_vnet/oplus_vnet.o

obj-m += oplus_network_tuning.o
oplus_network_tuning-y := network/oplus_network_tuning/oplus_network_tuning.o \
	network/oplus_network_tuning/oplus_tcp_congest_control/oplus_tcp_congest_control.o \
	network/oplus_network_tuning/oplus_tcp_congest_control/oplus_bbr.o \
	network/oplus_network_tuning/oplus_tcp_congest_control/oplus_win_minmax.o \
	network/oplus_network_tuning/oplus_tcp_syn/oplus_tcp_syn.o \
	network/oplus_network_tuning/oplus_dev_check/oplus_dev_check.o

obj-m += oplus_network_data_module.o
oplus_network_data_module-y := network/data_module/data_main.o \
	network/data_module/comm_netlink/comm_netlink.o \
	network/data_module/comm_netlink/protobuf-c.o \
	network/data_module/proto-src/netlink_msg.pb-c.o \
	network/data_module/dpi/dpi_core.o \
	network/data_module/dpi/log_stream.o \
	network/data_module/dpi/tmgp_sgame.o \
	network/data_module/dpi/heytap_market.o \
	network/data_module/cls_dpi/cls_dpi.o

obj-m += oplus_network_linkpower_module.o
oplus_network_linkpower_module-y := network/linkpower_module/linkpower_main.o \
	network/linkpower_module/linkpower_netlink/linkpower_netlink.o \
	network/linkpower_module/sk_pid_hook/sk_pid_hook.o \
	network/linkpower_module/data_wakeup_hook/data_wakeup_hook.o \
	network/linkpower_module/heartbeat_proxy/qualcomm/heartbeat_proxy_qcom.o \
	network/linkpower_module/qrtr_hook/qrtr_hook.o

obj-m += oplus_socket_stats_report.o
oplus_socket_stats_report-y := network/oplus_socket_stats_report/netlink_esreport.o

# Framework Stability
ccflags-y += -I$(src)/framework_stability
obj-m += oplus_sys_stability_helper.o
oplus_sys_stability_helper-y := framework_stability/oplus_stability_helper.o \
	framework_stability/binder_watcher.o \
	framework_stability/frk_netlink.o \
	framework_stability/thread_watcher.o \
	framework_stability/lowmem_watcher.o \
	framework_stability/hang_watcher.o

# Device Info
obj-m += oplus_devinfo.o
oplus_devinfo-y := device_info/device_info.o
