// SPDX-License-Identifier: GPL-2.0-only
#include <linux/numa_user_replication.h>
#include <asm/tlb.h>

#include "internal.h"

static int pick_remaining_node(struct page *page, struct vm_area_struct *vma,
		unsigned long addr)
{
	return mpol_misplaced(page_folio(page), vma, addr);
}

static int phys_deduplicate_pte_entry(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pmd_t *pmd, unsigned long addr,
		bool alloc_new_page, struct page **new_page)
{
	struct page *orig_page;
	pte_t *pte, entry, orig_entry;
	spinlock_t *ptl;
	struct pgtable_private ptes;
	int nid, orig_nid;

	pte = pte_offset_map_lock(vma->vm_mm, pmd, addr, &ptl);
	entry = ptep_get(pte);

	if (!pte_present(entry)) {
		pte_unmap_unlock(pte, ptl);
		return 0;
	}

	{
		struct page *page = vm_normal_page(vma, addr, entry);

		WARN_ON_ONCE(page && folio_test_large(page_folio(page)));
		if (!page || !PageReplicated(page)) {
			pte_unmap_unlock(pte, ptl);
			return 0;
		}
	}

	pgtable_update_pte(&ptes, pte);
	for_each_memory_node(nid) {
		ptes.replica_pages[nid] = vm_normal_page(vma, addr, ptep_get(ptes.pte_numa[nid]));
	}

	if (alloc_new_page) {
		orig_nid = NUMA_NO_NODE;
		orig_page = *new_page;
		*new_page = NULL;
	} else {
		orig_nid = pick_remaining_node(ptes.replica_pages[first_memory_node], vma, addr);
		if (orig_nid == NUMA_NO_NODE)
			orig_nid = first_memory_node;

		orig_page = ptes.replica_pages[orig_nid];
	}

	orig_entry = mk_pte(orig_page, vma->vm_page_prot);

	if (alloc_new_page) {
		void *src_vaddr = page_to_virt(ptes.replica_pages[first_memory_node]);
		void *new_vaddr = page_to_virt(orig_page);

		copy_page(new_vaddr, src_vaddr);

		__SetPageUptodate(orig_page);

		inc_mm_counter(vma->vm_mm, MM_ANONPAGES);
		add_reliable_page_counter(orig_page, vma->vm_mm, 1);
	} else {
		ClearPageReplicated(orig_page);
	}

	folio_add_new_anon_rmap(page_folio(orig_page), vma, addr, RMAP_EXCLUSIVE);
	folio_add_lru_vma(page_folio(orig_page), vma);

	for_each_memory_node(nid) {
		if (nid == orig_nid)
			continue;

		set_pte_at(vma->vm_mm, addr, ptes.pte_numa[nid], orig_entry);
		tlb_remove_tlb_entry(tlb, ptes.pte_numa[nid], addr);
	}

	pte_unmap_unlock(pte, ptl);

	for_each_memory_node(nid) {
		if (nid == orig_nid)
			continue;

		dec_mm_counter(vma->vm_mm, MM_ANONPAGES);
		add_reliable_page_counter(ptes.replica_pages[nid], vma->vm_mm, -1);

		tlb_remove_page(tlb, ptes.replica_pages[nid]);
	}

	return 0;
}

static int prealloc_page_for_deduplication(struct vm_area_struct *vma,
		unsigned long addr, bool alloc_new_page, struct page **page)
{
	struct folio *folio;

	if (!alloc_new_page || *page)
		return 0;

	folio = vma_alloc_zeroed_movable_folio(vma, addr);
	if (!folio)
		return -ENOMEM;
	if (mem_cgroup_charge(folio, vma->vm_mm, GFP_KERNEL)) {
		folio_put(folio);
		return -ENOMEM;
	}
	folio_throttle_swaprate(folio, GFP_KERNEL);

	*page = folio_page(folio, 0);
	return 0;
}

static int phys_deduplicate_pte_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pmd_t *pmd, unsigned long addr,
		unsigned long end, bool alloc_new_page)
{
	struct page *prealloc_page = NULL;
	int error = 0;

	tlb_change_page_size(tlb, PAGE_SIZE);

	flush_tlb_batched_pending(vma->vm_mm);
	arch_enter_lazy_mmu_mode();
	do {
		error = prealloc_page_for_deduplication(vma, addr, alloc_new_page, &prealloc_page);
		if (error)
			break;
		error = phys_deduplicate_pte_entry(tlb, vma, pmd,
			addr, alloc_new_page, &prealloc_page);
		if (error)
			break;
	} while (addr += PAGE_SIZE, addr != end);
	arch_leave_lazy_mmu_mode();

	if (prealloc_page)
		put_page(prealloc_page);

	return error;
}

static int phys_deduplicate_pmd_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pud_t *pud, unsigned long addr,
		unsigned long end, bool alloc_new_page)
{
	pmd_t *pmd;
	unsigned long next;
	int error = 0;

	pmd = pmd_offset(pud, addr);
	do {
		pmd_t _pmd;

		next = pmd_addr_end(addr, end);

		if (pmd_none(*pmd))
			goto next;

		_pmd = pmdp_get_lockless(pmd);
		if (is_swap_pmd(_pmd) || pmd_trans_huge(_pmd) || pmd_devmap(_pmd))
			WARN_ON(true); // not supported right now, probably only trans_huge will be

		error = phys_deduplicate_pte_range(tlb, vma, pmd, addr, next, alloc_new_page);
		if (error)
			break;
next:
		cond_resched();
	} while (pmd++, addr = next, addr != end);

	return error;
}

static int phys_deduplicate_pud_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, p4d_t *p4d, unsigned long addr,
		unsigned long end, bool alloc_new_page)
{
	pud_t *pud;
	unsigned long next;
	int error = 0;

	pud = pud_offset(p4d, addr);
	do {
		next = pud_addr_end(addr, end);
		if (pud_none_or_clear_bad(pud))
			continue;
		error = phys_deduplicate_pmd_range(tlb, vma, pud, addr, next, alloc_new_page);
		if (error)
			break;
	} while (pud++, addr = next, addr != end);

	return error;
}

static int phys_deduplicate_p4d_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pgd_t *pgd, unsigned long addr,
		unsigned long end, bool alloc_new_page)
{
	p4d_t *p4d;
	unsigned long next;
	int error = 0;

	p4d = p4d_offset(pgd, addr);
	do {
		next = p4d_addr_end(addr, end);
		if (p4d_none_or_clear_bad(p4d))
			continue;
		error = phys_deduplicate_pud_range(tlb, vma, p4d, addr, next, alloc_new_page);
		if (error)
			break;
	} while (p4d++, addr = next, addr != end);

	return error;
}

