// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2020-2025 Oplus. All rights reserved.
 */

#include "internal.h"
#include <linux/suspend.h>
#include <linux/sched.h>
#include "common.h"

#define PRIMARY_PANEL_ID 0
#define SECONDARY_PANEL_ID 1
#define MAX_PANEL_ID 2

static struct notifier_block pm_notif;
atomic_t display_off = ATOMIC_LONG_INIT(0);

static void set_display_off(bool set, int panel_id)
{
	(void)panel_id;
	atomic_set(&display_off, set);
	osvelte_set_scene(MM_SCENE_DISPLAY_OFF, set);
}

static int hybridswap_pm_notifier_callback(struct notifier_block *self,
		unsigned long event, void *data)
{
	if (event == PM_SUSPEND_PREPARE)
		set_display_off(true, PRIMARY_PANEL_ID);
	else if (event == PM_POST_SUSPEND)
		set_display_off(false, PRIMARY_PANEL_ID);
	return NOTIFY_OK;
}

void register_panel_event_notifier(void)
{
	pm_notif.notifier_call = hybridswap_pm_notifier_callback;
	if (register_pm_notifier(&pm_notif))
		log_err("register_pm_notifier failed\n");
}

void unregister_panel_event_notifier(void)
{
	unregister_pm_notifier(&pm_notif);
}
