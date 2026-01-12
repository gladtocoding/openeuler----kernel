/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2023 ARM Ltd.
 */

#ifndef __ASM_RMI_CMDS_H
#define __ASM_RMI_CMDS_H

#include <linux/arm-smccc.h>

#include <asm/rmi_smc.h>

struct rtt_entry {
	unsigned long walk_level;
	unsigned long desc;
	int state;
	int ripas;
};

/**
 * rmi_data_create() - Create a data granule
 * @rd: PA of the RD
 * @data: PA of the target granule
 * @ipa: IPA at which the granule will be mapped in the guest
 * @src: PA of the source granule
 * @flags: RMI_MEASURE_CONTENT if the contents should be measured
 *
 * Create a new data granule, copying contents from a non-secure granule.
 *
 * Return: RMI return code
 */
static inline int rmi_data_create(unsigned long rd, unsigned long data,
				  unsigned long ipa, unsigned long src,
				  unsigned long flags)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_DATA_CREATE, rd, data, ipa, src,
			     flags, &res);

	return res.a0;
}

static inline int rmi_enhanced_data_create(unsigned long rd, unsigned long data,
					   unsigned long ipa, unsigned long src,
					   unsigned long flags,
					   unsigned long level)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_ENHANCED_DATA_CREATE,
					   rd,
					   data,
					   ipa,
					   src,
					   flags,
					   level };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

/**
 * rmi_data_create_unknown() - Create a data granule with unknown contents
 * @rd: PA of the RD
 * @data: PA of the target granule
 * @ipa: IPA at which the granule will be mapped in the guest
 *
 * Return: RMI return code
 */
static inline int rmi_data_create_unknown(unsigned long rd,
					  unsigned long data,
					  unsigned long ipa)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_DATA_CREATE_UNKNOWN, rd, data, ipa, &res);

	return res.a0;
}

static inline int rmi_enhanced_data_create_unknown(unsigned long rd,
						   unsigned long data,
						   unsigned long ipa,
						   unsigned long level)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_ENHANCED_DATA_CREATE_UNKNOWN,
					   rd,
					   data,
					   ipa,
					   level };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

/**
 * rmi_data_destroy() - Destroy a data granule
 * @rd: PA of the RD
 * @ipa: IPA at which the granule is mapped in the guest
 * @data_out: PA of the granule which was destroyed
 * @top_out: Top IPA of non-live RTT entries
 *
 * Unmap a protected IPA from stage 2, transitioning it to DESTROYED.
 * The IPA cannot be used by the guest unless it is transitioned to RAM again
 * by the realm guest.
 *
 * Return: RMI return code
 */
static inline int rmi_data_destroy(unsigned long rd, unsigned long ipa,
				   unsigned long *data_out,
				   unsigned long *top_out)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_DATA_DESTROY, rd, ipa, &res);

	if (data_out)
		*data_out = res.a1;
	if (top_out)
		*top_out = res.a2;

	return res.a0;
}

static inline int rmi_enhanced_data_destroy(unsigned long rd, unsigned long ipa,
					    unsigned long level,
					    unsigned long *data_out,
					    unsigned long *top_out)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_ENHANCED_DATA_DESTROY, rd, ipa,
					   level };

	arm_smccc_1_2_smc(&regs, &regs);

	if (data_out)
		*data_out = regs.a1;
	if (top_out)
		*top_out = regs.a2;

	return regs.a0;
}

/**
 * rmi_features() - Read feature register
 * @index: Feature register index
 * @out: Feature register value is written to this pointer
 *
 * Return: RMI return code
 */
static inline int rmi_features(unsigned long index, unsigned long *out)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_FEATURES, index, &res);

	if (out)
		*out = res.a1;
	return res.a0;
}

/**
 * rmi_granule_delegate() - Delegate a granule
 * @phys: PA of the granule
 *
 * Delegate a granule for use by the realm world.
 *
 * Return: RMI return code
 */
static inline int rmi_granule_delegate(unsigned long phys)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_GRANULE_DELEGATE, phys, &res);

	return res.a0;
}

