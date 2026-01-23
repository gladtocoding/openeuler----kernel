/* SPDX-License-Identifier: GPL-2.0+ */

/*
 * Copyright (c) Hisilicon Technologies Co., Ltd. 2025-2025. All rights reserved.
 * Description: ubmempfd defines and function prototypes
 */

#ifndef __UBMEMPFD_H__
#define __UBMEMPFD_H__

#include <linux/kernel.h>

struct ubmempfd_ctx {
	struct rw_semaphore mapping_wr_lock;
	struct device *dev;
	struct iommu_domain *domain;
	bool work_state;
};

#endif /*__UBMEMPFD_H__*/