/*
 * Pages inside [addr; end) are 100% populated,
 * so we can't skip some checks and simplify code.
 */
static int phys_deduplicate_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, unsigned long addr,
		unsigned long end, bool alloc_new_page)
{
	struct mm_struct *mm = vma->vm_mm;
	pgd_t *pgd;
	unsigned long next;
	int error = 0;

	if (addr == end)
		return 0;

	WARN_ON_ONCE(addr >= end);
	pgd = pgd_offset_pgd(this_node_pgd(mm), addr);
	tlb_start_vma(tlb, vma);
	do {
		next = pgd_addr_end(addr, end);
		if (pgd_none_or_clear_bad(pgd))
			continue;
		error = phys_deduplicate_p4d_range(tlb, vma, pgd, addr, next, alloc_new_page);
		if (error)
			break;
	} while (pgd++, addr = next, addr != end);

	tlb_end_vma(tlb, vma);

	return error;
}

static int numa_remove_replicas(struct mmu_gather *tlb,
		struct vm_area_struct *vma, unsigned long start,
		unsigned long end, bool alloc_new_page)
{
	int error;

	start = start & PAGE_MASK;
	end = end & PAGE_MASK;

	error = phys_deduplicate_range(tlb, vma, start, end, alloc_new_page);
	WARN_ON_ONCE(error && !alloc_new_page);

	return error;
}

/*
 * We must hold at least mmap_read_lock or vma_read_lock
 */
int phys_deduplicate(struct vm_area_struct *vma, unsigned long start, size_t len,
		bool alloc_new_page)
{
	int error = 0;
	struct mmu_gather tlb;

	if (!vma) {
		pr_warn("%s -- %s:%d\n", __func__, __FILE__, __LINE__);
		return -EINVAL;
	}

	WARN_ON_ONCE(vma_has_replicas(vma) && !vma_might_be_replicated(vma));
	if (!vma_has_replicas(vma)) {
		pr_warn("%s -- %s:%d\n", __func__, __FILE__, __LINE__);
		return -EINVAL;
	}

	if ((start < vma->vm_start) || (start + len > vma->vm_end)) {
		pr_warn("Deduplication is possible only inside vma\n");
		pr_warn("vma->vm_start %zx; len %zx\n", vma->vm_start,
				vma->vm_end - vma->vm_start);
		return -EINVAL;
	}

	tlb_gather_mmu(&tlb, vma->vm_mm);
	error = numa_remove_replicas(&tlb, vma, vma->vm_start, vma->vm_end, alloc_new_page);
	tlb_finish_mmu(&tlb);

	return error;
}

static int __fixup_fault(struct vm_area_struct *vma, unsigned long addr)
{
	return (handle_mm_fault(vma, addr, FAULT_FLAG_INTERRUPTIBLE | FAULT_FLAG_KILLABLE |
					FAULT_FLAG_RETRY_NOWAIT  | FAULT_FLAG_ALLOW_RETRY, NULL) &
				VM_FAULT_ERROR);
}

static int fixup_fault(struct vm_area_struct *vma, unsigned long addr)
{
	vm_fault_t fault = __fixup_fault(vma, addr);

	if (fault & VM_FAULT_SIGBUS)
		return 0;
	return !!(fault & VM_FAULT_ERROR);
}

static int phys_duplicate_pte_entry(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pmd_t *pmd, unsigned long addr,
		struct page **replica_pages)
{
	struct page *orig_page;
	pte_t *pte, *orig_pte, orig_entry;
	spinlock_t *ptl;
	struct pgtable_private ptes;
	int nid;
	int reason = 0;
retry:
	pte = pte_offset_map_lock(vma->vm_mm, pmd, addr, &ptl);

	if (!numa_pgtable_replicated(pte)) {
		vm_fault_t fault;

		pte_unmap_unlock(pte, ptl);
		mmap_assert_locked(vma->vm_mm);
		fault = __fixup_fault(vma, addr);

		if (fault & (VM_FAULT_SIGBUS | VM_FAULT_RETRY))
			return -EBUSY;
		if (fault)
			return -ENOMEM;
		goto retry;
	}

	pgtable_update_pte(&ptes, pte);
	/* It could happen on a not yet faulted vaddr. Now we require from user to
	 * put MAP_POPULATE manually, but add it with MAP_REPLICA silently.
	 */
	orig_pte = ptes.pte_numa[first_memory_node];
	orig_entry = ptep_get(orig_pte);

	for_each_memory_node(nid) {
		/*
		 * For some unknown reasons, there are cases, when
		 * pte_level populated only on single node. This is not good,
		 * to avoid this check all ptes now, but this should not happening at all
		 */
		if (!pte_present(ptep_get(ptes.pte_numa[nid]))) {
			pte_unmap_unlock(pte, ptl);
			return -EBUSY;
		}
	}
	if (pte_write(orig_entry)) {
		reason = 2;
		goto bug;
	}

	/* We can handle this case only for 0th node table (I hope so),
	 * because we are under pte_lock, which serializes migration pte modifications
	 */
	orig_page = vm_normal_page(vma, addr, orig_entry);
	WARN_ON_ONCE(orig_page && folio_test_large(page_folio(orig_page)));

	if (orig_page && PageReplicated(orig_page)) {
		pte_unmap_unlock(pte, ptl);
		return -EBUSY;
	}

	for_each_memory_node(nid) {
		struct page *src_page, *new_page;
		void *src_vaddr, *new_vaddr;
		pte_t *curr_pte, curr_entry, new_entry;

		curr_pte = ptes.pte_numa[nid];
		curr_entry = ptep_get(curr_pte);
		src_page = pte_page(curr_entry);

		new_page = replica_pages[nid];
		replica_pages[nid] = NULL;

		new_vaddr = page_to_virt(new_page);
		src_vaddr = page_to_virt(src_page);
		copy_page(new_vaddr, src_vaddr);

		__SetPageUptodate(new_page);

		new_entry = mk_pte(new_page, vma->vm_page_prot);

		inc_mm_counter(vma->vm_mm, MM_ANONPAGES);
		add_reliable_page_counter(new_page, vma->vm_mm, 1);

		set_pte_at(vma->vm_mm, addr, curr_pte, new_entry);
		if (pte_needs_flush(curr_entry, new_entry))
			tlb_flush_pte_range(tlb, addr, PAGE_SIZE);
	}

	if (orig_page) {
		dec_mm_counter(vma->vm_mm, mm_counter(page_folio(orig_page)));
		add_reliable_page_counter(orig_page, vma->vm_mm, -1);
		folio_remove_rmap_pte(page_folio(orig_page), orig_page, vma);
	}

	pte_unmap_unlock(pte, ptl);