static inline int rmi_enhanced_granule_delegate(unsigned long phys,
						unsigned long level)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_ENHANCED_GRANULE_DELEGATE, phys,
					   level };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

/**
 * rmi_granule_undelegate() - Undelegate a granule
 * @phys: PA of the granule
 *
 * Undelegate a granule to allow use by the normal world. Will fail if the
 * granule is in use.
 *
 * Return: RMI return code
 */
static inline int rmi_granule_undelegate(unsigned long phys)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_GRANULE_UNDELEGATE, phys, &res);

	return res.a0;
}

static inline int rmi_enhanced_granule_undelegate(unsigned long phys,
						  unsigned long level)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_ENHANCED_GRANULE_UNDELEGATE,
					   phys, level };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

#define GRANULE_DELEGATE_SIZE 4096

static inline int granule_undelegate_range(unsigned long phys, size_t size)
{
	size_t off;
	int ret;

	if (!phys)
		return -EINVAL;

	for (off = 0; off < size; off += GRANULE_DELEGATE_SIZE) {
		ret = rmi_granule_undelegate(phys + off);
		if (ret)
			return ret;
	}

	return 0;
}

static inline int granule_delegate_range(unsigned long phys, size_t size)
{
	size_t off;
	int ret = 0;

	for (off = 0; off < size; off += GRANULE_DELEGATE_SIZE) {
		ret = rmi_granule_delegate(phys + off);
		if (ret)
			break;
	}

	if (ret)
		granule_undelegate_range(phys, off - GRANULE_DELEGATE_SIZE);

	return ret;
}

/**
 * rmi_psci_complete() - Complete pending PSCI command
 * @calling_rec: PA of the calling REC
 * @target_rec: PA of the target REC
 * @status: Status of the PSCI request
 *
 * Completes a pending PSCI command which was called with an MPIDR argument, by
 * providing the corresponding REC.
 *
 * Return: RMI return code
 */
static inline int rmi_psci_complete(unsigned long calling_rec,
				    unsigned long target_rec,
				    unsigned long status)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_PSCI_COMPLETE, calling_rec, target_rec,
			     status, &res);

	return res.a0;
}

/**
 * rmi_realm_activate() - Active a realm
 * @rd: PA of the RD
 *
 * Mark a realm as Active signalling that creation is complete and allowing
 * execution of the realm.
 *
 * Return: RMI return code
 */
static inline int rmi_realm_activate(unsigned long rd)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_REALM_ACTIVATE, rd, &res);

	return res.a0;
}

/**
 * rmi_realm_create() - Create a realm
 * @rd: PA of the RD
 * @params: PA of realm parameters
 *
 * Create a new realm using the given parameters.
 *
 * Return: RMI return code
 */
static inline int rmi_realm_create(unsigned long rd, unsigned long params)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_REALM_CREATE, rd, params, &res);

	return res.a0;
}

/**
 * rmi_realm_destroy() - Destroy a realm
 * @rd: PA of the RD
 *
 * Destroys a realm, all objects belonging to the realm must be destroyed first.
 *
 * Return: RMI return code
 */
static inline int rmi_realm_destroy(unsigned long rd)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_REALM_DESTROY, rd, &res);

	return res.a0;
}

/**
 * rmi_rec_aux_count() - Get number of auxiliary granules required
 * @rd: PA of the RD
 * @aux_count: Number of granules written to this pointer
 *
 * A REC may require extra auxiliary granules to be delegated for the RMM to
 * store metadata (not visible to the normal world) in. This function provides
 * the number of granules that are required.
 *
 * Return: RMI return code
 */
static inline int rmi_rec_aux_count(unsigned long rd, unsigned long *aux_count)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_REC_AUX_COUNT, rd, &res);

	if (aux_count)
		*aux_count = res.a1;
	return res.a0;
}

/**
 * rmi_rec_create() - Create a REC
 * @rd: PA of the RD
 * @rec: PA of the target REC
 * @params: PA of REC parameters
 *
 * Create a REC using the parameters specified in the struct rec_params pointed
 * to by @params.
 *
 * Return: RMI return code
 */
