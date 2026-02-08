// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2022-2025. All rights reserved.
 *
 * Description: ubcore device add and remove ops file
 * Author: Fan Yizhen
 * Create: 2022-07-28
 * Note:
 * History: 2022-07-28: create file
 */

#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/sched/mm.h>
#include <linux/sched/signal.h>
#include <linux/dma-mapping.h>
#include <linux/version.h>
#include <linux/scatterlist.h>
#include <linux/count_zeros.h>
#include <linux/log2.h>
#include <linux/kref.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>
#include <ub/urma/ubcore_types.h>
#include "ubcore_log.h"
#include "ubcore_workqueue.h"

static void umem_unpin_pages(struct ubcore_umem *umem, uint64_t nents)
{
	struct scatterlist *sg;
	uint32_t i;

	for_each_sg(umem->sg_head.sgl, sg, nents, i) {
		struct page *page = NULL;

		if (sg == NULL) {
			ubcore_log_err("Invalid sg pointer.\n");
			continue;
		}

		page = sg_page(sg);
		if (page == NULL) {
			ubcore_log_err("Invalid page pointer.\n");
			continue;
		}
		/* Prevent a large number of concurrent accesses
		 * from holding spin_lock for too long, causing system reset
		 */
		cond_resched();
		unpin_user_page(page);
	}
	sg_free_table(&umem->sg_head);
}

static void umem_free_sgt(struct ubcore_umem *umem)
{
	umem_unpin_pages(umem, umem->sg_head.nents);
}

static inline uint64_t umem_cal_npages(uint64_t va, uint64_t len)
{
	return (ALIGN(va + len, PAGE_SIZE) - ALIGN_DOWN(va, PAGE_SIZE)) /
	       PAGE_SIZE;
}

static int umem_pin_pages(uint64_t cur_base, uint64_t npages,
			  uint32_t gup_flags, struct page **page_list)
{
	int pinned;

	pinned = pin_user_pages_fast(cur_base,
				     min_t(unsigned long, (unsigned long)npages,
					   PAGE_SIZE / sizeof(struct page *)),
				     gup_flags | FOLL_LONGTERM, page_list);

	return pinned;
}

static uint64_t umem_atomic_add(uint64_t npages, struct mm_struct *mm)
{
	uint64_t ret;

	ret = atomic64_add_return(npages, &mm->pinned_vm);

	return ret;
}

static void umem_atomic_sub(uint64_t npages, struct mm_struct *mm)
{
	atomic64_sub(npages, &mm->pinned_vm);
}

static struct scatterlist *umem_sg_set_page(struct scatterlist *sg_start,
					    int pinned, struct page **page_list)
{
	struct scatterlist *sg;
	int i;

	for_each_sg(sg_start, sg, pinned, i) {
		sg_set_page(sg, page_list[i], PAGE_SIZE, 0);
	}
	return sg;
}

static int umem_add_new_pinned(struct ubcore_umem *umem, uint64_t npages)
{
	uint64_t lock_limit;
	uint64_t new_pinned;

	lock_limit = rlimit(RLIMIT_MEMLOCK) >> PAGE_SHIFT;
	new_pinned = umem_atomic_add(npages, umem->owning_mm);
	if (new_pinned > lock_limit && !capable(CAP_IPC_LOCK)) {
		ubcore_log_err(
			"Npages to be pinned is greater than RLIMIT_MEMLOCK[%llu].\n",
			lock_limit);
		return -ENOMEM;
	}
	return 0;
}

static uint64_t umem_pin_all_pages(struct ubcore_umem *umem, uint64_t npages,
				   uint32_t gup_flags, struct page **page_list)
{
	struct scatterlist *sg_list_start = umem->sg_head.sgl;
	uint64_t cur_base = umem->va & PAGE_MASK;
	uint64_t page_count = npages;
	int pinned;

	while (page_count != 0) {
		cond_resched();
		pinned = umem_pin_pages(cur_base, page_count, gup_flags,
					page_list);
		if (pinned < 0) {
			ubcore_log_err(
				"Pin pages failed, cur_base: %llx, page_count: %llx, pinned: %d.\n",
				cur_base, page_count, pinned);
			return npages - page_count;
		}
		cur_base += (uint64_t)pinned * PAGE_SIZE;
		page_count -= (uint64_t)pinned;
		sg_list_start =
			umem_sg_set_page(sg_list_start, pinned, page_list);
	}
	return npages;
}

