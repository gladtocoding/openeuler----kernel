/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_NUMA_USER_REPLICATION_H
#define _LINUX_NUMA_USER_REPLICATION_H

#include <linux/kabi.h>
#include <linux/mm_inline.h>
#include <linux/numa_kernel_replication.h>

/* Same as in numa_kernel_replication.h */
#if defined(linux)
#define tmp_linux_value linux
#undef linux
#endif

#include KABI_HIDE_INCLUDE(<linux/mempolicy.h>)

#if defined(tmp_linux_value)
#define linux tmp_linux_value
#undef tmp_linux_value
#endif

#ifdef CONFIG_USER_REPLICATION

struct pgtable_private {
	pte_t *pte_numa[MAX_NUMNODES];
	struct page *replica_pages[MAX_NUMNODES];
	bool pte_replicated;
};

static inline void pgtable_pte_step(struct pgtable_private *zp, int nr)
{
	int nid;

	if (zp->pte_replicated)
		for_each_memory_node(nid)
			zp->pte_numa[nid] += nr;
}

static inline void pgtable_update_pte(struct pgtable_private *zp, pte_t *pte)
{
	zp->pte_numa[page_to_nid(virt_to_page(pte))] = pte;
	zp->pte_replicated = false;

	if (numa_pgtable_replicated(pte)) {
		unsigned long offset;
		struct ptdesc *curr;
		pte_t *curr_pte;
		int nid;

		zp->pte_replicated = true;
		for_each_pgtable_replica(curr, curr_pte, pte, offset) {
			nid = page_to_nid(ptdesc_page(curr));
			zp->pte_numa[nid] = curr_pte;
		}
	}
}

static inline void set_master_page_for_puds(int allocated_node, pud_t **new)
{
	int nid;
	struct ptdesc *master_table;
	struct ptdesc *curr_table;

	if (allocated_node == NUMA_NO_NODE)
		allocated_node = first_memory_node;

	master_table = virt_to_ptdesc(new[allocated_node]);

	for_each_memory_node(nid) {
		curr_table = virt_to_ptdesc(new[nid]);
		curr_table->master_table = master_table;
	}
}

static inline void set_master_page_for_pmds(int allocated_node, pmd_t **new)
{
	int nid;
	struct ptdesc *master_table;
	struct ptdesc *curr_table;

	if (allocated_node == NUMA_NO_NODE)
		allocated_node = first_memory_node;

	master_table = virt_to_ptdesc(new[allocated_node]);

	for_each_memory_node(nid) {
		if (nid == allocated_node)
			continue;
		curr_table = virt_to_ptdesc(new[nid]);
		curr_table->master_table = master_table;
	}
}

static inline void set_master_page_for_ptes(int allocated_node, struct ptdesc **new)
{
	int nid;
	struct ptdesc *master_table;
	struct ptdesc *curr_table;

	if (allocated_node == NUMA_NO_NODE)
		allocated_node = first_memory_node;

	master_table = new[allocated_node];

	for_each_memory_node(nid) {
		if (nid == allocated_node)
			continue;
		curr_table = new[nid];
		curr_table->master_table = master_table;
	}
}

void numa_mm_handle_replication(struct mm_struct *mm, bool enable, enum fork_policy_t fork_policy);
int phys_duplicate(struct vm_area_struct *vma, unsigned long start, size_t len);
int phys_deduplicate(struct vm_area_struct *vma, unsigned long start, size_t len,
	bool alloc_new_page);
unsigned long phys_duplicate_pte_range(struct mmu_gather *tlb, struct vm_area_struct *vma,
		pmd_t *pmd, unsigned long addr, unsigned long end);

static inline int numa_is_vma_replicant(struct vm_area_struct *vma)
{
	if (vma->vm_flags & VM_REPLICA_INIT)
		return 1;
	return 0;
}

static inline bool vma_has_replicas(struct vm_area_struct *vma)
{
	return vma->vm_flags & VM_REPLICA_COMMIT;
}

static inline bool vmflags_might_be_replicated(vm_flags_t vm_flags)
{
	return (vm_flags & VM_REPLICA_INIT) && (vm_flags & VM_ACCESS_FLAGS) &&
		!(vm_flags & (VM_WRITE | VM_SHARED | VM_LOCKED_MASK));
}