static inline int rmi_rec_create(unsigned long rd, unsigned long rec,
				 unsigned long params)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_REC_CREATE, rd, rec, params, &res);

	return res.a0;
}

/**
 * rmi_rec_destroy() - Destroy a REC
 * @rec: PA of the target REC
 *
 * Destroys a REC. The REC must not be running.
 *
 * Return: RMI return code
 */
static inline int rmi_rec_destroy(unsigned long rec)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_REC_DESTROY, rec, &res);

	return res.a0;
}

/**
 * rmi_rec_enter() - Enter a REC
 * @rec: PA of the target REC
 * @run_ptr: PA of RecRun structure
 *
 * Starts (or continues) execution within a REC.
 *
 * Return: RMI return code
 */
static inline int rmi_rec_enter(unsigned long rec, unsigned long run_ptr)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_REC_ENTER, rec, run_ptr, &res);

	return res.a0;
}

/**
 * rmi_rtt_create() - Creates an RTT
 * @rd: PA of the RD
 * @rtt: PA of the target RTT
 * @ipa: Base of the IPA range described by the RTT
 * @level: Depth of the RTT within the tree
 *
 * Creates an RTT (Realm Translation Table) at the specified level for the
 * translation of the specified address within the realm.
 *
 * Return: RMI return code
 */
static inline int rmi_rtt_create(unsigned long rd, unsigned long rtt,
				 unsigned long ipa, long level)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_RTT_CREATE, rd, rtt, ipa, level, &res);

	return res.a0;
}

/**
 * rmi_rtt_destroy() - Destroy an RTT
 * @rd: PA of the RD
 * @ipa: Base of the IPA range described by the RTT
 * @level: Depth of the RTT within the tree
 * @out_rtt: Pointer to write the PA of the RTT which was destroyed
 * @out_top: Pointer to write the top IPA of non-live RTT entries
 *
 * Destroys an RTT. The RTT must be non-live, i.e. none of the entries in the
 * table are in ASSIGNED or TABLE state.
 *
 * Return: RMI return code.
 */
static inline int rmi_rtt_destroy(unsigned long rd,
				  unsigned long ipa,
				  long level,
				  unsigned long *out_rtt,
				  unsigned long *out_top)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_RTT_DESTROY, rd, ipa, level, &res);

	if (out_rtt)
		*out_rtt = res.a1;
	if (out_top)
		*out_top = res.a2;

	return res.a0;
}

/**
 * rmi_rtt_fold() - Fold an RTT
 * @rd: PA of the RD
 * @ipa: Base of the IPA range described by the RTT
 * @level: Depth of the RTT within the tree
 * @out_rtt: Pointer to write the PA of the RTT which was destroyed
 *
 * Folds an RTT. If all entries with the RTT are 'homogeneous' the RTT can be
 * folded into the parent and the RTT destroyed.
 *
 * Return: RMI return code
 */
static inline int rmi_rtt_fold(unsigned long rd, unsigned long ipa,
			       long level, unsigned long *out_rtt)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_RTT_FOLD, rd, ipa, level, &res);

	if (out_rtt)
		*out_rtt = res.a1;

	return res.a0;
}

/**
 * rmi_rtt_init_ripas() - Set RIPAS for new realm
 * @rd: PA of the RD
 * @base: Base of target IPA region
 * @top: Top of target IPA region
 * @out_top: Top IPA of range whose RIPAS was modified
 *
 * Sets the RIPAS of a target IPA range to RAM, for a realm in the NEW state.
 *
 * Return: RMI return code
 */
static inline int rmi_rtt_init_ripas(unsigned long rd, unsigned long base,
				     unsigned long top, unsigned long *out_top)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_RTT_INIT_RIPAS, rd, base, top, &res);

	if (out_top)
		*out_top = res.a1;

	return res.a0;
}

/**
 * rmi_rtt_map_unprotected() - Map NS granules into a realm
 * @rd: PA of the RD
 * @ipa: Base IPA of the mapping
 * @level: Depth within the RTT tree
 * @desc: RTTE descriptor
 *
 * Create a mapping from an Unprotected IPA to a Non-secure PA.
 *
 * Return: RMI return code
 */
