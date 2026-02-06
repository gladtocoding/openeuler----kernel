/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026-2026. All rights reserved.
 *
 * Description: ubmgr ping implementation file
 * Author: Wang Hang
 * Create: 2026-02-03
 * Note:
 * History: 2026-02-03 Create file
 */

#include <linux/kernel.h>
#include <linux/list.h>

#include <ub/urma/ubcore_types.h>
#include <ub/urma/ubcore_uapi.h>
#include "../ubcore_log.h"

#include "ubmgr_topo.h"

const uint32_t PING_WK_JETTY_ID = 123;
const uint32_t PING_SEND_DEPTH = 1024;
const uint32_t PING_RECV_DEPTH = 1024;
const uint32_t PING_MAX_MSG_SIZE = 4096;
const uint32_t PING_BUF_SIZE = PING_RECV_DEPTH * PING_MAX_MSG_SIZE;
const uint32_t PING_CR_SIZE = 16;

struct ubcore_client g_ping_client;

struct ubmgr_ping_ctx {
	void *buf;
	struct ubcore_target_seg *seg;
	struct ubcore_jfc *send_jfc;
	struct ubcore_jfc *recv_jfc;
	struct ubcore_jfr *jfr;
	struct ubcore_jetty *jetty;
	struct workqueue_struct *wq;
};

struct ubmgr_ping_work {
	struct work_struct work;
	struct ubcore_jfc *jfc;
	struct ubmgr_ping_ctx *ctx;
};

static struct ubcore_tjetty *ping_get_tjetty(struct ubmgr_ping_ctx *ctx,
					     struct ubcore_jetty_id *remote_id)
{
	// TODO
	return NULL;
}

static void ping_process_msg(struct ubmgr_ping_ctx *ctx, struct ubcore_cr *cr)
{
	int ret = 0;

	struct ubcore_tjetty *tjetty = ping_get_tjetty(ctx, &cr->remote_id);
	if (IS_ERR_OR_NULL(tjetty)) {
		ubcore_log_err("Failed to get tjetty for remote_id\n");
	}

	struct ubcore_sge sge = {
		.addr = cr->user_ctx,
		.len = max_t(uint32_t, cr->completion_len, PING_MAX_MSG_SIZE),
		.tseg = ctx->seg,
	};
	struct ubcore_jfs_wr wr = {
		.opcode = UBCORE_OPC_SEND_IMM,
		.tjetty = tjetty,
		.rw.src.sge = &sge,
		.rw.src.num_sge = 1,
	};
	ret = ubcore_post_jetty_send_wr(ctx->jetty, &wr, NULL);
	if (ret != 0) {
		ubcore_log_err("Fail to post send wr, ret:%d\n", ret);
	}
}

static void ping_work_handler(struct work_struct *w)
{
	struct ubmgr_ping_work *work =
		container_of(w, struct ubmgr_ping_work, work);
	struct ubmgr_ping_ctx *ctx = work->ctx;
	struct ubcore_jfc *jfc = work->jfc;
	struct ubcore_cr cr = { 0 };
	int ret;
	int cr_cnt = 0;

	do {
		cr_cnt = ubcore_poll_jfc(jfc, 1, &cr);
		if (cr_cnt < 0) {
			ubcore_log_err(
				"Failed to poll jfc, jfc_id: %u, ret: %d.\n",
				jfc->id, cr_cnt);
			break;
		} else if (cr_cnt == 0)
			break;

		if (cr.status == UBCORE_CR_SUCCESS) {
			ping_process_msg(ctx, &cr);
		} else {
			ubcore_log_err(
				"Rx status error. status %d, comp_len %u.\n",
				cr.status, cr.completion_len);
		}

		// supplement one consumed wqe
		// if (ubmad_post_recv(rsrc) != 0)
		// 	ubcore_log_err("");
	} while (cr_cnt > 0);

	ret = ubcore_rearm_jfc(jfc, false);
	if (ret != 0) {
		ubcore_log_err("Failed to rearm jfc, jfc_id: %u, ret: %d.\n",
			       jfc->id, ret);
	}

	kfree(work);
}

static void ping_recv_jfc_comp(struct ubcore_jfc *jfc)
{
	struct ubmgr_ping_work *work = NULL;
	int ret = 0;

	work = kzalloc(sizeof(struct ubmgr_ping_work), GFP_ATOMIC);
	if (IS_ERR_OR_NULL(work))
		return;

	INIT_WORK(&work->work, ping_work_handler);
	work->jfc = jfc;
	work->ctx = ubcore_get_client_ctx_data(jfc->ub_dev, &g_ping_client);

	ret = queue_work(work->ctx->wq, &work->work);
	if (!ret) {
		ubcore_log_err("Failed to queue work for recv, ret:%d.\n", ret);
	}
	return;
}