	if (orig_page)
		free_pages_and_swap_cache((struct encoded_page **) &orig_page, 1);

	return 0;

bug:
	dump_mm_pgtables(vma->vm_mm, addr, addr + PAGE_SIZE * 4 - 1);
	pr_info("Died because BUG_ON #%d\n", reason);
	WARN_ON(true);
	return -EINVAL;
}

static void release_prealloc_pages(struct page **pages)
{
	int nid;

	for_each_memory_node(nid) {
		if (pages[nid] != NULL) {
			put_page(pages[nid]);
			pages[nid] = NULL;
		}
	}
}

static int prealloc_pages_for_replicas(struct mm_struct *mm, struct page **pages)
{
	int nid;

	for_each_memory_node(nid) {
		/*
		 * Do not reclaim in case of memory shortage, just fail
		 * We already don't have enough memory.
		 * Also, make replica pages unmovable
		 */
		pages[nid] = alloc_pages_node(nid,
			(GFP_HIGHUSER | __GFP_THISNODE) & (~__GFP_DIRECT_RECLAIM), 0);
		if (pages[nid] == NULL)
			goto fail;
		SetPageReplicated(pages[nid]);
		if (mem_cgroup_charge(page_folio(pages[nid]), mm, GFP_KERNEL))
			goto fail;
	}

	for_each_memory_node(nid) {
		folio_throttle_swaprate(page_folio(pages[nid]), GFP_KERNEL);
	}

	return 0;

fail:
	release_prealloc_pages(pages);
	return -ENOMEM;
}

/*
 * We must hold at least mmap_read_lock or vma_read_lock
 */
unsigned long phys_duplicate_pte_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pmd_t *pmd, unsigned long addr,
		unsigned long end)
{
	struct page *prealloc_pages[MAX_NUMNODES] = {};

	tlb_change_page_size(tlb, PAGE_SIZE);

	flush_tlb_batched_pending(vma->vm_mm);
	arch_enter_lazy_mmu_mode();
	do {
		int ret = 0;

		if (prealloc_pages_for_replicas(vma->vm_mm, prealloc_pages))
			break;
		ret = phys_duplicate_pte_entry(tlb, vma, pmd, addr, prealloc_pages);
		if (ret)
			release_prealloc_pages(prealloc_pages);
		if (ret == -ENOMEM)
			break;
	} while (addr += PAGE_SIZE, addr != end);
	arch_leave_lazy_mmu_mode();

	return addr;
}

static unsigned long phys_duplicate_pmd_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pud_t *pud, unsigned long addr,
		unsigned long end)
{
	pmd_t *pmd;
	unsigned long next;
retry:
	pmd = pmd_offset(pud, addr);
	do {
		pmd_t _pmd;

		next = pmd_addr_end(addr, end);

		if (pmd_none(*pmd) || !numa_pgtable_replicated(pmd)) {
			if (fixup_fault(vma, addr))
				break;
			goto retry;
		}

		_pmd = pmdp_get_lockless(pmd);
		if (is_swap_pmd(_pmd) || pmd_trans_huge(_pmd) || pmd_devmap(_pmd))
			WARN_ON(true); // not supported right now, probably only trans_huge will be

		addr = phys_duplicate_pte_range(tlb, vma, pmd, addr, next);
		if (addr != next)
			break;
		cond_resched();
	} while (pmd++, addr != end);

	return addr;
}

static unsigned long phys_duplicate_pud_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, p4d_t *p4d, unsigned long addr,
		unsigned long end)
{
	pud_t *pud;
	unsigned long next;
retry:
	pud = pud_offset(p4d, addr);
	do {
		next = pud_addr_end(addr, end);
		if (pud_none_or_clear_bad(pud) || !numa_pgtable_replicated(pud)) {
			if (fixup_fault(vma, addr))
				break;
			goto retry;
		}
		addr = phys_duplicate_pmd_range(tlb, vma, pud, addr, next);
		if (addr != next)
			break;
	} while (pud++, addr != end);

	return addr;
}

static unsigned long phys_duplicate_p4d_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, pgd_t *pgd, unsigned long addr,
		unsigned long end)
{
	p4d_t *p4d;
	unsigned long next;
retry:
	p4d = p4d_offset(pgd, addr);
	do {
		next = p4d_addr_end(addr, end);
		if (p4d_none_or_clear_bad(p4d) || !numa_pgtable_replicated(p4d)) {
			if (fixup_fault(vma, addr))
				break;
			goto retry;
		}
		addr = phys_duplicate_pud_range(tlb, vma, p4d, addr, next);
		if (addr != next)
			break;
	} while (p4d++, addr != end);

	return addr;
}

static unsigned long phys_duplicate_range(struct mmu_gather *tlb,
		struct vm_area_struct *vma, unsigned long addr,
		unsigned long end)
{
	struct mm_struct *mm = vma->vm_mm;
	pgd_t *pgd;
	unsigned long next;

	mmap_assert_locked(mm);
	if (unlikely(anon_vma_prepare(vma)))
		return addr;

	WARN_ON_ONCE(addr >= end);
	pgd = pgd_offset_pgd(this_node_pgd(mm), addr);
	tlb_start_vma(tlb, vma);
retry:
	do {
		next = pgd_addr_end(addr, end);
		if (pgd_none_or_clear_bad(pgd)) {
			if (fixup_fault(vma, addr))
				break;
			goto retry;
		}
		addr = phys_duplicate_p4d_range(tlb, vma, pgd, addr, next);
		if (addr != next)
			break;
	} while (pgd++, addr != end);

	tlb_end_vma(tlb, vma);

	return addr;

}

static int numa_clone_pte(struct mmu_gather *tlb,
		struct vm_area_struct *vma, unsigned long start,
		unsigned long end)
{
	unsigned long last = 0;

	start = start & PAGE_MASK;
	end = end & PAGE_MASK;

	last = phys_duplicate_range(tlb, vma, start, end);
	if (last != end) {
		phys_deduplicate_range(tlb, vma, start, last, false);
		return -ENOMEM;
	}

	return 0;
}

/*
 * We must hold at least mmap_read_lock but not vma_read_lock
 */
int phys_duplicate(struct vm_area_struct *vma, unsigned long start, size_t len)
{
	int error = 0;
	struct mmu_gather tlb;

	if (!vma) {
		pr_warn("%s -- %s:%d\n", __func__, __FILE__, __LINE__);
		return -EINVAL;
	}

	WARN_ON_ONCE(vma_has_replicas(vma) && !vma_might_be_replicated(vma));
	if (!vma_has_replicas(vma)) {
		pr_warn("%s -- %s:%d\n", __func__, __FILE__, __LINE__);
		return -EINVAL;
	}

	if ((start < vma->vm_start) || (start + len > vma->vm_end)) {
		pr_warn("Replication is possible only inside vma\n");
		pr_warn("vma->vm_start %zx; len %zx\n", vma->vm_start,
				vma->vm_end - vma->vm_start);
		return -EINVAL;
	}

	tlb_gather_mmu(&tlb, vma->vm_mm);
	error = numa_clone_pte(&tlb, vma, start, start + len);
	tlb_finish_mmu(&tlb);

	return error;
}