static inline int rmi_rtt_map_unprotected(unsigned long rd,
					  unsigned long ipa,
					  long level,
					  unsigned long desc)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_RTT_MAP_UNPROTECTED, rd, ipa, level,
			     desc, &res);

	return res.a0;
}

/**
 * rmi_rtt_read_entry() - Read an RTTE
 * @rd: PA of the RD
 * @ipa: IPA for which to read the RTTE
 * @level: RTT level at which to read the RTTE
 * @rtt: Output structure describing the RTTE
 *
 * Reads a RTTE (Realm Translation Table Entry).
 *
 * Return: RMI return code
 */
static inline int rmi_rtt_read_entry(unsigned long rd, unsigned long ipa,
				     long level, struct rtt_entry *rtt)
{
	struct arm_smccc_1_2_regs regs = {
		SMC_RMI_RTT_READ_ENTRY,
		rd, ipa, level
	};

	arm_smccc_1_2_smc(&regs, &regs);

	rtt->walk_level = regs.a1;
	rtt->state = regs.a2 & 0xFF;
	rtt->desc = regs.a3;
	rtt->ripas = regs.a4 & 0xFF;

	return regs.a0;
}

/**
 * rmi_rtt_set_ripas() - Set RIPAS for an running realm
 * @rd: PA of the RD
 * @rec: PA of the REC making the request
 * @base: Base of target IPA region
 * @top: Top of target IPA region
 * @out_top: Pointer to write top IPA of range whose RIPAS was modified
 *
 * Completes a request made by the realm to change the RIPAS of a target IPA
 * range.
 *
 * Return: RMI return code
 */
static inline int rmi_rtt_set_ripas(unsigned long rd, unsigned long rec,
				    unsigned long base, unsigned long top,
				    unsigned long *out_top)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_RTT_SET_RIPAS, rd, rec, base, top, &res);

	if (out_top)
		*out_top = res.a1;

	return res.a0;
}

/**
 * rmi_rtt_unmap_unprotected() - Remove a NS mapping
 * @rd: PA of the RD
 * @ipa: Base IPA of the mapping
 * @level: Depth within the RTT tree
 * @out_top: Pointer to write top IPA of non-live RTT entries
 *
 * Removes a mapping at an Unprotected IPA.
 *
 * Return: RMI return code
 */
static inline int rmi_rtt_unmap_unprotected(unsigned long rd,
					    unsigned long ipa,
					    long level,
					    unsigned long *out_top)
{
	struct arm_smccc_res res;

	arm_smccc_1_1_invoke(SMC_RMI_RTT_UNMAP_UNPROTECTED, rd, ipa,
			     level, &res);

	if (out_top)
		*out_top = res.a1;

	return res.a0;
}

static inline int rmi_ccal_delegate_range(unsigned long start_addr,
					  unsigned long size)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCAL_DELEGATE_RANGE, start_addr,
					   size };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_ccal_delegate_io_range(unsigned long start_addr,
					     unsigned long size)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCAL_IO_DELEGATE_RANGE, start_addr,
					   size };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_ccal_undelegate_range(unsigned long start_addr,
					    unsigned long size)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCAL_UNDELEGATE_RANGE, start_addr,
					   size };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_ccal_undelegate_io_range(unsigned long start_addr,
					       unsigned long size)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCAL_IO_UNDELEGATE_RANGE, start_addr,
					   size };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_ccal_rtt_create(unsigned long rd, unsigned long ipa,
				      unsigned long level, unsigned long rtt1,
				      unsigned long rtt2)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCAL_RTT_PAIR_CREATE,
					   rd,
					   rtt1,
					   rtt2,
					   ipa,
					   level };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_ccal_rtt_fold(unsigned long rd, unsigned long ipa,
				    unsigned long level,
				    unsigned long *out_rtt1,
				    unsigned long *out_rtt2)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT, CCAL_RTT_FOLD, rd,
					   ipa, level };

	arm_smccc_1_2_smc(&regs, &regs);

	if (RMI_RETURN_STATUS(regs.a0) == RMI_SUCCESS) {
		if (out_rtt1)
			*out_rtt1 = regs.a1;

		if (out_rtt2)
			*out_rtt2 = regs.a2;
	}

	return regs.a0;
}

