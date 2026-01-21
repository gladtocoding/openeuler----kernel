/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Macros for manipulating and testing flags related to a
 * pageblock_nr_pages number of pages.
 *
 * Copyright (C) IBM Corporation, 2006
 *
 * Original author, Mel Gorman
 * Major cleanups and reduction of bit operations, Andy Whitcroft
 */
#ifndef PAGEBLOCK_FLAGS_H
#define PAGEBLOCK_FLAGS_H

#include <linux/types.h>

#define PB_migratetype_bits 3
/* Bit indices that affect a whole block of pages */
enum pageblock_bits {
	PB_migrate,
	PB_migrate_end = PB_migrate + PB_migratetype_bits - 1,
			/* 3 bits required for migrate types */
	PB_migrate_skip,/* If set the block is skipped by compaction */

	/*
	 * Assume the bits will always align on a word. If this assumption
	 * changes then get/set pageblock needs updating.
	 */
	NR_PAGEBLOCK_BITS
};

struct thp_block_util_entry {
    unsigned long start_pfn;
    struct list_head list_type;
    atomic_t nr_migratable;
    atomic_t isolated;
    int used;
    int tick;
    int list_mark;
};

#ifdef CONFIG_HUGETLB_PAGE

#ifdef CONFIG_HUGETLB_PAGE_SIZE_VARIABLE

/* Huge page sizes are variable */
extern unsigned int pageblock_order;

#else /* CONFIG_HUGETLB_PAGE_SIZE_VARIABLE */

/*
 * Huge pages are a constant size, but don't exceed the maximum allocation
 * granularity.
 */
#define pageblock_order		min_t(unsigned int, HUGETLB_PAGE_ORDER, MAX_ORDER)

#endif /* CONFIG_HUGETLB_PAGE_SIZE_VARIABLE */

#else /* CONFIG_HUGETLB_PAGE */

/* If huge pages are not used, group by MAX_ORDER_NR_PAGES */
#define pageblock_order		MAX_ORDER

#endif /* CONFIG_HUGETLB_PAGE */

#define pageblock_nr_pages	(1UL << pageblock_order)
#define pageblock_align(pfn)	ALIGN((pfn), pageblock_nr_pages)
#define pageblock_aligned(pfn)	IS_ALIGNED((pfn), pageblock_nr_pages)
#define pageblock_start_pfn(pfn)	ALIGN_DOWN((pfn), pageblock_nr_pages)
#define pageblock_end_pfn(pfn)		ALIGN((pfn) + 1, pageblock_nr_pages)

/* Forward declaration */
struct page;
struct folio;
struct zone;

unsigned long get_pfnblock_flags_mask(const struct page *page,
				unsigned long pfn,
				unsigned long mask);

void set_pfnblock_flags_mask(struct page *page,
				unsigned long flags,
				unsigned long pfn,
				unsigned long mask);

#define block_max_tick              32
#define migrate_threshold			(pageblock_nr_pages >> 1)
 
#define get_block_mig(block)        (atomic_read(&block->nr_migratable))
#define get_block_used(block)       (block->used)
#define add_block_mig(block, v)     (atomic_add(v, &block->nr_migratable))
#define add_block_used(block, v)    (block->used += v)
#define set_block_mig(block, v)     (atomic_set(&block->nr_migratable, v))
#define set_block_used(block, v)    (block->used = v)
 
#define thp_block_list_first_entry_or_null(zone) \
	list_first_entry_or_null(&zone->block_lists, struct thp_block_util_entry, list_type);

/* Declarations for getting and setting flags. See mm/page_alloc.c */
#ifdef CONFIG_COMPACTION
#define get_pageblock_skip(page) \
	get_pfnblock_flags_mask(page, page_to_pfn(page),	\
			(1 << (PB_migrate_skip)))
#define clear_pageblock_skip(page) \
	set_pfnblock_flags_mask(page, 0, page_to_pfn(page),	\
			(1 << PB_migrate_skip))
#define set_pageblock_skip(page) \
	set_pfnblock_flags_mask(page, (1 << PB_migrate_skip),	\
			page_to_pfn(page),			\
			(1 << PB_migrate_skip))

/**
 * called when flags of a folio/page is set/clear
 */
void thp_block_add_mig_folio(struct folio *folio, unsigned long flag);
void thp_block_add_mig_page(struct page *page, unsigned long flag);
void thp_block_dec_mig_folio(struct folio *folio, unsigned long flag);
void thp_block_dec_mig_page(struct page *page, unsigned long flag);
/**
 * called when a page is (borrowed from/return to) the buddy list
 */
void thp_block_add_used_page(struct zone *zone, struct page *page, unsigned long order);
void thp_block_dec_used_page(struct zone *zone, struct page *page, unsigned long order);
 
int block_ready_migration(struct thp_block_util_entry *block);
int test_and_set_block_isolated(struct page *page);
void clear_block_isolated(struct page *page);
void set_block_skip(struct zone *zone, struct page *page);
void __set_block_skip(struct zone *zone, struct thp_block_util_entry *block);
#else
static inline bool get_pageblock_skip(struct page *page)
{
	return false;
}
static inline void clear_pageblock_skip(struct page *page)
{
}
static inline void set_pageblock_skip(struct page *page)
{
}
static inline void thp_block_add_mig_folio(struct folio *folio, unsigned long flag) {}
static inline void thp_block_add_mig_page(struct page *page, unsigned long flag) {}
static inline void thp_block_dec_mig_folio(struct folio *folio, unsigned long flag) {}
static inline void thp_block_dec_mig_page(struct page *page, unsigned long flag) {}
static inline void thp_block_add_used_page(struct zone *zone, struct page *page, unsigned long order) {}
static inline void thp_block_dec_used_page(struct zone *zone, struct page *page, unsigned long order) {}
 
static inline int block_ready_migration(struct thp_block_util_entry *block) {return 0;}
static inline int test_and_set_block_isolated(struct page *page) {return 0;}
static inline void clear_block_isolated(struct page *page) {}
static inline void set_block_skip(struct zone *zone, struct page *page) {}
static inline void __set_block_skip(struct zone *zone, struct thp_block_util_entry *block) {}
#endif /* CONFIG_COMPACTION */

#endif	/* PAGEBLOCK_FLAGS_H */
