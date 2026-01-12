/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2023-2024 ARM Ltd.
 *
 * The values and structures in this file are from the Realm Management Monitor
 * specification (DEN0137) version 1.0-rel0:
 * https://developer.arm.com/documentation/den0137/1-0rel0/
 */

#ifndef __ASM_RMI_SMC_H
#define __ASM_RMI_SMC_H

#include <linux/arm-smccc.h>

#define SMC_RMI_CALL(func)				\
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,		\
			   ARM_SMCCC_SMC_64,		\
			   ARM_SMCCC_OWNER_STANDARD,	\
			   (func))

#define SMC_RMI_VERSION			SMC_RMI_CALL(0x0150)
#define SMC_RMI_GRANULE_DELEGATE	SMC_RMI_CALL(0x0151)
#define SMC_RMI_GRANULE_UNDELEGATE	SMC_RMI_CALL(0x0152)
#define SMC_RMI_DATA_CREATE		SMC_RMI_CALL(0x0153)
#define SMC_RMI_DATA_CREATE_UNKNOWN	SMC_RMI_CALL(0x0154)
#define SMC_RMI_DATA_DESTROY		SMC_RMI_CALL(0x0155)

#define SMC_RMI_REALM_ACTIVATE		SMC_RMI_CALL(0x0157)
#define SMC_RMI_REALM_CREATE		SMC_RMI_CALL(0x0158)
#define SMC_RMI_REALM_DESTROY		SMC_RMI_CALL(0x0159)
#define SMC_RMI_REC_CREATE		SMC_RMI_CALL(0x015a)
#define SMC_RMI_REC_DESTROY		SMC_RMI_CALL(0x015b)
#define SMC_RMI_REC_ENTER		SMC_RMI_CALL(0x015c)
#define SMC_RMI_RTT_CREATE		SMC_RMI_CALL(0x015d)
#define SMC_RMI_RTT_DESTROY		SMC_RMI_CALL(0x015e)
#define SMC_RMI_RTT_MAP_UNPROTECTED	SMC_RMI_CALL(0x015f)

#define SMC_RMI_RTT_READ_ENTRY		SMC_RMI_CALL(0x0161)
#define SMC_RMI_RTT_UNMAP_UNPROTECTED	SMC_RMI_CALL(0x0162)

#define SMC_RMI_PSCI_COMPLETE		SMC_RMI_CALL(0x0164)
#define SMC_RMI_FEATURES		SMC_RMI_CALL(0x0165)
#define SMC_RMI_RTT_FOLD		SMC_RMI_CALL(0x0166)
#define SMC_RMI_REC_AUX_COUNT		SMC_RMI_CALL(0x0167)
#define SMC_RMI_RTT_INIT_RIPAS		SMC_RMI_CALL(0x0168)
#define SMC_RMI_RTT_SET_RIPAS		SMC_RMI_CALL(0x0169)

#define SMC_RMI_HISI_EXT			SMC_RMI_CALL(0x0170)

enum hisi_ext_cmd {
	CCAL_DELEGATE_RANGE = 0,
	CCAL_UNDELEGATE_RANGE,
	CCAL_IO_DELEGATE_RANGE,
	CCAL_IO_UNDELEGATE_RANGE,
	CCAL_RTT_PAIR_CREATE,
	CCAL_RTT_DESTROY,
	CCAL_RTT_FOLD,
	CCAL_BLOCK_DATA_CREATE_LVL2,
	CCAL_BLOCK_DATA_CREATE_UNKNOWN_LVL2,
	CCAL_DATA_DESTROY,
#ifdef CONFIG_HISI_CCA_DA
    CCA_DA_SMMU_MAP = 0x20,
    CCA_DA_SMMU_PAGE_TABLE_CREATE = 0x21,
    CCA_DA_SMMU_PAGE_TABLE_DESTROY = 0x22,
    CCA_DA_SMMU_STE_WRITE = 0x23,
    CCA_DA_SMMU_CONFIG = 0x24,
    CCA_DA_SMMU_REG_RW = 0x25,
    CCA_DA_SMMU_READ_PTE = 0x26,
    CCA_DA_SMMU_SEND_CMDLIST = 0x27,
    CCA_DA_SMMU_IOVA_TO_PHYS = 0x28,
    CCA_DA_SMMU_READ_EVENT = 0x29,
    CCA_DA_GRANULE_IO_DELEGATE = 0x2a,
    CCA_DA_GRANULE_IO_UNDELEGATE = 0x2b,
    CCA_DA_MMIO_RW = 0x2c,
    CCA_DA_DEV_DELEGATE = 0x2d,
    CCA_DA_IO_CREATE = 0x2e,
    CCA_DA_IO_DESTROY = 0x2f,
    CCA_DA_DEV_MODE_SWITCH = 0x30,
    CCA_DA_DEV_ATTACH = 0x31,
    CCA_DA_DEV_DONATE_PAGE = 0x40,