static int ping_ctx_prefill_recv_wr(struct ubmgr_ping_ctx *ctx)
{
	for (uint32_t i = 0; i < PING_RECV_DEPTH; i++) {
		uint64_t addr = (uint64_t)(uintptr_t)(ctx->buf);
		struct ubcore_sge sge = {
			.addr = addr + i * PING_MAX_MSG_SIZE,
			.len = PING_MAX_MSG_SIZE,
			.tseg = ctx->seg,
		};
		struct ubcore_jfr_wr wr = {
			.src.sge = &sge,
			.src.num_sge = 1,
			.user_ctx = sge.addr,
		};

		int ret = ubcore_post_jetty_recv_wr(ctx->jetty, &wr, NULL);
		if (ret != 0) {
			ubcore_log_err("Fail to post recv wr, idx:%d, ret:%d\n",
				       i, ret);
			return ret;
		}
	}
	return 0;
}

static int ping_ctx_init_jetty(struct ubcore_device *dev,
			       struct ubmgr_ping_ctx *ctx, uint32_t eid_index)
{
	int ret = 0;

	struct ubcore_seg_cfg seg_cfg = {
		.va = (uint64_t)(uintptr_t)(ctx->buf),
		.len = PING_BUF_SIZE,
		.eid_index = eid_index,
		.flag.bs.access = UBCORE_ACCESS_LOCAL_ONLY,
	};
	ctx->seg = ubcore_register_seg(dev, &seg_cfg, NULL);
	if (IS_ERR_OR_NULL(ctx->seg)) {
		ubcore_log_err("Fail to register ping seg, dev:%s\n",
			       dev->dev_name);
		return -EINVAL;
	}

	struct ubcore_jfc_cfg send_jfc_cfg = {
		.depth = PING_SEND_DEPTH,
	};
	ctx->send_jfc = ubcore_create_jfc(dev, &send_jfc_cfg, NULL, NULL, NULL);
	if (IS_ERR_OR_NULL(ctx->send_jfc)) {
		ubcore_log_err("Fail to create ping send jfc, dev:%s\n",
			       dev->dev_name);
		ret = -EINVAL;
		goto unregister_seg;
	}

	struct ubcore_jfc_cfg recv_jfc_cfg = {
		.depth = PING_RECV_DEPTH,
	};
	ctx->recv_jfc = ubcore_create_jfc(dev, &recv_jfc_cfg,
					  ping_recv_jfc_comp, NULL, NULL);
	if (IS_ERR_OR_NULL(ctx->recv_jfc)) {
		ubcore_log_err("Fail to create ping recv jfc, dev:%s\n",
			       dev->dev_name);
		ret = -EINVAL;
		goto delete_send_jfc;
	}

	struct ubcore_jfr_cfg jfr_cfg = {
		.depth = PING_RECV_DEPTH,
		.trans_mode = UBCORE_TP_RM,
		.eid_index = eid_index,
		.max_sge = 1,
		.jfc = ctx->recv_jfc,
	};
	ctx->jfr = ubcore_create_jfr(dev, &jfr_cfg, NULL, NULL);
	if (IS_ERR_OR_NULL(ctx->jfr)) {
		ubcore_log_err("Fail to create ping jfr, dev:%s\n",
			       dev->dev_name);
		ret = -EINVAL;
		goto delete_recv_jfc;
	}

	struct ubcore_jetty_cfg jetty_cfg = {
		.id = PING_WK_JETTY_ID,
		.flag.bs.share_jfr = 1,
		.trans_mode = UBCORE_TP_RM,
		.eid_index = eid_index,
		.jfs_depth = PING_SEND_DEPTH,
		.max_send_sge = 1,
		.max_send_rsge = 1,
		.send_jfc = ctx->send_jfc,
		.recv_jfc = ctx->recv_jfc,
		.jfr = ctx->jfr,
	};
	ctx->jetty = ubcore_create_jetty(dev, &jetty_cfg, NULL, NULL);
	if (IS_ERR_OR_NULL(ctx->jetty)) {
		ubcore_log_err("Fail to create ping wk jetty, dev:%s, id:%u\n",
			       dev->dev_name, ctx->jetty->jetty_id.id);
		ret = -EINVAL;
		goto delete_jfr;
	}