void numa_mm_handle_replication(struct mm_struct *mm, bool enable, enum fork_policy_t fork_policy)
{
	struct vm_area_struct *vma;

	MA_STATE(mas, &mm->mm_mt, 0, 0);

	mmap_write_lock(mm);

	switch (fork_policy) {
	case FORK_DISCARD_REPLICA:
		if (enable)
			mm->cg_user_replication_active = true;
		else
			WARN_ON_ONCE(mm->cg_user_replication_active);
		break;
	case FORK_KEEP_REPLICA:
		if (enable) {
			mm->cg_user_replication_active = true;
			mm->fork_policy = FORK_KEEP_REPLICA;
		} else {
			mm->fork_policy = FORK_DISCARD_REPLICA;
		}
		break;
	case FORK_NO_REPLICA:
	default:
		WARN_ON_ONCE(true);
	}

	if (!enable)
		goto out;

	mas_for_each(&mas, vma, ULONG_MAX) {
		vm_flags_set(vma, VM_REPLICA_INIT);
		if (vma_might_be_replicated(vma)) {
			vm_flags_set(vma, VM_REPLICA_COMMIT);
			phys_duplicate(vma, vma->vm_start, vma->vm_end - vma->vm_start);
		}
	}

out:
	mmap_write_unlock(mm);
}

static inline bool replicated_p4d_level(struct vm_fault *vmf)
{
	//TODO Do something better
	return mm_p4d_folded(vmf->vma->vm_mm) || vmf->p4d_replicated || pgd_none(*(vmf->pgd));
}

static inline bool replicated_pud_level(struct vm_fault *vmf)
{
	//TODO Do something better
	/* We don't have entries on this level, or they are not the same*/
	return mm_pud_folded(vmf->vma->vm_mm) || vmf->pud_replicated || p4d_none(*(vmf->p4d));
}

static inline bool replicated_pmd_level(struct vm_fault *vmf)
{
	//TODO Do something better
	/* We don't have entries on this level, or they are not the same*/
	return mm_pmd_folded(vmf->vma->vm_mm) || vmf->pmd_replicated || pud_none(*(vmf->pud));
}

static inline bool replicated_pte_level(struct vm_fault *vmf)
{
	//TODO Do something better
	/* We don't have entries on this level, or they are not the same*/
	return vmf->pte_replicated || pmd_none(*(vmf->pmd));
}

static inline bool overlap_pmd_entry(unsigned long address, unsigned long left, unsigned long right)
{
	return  ((address & PMD_MASK) == (left & PMD_MASK)) ||
		((address & PMD_MASK) == (right & PMD_MASK));
}

static inline bool overlap_pud_entry(unsigned long address, unsigned long left, unsigned long right)
{
	return  ((address & PUD_MASK) == (left & PUD_MASK)) ||
		((address & PUD_MASK) == (right & PUD_MASK));
}

static inline bool overlap_p4d_entry(unsigned long address, unsigned long left, unsigned long right)
{
	return  ((address & P4D_MASK) == (left & P4D_MASK)) ||
		((address & P4D_MASK) == (right & P4D_MASK));
}

static inline bool overlap_pgd_entry(unsigned long address, unsigned long left, unsigned long right)
{
	return  ((address & PGDIR_MASK) == (left & PGDIR_MASK)) ||
		((address & PGDIR_MASK) == (right & PGDIR_MASK));
}

static inline void get_replicant_neighbours(struct mm_struct *mm, struct vm_area_struct *vma,
			      unsigned long address, unsigned long *left, unsigned long *right)
{
	*left = ULONG_MAX;
	*right = ULONG_MAX;

	if (numa_is_vma_replicant(vma))
		*left = *right = address;
}

static inline void __replication_path_action(struct vm_fault *vmf, bool replicated)
{
	if (vmf->replica_action != REPLICA_NONE) {
		/*
		 * If we meet propagation action again, that means upper
		 * level has already been propagated and we don't have
		 * replicas anylower -- we need to completely switch
		 * to default handling.
		 */
		if (vmf->replica_action == REPLICA_PROPAGATE)
			vmf->replica_action = REPLICA_NONE;
		else
			vmf->replica_action = replicated ? REPLICA_KEEP : REPLICA_PROPAGATE;
	}
}

static bool replication_path_pgd(struct vm_fault *vmf)
{
	bool p4d_folded = mm_p4d_folded(vmf->vma->vm_mm), replicated;
	struct mm_struct *mm = vmf->vma->vm_mm;
	unsigned long address = vmf->real_address;
	/* There are replicated tables in our pgd entry or there is vma requiring it.
	 * Need to replicate next level. 5-level paging and folded p4d give us a lot of grief.
	 * If 5-level paging disabled, handle_mm_fault_pgd function doing nothing, except
	 * filling vmf->p4d_numa with same values as in vmf->pgd_numa and propagation will not
	 * work correctly. So we need to go in  __handle_mm_fault_p4d_replicant, because we
	 * might still want to propagate it.
	 */
	get_replicant_neighbours(mm, vmf->vma, address,
		&(vmf->left_replicant), &(vmf->right_replicant));
	if (!p4d_folded)
		vmf->p4d_replicated = !pgd_none(*(vmf->pgd)) &&
			PageReplicated(virt_to_page((p4d_t *) pgd_page_vaddr(*vmf->pgd)));

	replicated = p4d_folded || overlap_pgd_entry(address,
		vmf->left_replicant, vmf->right_replicant) || vmf->p4d_replicated;
	/*
	 * Here replica_action may be REPLICA_NONE, so we ignore that,
	 * because we always replicate top level table.
	 */

	vmf->replica_action = replicated ? REPLICA_KEEP : REPLICA_PROPAGATE;
	return replicated;
}

static bool replication_path_p4d(struct vm_fault *vmf)
{
	bool pud_folded = mm_pud_folded(vmf->vma->vm_mm), replicated;
	unsigned long address = vmf->real_address;

	if (vmf->replica_action == REPLICA_PROPAGATE) {
		/*
		 * We have already propagated upper level,
		 * so we'll never use XXX_replicated values again
		 * during this fault.
		 */
		vmf->replica_action = REPLICA_NONE;
		return false;
	}

	if (!pud_folded)
		vmf->pud_replicated = !p4d_none(*(vmf->p4d)) &&
			PageReplicated(virt_to_page(p4d_pgtable(*vmf->p4d)));

	replicated = pud_folded || overlap_p4d_entry(address,
		vmf->left_replicant, vmf->right_replicant) || vmf->pud_replicated;

	__replication_path_action(vmf, replicated);
	return replicated;
}