static inline int rmi_ccal_block_create(unsigned long rd, unsigned long data,
					unsigned long ipa, unsigned long src,
					unsigned long flags)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCAL_BLOCK_DATA_CREATE_LVL2,
					   rd,
					   data,
					   ipa,
					   src,
					   flags };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_ccal_block_create_unknown(unsigned long rd,
						unsigned long data,
						unsigned long ipa)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCAL_BLOCK_DATA_CREATE_UNKNOWN_LVL2,
					   rd, data, ipa };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_ccal_data_destroy(unsigned long rd, unsigned long ipa,
					unsigned long *pa, unsigned long *size,
					unsigned long *granule_type,
					unsigned long *top_ipa)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT, CCAL_DATA_DESTROY,
					   rd, ipa };

	arm_smccc_1_2_smc(&regs, &regs);

	*pa = regs.a1;
	*size = regs.a2;
	*granule_type = regs.a3;
	*top_ipa = regs.a4;

	return regs.a0;
}

#ifdef CONFIG_HISI_CCA_DA

static inline int rmi_smmu_map(unsigned long pgd, unsigned long iova,
			       unsigned long pa, unsigned long prot,
			       unsigned long num_entries, unsigned long size,
			       int *level, unsigned long *map_cnt)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_SMMU_MAP,
					   pgd,
					   iova,
					   pa,
					   prot,
					   num_entries,
					   size };

	arm_smccc_1_2_smc(&regs, &regs);

	*level = regs.a1;
	*map_cnt = regs.a2;

	return regs.a0;
}

static inline int rmi_smmu_page_table_create(unsigned long pgd,
					     unsigned long iova,
					     unsigned long tbl_entry,
					     unsigned long tbl_size,
					     unsigned long lvl)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_SMMU_PAGE_TABLE_CREATE,
					   pgd,
					   iova,
					   tbl_entry,
					   tbl_size,
					   lvl };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_smmu_page_table_destroy(unsigned long pgd,
					      unsigned long iova,
					      unsigned long tbl_pa,
					      unsigned long tbl_size,
					      unsigned long lvl)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_SMMU_PAGE_TABLE_DESTROY,
					   pgd,
					   iova,
					   tbl_pa,
					   tbl_size,
					   lvl };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_smmu_ste_write(unsigned long strtab_pa, unsigned long sid,
				     unsigned long ste_pa,
				     unsigned long lvl_strtab)
{
	struct arm_smccc_1_2_regs regs = {
		SMC_RMI_HISI_EXT, CCA_DA_SMMU_STE_WRITE, strtab_pa, sid, ste_pa,
		lvl_strtab
	};

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_smmu_config(unsigned long config, unsigned long ns_params)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT, CCA_DA_SMMU_CONFIG,
					   config, ns_params };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_smmu_read_pte(unsigned long pgd, unsigned long iova,
				    unsigned long lvl, unsigned long *pte)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_SMMU_READ_PTE, pgd, iova,
					   lvl };

	arm_smccc_1_2_smc(&regs, &regs);

	*pte = regs.a1;
	return regs.a0;
}

static inline int rmi_smmu_send_cmdlist(unsigned long ioaddr,
					unsigned long rcmds, unsigned long n,
					unsigned long sync)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_SMMU_SEND_CMDLIST,
					   ioaddr,
					   rcmds,
					   n,
					   sync };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_smmu_iova_to_phys(unsigned long pgd, unsigned long iova,
					unsigned long *phys)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_SMMU_IOVA_TO_PHYS, pgd,
					   iova };

	arm_smccc_1_2_smc(&regs, &regs);
	*phys = regs.a2;

	return regs.a1;
}

