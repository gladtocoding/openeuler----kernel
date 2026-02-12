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

#include "ubcore_log.h"
#include "ubcore_topo_info.h"

static int ubmgr_find_topo_node_by_eid(struct ubcore_topo_map *topo_map, uint8_t *eid, int *dev_idx)
{
	for (int i = 0; i < (int)topo_map->node_num; i++) {
		for (int j = 0; j < DEV_NUM; j++) {
			for (int k = 0; k < IODIE_NUM; k++) {
				if (memcmp(eid, topo_map->topo_infos[i].agg_devs[j].ues[k].primary_eid, UBCORE_EID_SIZE) == 0) {
					(*dev_idx) = j;
					return i;
				}
				for (int l = 0; l < PORT_NUM; l++) {
					if (memcmp(eid, topo_map->topo_infos[i].agg_devs[j].ues[k].port_eid[l], UBCORE_EID_SIZE) == 0) {
						(*dev_idx) = j;
						return i;
					}
				}
			}
		}
	}
	return -1;
}

static uint8_t *ubmgr_get_first_eid(struct ubcore_device *dev)
{
	spin_lock(&dev->eid_table.lock);
	for (int i = 0; i < dev->attr.dev_cap.max_eid_cnt; i++) {
		if (dev->eid_table.eid_entries[i].valid == true) {
			uint8_t *ret = dev->eid_table.eid_entries[i].eid.raw;
			spin_unlock(&dev->eid_table.lock);
			return ret;
		}
	}
	spin_unlock(&dev->eid_table.lock);
	return NULL;
}

int ubmgr_get_first_primary_eid(struct ubcore_device *dev,
				struct ubcore_eid_info *primary_eid)
{
	int node_idx, dev_idx;
	struct ubcore_topo_map *topo_map;

	uint8_t *first_eid = ubmgr_get_first_eid(dev);
	if (first_eid == NULL) {
		ubcore_log_err("Failed to get first eid\n");
		return -ENOMEM;
	}

	topo_map = ubcore_get_global_topo_map();
	if (topo_map == NULL) {
		ubcore_log_err("Failed to get topo map\n");
		return -ENOMEM;
	}

	node_idx = ubmgr_find_topo_node_by_eid(topo_map, first_eid, &dev_idx);
	if (node_idx == -1) {
		ubcore_log_err("Failed to match eid to node\n");
		return -ENOMEM;
	}
	memcpy(primary_eid->eid.raw, topo_map->topo_infos[node_idx].agg_devs[dev_idx].ues[0].primary_eid, UBCORE_EID_SIZE);

	spin_lock(&dev->eid_table.lock);
	for (int i = 0; i < dev->attr.dev_cap.max_eid_cnt; i++) {
		if (dev->eid_table.eid_entries[i].valid == true) {
			if(memcmp(primary_eid->eid.raw, dev->eid_table.eid_entries[i].eid.raw, UBCORE_EID_SIZE) == 0) {
				primary_eid->eid_index = i;
			}
		}
	}
	spin_unlock(&dev->eid_table.lock);

	return 0;
}

static struct list_head g_ubmgr_event_notifier_list = LIST_HEAD_INIT(g_ubmgr_event_notifier_list);
static DEFINE_SPINLOCK(g_ubmgr_notifier_list);

void ubmgr_register_event_notifier(struct ubmgr_event_notifier *notifier)
{
	unsigned long flags;
	spin_lock_irqsave(&g_ubmgr_notifier_list, flags);
	list_add(&notifier->node, &g_ubmgr_event_notifier_list);
	spin_unlock_irqrestore(&g_ubmgr_notifier_list, flags);
}

void ubmgr_unregister_event_notifier(struct ubmgr_event_notifier *notifier)
{
	unsigned long flags;
	spin_lock_irqsave(&g_ubmgr_notifier_list, flags);
	list_del(&notifier->node);
	spin_unlock_irqrestore(&g_ubmgr_notifier_list, flags);
}

void ubmgr_notify_mgmt_event(struct ubcore_mgmt_event *event)
{
	if (event->event_type == UBCORE_MGMT_EVENT_EID_ADD) {
		struct ubcore_eid_info primary_eid;
		int ret = ubmgr_get_first_primary_eid(event->ub_dev, &primary_eid);
		if (ret == 0 && memcmp(primary_eid.eid.raw, event->element.eid_info->eid.raw, UBCORE_EID_SIZE) == 0) {
			ubmgr_notify_event(UBMGR_EVENT_PRIMARY_EID_CHANGE, event->ub_dev);
		}
	}
}

void ubmgr_notify_event(enum ubmgr_event_type event_type, void *event_data)
{
	unsigned long flags;
	spin_lock_irqsave(&g_ubmgr_notifier_list, flags);
	struct ubmgr_event_notifier *iter;
	list_for_each_entry(iter, &g_ubmgr_event_notifier_list, node) {
		iter->cb(event_type, event_data, NULL);
	}
	spin_unlock_irqrestore(&g_ubmgr_notifier_list, flags);
}