    CCA_ENHANCED_GRANULE_DELEGATE   = 0x50,
    CCA_ENHANCED_GRANULE_UNDELEGATE = 0x51,
    CCA_ENHANCED_DATA_CREATE        = 0x52,
    CCA_ENHANCED_DATA_CREATE_UNKNOWN = 0x53,
    CCA_ENHANCED_DATA_DESTROY       = 0x54,
#endif // CONFIG_HISI_CCA_DA
};

#define RMI_ABI_MAJOR_VERSION	1
#define RMI_ABI_MINOR_VERSION	0

#define RMI_ABI_VERSION_GET_MAJOR(version) ((version) >> 16)
#define RMI_ABI_VERSION_GET_MINOR(version) ((version) & 0xFFFF)
#define RMI_ABI_VERSION(major, minor)      (((major) << 16) | (minor))

#define RMI_UNASSIGNED			0
#define RMI_ASSIGNED			1
#define RMI_TABLE			2
#define RMI_ASSIGNED_IO_PRIVATE	3

#define RMI_RETURN_STATUS(ret)		((ret) & 0xFF)
#define RMI_RETURN_INDEX(ret)		(((ret) >> 8) & 0xFF)

#define RMI_SUCCESS		0
#define RMI_ERROR_INPUT		1
#define RMI_ERROR_REALM		2
#define RMI_ERROR_REC		3
#define RMI_ERROR_RTT		4
#define RMI_ERROR_COUNT		6

enum rmi_ripas {
	RMI_EMPTY = 0,
	RMI_RAM = 1,
	RMI_DESTROYED = 2,
	RMI_IO = 3,
};

#define RMI_NO_MEASURE_CONTENT	0
#define RMI_MEASURE_CONTENT	1

#define RMI_FEATURE_REGISTER_0_S2SZ		GENMASK(7, 0)
#define RMI_FEATURE_REGISTER_0_LPA2		BIT(8)
#define RMI_FEATURE_REGISTER_0_SVE_EN		BIT(9)
#define RMI_FEATURE_REGISTER_0_SVE_VL		GENMASK(13, 10)
#define RMI_FEATURE_REGISTER_0_NUM_BPS		GENMASK(19, 14)
#define RMI_FEATURE_REGISTER_0_NUM_WPS		GENMASK(25, 20)
#define RMI_FEATURE_REGISTER_0_PMU_EN		BIT(26)
#define RMI_FEATURE_REGISTER_0_PMU_NUM_CTRS	GENMASK(31, 27)
#define RMI_FEATURE_REGISTER_0_HASH_SHA_256	BIT(32)
#define RMI_FEATURE_REGISTER_0_HASH_SHA_512	BIT(33)
#define RMI_FEATURE_REGISTER_0_GICV3_NUM_LRS	GENMASK(37, 34)
#define RMI_FEATURE_REGISTER_0_MAX_RECS_ORDER	GENMASK(41, 38)
#define RMI_FEATURE_REGISTER_0_Reserved		GENMASK(63, 42)

#define RMI_REALM_PARAM_FLAG_LPA2		BIT(0)
#define RMI_REALM_PARAM_FLAG_SVE		BIT(1)
#define RMI_REALM_PARAM_FLAG_PMU		BIT(2)
#define RMI_REALM_PARAM_FLAG_CCAL		BIT(3)

/*
 * Note many of these fields are smaller than u64 but all fields have u64
 * alignment, so use u64 to ensure correct alignment.
 */
struct realm_params {
	union { /* 0x0 */
		struct {
			u64 flags;
			u64 s2sz;
			u64 sve_vl;
			u64 num_bps;
			u64 num_wps;
			u64 pmu_num_ctrs;
			u64 hash_algo;
		};
		u8 padding0[0x400];
	};
	union { /* 0x400 */
		u8 rpv[64];
		u8 padding1[0x400];
	};
	union { /* 0x800 */
		struct {
			u64 vmid;
			u64 rtt_base;
			s64 rtt_level_start;
			u64 rtt_num_start;
		};
		u8 padding2[0x800];
	};
};