static bool replication_path_pud(struct vm_fault *vmf)
{
	bool pmd_folded = mm_pmd_folded(vmf->vma->vm_mm), replicated;
	unsigned long address = vmf->real_address;

	if (vmf->replica_action == REPLICA_PROPAGATE) {
		/*
		 * We have already propagated upper level,
		 * so we'll never use XXX_replicated values again
		 * during this fault.
		 */
		vmf->replica_action = REPLICA_NONE;
		return false;
	}

	if (!pmd_folded)
		vmf->pmd_replicated = !pud_none(*(vmf->pud)) &&
			PageReplicated(virt_to_page(pud_pgtable(*vmf->pud)));

	replicated = pmd_folded || overlap_pud_entry(address,
		vmf->left_replicant, vmf->right_replicant) || vmf->pmd_replicated;

	__replication_path_action(vmf, replicated);
	return replicated;
}

static bool replication_path_pmd(struct vm_fault *vmf)
{
	bool replicated;
	unsigned long address = vmf->real_address;

	if (vmf->replica_action == REPLICA_PROPAGATE) {
		/*
		 * We have already propagated upper level,
		 * so we'll never use XXX_replicated values again
		 * during this fault.
		 */
		vmf->replica_action = REPLICA_NONE;
		return false;
	}

	vmf->pte_replicated = !pmd_none(*(vmf->pmd)) &&
						  PageReplicated(pmd_pgtable(*vmf->pmd));
	replicated = overlap_pmd_entry(address, vmf->left_replicant, vmf->right_replicant)
			|| vmf->pte_replicated;
	__replication_path_action(vmf, replicated);
	return replicated;
}

static void
release_replicated_p4d_tables(int allocated_node, p4d_t **new, struct mm_struct *mm)
{
	int nid;

	for_each_memory_node(nid) {
		if (nid == allocated_node || new[nid] == NULL)
			continue;
		p4d_free(mm, new[nid]);
	}
}

static void
release_replicated_pud_tables(int allocated_node, pud_t **new, struct mm_struct *mm)
{
	int nid;

	for_each_memory_node(nid) {
		if (nid == allocated_node || new[nid] == NULL)
			continue;
		pud_free(mm, new[nid]);
	}
}

static void
release_replicated_pmd_tables(int allocated_node, pmd_t **new, struct mm_struct *mm)
{
	int nid;

	for_each_memory_node(nid) {
		if (nid == allocated_node || new[nid] == NULL)
			continue;
		pmd_free(mm, new[nid]);
	}
}

static void
release_replicated_pte_tables(int allocated_node, struct ptdesc **new, struct mm_struct *mm)
{
	int nid;

	for_each_memory_node(nid) {
		if (nid == allocated_node || new[nid] == NULL)
			continue;

		if (allocated_node == NUMA_NO_NODE) {
			ClearPageReplicated(ptdesc_page(new[nid]));
			new[nid]->replica_list_node.next = NULL;
		}
		pte_free(mm, ptdesc_page(new[nid]));
	}
}

static void
sync_replicated_p4d_tables(int allocated_node, p4d_t **new, pgd_t *start_pgd, struct mm_struct *mm)
{
	int nid;
	unsigned long offset;
	struct ptdesc *curr;
	pgd_t *curr_pgd;
	bool start;

	for_each_pgtable(curr, curr_pgd, start_pgd, nid, offset, start) {
		SetPageReplicated(virt_to_page(new[nid]));
		if (nid == allocated_node)
			continue;

		if (allocated_node != NUMA_NO_NODE)
			copy_page(new[nid], new[allocated_node]);
		/*
		 * The smp_wmb() ensures the copy_page writes become visible
		 * before the pgd_populate() write.
		 */
		smp_wmb();
		pgd_populate(mm, curr_pgd, new[nid]);
	}
}

static void
sync_replicated_pud_tables(int allocated_node, pud_t **new, p4d_t *start_p4d, struct mm_struct *mm)
{
	int nid;
	unsigned long offset;
	struct ptdesc *curr;
	p4d_t *curr_p4d;
	bool start;

	/*
	 * Do not need locking from sync_replicated_pte_tables,
	 * because pud_lockptr == page_table_lock
	 */

	build_pud_chain(new);
	set_master_page_for_puds(allocated_node, new);

	for_each_pgtable(curr, curr_p4d, start_p4d, nid, offset, start) {
		SetPageReplicated(virt_to_page(new[nid]));
		if (nid == allocated_node)
			continue;

		if (allocated_node != NUMA_NO_NODE)
			copy_page(new[nid], new[allocated_node]);

		mm_inc_nr_puds(mm);
		/*
		 * The smp_wmb() ensures the copy_page writes become visible
		 * before the p4d_populate() write.
		 */
		smp_wmb();
		p4d_populate(mm, curr_p4d, new[nid]);
	}
}

static void
sync_replicated_pmd_tables(int allocated_node, pmd_t **new, pud_t *start_pud, struct mm_struct *mm)
{
	int nid;
	unsigned long offset;
	struct ptdesc *curr;
	pud_t *curr_pud;
	bool start;

	/*
	 * Locking here the same as in the sync_replicated_pte_tables
	 */
	spinlock_t *ptl = NULL;

	if (allocated_node != NUMA_NO_NODE) {
		ptl = pmd_lockptr(mm, new[allocated_node]);
		spin_lock_nested(ptl, 1);
	}

	BUILD_BUG_ON(!USE_SPLIT_PMD_PTLOCKS);

	build_pmd_chain(new);
	set_master_page_for_pmds(allocated_node, new);

	for_each_pgtable(curr, curr_pud, start_pud, nid, offset, start) {
		SetPageReplicated(virt_to_page(new[nid]));
		if (nid == allocated_node)
			continue;
		if (allocated_node != NUMA_NO_NODE)
			copy_page(new[nid], new[allocated_node]);

		mm_inc_nr_pmds(mm);
		/*
		 * The smp_wmb() ensures the copy_page writes become visible
		 * before the pud_populate() write.
		 */
		smp_wmb();
		pud_populate(mm, curr_pud, new[nid]);
	}

	if (ptl)
		spin_unlock(ptl);
}