static inline bool vma_might_be_replicated(struct vm_area_struct *vma)
{
	return (vma->vm_file || vma_is_anonymous(vma)) &&
		vmflags_might_be_replicated(vma->vm_flags);
}

static inline bool memcg_replication_enabled(struct mm_struct *mm)
{
	return mm->cg_user_replication_active;
}

/*
 * Arch specific implementation
 */
#if defined(CONFIG_ARM64) && !defined(CONFIG_ARM64_CONTPTE)

static inline void set_ptes_replicated(struct mm_struct *mm, unsigned long addr,
		pte_t *ptep, pte_t pte, unsigned int nr)
{
	pte_t *ptep_numa[MAX_NUMNODES];
	unsigned long offset;
	bool start;
	struct ptdesc *curr;
	pte_t *curr_ptep;
	int nid;

	if (!numa_pgtable_replicated(ptep))
		return set_ptes(mm, addr, ptep, pte, nr);

	for_each_pgtable(curr, curr_ptep, ptep, nid, offset, start) {
		ptep_numa[nid] = curr_ptep;
	}

	for_each_memory_node(nid)
		page_table_check_ptes_set(mm, ptep_numa[nid], pte, nr);
	__sync_cache_and_tags(pte, nr);

	for (;;) {
		for_each_memory_node(nid)
			__check_safe_pte_update(mm, ptep_numa[nid], pte);

		for_each_memory_node(nid)
			WRITE_ONCE(*ptep_numa[nid], pte);
		if (pte_valid_not_user(pte)) {
			dsb(ishst);
			isb();
		}

		if (--nr == 0)
			break;
		for_each_memory_node(nid)
			ptep_numa[nid]++;
		pte = pte_advance_pfn(pte, 1);
	}
}
#define set_pte_at_replicated(mm, addr, ptep, pte) set_ptes_replicated(mm, addr, ptep, pte, 1)

#ifdef CONFIG_MMU_NOTIFIER
#define set_pte_at_notify_replicated(__mm, __address, __ptep, __pte)		\
({									\
	struct mm_struct *___mm = __mm;					\
	unsigned long ___address = __address;				\
	pte_t ___pte = __pte;						\
									\
	mmu_notifier_change_pte(___mm, ___address, ___pte);		\
	set_pte_at_replicated(___mm, ___address, __ptep, ___pte);			\
})
#else
#define set_pte_at_notify_replicated set_pte_at_replicated
#endif

static inline void wrprotect_ptes_replicated(struct mm_struct *mm,
				unsigned long addr, pte_t *ptep, unsigned int nr)
{
	wrprotect_ptes(mm, addr, ptep, nr);

	if (numa_pgtable_replicated(ptep)) {
		unsigned long offset;
		struct ptdesc *curr;
		pte_t *curr_ptep;

		for_each_pgtable_replica(curr, curr_ptep, ptep, offset) {
			wrprotect_ptes(mm, addr, curr_ptep, nr);
		}
	}
}

static inline void pte_clear_replicated(struct mm_struct *mm,
				unsigned long addr, pte_t *ptep)
{
	pte_t pte = __pte(0);

	WRITE_ONCE(*ptep, pte);

	if (numa_pgtable_replicated(ptep)) {
		unsigned long offset;
		struct ptdesc *curr;
		pte_t *curr_ptep;

		for_each_pgtable_replica(curr, curr_ptep, ptep, offset)
			WRITE_ONCE(*curr_ptep, pte);
	}

	/*
	 * Only if the new pte is valid and kernel, otherwise TLB maintenance
	 * or update_mmu_cache() have the necessary barriers.
	 */
	if (pte_valid_not_user(pte)) {
		dsb(ishst);
		isb();
	}
}

static inline void pmd_clear_replicated(pmd_t *pmdp)
{
	pmd_t pmd = __pmd(0);

#ifdef __PAGETABLE_PMD_FOLDED
	if (in_swapper_pgdir(pmdp)) {
		WARN_ON_ONCE(numa_pgtable_replicated(pmdp));
		set_swapper_pgd((pgd_t *)pmdp, __pgd(pmd_val(pmd)));
		return;
	}
#endif /* __PAGETABLE_PMD_FOLDED */

	WRITE_ONCE(*pmdp, pmd);

	if (numa_pgtable_replicated(pmdp)) {
		unsigned long offset;
		struct ptdesc *curr;
		pmd_t *curr_pmdp;

		for_each_pgtable_replica(curr, curr_pmdp, pmdp, offset)
			WRITE_ONCE(*curr_pmdp, pmd);
	}

	if (pmd_valid(pmd)) {
		dsb(ishst);
		isb();
	}
}