static inline int rmi_smmu_read_event(unsigned long ioaddr, u64 *evt)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_SMMU_READ_EVENT, ioaddr };

	arm_smccc_1_2_smc(&regs, &regs);

	evt[0] = regs.a1;
	evt[1] = regs.a2;
	evt[2] = regs.a3;
	evt[3] = regs.a4;

	return regs.a0;
}

#define MMIO_REG_READ 0
#define MMIO_REG_WRITE 1

#define SMMU_R_REG_32_BIT 32
#define SMMU_R_REG_64_BIT 64

static inline int rmi_smmu_reg_read(unsigned long ioaddr, unsigned long reg,
				    unsigned long bits, unsigned long *value)
{
	struct arm_smccc_1_2_regs regs = {
		SMC_RMI_HISI_EXT,
		CCA_DA_SMMU_REG_RW,
		ioaddr,
		MMIO_REG_READ,
		reg,
		0,
		bits,
	};

	arm_smccc_1_2_smc(&regs, &regs);

	if (regs.a0 == 0)
		*value = regs.a1;

	return regs.a0;
}

static inline int rmi_smmu_reg_read32(unsigned long ioaddr, unsigned long reg,
				      u32 *value)
{
	unsigned long reg_value;
	int ret;

	ret = rmi_smmu_reg_read(ioaddr, reg, SMMU_R_REG_32_BIT, &reg_value);
	*value = (u32)reg_value;

	return ret;
}

static inline int rmi_smmu_reg_write(unsigned long ioaddr, unsigned long reg,
				     unsigned long bits, unsigned long value)
{
	struct arm_smccc_1_2_regs regs = {
		SMC_RMI_HISI_EXT,
		CCA_DA_SMMU_REG_RW,
		ioaddr,
		MMIO_REG_WRITE,
		reg,
		value,
		bits,
	};

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_smmu_reg_write32(unsigned long ioaddr, unsigned long reg,
				       u32 value)
{
	return rmi_smmu_reg_write(ioaddr, reg, SMMU_R_REG_32_BIT,
				  (unsigned long)value);
}

static inline int rmi_smmu_reg_write64(unsigned long ioaddr, unsigned long reg,
				       unsigned long value)
{
	return rmi_smmu_reg_write(ioaddr, reg, SMMU_R_REG_64_BIT, value);
}

/**
 * rmi_granule_io_delegate() - Delegate a Granule
 * @phys: PA of the target Granule
 * @flags: Flags
 *
 * Delegate a IO Granule for use by the Realm World.
 *
 * Return: RMI return code
 */
static inline int rmi_granule_io_delegate(unsigned long phys,
					  unsigned long flags)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_GRANULE_IO_DELEGATE, phys,
					   flags };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

/**
 * rmi_granule_io_undelegate() - Undelegate a Granule
 * @phys: PA of the Granule
 *
 * Undelegate a Granule to allow use by the Normal World. Will fail if the
 * Granule is in use.
 *
 * Return: RMI return code
 */
static inline int rmi_granule_io_undelegate(unsigned long phys)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_GRANULE_IO_UNDELEGATE, phys };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

/**
 * rmi_io_create() - Create a IO Granule
 * @rd: PA of the RD
 * @ipa: IPA at which the granule will be mapped in the guest
 * @flags: PA of the source granule
 * @rtt: Output structure describing the RTTE
 *
 * Create an IO Granule.
 *
 * Return: RMI return code
 */
static inline int rmi_io_create(unsigned long rd, unsigned long pa,
				unsigned long ipa)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT, CCA_DA_IO_CREATE,
					   rd, pa, ipa };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

/**
 * rmi_io_destroy() - Destroy a IO Granule
 * @rd: PA of the RD
 * @ipa: IPA at which the granule is mapped in the guest
 * @data_out: PA of the granule which was destroyed
 * @top_out: Top IPA of non-live RTT entries
 *
 * Transitions the granule to empty, which can be used later.
 *
 * Return: RMI return code
 */

static inline int rmi_io_destroy(unsigned long rd, unsigned long ipa,
				 unsigned long *data_out,
				 unsigned long *top_out)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT, CCA_DA_IO_DESTROY,
					   rd, ipa };

	arm_smccc_1_2_smc(&regs, &regs);

	*data_out = regs.a1;
	*top_out = regs.a2;

	return regs.a0;
}