static int umem_verify_input(struct ubcore_device *ub_dev, uint64_t va,
			     uint64_t len, union ubcore_umem_flag flag)
{
	if (ub_dev == NULL || ((va + len) < va) ||
	    PAGE_ALIGN(va + len) < (va + len)) {
		ubcore_log_err("Invalid parameter, va or len is invalid.\n");
		return -EINVAL;
	}
	if (flag.bs.non_pin == 1) {
		ubcore_log_err("Non-pin mode is not supported.\n");
		return -EINVAL;
	}
	if (can_do_mlock() == 0)
		return -EPERM;
	return 0;
}

static int umem_dma_map(struct ubcore_umem *umem, uint64_t npages,
			unsigned long dma_attrs)
{
	int ret;

	ret = dma_map_sg_attrs(umem->ub_dev->dma_dev, umem->sg_head.sgl,
			       (int)npages, DMA_BIDIRECTIONAL, dma_attrs);
	if (ret == 0) {
		ubcore_log_err("Dma map failed, ret: %d\n", ret);
		return -ENOMEM;
	}
	umem->nmap += (uint32_t)ret;
	return 0;
}

static int ubcore_fill_umem(struct ubcore_umem *umem, struct ubcore_device *dev,
			    uint64_t va, uint64_t len,
			    union ubcore_umem_flag flag)
{
	umem->ub_dev = dev;
	umem->va = va;
	umem->length = len;
	umem->flag = flag;
	umem->owning_mm = current->mm;
	if (!umem->owning_mm) {
		ubcore_log_err("mm is null.\n");
		return -EINVAL;
	}
	mmgrab(umem->owning_mm);
	return 0;
}

static struct ubcore_umem *ubcore_get_target_umem(struct ubcore_device *dev,
						  uint64_t va, uint64_t len,
						  union ubcore_umem_flag flag,
						  struct page **page_list)
{
	/* FOLL_LONGTERM flag added when pin_user_pages_fast called */
	uint32_t gup_flags = (flag.bs.writable == 1) ? FOLL_WRITE : 0;
	unsigned long dma_attrs = 0;
	struct ubcore_umem *umem;
	uint64_t npages;
	uint64_t pinned;
	int ret = 0;

	umem = kzalloc(sizeof(*umem), GFP_KERNEL);
	if (umem == NULL) {
		ret = -ENOMEM;
		goto out;
	}

	ret = ubcore_fill_umem(umem, dev, va, len, flag);
	if (ret != 0) {
		kfree(umem);
		goto out;
	}

	npages = umem_cal_npages(umem->va, umem->length);
	if (npages == 0 || npages > UINT_MAX) {
		ret = -EINVAL;
		goto umem_kfree;
	}

	ret = umem_add_new_pinned(umem, npages);
	if (ret != 0)
		goto sub_pinned_vm;

	ret = sg_alloc_table(&umem->sg_head, (unsigned int)npages, GFP_KERNEL);
	if (ret != 0)
		goto sub_pinned_vm;

	pinned = umem_pin_all_pages(umem, npages, gup_flags, page_list);
	if (pinned != npages) {
		ret = -ENOMEM;
		goto umem_release;
	}

	ret = umem_dma_map(umem, npages, dma_attrs);
	if (ret != 0)
		goto umem_release;

	goto out;

umem_release:
	umem_unpin_pages(umem, pinned);
sub_pinned_vm:
	umem_atomic_sub(npages, umem->owning_mm);
umem_kfree:
	mmdrop(umem->owning_mm);
	kfree(umem);
out:
	free_page((unsigned long)page_list);
	return ret != 0 ? ERR_PTR(ret) : umem;
}

struct ubcore_umem *ubcore_umem_get(struct ubcore_device *dev, uint64_t va,
				    uint64_t len, union ubcore_umem_flag flag)
{
	struct page **page_list;
	int ret;

	ret = umem_verify_input(dev, va, len, flag);
	if (ret < 0)
		return ERR_PTR(ret);

	page_list = (struct page **)__get_free_page(GFP_KERNEL);
	if (page_list == NULL)
		return ERR_PTR(-ENOMEM);

	return ubcore_get_target_umem(dev, va, len, flag, page_list);
}
EXPORT_SYMBOL(ubcore_umem_get);

void ubcore_umem_release(struct ubcore_umem *umem)
{
	uint64_t npages;

	if (IS_ERR_OR_NULL(umem) || umem->ub_dev == NULL ||
	    umem->owning_mm == NULL) {
		ubcore_log_err("Invalid parameter.\n");
		return;
	}

	if (((umem->va + umem->length) < umem->va) ||
	    PAGE_ALIGN(umem->va + umem->length) < (umem->va + umem->length)) {
		ubcore_log_err("Invalid parameter, va or len is invalid.\n");
		return;
	}

	npages = umem_cal_npages(umem->va, umem->length);
	dma_unmap_sg(umem->ub_dev->dma_dev, umem->sg_head.sgl, (int)umem->nmap,
		     DMA_BIDIRECTIONAL);
	umem_free_sgt(umem);
	umem_atomic_sub(npages, umem->owning_mm);
	mmdrop(umem->owning_mm);
	kfree(umem);
}
EXPORT_SYMBOL(ubcore_umem_release);