#if CONFIG_PGTABLE_LEVELS > 2
static inline void pud_clear_replicated(pud_t *pudp)
{
	pud_t pud = __pud(0);

#ifdef __PAGETABLE_PUD_FOLDED
	if (in_swapper_pgdir(pudp)) {
		WARN_ON_ONCE(numa_pgtable_replicated(pudp));
		set_swapper_pgd((pgd_t *)pudp, __pgd(pud_val(pud)));
		return;
	}
#endif /* __PAGETABLE_PUD_FOLDED */

	WRITE_ONCE(*pudp, pud);

	if (numa_pgtable_replicated(pudp)) {
		unsigned long offset;
		struct ptdesc *curr;
		pud_t *curr_pudp;

		for_each_pgtable_replica(curr, curr_pudp, pudp, offset)
			WRITE_ONCE(*curr_pudp, pud);
	}

	if (pud_valid(pud)) {
		dsb(ishst);
		isb();
	}
}
#endif

static inline void pte_clear_not_present_full_replicated(struct mm_struct *mm,
		unsigned long address, pte_t *ptep, int full)
{
	pte_clear_replicated(mm, address, ptep);
}

static inline void clear_not_present_full_ptes_replicated(struct mm_struct *mm,
		unsigned long addr, pte_t *ptep, unsigned int nr, int full)
{
	for (;;) {
		pte_clear_not_present_full_replicated(mm, addr, ptep, full);
		if (--nr == 0)
			break;
		ptep++;
		addr += PAGE_SIZE;
	}
}

static inline pte_t ptep_get_and_clear_replicated(struct mm_struct *mm,
				unsigned long addr, pte_t *ptep)
{
	pte_t pte = ptep_get_and_clear(mm, addr, ptep);

	if (numa_pgtable_replicated(ptep)) {
		unsigned long offset;
		struct ptdesc *curr;
		pte_t *curr_ptep;

		for_each_pgtable_replica(curr, curr_ptep, ptep, offset) {
			pte_t curr_pte = ptep_get_and_clear(mm, addr, curr_ptep);

			if (pte_dirty(curr_pte))
				pte = pte_mkdirty(pte);
			if (pte_young(curr_pte))
				pte = pte_mkyoung(pte);
		}
	}

	return pte;
}

static inline pte_t ptep_clear_flush_replicated(struct vm_area_struct *vma,
				unsigned long address, pte_t *ptep)
{
	struct mm_struct *mm = (vma)->vm_mm;
	pte_t pte;

	pte = ptep_get_and_clear_replicated(mm, address, ptep);
	if (pte_accessible(mm, pte))
		flush_tlb_page(vma, address);
	return pte;
}

static inline pte_t ptep_modify_prot_start_replicated(struct vm_area_struct *vma,
				unsigned long addr, pte_t *ptep)
{
	if (IS_ENABLED(CONFIG_ARM64_ERRATUM_2645198) &&
	    cpus_have_const_cap(ARM64_WORKAROUND_2645198)) {
		/*
		 * Break-before-make (BBM) is required for all user space mappings
		 * when the permission changes from executable to non-executable
		 * in cases where cpu is affected with errata #2645198.
		 */
		if (pte_user_exec(ptep_get(ptep)))
			return ptep_clear_flush_replicated(vma, addr, ptep);
	}
	return ptep_get_and_clear_replicated(vma->vm_mm, addr, ptep);
}

static inline void ptep_modify_prot_commit_replicated(struct vm_area_struct *vma,
				unsigned long addr, pte_t *ptep, pte_t old_pte, pte_t pte)
{
	set_pte_at_replicated(vma->vm_mm, addr, ptep, pte);
}

static inline int ptep_test_and_clear_young_replicated(struct vm_area_struct *vma,
				unsigned long address, pte_t *ptep)
{
	int ret = ptep_test_and_clear_young(vma, address, ptep);

	if (numa_pgtable_replicated(ptep)) {
		unsigned long offset;
		struct ptdesc *curr;
		pte_t *curr_ptep;

		for_each_pgtable_replica(curr, curr_ptep, ptep, offset) {
			ret |= ptep_test_and_clear_young(vma, address, curr_ptep);
		}
	}

	return ret;
}