enum device_operation {
	ADD_REALM_DEV, /* Add realm dev to rmm */
	REMOVE_REALM_DEV, /* Remove realm dev from rmm */
	SWITCH_ADD_REALM_DEV, /* Switch device mode to realm and add dev to rmm */
	SWITCH_REMOVE_REALM_DEV, /* Switch device mode to ns and remove dev from rmm */
};

/**
 * rmi_dev_mode_switch() - Switch device mode to realm or ns
 * @pci_devid: bdf number of the ACC PF, or root port of the PCI device
 * @device_id: device id of the assigned device
 * @dev_bdf: device bdf of the assigned device
 * @device_operation: see device_operation
 *
 * Switch device mode to realm or ns, pass pci bdf and device_id to rmm.
 *
 * Return: RMI return code
 */

static inline int rmi_dev_mode_switch(u16 pci_devid, u16 device_id, u16 dev_bdf,
				      enum device_operation op)
{
	struct arm_smccc_1_2_regs regs = {
		SMC_RMI_HISI_EXT, CCA_DA_DEV_MODE_SWITCH,
		pci_devid,	  device_id,
		dev_bdf,	  op
	};

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_dev_delegate(unsigned long params)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_DEV_DELEGATE, params };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

static inline int rmi_dev_attach(unsigned long dev_bdf, unsigned long rd)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT, CCA_DA_DEV_ATTACH,
					   dev_bdf, rd };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

enum mmio_operation {
	RMI_MMIO_READ,
	RMI_MMIO_WRITE,
};

/**
 * rmi_mmio_read() - Read from PCIe MSIX MMIO
 * @addr: Physical address of the MMIO region to read from
 * @size: Byte length of the region to read, can be 1, 2, 4, 8
 *
 * This function forwards the read request to the RMM for handling. It is used
 * to read data from the MMIO region of a PCIe MSIX Table.
 *
 * Return: The value read from the MMIO region
 */

static inline u64 rmi_mmio_read(unsigned long addr, unsigned long size,
				unsigned long dev_bdf)
{
	struct arm_smccc_1_2_regs regs = {
		SMC_RMI_HISI_EXT, CCA_DA_MMIO_RW, addr,	  0UL,
		RMI_MMIO_READ,	  size,		  dev_bdf
	};

	arm_smccc_1_2_smc(&regs, &regs);

	return (u64)regs.a1;
}

/**
 * rmi_mmio_write() - Write to PCIe MSIX MMIO
 * @addr: Physical address of the MMIO region to write to
 * @value: Value to write to the MMIO region
 * @size: Byte length of the region to write, can be 1, 2, 4, 8
 *
 * This function forwards the write request to the RMMfor handling. It is used
 * to write data to the MMIO region of a PCIe MSIX Table.
 *
 * Return: RMI return code
 */

static inline int rmi_mmio_write(unsigned long addr, unsigned long value,
				 unsigned long size, unsigned long dev_bdf)
{
	struct arm_smccc_1_2_regs regs = {
		SMC_RMI_HISI_EXT, CCA_DA_MMIO_RW, addr,	  value,
		RMI_MMIO_WRITE,	  size,		  dev_bdf
	};

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

/**
 * rmi_dev_donate_page() - Donate a 4K page to RMM for Dev Info structures
 * @addr: Physical address of the donated page
 *
 * This function donate a normal 4k page to RMM for the creation of Dev Info
 * structures. The donated page will be delegated by RMM and will never given
 * back.
 *
 * Return: whether the donation is succeeded
 */

static inline u64 rmi_dev_donate_page(unsigned long addr)
{
	struct arm_smccc_1_2_regs regs = { SMC_RMI_HISI_EXT,
					   CCA_DA_DEV_DONATE_PAGE, addr };

	arm_smccc_1_2_smc(&regs, &regs);

	return regs.a0;
}

#endif // CONFIG_HISI_CCA_DA
#endif /* __ASM_RMI_CMDS_H */