uint64_t ubcore_umem_find_best_page_size(struct ubcore_umem *umem,
					 uint64_t page_size_bitmap, uint64_t va)
{
	uint64_t tmp_ps_bitmap;
	struct scatterlist *sg;
	uint64_t tmp_va, page_off;
	dma_addr_t mask;
	int i;

	if (IS_ERR_OR_NULL(umem)) {
		ubcore_log_err("Invalid parameter.\n");
		return 0;
	}
	tmp_ps_bitmap = page_size_bitmap &
			GENMASK(BITS_PER_LONG - 1, PAGE_SHIFT);

	tmp_va = va;
	mask = tmp_ps_bitmap & GENMASK(BITS_PER_LONG - 1,
				       bits_per((umem->length - 1 + va) ^ va));
	page_off = umem->va & ~PAGE_MASK;

	for_each_sg(umem->sg_head.sgl, sg, umem->sg_head.nents, i) {
		mask |= (sg_dma_address(sg) + page_off) ^ tmp_va;
		tmp_va += sg_dma_len(sg) - page_off;
		if (i != (umem->sg_head.nents - 1))
			mask |= tmp_va;
		page_off = 0;
	}

	if (mask)
		tmp_ps_bitmap &= GENMASK(count_trailing_zeros(mask), 0);

	return tmp_ps_bitmap ? rounddown_pow_of_two(tmp_ps_bitmap) : 0;
}
EXPORT_SYMBOL(ubcore_umem_find_best_page_size);

/* ========== DMA Managed Memory Implementation ========== */

/* VMA private data structure for mmap */
struct ubcore_umem_vma_priv {
	struct ubcore_umem *umem;
	struct vm_area_struct *vma;
	struct list_head list;
};

/* Allocate physical pages from kernel */
static int ubcore_alloc_kernel_pages(struct ubcore_umem *umem, uint64_t npages)
{
	struct page **pages;
	int i;
	gfp_t gfp_flags = GFP_KERNEL | __GFP_ZERO;

	pages = kcalloc(npages, sizeof(struct page *), GFP_KERNEL);
	if (!pages)
		return -ENOMEM;

	for (i = 0; i < npages; i++) {
		pages[i] = alloc_page(gfp_flags);
		if (!pages[i]) {
			/* Free already allocated pages */
			while (--i >= 0)
				__free_page(pages[i]);
			kfree(pages);
			return -ENOMEM;
		}
	}

	umem->pages = pages;
	umem->npages = (int)npages;
	umem->kernel_owned = true;

	return 0;
}

/* Build sg_table from kernel allocated pages */
static int ubcore_build_sgt_from_pages(struct ubcore_umem *umem)
{
	struct scatterlist *sg;
	int i;
	int ret;

	ret = sg_alloc_table(&umem->sg_head, (unsigned int)umem->npages, GFP_KERNEL);
	if (ret)
		return ret;

	for_each_sg(umem->sg_head.sgl, sg, umem->npages, i) {
		sg_set_page(sg, umem->pages[i], PAGE_SIZE, 0);
	}

	return 0;
}

/* Free kernel allocated pages */
static void ubcore_free_kernel_pages(struct ubcore_umem *umem)
{
	int i;

	if (!umem->pages || !umem->kernel_owned)
		return;

	for (i = 0; i < umem->npages; i++) {
		if (umem->pages[i])
			__free_page(umem->pages[i]);
	}

	kfree(umem->pages);
	umem->pages = NULL;
	umem->npages = 0;
}

/* Hardware quiesce callback - to be implemented by hardware driver */
static int ubcore_quiesce_hardware(struct ubcore_device *dev, u32 lkey)
{
	/* This will call udma driver's quiesce function */
	if (dev && dev->ops && dev->ops->quiesce_mr)
		return dev->ops->quiesce_mr(dev, lkey);
	return 0;
}