static inline int ptep_clear_flush_young_replicated(struct vm_area_struct *vma,
				unsigned long address, pte_t *ptep)
{
	int young = ptep_test_and_clear_young_replicated(vma, address, ptep);

	if (young) {
		/*
		 * We can elide the trailing DSB here since the worst that can
		 * happen is that a CPU continues to use the young entry in its
		 * TLB and we mistakenly reclaim the associated page. The
		 * window for such an event is bounded by the next
		 * context-switch, which provides a DSB to complete the TLB
		 * invalidation.
		 */
		flush_tlb_page_nosync(vma, address);
	}

	return young;
}

#ifdef CONFIG_MMU_NOTIFIER
#define ptep_clear_young_notify_replicated(__vma, __address, __ptep)		\
({									\
	int __young;							\
	struct vm_area_struct *___vma = __vma;				\
	unsigned long ___address = __address;				\
	__young = ptep_test_and_clear_young_replicated(___vma, ___address, __ptep);\
	__young |= mmu_notifier_clear_young(___vma->vm_mm, ___address,	\
					    ___address + PAGE_SIZE);	\
	__young;							\
})

#define ptep_clear_flush_young_notify_replicated(__vma, __address, __ptep)		\
({									\
	int __young;							\
	struct vm_area_struct *___vma = __vma;				\
	unsigned long ___address = __address;				\
	__young = ptep_clear_flush_young_replicated(___vma, ___address, __ptep);	\
	__young |= mmu_notifier_clear_flush_young(___vma->vm_mm,	\
						  ___address,		\
						  ___address +		\
							PAGE_SIZE);	\
	__young;							\
})
#else
#define ptep_clear_young_notify_replicated ptep_test_and_clear_young_replicated
#define ptep_clear_flush_young_notify_replicated ptep_clear_flush_young_replicated
#endif

static inline int __ptep_set_access_flags_no_flush(struct vm_area_struct *vma,
		unsigned long address, pte_t *ptep, pte_t entry)
{
	pteval_t old_pteval, pteval;
	pte_t pte = __ptep_get(ptep);

	if (pte_same(pte, entry))
		return 0;

	/* only preserve the access flags and write permission */
	pte_val(entry) &= PTE_RDONLY | PTE_AF | PTE_WRITE | PTE_DIRTY;

	/*
	 * Setting the flags must be done atomically to avoid racing with the
	 * hardware update of the access/dirty state. The PTE_RDONLY bit must
	 * be set to the most permissive (lowest value) of *ptep and entry
	 * (calculated as: a & b == ~(~a | ~b)).
	 */
	pte_val(entry) ^= PTE_RDONLY;
	pteval = pte_val(pte);
	do {
		old_pteval = pteval;
		pteval ^= PTE_RDONLY;
		pteval |= pte_val(entry);
		pteval ^= PTE_RDONLY;
		pteval = cmpxchg_relaxed(&pte_val(*ptep), old_pteval, pteval);
	} while (pteval != old_pteval);

	return 1;
}

static inline int ptep_set_access_flags_replicated(struct vm_area_struct *vma,
		unsigned long addr, pte_t *ptep, pte_t entry, int dirty)
{
	int ret = __ptep_set_access_flags_no_flush(vma, addr, ptep, entry);

	if (numa_pgtable_replicated(ptep)) {
		pgprot_t prot = pte_pgprot(entry);
		unsigned long offset;
		struct ptdesc *curr;
		pte_t *curr_ptep;

		for_each_pgtable_replica(curr, curr_ptep, ptep, offset) {
			WARN_ON(!pte_present(__ptep_get(curr_ptep)));

			entry = pfn_pte(pte_pfn(__ptep_get(curr_ptep)), prot);
			ret |= __ptep_set_access_flags_no_flush(vma, addr, curr_ptep, entry);
		}
	}

	/* Invalidate a stale read-only entry */
	if (dirty)
		flush_tlb_page(vma, addr);

	return ret;
}

static inline void clear_young_dirty_ptes_replicated(struct vm_area_struct *vma,
		unsigned long addr, pte_t *ptep, unsigned int nr, cydp_t flags)
{
	clear_young_dirty_ptes(vma, addr, ptep, nr, flags);

	if (numa_pgtable_replicated(ptep)) {
		unsigned long offset;
		struct ptdesc *curr;
		pte_t *curr_ptep;

		for_each_pgtable_replica(curr, curr_ptep, ptep, offset)
			clear_young_dirty_ptes(vma, addr, curr_ptep, nr, flags);
	}
}