#ifdef CONFIG_ARM64
static void
sync_replicated_pte_tables(int allocated_node, struct ptdesc **new, pmd_t *start_pmd,
	struct mm_struct *mm)
{
	int nid;
	unsigned long offset;
	struct ptdesc *curr;
	pmd_t *curr_pmd;
	bool start;
	spinlock_t *ptl = NULL;

	/* Why we need (sometimes) ptl from allocated_node here?
	 * If replicate existed table, concurrent page fault might
	 * observe replicated table which content was not copied
	 * from original table yet. At this point master_locks are
	 * already set (which is lock from original table), so we
	 * need to hold it here.
	 *
	 * Obviously, if there was no any table before,
	 * we do not need to hold any pte lock at all, everything will be propagated
	 * correctly via replica_list
	 */
	BUILD_BUG_ON(!USE_SPLIT_PTE_PTLOCKS);

	if (allocated_node != NUMA_NO_NODE) {
		ptl = ptlock_ptr(new[allocated_node]);
		spin_lock_nested(ptl, 1);

		build_pte_chain(new);
		set_master_page_for_ptes(allocated_node, new);

		for_each_memory_node(nid) {
			SetPageReplicated(ptdesc_page(new[nid]));
			if (nid == allocated_node)
				continue;
			copy_page(ptdesc_to_virt(new[nid]), ptdesc_to_virt(new[allocated_node]));
		}
	}
	/*
	 * The smp_wmb() ensures the copy_page writes become visible
	 * before the pmd_populate() writes below.
	 */
	smp_wmb();

	for_each_pgtable(curr, curr_pmd, start_pmd, nid, offset, start) {
		/*
		 * We are safe to set this flag here even for original table,
		 * because replica list have already been created.
		 * So, in the case if some propagation will be required,
		 * we are able to do it, even if not all upper tables are populated yet
		 */
		if (nid == allocated_node)
			continue;

		mm_inc_nr_ptes(mm);

		WRITE_ONCE(*curr_pmd, __pmd(__phys_to_pmd_val(page_to_phys(ptdesc_page(new[nid]))) |
			PMD_TYPE_TABLE | PMD_TABLE_AF | PMD_TABLE_PXN));
	}

	dsb(ishst);
	isb();

	if (ptl)
		spin_unlock(ptl);
}
#endif

static int
prepare_replicated_p4d_tables(int allocated_node, p4d_t **new, struct mm_struct *mm,
	unsigned long address)
{
	int nid;
	p4d_t *new_p4d;
	bool fail = false;

	for_each_memory_node(nid) {
		if (nid == allocated_node)
			continue;
		new_p4d = p4d_alloc_one_node(nid, mm, address);

		if (unlikely(!new_p4d))
			fail = true;

		new[nid] = new_p4d;
	}

	if (unlikely(fail)) {
		release_replicated_p4d_tables(allocated_node, new, mm);
		return -ENOMEM;
	}

	return 0;
}

static int
prepare_replicated_pud_tables(int allocated_node, pud_t **new, struct mm_struct *mm,
	unsigned long address)
{
	int nid;
	pud_t *new_pud;
	bool fail = false;

	for_each_memory_node(nid) {
		if (nid == allocated_node)
			continue;
		new_pud = pud_alloc_one_node(nid, mm, address);

		if (unlikely(!new_pud))
			fail = true;

		new[nid] = new_pud;
	}

	if (unlikely(fail)) {
		release_replicated_pud_tables(allocated_node, new, mm);
		return -ENOMEM;
	}

	return 0;
}

static int
prepare_replicated_pmd_tables(int allocated_node, pmd_t **new, struct mm_struct *mm,
	unsigned long address)
{
	int nid;
	pmd_t *new_pmd;
	bool fail = false;

	for_each_memory_node(nid) {
		if (nid == allocated_node)
			continue;
		new_pmd = pmd_alloc_one_node(nid, mm, address);

		if (unlikely(!new_pmd))
			fail = true;

		new[nid] = new_pmd;
	}

	if (unlikely(fail)) {
		release_replicated_pmd_tables(allocated_node, new, mm);
		return -ENOMEM;
	}

	return 0;
}

static int
prepare_replicated_pte_tables(int allocated_node, struct ptdesc **new, struct mm_struct *mm)
{
	int nid;
	struct page *new_pte;
	bool fail = false;

	for_each_memory_node(nid) {
		if (nid == allocated_node)
			continue;
		new_pte = pte_alloc_one_node(nid, mm);

		if (unlikely(!new_pte))
			fail = true;

		new[nid] = page_ptdesc(new_pte);
	}

	if (unlikely(fail)) {
		release_replicated_pte_tables(allocated_node, new, mm);
		return -ENOMEM;
	}

	if (allocated_node == NUMA_NO_NODE) {
		build_pte_chain(new);
		set_master_page_for_ptes(allocated_node, new);

		for_each_memory_node(nid) {
			SetPageReplicated(ptdesc_page(new[nid]));
		}
	}

	return 0;
}

/* TODO Need to clarify, how this going to work with and without 5-level paging*/
static vm_fault_t replication_handle_p4d_fault(struct vm_fault *vmf)
{
	int ret;
	p4d_t *p4d_tables[MAX_NUMNODES];
	unsigned long address = vmf->real_address;
	struct mm_struct *mm = vmf->vma->vm_mm;

	if (replicated_p4d_level(vmf)) {
		if (!pgd_none(*vmf->pgd)) {
			vmf->p4d = p4d_offset(vmf->pgd, address);
			return 0;
		}
		ret = prepare_replicated_p4d_tables(NUMA_NO_NODE, p4d_tables, mm, address);
		if (ret)
			goto fault_oom;

		spin_lock(&mm->page_table_lock);
		if (pgd_present(*vmf->pgd)) {
			/* Someone else has replicated this level */
			WARN_ON_ONCE(!PageReplicated(virt_to_page((p4d_t *) pgd_page_vaddr(*(vmf->pgd)))));
			release_replicated_p4d_tables(NUMA_NO_NODE, p4d_tables, mm);
		} else
			sync_replicated_p4d_tables(NUMA_NO_NODE, p4d_tables, vmf->pgd, mm);
		spin_unlock(&mm->page_table_lock);

	} else {
		p4d_t *table_page = (p4d_t *)pgd_page_vaddr(*(vmf->pgd));
		int p4d_node = page_to_nid(virt_to_page(table_page));

		p4d_tables[p4d_node] = table_page;
		ret = prepare_replicated_p4d_tables(p4d_node, p4d_tables, mm, address);
		if (ret)
			goto fault_oom;

		spin_lock(&mm->page_table_lock);
		if (PageReplicated(virt_to_page(table_page)))
			/* Someone else has replicated this level */
			release_replicated_p4d_tables(p4d_node, p4d_tables, mm);
		else
			sync_replicated_p4d_tables(p4d_node, p4d_tables, vmf->pgd, mm);
		spin_unlock(&mm->page_table_lock);
	}

	vmf->p4d = p4d_offset(vmf->pgd, address);

	return 0;

fault_oom:
	vmf->replica_action = REPLICA_FAIL;
	return VM_FAULT_OOM;
}