/* Async release work function */
static void ubcore_umem_free_work(struct work_struct *work)
{
	struct ubcore_umem *umem = container_of(work, struct ubcore_umem, free_work);
	int ret;

	ubcore_log_info("Starting async release of umem, lkey=%u\n", umem->lkey);

	/* Step 1: Hardware quiesce */
	if (umem->lkey) {
		ret = ubcore_quiesce_hardware(umem->ub_dev, umem->lkey);
		if (ret) {
			ubcore_log_err("Hardware quiesce failed, ret=%d\n", ret);
			/* Continue with release even if quiesce fails */
		}
	}

	/* Step 2: Unmap DMA */
	if (umem->nmap > 0) {
		dma_unmap_sg(umem->ub_dev->dma_dev, umem->sg_head.sgl,
			     (int)umem->nmap, DMA_BIDIRECTIONAL);
		umem->nmap = 0;
	}

	/* Step 3: Free sg_table */
	sg_free_table(&umem->sg_head);

	/* Step 4: Free physical pages */
	if (umem->kernel_owned) {
		ubcore_free_kernel_pages(umem);
	}

	/* Step 5: Free umem structure */
	if (umem->owning_mm)
		mmdrop(umem->owning_mm);
	kfree(umem);

	ubcore_log_info("Async release of umem completed\n");
}

/* kref release callback */
static void ubcore_umem_release(struct kref *ref)
{
	struct ubcore_umem *umem = container_of(ref, struct ubcore_umem, refcount);

	ubcore_log_info("kref reached zero, scheduling async release\n");

	/* Schedule async release work */
	INIT_WORK(&umem->free_work, ubcore_umem_free_work);
	ubcore_queue_work(UBCORE_DISPATCH_EVENT_WQ, &umem->free_work);
}

/* Get reference to umem */
void ubcore_umem_get_ref(struct ubcore_umem *umem)
{
	if (umem && umem->kernel_owned)
		kref_get(&umem->refcount);
}
EXPORT_SYMBOL(ubcore_umem_get_ref);

/* Put reference to umem */
void ubcore_umem_put_ref(struct ubcore_umem *umem)
{
	if (umem && umem->kernel_owned)
		kref_put(&umem->refcount, ubcore_umem_release);
}
EXPORT_SYMBOL(ubcore_umem_put_ref);

/* Allocate umem with kernel managed memory */
struct ubcore_umem *ubcore_umem_alloc_kernel(struct ubcore_device *dev,
					     uint64_t len,
					     union ubcore_umem_flag flag)
{
	struct ubcore_umem *umem;
	uint64_t npages;
	int ret;

	if (!dev || len == 0) {
		ubcore_log_err("Invalid parameter.\n");
		return ERR_PTR(-EINVAL);
	}

	npages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
	if (npages == 0 || npages > UINT_MAX) {
		ubcore_log_err("Invalid npages %llu\n", npages);
		return ERR_PTR(-EINVAL);
	}

	umem = kzalloc(sizeof(*umem), GFP_KERNEL);
	if (!umem)
		return ERR_PTR(-ENOMEM);

	umem->ub_dev = dev;
	umem->length = len;
	umem->flag = flag;
	umem->owning_mm = current->mm;
	if (umem->owning_mm)
		mmgrab(umem->owning_mm);

	/* Initialize kref */
	kref_init(&umem->refcount);

	/* Initialize VMA list */
	INIT_LIST_HEAD(&umem->vma_list);
	mutex_init(&umem->vma_mutex);

	/* Allocate physical pages from kernel */
	ret = ubcore_alloc_kernel_pages(umem, npages);
	if (ret) {
		ubcore_log_err("Failed to allocate kernel pages, ret=%d\n", ret);
		if (umem->owning_mm)
			mmdrop(umem->owning_mm);
		kfree(umem);
		return ERR_PTR(ret);
	}

	/* Build sg_table */
	ret = ubcore_build_sgt_from_pages(umem);
	if (ret) {
		ubcore_log_err("Failed to build sg_table, ret=%d\n", ret);
		ubcore_free_kernel_pages(umem);
		if (umem->owning_mm)
			mmdrop(umem->owning_mm);
		kfree(umem);
		return ERR_PTR(ret);
	}

	/* DMA map */
	ret = dma_map_sg(dev->dma_dev, umem->sg_head.sgl,
			 (int)umem->npages, DMA_BIDIRECTIONAL);
	if (ret == 0) {
		ubcore_log_err("DMA map failed\n");
		sg_free_table(&umem->sg_head);
		ubcore_free_kernel_pages(umem);
		if (umem->owning_mm)
			mmdrop(umem->owning_mm);
		kfree(umem);
		return ERR_PTR(-ENOMEM);
	}
	umem->nmap = (uint32_t)ret;

	ubcore_log_info("Allocated kernel managed umem, npages=%llu\n", npages);

	return umem;
}
EXPORT_SYMBOL(ubcore_umem_alloc_kernel);
