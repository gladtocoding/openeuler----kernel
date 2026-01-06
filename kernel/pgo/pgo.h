/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2019 Google, Inc.
 *
 * Author:
 *     Sami Tolvanen <samitolvanen@google.com>
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 */

#ifndef _PGO_H
#define _PGO_H

#include <profile/InstrProfData.inc>

enum llvm_prf_value_kind {
#define VALUE_PROF_KIND(Enumerator, Value, Descr) Enumerator = Value,
#include <profile/InstrProfData.inc>
};

struct llvm_prf_header {
#define INSTR_PROF_RAW_HEADER(Type, Name, Initializer) Type Name;
#include <profile/InstrProfData.inc>
};

typedef void *IntPtrT;
struct llvm_prf_data {
#define INSTR_PROF_DATA(Type, LLVMType, Name, Initializer) Type Name;
#include <profile/InstrProfData.inc>
} __aligned(INSTR_PROF_DATA_ALIGNMENT);

typedef struct llvm_prf_value_node *PtrToNodeT;
struct llvm_prf_value_node {
#define INSTR_PROF_VALUE_NODE(Type, LLVMType, Name, Initializer) Type Name;
#include <profile/InstrProfData.inc>
};

#define INSTR_PROF_VALUE_PROF_DATA
#include <profile/InstrProfData.inc>

#define prf_get_value_record_header_size() \
	offsetof(ValueProfRecord, SiteCountArray)
#define prf_get_value_record_site_count_size(sites) roundup((sites), 8)
#define prf_get_value_record_size(sites)      \
	(prf_get_value_record_header_size() + \
	 prf_get_value_record_site_count_size((sites)))

/* Data sections */
extern struct llvm_prf_data __llvm_prf_data_start[];
extern struct llvm_prf_data __llvm_prf_data_end[];

extern u64 __llvm_prf_cnts_start[];
extern u64 __llvm_prf_cnts_end[];

extern char __llvm_prf_names_start[];
extern char __llvm_prf_names_end[];

extern struct llvm_prf_value_node __llvm_prf_vnds_start[];
extern struct llvm_prf_value_node __llvm_prf_vnds_end[];

/* Locking for vnodes */
extern unsigned long prf_lock(void);
extern void prf_unlock(unsigned long flags);

#define __DEFINE_PRF_SIZE(s)                                                 \
	static inline unsigned long prf_##s##_size(void)                     \
	{                                                                    \
		unsigned long start = (unsigned long)__llvm_prf_##s##_start; \
		unsigned long end = (unsigned long)__llvm_prf_##s##_end;     \
		return roundup(end - start,                                  \
			       sizeof(__llvm_prf_##s##_start[0]));           \
	}                                                                    \
	static inline unsigned long prf_##s##_count(void)                    \
	{                                                                    \
		return prf_##s##_size() / sizeof(__llvm_prf_##s##_start[0]); \
	}

__DEFINE_PRF_SIZE(data);
__DEFINE_PRF_SIZE(cnts);
__DEFINE_PRF_SIZE(names);
__DEFINE_PRF_SIZE(vnds);

#undef __DEFINE_PRF_SIZE

#endif /* _PGO_H */
