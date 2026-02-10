/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025-2025. All rights reserved.
 */

#ifndef __ASM_KVM_RME_HISI_CCA_H
#define __ASM_KVM_RME_HISI_CCA_H
#ifdef CONFIG_HISI_CCA

#include <asm/kvm_host.h>
#include <linux/kvm_host.h>

enum HISI_CCA_GRANULE_TYPES {
	HISI_CCA_GRANULE_NORMAL,
	HISI_CCA_GRANULE_DEV,
	HISI_CCA_GRANULE_NS,
	HISI_CCA_GRANULE_TYPES_NUM
};

int realm_hisi_cca_populate_region(struct kvm *kvm, phys_addr_t ipa_base,
			phys_addr_t ipa_end, phys_addr_t *ipa_top,
			u32 flags);

int realm_hisi_cca_map_ram(struct kvm *kvm,
			struct arm_rme_map_ram_args *args);

int realm_hisi_cca_set_ipa_state(struct kvm_vcpu *vcpu, unsigned long start,
			unsigned long end, unsigned long ripas,
			unsigned long *top_ipa);

int get_start_level(struct realm *realm);

int find_map_level(struct realm *realm,
			unsigned long start,
			unsigned long end);

#endif /* CONFIG_HISI_CCA */
#endif