static vm_fault_t replication_handle_pud_fault(struct vm_fault *vmf)
{
	int ret;
	pud_t *pud_tables[MAX_NUMNODES];
	unsigned long address = vmf->real_address;
	struct mm_struct *mm = vmf->vma->vm_mm;

	/* See replication_handle_p4d_fault in mm/numa_replication.c */
	if (replicated_pud_level(vmf)) {
		if (!p4d_none(*vmf->p4d)) {
			vmf->pud = pud_offset(vmf->p4d, address);
			return 0;
		}
		ret = prepare_replicated_pud_tables(NUMA_NO_NODE, pud_tables, mm, address);
		if (ret)
			goto fault_oom;

		spin_lock(&mm->page_table_lock);
		if (p4d_present(*vmf->p4d)) {
			/* Someone else has replicated this level */
			WARN_ON_ONCE(!PageReplicated(virt_to_page(p4d_pgtable(*(vmf->p4d)))));
			release_replicated_pud_tables(NUMA_NO_NODE, pud_tables, mm);
		} else
			sync_replicated_pud_tables(NUMA_NO_NODE, pud_tables, vmf->p4d, mm);
		spin_unlock(&mm->page_table_lock);
	} else {
		pud_t *table_page = p4d_pgtable(*(vmf->p4d));
		int pud_node = page_to_nid(virt_to_page(table_page));

		pud_tables[pud_node] = table_page;
		ret = prepare_replicated_pud_tables(pud_node, pud_tables, mm, address);
		if (ret)
			goto fault_oom;

		spin_lock(&mm->page_table_lock);
		if (PageReplicated(virt_to_page(table_page)))
			/* Someone else has replicated this level */
			release_replicated_pud_tables(pud_node, pud_tables, mm);
		else
			sync_replicated_pud_tables(pud_node, pud_tables, vmf->p4d, mm);
		spin_unlock(&mm->page_table_lock);
	}

	vmf->pud = pud_offset(vmf->p4d, address);

	return 0;

fault_oom:
	vmf->replica_action = REPLICA_FAIL;
	return VM_FAULT_OOM;
}

static vm_fault_t replication_handle_pmd_fault(struct vm_fault *vmf)
{
	int ret;
	pmd_t *pmd_tables[MAX_NUMNODES];
	unsigned long address = vmf->real_address;
	struct mm_struct *mm = vmf->vma->vm_mm;
	spinlock_t *ptl;

	/* See replication_handle_p4d_fault in mm/numa_replication.c */
	if (replicated_pmd_level(vmf)) {
		if (!pud_none(*vmf->pud)) {
			vmf->pmd = pmd_offset(vmf->pud, address);
			return 0;
		}
		ret = prepare_replicated_pmd_tables(NUMA_NO_NODE, pmd_tables, mm, address);
		if (ret)
			goto fault_oom;

		ptl = pud_lock(mm, vmf->pud);
		if (pud_present(*vmf->pud)) {
			/* Someone else has replicated this level */
			WARN_ON_ONCE(!PageReplicated(virt_to_page(pud_pgtable(*(vmf->pud)))));
			release_replicated_pmd_tables(NUMA_NO_NODE, pmd_tables, mm);
		} else
			sync_replicated_pmd_tables(NUMA_NO_NODE, pmd_tables, vmf->pud, mm);
		spin_unlock(ptl);
	} else {
		pmd_t *table_page = pud_pgtable(*(vmf->pud));
		int pmd_node = page_to_nid(virt_to_page(table_page));

		pmd_tables[pmd_node] = table_page;
		ret = prepare_replicated_pmd_tables(pmd_node, pmd_tables, mm, address);
		if (ret)
			goto fault_oom;

		ptl = pud_lock(mm, vmf->pud);
		if (PageReplicated(virt_to_page(table_page)))
			/* Someone else has replicated this level */
			release_replicated_pmd_tables(pmd_node, pmd_tables, mm);
		else
			sync_replicated_pmd_tables(pmd_node, pmd_tables, vmf->pud, mm);
		spin_unlock(ptl);
	}

	vmf->pmd = pmd_offset(vmf->pud, address);

	return 0;

fault_oom:
	vmf->replica_action = REPLICA_FAIL;
	return VM_FAULT_OOM;
}

static vm_fault_t replication_handle_pte_fault(struct vm_fault *vmf)
{
	int ret;
	struct mm_struct *mm = vmf->vma->vm_mm;
	struct ptdesc *pte_tables[MAX_NUMNODES];
	spinlock_t *ptl;

	if (replicated_pte_level(vmf)) {
		/*
		 * If pmd from 0th node populated and PageReplciated flag is set,
		 * we don't care whether other nodes are populated or not,
		 * beacause pgtable lists are already built and we can use them
		 */
		if (!pmd_none(*vmf->pmd))
			return 0;
		ret = prepare_replicated_pte_tables(NUMA_NO_NODE, pte_tables, mm);
		if (ret)
			goto fault_oom;
		ptl = pmd_lock(mm, vmf->pmd);
		if (unlikely(pmd_present(*vmf->pmd))) {
			/* Someone else has replicated this level */
			WARN_ON_ONCE(!PageReplicated(pmd_pgtable(*(vmf->pmd))));
			spin_unlock(ptl);
			release_replicated_pte_tables(NUMA_NO_NODE, pte_tables, mm);
		} else {
			sync_replicated_pte_tables(NUMA_NO_NODE, pte_tables, vmf->pmd, mm);
			spin_unlock(ptl);
		}
	} else {
		struct page *table_page = pmd_pgtable(*(vmf->pmd));
		int pte_node = page_to_nid(table_page);

		pte_tables[pte_node] = page_ptdesc(table_page);
		ret = prepare_replicated_pte_tables(pte_node, pte_tables, mm);
		if (ret)
			goto fault_oom;

		ptl = pmd_lock(mm, vmf->pmd);
		if (unlikely(PageReplicated(table_page))) {
			spin_unlock(ptl);
			/* Someone else has replicated this level */
			release_replicated_pte_tables(pte_node, pte_tables, mm);
		} else {
			sync_replicated_pte_tables(pte_node, pte_tables, vmf->pmd, mm);
			spin_unlock(ptl);
		}
	}

	return 0;

fault_oom:
	vmf->replica_action = REPLICA_FAIL;
	return VM_FAULT_OOM;
}

