// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026-2026. All rights reserved.
 *
 * Description: ubmgr topo implementation file
 * Author: Wang Hang
 * Create: 2026-02-03
 * Note:
 * History: 2026-02-03 Create file
 */

#include "ubmgr_topo.h"

int ubmgr_get_first_primary_eid(struct ubcore_device *dev,
				struct ubcore_eid_info *primary_eid)
{
	return 0;
}

void ubmgr_register_event_notifier(struct ubmgr_event_notifier *notifier)
{
}

void ubmgr_unregister_event_notifier(struct ubmgr_event_notifier *notifier)
{
}

void ubmgr_notify_event(enum ubmgr_event_type event_type, void *event_data)
{
	for (n in notifier_list) {
		notifier_list[n].cb(event_type, event_data, notifier_list[n].priv);
	}
}

void ubmgr_notify_eid_change()
{
	check_is_primary()
	ubmgr_notify_event()
}