#endif

static inline void build_pte_chain(struct ptdesc **tables)
{
	int nid;
	int prev_node = -1;

	for_each_memory_node(nid) {
		tables[nid]->replica_list_head.first = NULL;
		if (prev_node != -1)
			llist_add(&tables[nid]->replica_list_node,
				&tables[prev_node]->replica_list_head);
		else
			tables[nid]->replica_list_node.next = &tables[nid]->replica_list_node;
		prev_node = nid;
	}
}

static inline void build_pmd_chain(pmd_t **tables)
{
	int nid;
	int prev_node = -1;

	for_each_memory_node(nid) {
		struct ptdesc *curr_ptdesc = virt_to_ptdesc(tables[nid]);

		curr_ptdesc->replica_list_head.first = NULL;
		if (prev_node != -1) {
			struct ptdesc *prev_ptdesc = virt_to_ptdesc(tables[prev_node]);
			llist_add(&curr_ptdesc->replica_list_node, &prev_ptdesc->replica_list_head);
		} else {
			curr_ptdesc->replica_list_node.next = &curr_ptdesc->replica_list_node;
		}
		prev_node = nid;
	}
}

static inline void build_pud_chain(pud_t **tables)
{
	int nid;
	int prev_node = -1;

	for_each_memory_node(nid) {
		struct ptdesc *curr_ptdesc = virt_to_ptdesc(tables[nid]);

		curr_ptdesc->replica_list_head.first = NULL;
		if (prev_node != -1) {
			struct ptdesc *prev_ptdesc = virt_to_ptdesc(tables[prev_node]);
			llist_add(&curr_ptdesc->replica_list_node, &prev_ptdesc->replica_list_head);
		} else {
			curr_ptdesc->replica_list_node.next = &curr_ptdesc->replica_list_node;
		}
		prev_node = nid;
	}
}

static inline void build_p4d_chain(p4d_t **tables)
{
	int nid;
	int prev_node = -1;

	for_each_memory_node(nid) {
		struct ptdesc *curr_ptdesc = virt_to_ptdesc(tables[nid]);

		curr_ptdesc->replica_list_head.first = NULL;
		if (prev_node != -1) {
			struct ptdesc *prev_ptdesc = virt_to_ptdesc(tables[prev_node]);
			llist_add(&curr_ptdesc->replica_list_node, &prev_ptdesc->replica_list_head);
		} else {
			curr_ptdesc->replica_list_node.next = &curr_ptdesc->replica_list_node;
		}
		prev_node = nid;
	}
}

pgd_t *fault_pgd_offset(struct vm_fault *vmf, unsigned long address);
p4d_t *fault_p4d_alloc(struct vm_fault *vmf, struct mm_struct *mm, pgd_t *pgd,
	unsigned long address);
pud_t *fault_pud_alloc(struct vm_fault *vmf, struct mm_struct *mm, p4d_t *p4d,
	unsigned long address);
pmd_t *fault_pmd_alloc(struct vm_fault *vmf, struct mm_struct *mm, pud_t *pud,
	unsigned long address);
int fault_pte_alloc(struct vm_fault *vmf);

pte_t *cpr_alloc_pte_map_lock(struct mm_struct *dst_mm, unsigned long addr,
		pmd_t *src_pmd, pmd_t *dst_pmd, spinlock_t **ptl);
pmd_t *cpr_alloc_pmd(struct mm_struct *dst_mm, unsigned long addr,
		pud_t *src_pud, pud_t *dst_pud);
pud_t *cpr_alloc_pud(struct mm_struct *dst_mm, unsigned long addr,
		p4d_t *src_p4d, p4d_t *dst_p4d);
p4d_t *cpr_alloc_p4d(struct mm_struct *dst_mm, unsigned long addr,
		pgd_t *src_pgd, pgd_t *dst_pgd);

static inline void cleanup_pte_list(pgtable_t table)
{
	page_ptdesc(table)->replica_list_node.next = NULL;
}

static inline void cleanup_pmd_list(struct ptdesc *table)
{
#ifndef __PAGETABLE_PMD_FOLDED
	table->replica_list_node.next = NULL;
#endif
}