/*
 * The number of GPRs (starting from X0) that are
 * configured by the host when a REC is created.
 */
#define REC_CREATE_NR_GPRS		8

#define REC_PARAMS_FLAG_RUNNABLE	BIT_ULL(0)

#define REC_PARAMS_AUX_GRANULES		16

struct rec_params {
	union { /* 0x0 */
		u64 flags;
		u8 padding0[0x100];
	};
	union { /* 0x100 */
		u64 mpidr;
		u8 padding1[0x100];
	};
	union { /* 0x200 */
		u64 pc;
		u8 padding2[0x100];
	};
	union { /* 0x300 */
		u64 gprs[REC_CREATE_NR_GPRS];
		u8 padding3[0x500];
	};
	union { /* 0x800 */
		struct {
			u64 num_rec_aux;
			u64 aux[REC_PARAMS_AUX_GRANULES];
		};
		u8 padding4[0x800];
	};
};

#define REC_ENTER_FLAG_EMULATED_MMIO	BIT(0)
#define REC_ENTER_FLAG_INJECT_SEA	BIT(1)
#define REC_ENTER_FLAG_TRAP_WFI		BIT(2)
#define REC_ENTER_FLAG_TRAP_WFE		BIT(3)
#define REC_ENTER_FLAG_RIPAS_RESPONSE	BIT(4)

#define REC_RUN_GPRS			31
#define REC_MAX_GIC_NUM_LRS		16

struct rec_enter {
	union { /* 0x000 */
		u64 flags;
		u8 padding0[0x200];
	};
	union { /* 0x200 */
		u64 gprs[REC_RUN_GPRS];
		u8 padding1[0x100];
	};
	union { /* 0x300 */
		struct {
			u64 gicv3_hcr;
			u64 gicv3_lrs[REC_MAX_GIC_NUM_LRS];
		};
		u8 padding2[0x100];
	};
	union { /* 0x400 */
		struct {
			u16 guest_dev_bdf;
			u16 dev_bdf;
			u8 dev_valid;
			u8 vfio_dev;
		};
		u8 padding3[0x100];
	};
	u8 padding4[0x300];
};

#define RMI_EXIT_SYNC			0x00
#define RMI_EXIT_IRQ			0x01
#define RMI_EXIT_FIQ			0x02
#define RMI_EXIT_PSCI			0x03
#define RMI_EXIT_RIPAS_CHANGE		0x04
#define RMI_EXIT_HOST_CALL		0x05
#define RMI_EXIT_SERROR			0x06
#define RMI_EXIT_VALIDATE_DEV		0x07

struct rec_exit {
	union { /* 0x000 */
		u8 exit_reason;
		u8 padding0[0x100];
	};
	union { /* 0x100 */
		struct {
			u64 esr;
			u64 far;
			u64 hpfar;
		};
		u8 padding1[0x100];
	};
	union { /* 0x200 */
		u64 gprs[REC_RUN_GPRS];
		u8 padding2[0x100];
	};
	union { /* 0x300 */
		struct {
			u64 gicv3_hcr;
			u64 gicv3_lrs[REC_MAX_GIC_NUM_LRS];
			u64 gicv3_misr;
			u64 gicv3_vmcr;
		};
		u8 padding3[0x100];
	};
	union { /* 0x400 */
		struct {
			u64 cntp_ctl;
			u64 cntp_cval;
			u64 cntv_ctl;
			u64 cntv_cval;
		};
		u8 padding4[0x100];
	};
	union { /* 0x500 */
		struct {
			u64 ripas_base;
			u64 ripas_top;
			u64 ripas_value;
		};
		u8 padding5[0x100];
	};
	union { /* 0x600 */
		u16 imm;
		u8 padding6[0x100];
	};
	union { /* 0x700 */
		struct {
			u8 pmu_ovf_status;
		};
		u8 padding7[0x80];
	};
	union { /* 0x780 */
		u16 guest_dev_bdf;
		u8 padding8[0x20];
	};
};

struct rec_run {
	struct rec_enter enter;
	struct rec_exit exit;
};

#endif /* __ASM_RMI_SMC_H */