	if (ping_ctx_prefill_recv_wr(ctx) != 0) {
		ret = -EINVAL;
		goto delete_jetty;
	}

	return 0;

delete_jetty:
	ubcore_delete_jetty(ctx->jetty);
delete_jfr:
	ubcore_delete_jfr(ctx->jfr);
delete_recv_jfc:
	ubcore_delete_jfc(ctx->recv_jfc);
delete_send_jfc:
	ubcore_delete_jfc(ctx->send_jfc);
unregister_seg:
	ubcore_unregister_seg(ctx->seg);
	return ret;
}

static void ping_ctx_uninit_jetty(struct ubmgr_ping_ctx *ctx)
{
	ubcore_delete_jetty(ctx->jetty);
	ubcore_delete_jfr(ctx->jfr);
	ubcore_delete_jfc(ctx->recv_jfc);
	ubcore_delete_jfc(ctx->send_jfc);
	ubcore_unregister_seg(ctx->seg);
	kfree(ctx->buf);
}

static int ping_on_add_device(struct ubcore_device *dev)
{
	int ret = 0;

	struct ubmgr_ping_ctx *ping_ctx;
	ping_ctx = kzalloc(sizeof(struct ubmgr_ping_ctx), GFP_KERNEL);
	if (ping_ctx == NULL)
		return -ENOMEM;

	ping_ctx->buf = kzalloc(PING_BUF_SIZE, GFP_KERNEL);
	if (ping_ctx->buf == NULL) {
		ret = -ENOMEM;
		goto free_ctx;
	}

	ping_ctx->wq = alloc_workqueue(
		"ping_wq", WQ_UNBOUND | WQ_MEM_RECLAIM | WQ_FREEZABLE, 0);
	if (ping_ctx->wq == NULL) {
		ret = -ENOMEM;
		goto free_buf;
	}

	struct ubcore_eid_info eid_info = { 0 };
	if (ubmgr_get_first_primary_eid(dev, &eid_info) != 0) {
		ubcore_log_info(
			"Primary eid not found, init deferred, dev:%s\n",
			dev->dev_name);
		goto complete;
	}

	ret = ping_ctx_init_jetty(dev, ping_ctx, eid_info.eid_index);
	if (ret != 0) {
		ubcore_log_err("Failed to init ping ctx, dev:%s, ret=%d\n",
			       dev->dev_name, ret);
		goto destroy_wq;
	}

complete:
	ubcore_set_client_ctx_data(dev, &g_ping_client, ping_ctx);
	return 0;

destroy_wq:
	destroy_workqueue(ping_ctx->wq);
free_buf:
	kfree(ping_ctx->buf);
free_ctx:
	kfree(ping_ctx);
	return ret;
}

static void ping_on_remove_device(struct ubcore_device *dev, void *client_ctx)
{
	struct ubmgr_ping_ctx *ping_ctx = client_ctx;

	drain_workqueue(ping_ctx->wq);
	ping_ctx_uninit_jetty(ping_ctx);
	kfree(ping_ctx->buf);
	kfree(ping_ctx);
}

struct ubcore_client g_ping_client = {
	.list_node = LIST_HEAD_INIT(g_ping_client.list_node),
	.client_name = "ubmgr_ping",
	.add = ping_on_add_device,
	.remove = ping_on_remove_device,
	.stop = NULL,
};

static void ping_on_event(enum ubmgr_event_type event_type, void *event_data,
			  void *priv)
{
	struct ubmgr_ping_ctx *ping_ctx;
	struct ubcore_device *dev = (struct ubcore_device *)event_data;

	ping_ctx = ubcore_get_client_ctx_data(dev, &g_ping_client);
	if (IS_ERR_OR_NULL(ping_ctx)) {
		ubcore_log_err("Failed to get ping client ctx, dev:%s\n",
			       dev->dev_name);
	}
}

struct ubmgr_event_notifier notifier = {
	.cb = ping_on_event,
	.priv = NULL,
	.node = LIST_HEAD_INIT(notifier.node),
};

int ubmgr_ping_init(void)
{
	int ret = 0;

	ubmgr_register_event_notifier(&notifier);

	ret = ubcore_register_client(&g_ping_client);
	if (ret != 0) {
		ubcore_log_err("Failed to register ping client, ret=%d\n", ret);
		return ret;
	}

	return 0;
}

void ubmgr_ping_uninit(void)
{
	ubcore_unregister_client(&g_ping_client);
	ubmgr_unregister_event_notifier(&notifier);
}