static inline void cleanup_pud_list(struct ptdesc *table)
{
#ifndef __PAGETABLE_PUD_FOLDED
	table->replica_list_node.next = NULL;
#endif
}

static inline void cleanup_p4d_list(struct ptdesc *table)
{
#ifndef __PAGETABLE_P4D_FOLDED
	table->replica_list_node.next = NULL;
#endif
}

#else /* !CONFIG_USER_REPLICATION */

struct pgtable_private {
	pte_t **pte_numa;
	struct page **replica_pages;
	bool pte_replicated;
};

static inline void pgtable_pte_step(struct pgtable_private *zp, int nr) { }
static inline void pgtable_update_pte(struct pgtable_private *zp, pte_t *pte)
{
	zp->pte_replicated = false;
}

static inline int numa_is_vma_replicant(struct vm_area_struct *vma)
{
	return 0;
}

static inline bool vma_has_replicas(struct vm_area_struct *vma)
{
	return 0;
}

static inline bool vmflags_might_be_replicated(vm_flags_t vm_flags)
{
	return 0;
}

static inline bool vma_might_be_replicated(struct vm_area_struct *vma)
{
	return 0;
}

static inline bool memcg_replication_enabled(struct mm_struct *mm)
{
	return 0;
}

static inline pgd_t *fault_pgd_offset(struct vm_fault *vmf, unsigned long address)
{
	return pgd_offset(vmf->vma->vm_mm, address);
}

static inline p4d_t *fault_p4d_alloc(struct vm_fault *vmf, struct mm_struct *mm,
	pgd_t *pgd, unsigned long address)
{
	return p4d_alloc(mm, pgd, address);
}

static inline pud_t *fault_pud_alloc(struct vm_fault *vmf, struct mm_struct *mm,
	p4d_t *p4d, unsigned long address)
{
	return pud_alloc(mm, p4d, address);
}

static inline pmd_t *fault_pmd_alloc(struct vm_fault *vmf, struct mm_struct *mm,
	pud_t *pud, unsigned long address)
{
	return pmd_alloc(mm, pud, address);
}

static inline int fault_pte_alloc(struct vm_fault *vmf)
{
	return 0;
}

static inline pte_t *cpr_alloc_pte_map_lock(struct mm_struct *dst_mm, unsigned long addr,
		pmd_t *src_pmd, pmd_t *dst_pmd, spinlock_t **ptl)
{
	return pte_alloc_map_lock(dst_mm, dst_pmd, addr, ptl);
}

static inline pmd_t *cpr_alloc_pmd(struct mm_struct *dst_mm, unsigned long addr,
		pud_t *src_pud, pud_t *dst_pud)
{
	return pmd_alloc(dst_mm, dst_pud, addr);
}

static inline pud_t *cpr_alloc_pud(struct mm_struct *dst_mm, unsigned long addr,
		p4d_t *src_p4d, p4d_t *dst_p4d)
{
	return pud_alloc(dst_mm, dst_p4d, addr);
}

static inline p4d_t *cpr_alloc_p4d(struct mm_struct *dst_mm, unsigned long addr,
		pgd_t *src_pgd, pgd_t *dst_pgd)
{
	return p4d_alloc(dst_mm, dst_pgd, addr);
}

#define set_ptes_replicated set_ptes
#define set_pte_at_replicated set_pte_at
#define set_pte_at_notify_replicated set_pte_at_notify

#define wrprotect_ptes_replicated wrprotect_ptes

#define pte_clear_replicated pte_clear
#define pmd_clear_replicated pmd_clear
#define pud_clear_replicated pud_clear

#define pte_clear_not_present_full_replicated pte_clear_not_present_full
#define clear_not_present_full_ptes_replicated clear_not_present_full_ptes

#define ptep_get_and_clear_replicated ptep_get_and_clear
#define ptep_clear_flush_replicated ptep_clear_flush
#define ptep_modify_prot_start_replicated ptep_modify_prot_start
#define ptep_modify_prot_commit_replicated ptep_modify_prot_commit
#define ptep_clear_young_notify_replicated ptep_clear_young_notify
#define ptep_clear_flush_young_notify_replicated ptep_clear_flush_young_notify

#define ptep_set_access_flags_replicated ptep_set_access_flags
#define clear_young_dirty_ptes_replicated clear_young_dirty_ptes

#endif /* CONFIG_USER_REPLICATION */

#endif /* _LINUX_NUMA_USER_REPLICATION_H */
