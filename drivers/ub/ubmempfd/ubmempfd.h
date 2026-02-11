/* SPDX-License-Identifier: GPL-2.0+ */

/*
 * Copyright (c) Hisilicon Technologies Co., Ltd. 2025-2025. All rights reserved.
 * Description: ubmempfd defines and function prototypes
 */

#ifndef __UBMEMPFD_H__
#define __UBMEMPFD_H__

#include <linux/kernel.h>

enum ubmempfd_opcode {
	UBMEMPFD_OPCODE_MAP = 0,
	UBMEMPFD_OPCODE_UNMAP = 1,
	UBMEMPFD_OPCODE_DEFAULT = 2
};

struct ubm_request {
	u32 opcode;  // map or unmap
	u32 tid;
	u64 uba;
	u64 size;
	u64 areas_num;
	struct {
		u64 hva;
		u64 size;
	} areas[];
};

struct ubmempfd_ctx {
	struct rw_semaphore mapping_wr_lock;
	struct device *dev;
	struct iommu_domain *domain;
	bool work_state;
};

#endif /*__UBMEMPFD_H__*/