pgd_t *fault_pgd_offset(struct vm_fault *vmf, unsigned long address)
{
	vmf->pgd = pgd_offset_pgd(this_node_pgd(vmf->vma->vm_mm), address);
	return vmf->pgd;
}

p4d_t *fault_p4d_alloc(struct vm_fault *vmf, struct mm_struct *mm, pgd_t *pgd,
	unsigned long address)
{
	if (replication_path_pgd(vmf)) {
		if (replication_handle_p4d_fault(vmf))
			return NULL;
	} else {
		vmf->p4d = p4d_alloc(mm, pgd, address);
	}

	return vmf->p4d;
}

pud_t *fault_pud_alloc(struct vm_fault *vmf, struct mm_struct *mm, p4d_t *p4d,
	unsigned long address)
{
	if (vmf->replica_action != REPLICA_NONE && replication_path_p4d(vmf)) {
		if (replication_handle_pud_fault(vmf))
			return NULL;
	} else {
		vmf->pud = pud_alloc(mm, p4d, address);
	}
	return vmf->pud;
}

pmd_t *fault_pmd_alloc(struct vm_fault *vmf, struct mm_struct *mm, pud_t *pud,
	unsigned long address)
{
	if (vmf->replica_action != REPLICA_NONE && replication_path_pud(vmf)) {
		if (replication_handle_pmd_fault(vmf))
			return NULL;
	} else {
		vmf->pmd = pmd_alloc(mm, pud, address);
	}
	return vmf->pmd;
}

int fault_pte_alloc(struct vm_fault *vmf)
{
	if (vmf->replica_action != REPLICA_NONE && replication_path_pmd(vmf))
		return replication_handle_pte_fault(vmf);
	return 0;
}

pte_t *cpr_alloc_pte_map_lock(struct mm_struct *dst_mm, unsigned long addr,
		pmd_t *src_pmd, pmd_t *dst_pmd, spinlock_t **ptl)
{
	struct ptdesc *pte_tables[MAX_NUMNODES];
	struct page *src_pte = pmd_pgtable(*src_pmd);
	spinlock_t *pmd_ptl;

	bool pte_replicated_src = numa_pgtable_replicated(page_to_virt(src_pte));
	bool pmd_replicated_dst = numa_pgtable_replicated(dst_pmd);

	if (memcg_replication_enabled(dst_mm) && pte_replicated_src && pmd_replicated_dst) {
		if (!pmd_none(*dst_pmd))
			return pte_offset_map_lock(dst_mm, dst_pmd, addr, ptl);

		if (prepare_replicated_pte_tables(NUMA_NO_NODE, pte_tables, dst_mm))
			return NULL;

		pmd_ptl = pmd_lock(dst_mm, dst_pmd);
		sync_replicated_pte_tables(NUMA_NO_NODE, pte_tables, dst_pmd, dst_mm);
		spin_unlock(pmd_ptl);

		return pte_offset_map_lock(dst_mm, dst_pmd, addr, ptl);
	}

	return pte_alloc_map_lock(dst_mm, dst_pmd, addr, ptl);
}

pmd_t *cpr_alloc_pmd(struct mm_struct *dst_mm, unsigned long addr,
		pud_t *src_pud, pud_t *dst_pud)
{
	pmd_t *pmd_tables[MAX_NUMNODES];
	pmd_t *src_pmd = pud_pgtable(*src_pud);
	spinlock_t *ptl;

	bool pmd_replicated_src = numa_pgtable_replicated(src_pmd);
	bool pud_replicated_dst = numa_pgtable_replicated(dst_pud);

	if (memcg_replication_enabled(dst_mm) && pmd_replicated_src && pud_replicated_dst) {
		if (!pud_none(*dst_pud))
			return pmd_offset(dst_pud, addr);

		if (prepare_replicated_pmd_tables(NUMA_NO_NODE, pmd_tables, dst_mm, addr))
			return NULL;

		ptl = pud_lock(dst_mm, dst_pud);
		sync_replicated_pmd_tables(NUMA_NO_NODE, pmd_tables, dst_pud, dst_mm);
		spin_unlock(ptl);

		return pmd_offset(dst_pud, addr);
	}

	return pmd_alloc(dst_mm, dst_pud, addr);
}

pud_t *cpr_alloc_pud(struct mm_struct *dst_mm, unsigned long addr,
		p4d_t *src_p4d, p4d_t *dst_p4d)
{
#if CONFIG_PGTABLE_LEVELS >= 4
	pud_t *pud_tables[MAX_NUMNODES];
	pud_t *src_pud = p4d_pgtable(*src_p4d);

	bool pud_replicated_src = numa_pgtable_replicated(src_pud);
	bool p4d_replicated_dst = numa_pgtable_replicated(dst_p4d);

	if (memcg_replication_enabled(dst_mm) && pud_replicated_src && p4d_replicated_dst) {
		if (!p4d_none(*dst_p4d))
			return pud_offset(dst_p4d, addr);

		if (prepare_replicated_pud_tables(NUMA_NO_NODE, pud_tables, dst_mm, addr))
			return NULL;

		spin_lock(&dst_mm->page_table_lock);
		sync_replicated_pud_tables(NUMA_NO_NODE, pud_tables, dst_p4d, dst_mm);
		spin_unlock(&dst_mm->page_table_lock);

		return pud_offset(dst_p4d, addr);
	}

	return pud_alloc(dst_mm, dst_p4d, addr);
#else
	return pud_offset(dst_p4d, addr);
#endif
}

p4d_t *cpr_alloc_p4d(struct mm_struct *dst_mm, unsigned long addr,
		pgd_t *src_pgd, pgd_t *dst_pgd)
{
#if CONFIG_PGTABLE_LEVELS == 5
	p4d_t *p4d_tables[MAX_NUMNODES];
	p4d_t *src_p4d = pgd_pgtable(*src_pgd);

	bool p4d_replicated_src = numa_pgtable_replicated(src_p4d);

	if (memcg_replication_enabled(dst_mm) && p4d_replicated_src) {
		if (!pgd_none(*dst_pgd))
			return p4d_offset(dst_pgd, addr);

		if (prepare_replicated_p4d_tables(NUMA_NO_NODE, p4d_tables, dst_mm, addr))
			return NULL;

		spin_lock(&dst_mm->page_table_lock);
		sync_replicated_p4d_tables(NUMA_NO_NODE, p4d_tables, dst_pgd, dst_mm);
		spin_unlock(&dst_mm->page_table_lock);

		return p4d_offset(dst_pgd, addr);
	}

	return p4d_alloc(dst_mm, dst_pgd, addr);
#else
	return p4d_offset(dst_pgd, addr);
#endif
}
