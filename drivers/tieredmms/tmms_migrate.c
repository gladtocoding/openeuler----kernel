#include <linux/version.h>
#include <linux/wait.h>
#include <linux/migrate.h>
#include <linux/delay.h>

#include "tmms_migrate.h"
#include "internal.h"

#define MIN_WATERMARK_LOWER_LIMIT (128 * 100) // 50MB
#define MIN_WATERMARK_UPPER_LIMIT (2560 * 100) // 1000MB
#define MAX_WATERMARK_LOWER_LIMIT (256 * 100) // 100MB
#define MAX_WATERMARK_UPPER_LIMIT (3840 * 100) // 1500MB

#define GETNODE(nid) (nid ? "SLOWNODE" : "FASTNODE")
#define MAX_NR_SCAN 8192 // 暂时不用
#define MAX_NR_PROMOTE 32
#define MAX_NR_TO_ACTIVE 4096 // 暂时不用
#define ENABLE_VADDR 0

#define lru_head_to_page(head) (list_entry((head)->next, struct page, lru))

enum reason {
	DONE = 0,
	INACTIVED,
	ISOLATE_FAILED,
	REF_ZERO,
	NOLRU,
	DEFAULT_ERR
};

KP(kallsyms_lookup_name);
FUNCPTR(kallsyms_lookup_name);
FUNCPTR(mem_cgroup_iter);
//FUNCPTR(lock_page_lruvec_irq);
FUNCPTR(lru_add_drain);
FUNCPTR(mem_cgroup_calculate_protection);
//FUNCPTR(free_unref_page_list);

#if LINUX_VERSION_CODE == KERNEL_VERSION(5, 10, 0)
FUNCPTR(__isolate_lru_page_prepare);
FUNCPTR(mem_cgroup_uncharge_list);
#endif

#if LINUX_VERSION_CODE == KERNEL_VERSION(5, 15, 0)
FUNCPTR(__mem_cgroup_uncharge_list);
#endif

#if LINUX_VERSION_CODE == KERNEL_VERSION(6, 6, 0)
FUNCPTR(__isolate_lru_folio_prepare);
FUNCPTR(uncharge_folio)
FUNCPTR(uncharge_batch)
#endif

FUNCPTR(migrate_pages);
FUNCPTR(mem_cgroup_update_lru_size);
FUNCPTR(__mod_lruvec_state);
FUNCPTR(vma_migratable);
FUNCPTR(follow_page);
FUNCPTR(move_folios_to_lru);
FUNCPTR(node_page_state);
VARPTR(root_mem_cgroup);

#define debug 0

unsigned long g_nr_to_active = 0;
unsigned long g_nr_to_inactive = 0;
unsigned long g_nr_fast_to_slow = 0;
unsigned long g_nr_slow_to_fast = 0;
unsigned long g_mig_to_active = 0;
unsigned long g_mig_to_inactive = 0;
bool need_direct_demote = false;
struct mig_info *migrater = NULL;
bool _cooling = true;

//static bool is_cooling(void)
//{
//    return READ_ONCE(_cooling);
//}

//static void set_cooling(bool cooling)
//{
//    WRITE_ONCE(_cooling, cooling);
//}

#if ENABLE_VADDR
static int get_va_page(struct mm_struct *mm, unsigned long addr,
		       struct page **page)
{
	struct vm_area_struct *vma;
	unsigned int follflags;
	int err;

	mmap_read_lock(mm);
	err = -EFAULT;
	vma = find_vma(mm, addr);
	if (!vma || addr < vma->vm_start || !tmg_vma_migratable(vma))
		goto out;

	/* FOLL_DUMP to ignore special (like zero) pages
     * FOLL_GET get_page;
     */
	follflags = FOLL_GET;
	*page = tmg_follow_page(vma, addr, follflags);

	err = PTR_ERR(*page);
	if (IS_ERR(*page))
		goto out;

	err = -ENOENT;
	if (!*page)
		goto out;

	put_page(*page);
	err = 0;
out:
	mmap_read_unlock(mm);

	return err;
}
#endif

/*
static int is_valid_vaddr(struct mm_struct *mm, unsigned long addr)
{
	struct vm_area_struct *vma;
	unsigned int follflags;
	int err;

	mmap_read_lock(mm);
	err = -EFAULT;
	vma = find_vma(mm, addr);
	if (!vma || addr < vma->vm_start || !tmg_vma_migratable(vma))
		goto out;
    err = 0;
out:
    mmap_read_unlock(mm);

    return err;
}*/

//static inline void tmg_destroy_compound_page(struct page *page)
//{
//	VM_BUG_ON_PAGE(page[1].compound_dtor >= NR_COMPOUND_DTORS, page);
//	(*tmg_compound_page_dtors)[page[1].compound_dtor](page);
//}

//ERROR: modpost: "root_mem_cgroup" [/mnt/share/tmg/tmms.ko] undefined!
static inline bool tmg_mem_cgroup_is_root(struct mem_cgroup *memcg)
{
	return (memcg == *tmg_root_mem_cgroup);
}

static inline bool tmg_mem_cgroup_disabled(void)
{
	return !cgroup_subsys_enabled(memory_cgrp_subsys);
}

static inline bool tmg_mem_cgroup_supports_protection(struct mem_cgroup *memcg)
{
	/*
	 * The root memcg doesn't account charges, and doesn't support
	 * protection.
	 */
	return !tmg_mem_cgroup_disabled() && !tmg_mem_cgroup_is_root(memcg);
}

static inline bool tmg_mem_cgroup_below_min(struct mem_cgroup *memcg)
{
	if (!tmg_mem_cgroup_supports_protection(memcg))
		return false;

	return READ_ONCE(memcg->memory.emin) >=
	       page_counter_read(&memcg->memory);
}

void tmg_mem_cgroup_uncharge_list(struct list_head *folio_list)
{
	struct uncharge_gather ug;
	struct folio *folio;

	if (tmg_mem_cgroup_disabled())
		return;
	//uncharge_gather_clear(&ug);
	memset(&ug, 0, sizeof(ug));
	list_for_each_entry(folio, folio_list, lru)
		tmg_uncharge_folio(folio, &ug);
	if (ug.memcg)
		tmg_uncharge_batch(&ug);
}

/**
 * mem_cgroup_lruvec - get the lru list vector for a memcg & node
 * @memcg: memcg of the wanted lruvec
 *
 * Returns the lru list vector holding pages for a given @memcg &
 * @node combination. This can be the node lruvec, if the memory
 * controller is disabled.
 */
static inline struct lruvec *tmg_mem_cgroup_lruvec(struct mem_cgroup *memcg,
						   struct pglist_data *pgdat)
{
	struct mem_cgroup_per_node *mz;
	struct lruvec *lruvec;

	if (tmg_mem_cgroup_disabled()) {
		lruvec = &pgdat->__lruvec;
		goto out;
	}

	if (!memcg)
		memcg = *tmg_root_mem_cgroup;
	mz = memcg->nodeinfo[pgdat->node_id];

	if (!mz) {
		pr_err("tmg_mem_cgroup_lruvec mz is null.");
		return NULL;
	}
	lruvec = &mz->lruvec;
	if (!lruvec) {
		pr_err("lruvec null, memcg %pK pgdat %pK pgdat->node_id %d",
		       memcg, pgdat, pgdat->node_id);
		return lruvec;
	}
out:
	/*
	 * Since a node can be onlined after the mem_cgroup was created,
	 * we have to be prepared to initialize lruvec->pgdat here;
	 * and if offlined then reonlined, we need to reinitialize it.
	 */
	if (unlikely(lruvec->pgdat != pgdat))
		lruvec->pgdat = pgdat;
	return lruvec;
}

/**
 * folio_lruvec - return lruvec for isolating/putting an LRU folio
 * @folio: Pointer to the folio.
 *
 * This function relies on folio->mem_cgroup being stable.
 */
static inline struct lruvec *tmg_folio_lruvec(struct folio *folio)
{
	struct mem_cgroup *memcg = folio_memcg(folio);

	VM_WARN_ON_ONCE_FOLIO(!memcg && !tmg_mem_cgroup_disabled(), folio);
	return tmg_mem_cgroup_lruvec(memcg, folio_pgdat(folio));
}

/** END mem cgroup inline . "root_mem_cgroup" undefine */

#ifdef ARCH_HAS_PREFETCHW
#define prefetchw_prev_lru_page(_page, _base, _field)      \
	do {                                               \
		if ((_page)->lru.prev != _base) {          \
			struct page *prev;                 \
			prev = lru_to_page(&(_page->lru)); \
			prefetchw(&prev->_field);          \
		}                                          \
	} while (0)
#else
#define prefetchw_prev_lru_page(_page, _base, _field) \
	do {                                          \
	} while (0)
#endif

#ifdef ARCH_HAS_PREFETCHW
#define prefetchw_prev_lru_folio(_folio, _base, _field)      \
	do {                                                 \
		if ((_folio)->lru.prev != _base) {           \
			struct folio *prev;                  \
                                                             \
			prev = lru_to_folio(&(_folio->lru)); \
			prefetchw(&prev->_field);            \
		}                                            \
	} while (0)
#else
#define prefetchw_prev_lru_folio(_folio, _base, _field) \
	do {                                            \
	} while (0)
#endif

struct demote_scan_control {
	struct mem_cgroup *target_mem_cgroup;
	enum lru_list lru;
	unsigned long nr_demoted;
};

unsigned int tmms_demotion_period_in_ms = 500;
unsigned int tmms_promotion_period_in_ms = 500;
unsigned int tmms_hotness_period_in_ms = 1;
unsigned int tmms_coldness_period_in_ms = 1;
unsigned long kernel_nr_page = 0;

static unsigned long get_kernel_nr_page(void)
{
	int nid;
	pg_data_t *pg_dat;
	unsigned long size = 0;
	for_each_node_state(nid, N_MEMORY) {
		pg_dat = NODE_DATA(nid);
		size += pg_dat->node_present_pages;
	}
	size = (size * sizeof(struct page)) >> PAGE_SHIFT;
	kernel_nr_page = size;
	return size;
}

/*
enum lru_list {
	LRU_INACTIVE_ANON = LRU_BASE,
	LRU_ACTIVE_ANON = LRU_BASE + LRU_ACTIVE,
	LRU_INACTIVE_FILE = LRU_BASE + LRU_FILE,
	LRU_ACTIVE_FILE = LRU_BASE + LRU_FILE + LRU_ACTIVE,
	LRU_UNEVICTABLE,
	NR_LRU_LISTS
};
*/
/*
static inline void pr_lru(struct page *page, enum lru_list lru)
{
    switch (lru){
        case LRU_INACTIVE_ANON:
            pr_info("page %lx lru inactive anon.", page);
            break;
        case LRU_ACTIVE_ANON:
            pr_info("page %lx lru active anon.", page);
            break;
        case LRU_INACTIVE_FILE:
            pr_info("page %lx lru inactive file.", page);
            break;
        case LRU_ACTIVE_FILE:
            pr_info("page %lx lru active file.", page);
            break;
        case LRU_UNEVICTABLE:
            pr_info("page %lx lru unevictable.", page);
            break;
        default:
            pr_info("page %lx lru null.", page);
            return;
    }
}*/

/*mm_inline.h*/

/**
 * page_is_file_lru - should the page be on a file LRU or anon LRU?
 * @page: the page to test
 *
 * Returns 1 if @page is a regular filesystem backed page cache page or a lazily
 * freed anonymous page (e.g. via MADV_FREE).  Returns 0 if @page is a normal
 * anonymous page, a tmpfs page or otherwise ram or swap backed page.  Used by
 * functions that manipulate the LRU lists, to sort a page onto the right LRU
 * list.
 *
 * We would like to get this info without a page flag, but the state
 * needs to survive until the page is last deleted from the LRU, which
 * could be as far down as __page_cache_release.
 */
static inline int page_is_file_lru(struct page *page)
{
	return !PageSwapBacked(page);
}

/**
 * folio_is_file_lru - Should the folio be on a file LRU or anon LRU?
 * @folio: The folio to test.
 *
 * We would like to get this info without a page flag, but the state
 * needs to survive until the folio is last deleted from the LRU, which
 * could be as far down as __page_cache_release.
 *
 * Return: An integer (not a boolean!) used to sort a folio onto the
 * right LRU list and to account folios correctly.
 * 1 if @folio is a regular filesystem backed page cache folio
 * or a lazily freed anonymous folio (e.g. via MADV_FREE).
 * 0 if @folio is a normal anonymous folio, a tmpfs folio or otherwise
 * ram or swap backed folio.
 */
static inline int folio_is_file_lru(struct folio *folio)
{
	return !folio_test_swapbacked(folio);
}

/**
 * page_lru - which LRU list should a page be on?
 * @page: the page to test
 *
 * Returns the LRU list a page should be on, as an index
 * into the array of LRU lists.
 */
static __always_inline enum lru_list page_lru(struct page *page)
{
	enum lru_list lru;

	VM_BUG_ON_PAGE(PageActive(page) && PageUnevictable(page), page);

	if (PageUnevictable(page))
		return LRU_UNEVICTABLE;

	lru = page_is_file_lru(page) ? LRU_INACTIVE_FILE : LRU_INACTIVE_ANON;
	if (PageActive(page))
		lru += LRU_ACTIVE;

	return lru;
}

/**
 * folio_lru_list - Which LRU list should a folio be on?
 * @folio: The folio to test.
 *
 * Return: The LRU list a folio should be on, as an index
 * into the array of LRU lists.
 */
static __always_inline enum lru_list folio_lru_list(struct folio *folio)
{
	enum lru_list lru;

	VM_BUG_ON_FOLIO(folio_test_active(folio) &&
				folio_test_unevictable(folio),
			folio);

	if (folio_test_unevictable(folio))
		return LRU_UNEVICTABLE;

	lru = folio_is_file_lru(folio) ? LRU_INACTIVE_FILE : LRU_INACTIVE_ANON;
	if (folio_test_active(folio))
		lru += LRU_ACTIVE;

	return lru;
}

static __always_inline void update_lru_size(struct lruvec *lruvec,
					    enum lru_list lru,
					    enum zone_type zid, int nr_pages)
{
	struct pglist_data *pgdat = lruvec_pgdat(lruvec);

	tmg___mod_lruvec_state(lruvec, NR_LRU_BASE + lru, nr_pages);
	__mod_zone_page_state(&pgdat->node_zones[zid], NR_ZONE_LRU_BASE + lru,
			      nr_pages);
#ifdef CONFIG_MEMCG
	tmg_mem_cgroup_update_lru_size(lruvec, lru, zid, nr_pages);
#endif
}

static __always_inline void add_page_to_lru_list(struct page *page,
						 struct lruvec *lruvec)
{
	enum lru_list lru = page_lru(page);

	update_lru_size(lruvec, lru, page_zonenum(page), thp_nr_pages(page));
	list_add(&page->lru, &lruvec->lists[lru]);
}

static __always_inline void del_page_from_lru_list(struct page *page,
						   struct lruvec *lruvec)
{
	list_del(&page->lru);
	update_lru_size(lruvec, page_lru(page), page_zonenum(page),
			-thp_nr_pages(page));
}

/*END mm_inline.h**/

/* mmcontrol.h inline function */
/**
 * mem_cgroup_page_lruvec - return lruvec for isolating/putting an LRU page
 * @page: the page
 *
 * This function relies on page->mem_cgroup being stable.
 */
static inline struct lruvec *tmg_mem_cgroup_page_lruvec(struct page *page)
{
	pg_data_t *pgdat = page_pgdat(page);
	struct mem_cgroup *memcg = page_memcg(page);

	VM_WARN_ON_ONCE_PAGE(!memcg && !tmg_mem_cgroup_disabled(), page);
	return tmg_mem_cgroup_lruvec(memcg, pgdat);
}

#if LINUX_VERSION_CODE == KERNEL_VERSION(5, 15, 0)
static inline void tmg_mem_cgroup_uncharge_list(struct list_head *page_list)
{
	if (tmg_mem_cgroup_disabled())
		return;
	tmg___mem_cgroup_uncharge_list(page_list);
}
#endif
/* END*/

/* vmscan.c copy */
/**
 * lruvec_lru_size -  Returns the number of pages on the given LRU list.
 * @lruvec: lru vector
 * @lru: lru to use
 * @zone_idx: zones to consider (use MAX_NR_ZONES for the whole LRU list)
 */
static unsigned long tmg_lruvec_lru_size(struct lruvec *lruvec,
					 enum lru_list lru, int zone_idx)
{
	unsigned long size = 0;
	int zid;

	for (zid = 0; zid <= zone_idx && zid < MAX_NR_ZONES; zid++) {
		struct zone *zone = &lruvec_pgdat(lruvec)->node_zones[zid];

		if (!managed_zone(zone))
			continue;

		if (!tmg_mem_cgroup_disabled())
			size += mem_cgroup_get_zone_lru_size(lruvec, lru, zid);
		else
			size += zone_page_state(zone, NR_ZONE_LRU_BASE + lru);
	}
	return size;
}

/* 5.15 没有这个函数，暂时copy 一份
 * Attempt to remove the specified page from its LRU.  Only take this page
 * if it is of the appropriate PageActive status.  Pages which are being
 * freed elsewhere are also ignored.
 *
 * page:	page to consider
 * mode:	one of the LRU isolation modes defined above
 *
 * returns true on success, false on failure.
 */
#if LINUX_VERSION_CODE == KERNEL_VERSION(5, 15, 0)
bool tmg___isolate_lru_page_prepare(struct page *page, isolate_mode_t mode)
{
	/* Only take pages on the LRU. */
	if (!PageLRU(page)) {
		//pr_err("page %lx no lru", page);
		return false;
	}

	/* Compaction should not handle unevictable pages but CMA can do so */
	if (PageUnevictable(page) && !(mode & ISOLATE_UNEVICTABLE)) {
		//pr_err("page %lx PageUnevictable", page);
		return false;
	}

	/*
	 * To minimise LRU disruption, the caller can indicate that it only
	 * wants to isolate pages it will be able to operate on without
	 * blocking - clean pages for the most part.
	 *
	 * ISOLATE_ASYNC_MIGRATE is used to indicate that it only wants to pages
	 * that it is possible to migrate without blocking
	 */
	if (mode & ISOLATE_ASYNC_MIGRATE) {
		/* All the caller can do on PageWriteback is block */
		if (PageWriteback(page))
			return false;

		if (PageDirty(page)) {
			struct address_space *mapping;
			bool migrate_dirty;

			/*
			 * Only pages without mappings or that have a
			 * ->migratepage callback are possible to migrate
			 * without blocking. However, we can be racing with
			 * truncation so it's necessary to lock the page
			 * to stabilise the mapping as truncation holds
			 * the page lock until after the page is removed
			 * from the page cache.
			 */
			if (!trylock_page(page))
				return false;

			mapping = page_mapping(page);
			migrate_dirty = !mapping || mapping->a_ops->migratepage;
			unlock_page(page);
			if (!migrate_dirty)
				return false;
		}
	}

	if ((mode & ISOLATE_UNMAPPED) && page_mapped(page))
		return false;

	return true;
}
#endif

static unsigned long node_free_pages(pg_data_t *pgdat)
{
	int z;
	long free_pages;
	long total = 0;

	for (z = pgdat->nr_zones - 1; z >= 0; z--) {
		struct zone *zone = pgdat->node_zones + z;
		long nr_high_wmark_pages;

		if (!populated_zone(zone))
			continue;

		free_pages = zone_page_state(zone, NR_FREE_PAGES);
		free_pages -= zone->nr_reserved_highatomic;
		free_pages -= zone->lowmem_reserve[ZONE_MOVABLE];

		nr_high_wmark_pages = high_wmark_pages(zone);
		if (free_pages >= nr_high_wmark_pages)
			total += (free_pages - nr_high_wmark_pages);
	}
	return (unsigned long)total;
}

/*
 * migrate_pages - migrate the pages specified in a list, to the free pages
 *		   supplied as the target for the page migration
 *
 * @from:		The list of pages to be migrated.
 * @get_new_page:	The function used to allocate free pages to be used
 *			as the target of the page migration.
 * @put_new_page:	The function used to free target pages if migration
 *			fails, or NULL if no special handling is necessary.
 * @private:		Private data to be passed on to get_new_page()
 * @mode:		The migration mode that specifies the constraints for
 *			page migration, if any.
 * @reason:		The reason for page migration.
 *
 * The function returns after 10 attempts or if no pages are movable any more
 * because the list has become empty or no retryable pages exist any more.
 * The caller should call putback_movable_pages() to return pages to the LRU
 * or free list only if ret != 0.
 *
 * Returns the number of pages that were not migrated, or an error code.
 * int migrate_pages(struct list_head *from, new_page_t get_new_page,
		free_page_t put_new_page, unsigned long private,
		enum migrate_mode mode, int reason)
 */

static struct folio *alloc_migrate_page(struct folio *src, unsigned long node)
{
	int nid = (int)node;
	int order = folio_order(src);

	gfp_t gfp = __GFP_THISNODE;

	if (order > 0)
		gfp |= GFP_TRANSHUGE_LIGHT;
	else {
		gfp |= GFP_HIGHUSER_MOVABLE | __GFP_NOMEMALLOC | __GFP_NORETRY |
		       __GFP_NOWARN;
		gfp &= ~__GFP_RECLAIM;
	}
	return __folio_alloc_node(gfp, order, nid);
}

static int migrate_page_list_to_node(struct list_head *migrate_list, int node)
{
	int nr_failed = 0;
	unsigned int nr_succeeded = 0;

	if (list_empty(migrate_list))
		return 0;
	/* Returns the number of pages that were not migrated, or an error code. */
	nr_failed = tmg_migrate_pages(migrate_list, alloc_migrate_page, NULL,
				      node, MIGRATE_ASYNC, MR_NUMA_MISPLACED,
				      &nr_succeeded);
	/*
    if (nr_failed)
    {
        pr_err("migrate_page_list_to_node node: %d, nr_failed: %d, nr_successed %ld", node, nr_failed, nr_succeeded);
    } else {
         pr_info("migrate_page_list_to_node node: %d, nr_failed: 0, nr_successed %ld", node, nr_succeeded);
    }*/

	return nr_succeeded;
}

/*
* @page_list: page list isolated from fast node LRU
* @nr_to_reclaim:
*/
static unsigned long migrate_folios_to_slow(struct list_head *folio_list,
					    unsigned long nr_to_migrate,
					    bool shrink_active)
{
	LIST_HEAD(demote_folios);
	LIST_HEAD(ret_folios);

	unsigned long nr_reclaimed = 0;
	unsigned long nr_active = 0;
	unsigned long nr_writeback = 0;
	unsigned long nr_unevictable = 0;
	//unsigned long nr_comp = 0;
	unsigned long nr_succeeded = 0;

	//cond_resched();

	while (!list_empty(folio_list)) {
		//struct page *page;
		//page = lru_to_page(page_list);
		struct folio *folio;
		folio = lru_to_folio(folio_list);
		list_del(&folio->lru);

		if (!folio_trylock(folio))
			goto keep;

		/* If shrink_active is false, skip active anon pages */
		if (!shrink_active && folio_test_anon(folio) &&
		    folio_test_active(folio)) {
			nr_active++;
			goto keep_locked;
		}
		if (!folio_evictable(folio)) {
			nr_unevictable++;
			goto keep_locked;
		}

		if (folio_test_writeback(folio)) {
			nr_writeback++;
			goto keep_locked;
		}
		/* Skip huge pages */
		//if (PageCompound(page))
		//{
		//    nr_comp++;
		//    goto keep_locked;
		//}
		/*
        if (PageTransHuge(page) && !thp_migration_supported())
            goto keep_locked;
        */

		folio_unlock(folio);
		list_add(&folio->lru, &demote_folios);
		continue;

keep_locked:
		folio_unlock(folio);
keep:
		list_add(&folio->lru, &ret_folios);
	}
	if (!list_empty(&demote_folios))
		nr_succeeded =
			migrate_page_list_to_node(&demote_folios, SLOWNODE);
	if (!list_empty(&demote_folios))
		list_splice(&demote_folios, folio_list);

	list_splice(&ret_folios, folio_list);
	/*pr_info("migrate_pages_to_slow: nr_to_migrate %ld nr_succeeded %ld.",
                nr_to_migrate, nr_succeeded);
    /pr_info("Skip migrate nr_active: %ld, nr_writeback: %ld, nr_unevictable: %ld, nr_comp: %ld",
            nr_active, nr_writeback, nr_unevictable, nr_comp);*/

	nr_reclaimed = nr_succeeded;
	return nr_reclaimed;
}

static __always_inline void update_lru_sizes(struct lruvec *lruvec,
					     enum lru_list lru,
					     unsigned long *nr_zone_taken)
{
	int zid;

	for (zid = 0; zid < MAX_NR_ZONES; zid++) {
		if (!nr_zone_taken[zid]) {
			continue;
		}

		update_lru_size(lruvec, lru, zid, -nr_zone_taken[zid]);
	}
}

static unsigned long isolate_lru_folios(unsigned long nr_to_scan,
					struct lruvec *lruvec,
					enum lru_list lru,
					struct list_head *dst)
{
	struct list_head *src = &lruvec->lists[lru];
	unsigned long nr_zone_taken[MAX_NR_ZONES] = { 0 };
	unsigned long scan = 0, nr_taken = 0;
	LIST_HEAD(busy_list);

	while (scan < nr_to_scan && !list_empty(src)) {
		//struct page *page;
		struct folio *folio;
		unsigned long nr_pages;

		folio = lru_to_folio(src);
		//nr_pages = compound_nr(page);
		nr_pages = folio_nr_pages(folio);
		scan += nr_pages;

		/* Skip compound page*/
		//if(PageCompound(page))
		//    continue;

		prefetchw_prev_lru_folio(folio, src, flags);
		//VM_WARN_ON(!PageLRU(page));
		VM_WARN_ON(!folio_test_lru(folio));

		/* 5.15 返回和 5.10 函数返回不同，5.10 返回0
         * returns 0 on success, -ve errno on failure.
        */
		if (!tmg___isolate_lru_folio_prepare(folio, 0)) {
			list_move(&folio->lru, src);
			continue;
		}
		if (unlikely(!folio_try_get(folio))) {
			list_move(&folio->lru, src);
			continue;
		}
		if (!folio_test_clear_lru(folio)) {
			folio_put(folio);
			list_move(&folio->lru, src);
			continue;
		}
		nr_taken++;
		nr_zone_taken[folio_zonenum(folio)] += 1;
		list_move(&folio->lru, dst);
	}

	update_lru_sizes(lruvec, lru, nr_zone_taken);
	return nr_taken;
}

static void move_page_to_active_lru(struct folio *folio)
{
	struct lruvec *lruvec;
	pg_data_t *pgdat;
	LIST_HEAD(l_active);
	pgdat = folio_pgdat(folio);
	//lruvec = tmg_mem_cgroup_page_lruvec(folio);
	lruvec = tmg_folio_lruvec(folio);
	if (!lruvec)
		return;

	spin_lock_irq(&lruvec->lru_lock);

	if (!tmg___isolate_lru_folio_prepare(folio, 0)) {
		goto lru_unlock;
	}

	if (unlikely(!folio_try_get(folio))) {
		goto lru_unlock;
	}

	if (folio_test_active(folio)) {
		struct list_head *src;
		src = &lruvec->lists[folio_lru_list(folio)];
		// move to lru head
		if (src)
			list_move(&folio->lru, src);
		folio_put(folio);
		goto lru_unlock;
	}

	if (!folio_test_clear_lru(folio)) {
		folio_put(folio);
		goto lru_unlock;
	}

	list_move(&folio->lru, &l_active);
	//    update_lru_size(lruvec, folio_lru(folio), folio_zonenum(folio),
	//		    -thp_nr_pages(page));
	update_lru_size(lruvec, folio_lru_list(folio), folio_zonenum(folio),
			-folio_nr_pages(folio));
	folio_set_active(folio);

	if (!list_empty(&l_active))
		tmg_move_folios_to_lru(lruvec, &l_active);
lru_unlock:
	spin_unlock_irq(&lruvec->lru_lock);

	if (!list_empty(&l_active))
		BUG();
}

static enum reason move_page_to_inactive_lru(struct folio *folio)
{
	struct lruvec *lruvec;
	pg_data_t *pgdat;
	LIST_HEAD(l_inactive);
	enum reason ret;
	ret = DEFAULT_ERR;
	pgdat = folio_pgdat(folio);

	//lruvec = tmg_mem_cgroup_page_lruvec(folio);
	lruvec = tmg_folio_lruvec(folio);
	if (!lruvec)
		return ret;

	spin_lock_irq(&lruvec->lru_lock);

	if (!tmg___isolate_lru_folio_prepare(folio, 0)) {
		ret = ISOLATE_FAILED;
		goto lru_unlock;
	}

	if (!folio_test_active(folio)) {
		ret = INACTIVED;
		goto lru_unlock;
	}

	if (unlikely(!folio_try_get(folio))) {
		ret = REF_ZERO;
		goto lru_unlock;
	}
	if (!folio_test_clear_lru(folio)) {
		ret = NOLRU;
		folio_put(folio);
		goto lru_unlock;
	}

	list_move(&folio->lru, &l_inactive);
	update_lru_size(lruvec, folio_lru_list(folio), folio_zonenum(folio),
			-folio_nr_pages(folio));
	//ClearPageActive(page);
	folio_clear_active(folio);
	ret = DONE;

	if (!list_empty(&l_inactive))
		tmg_move_folios_to_lru(lruvec, &l_inactive);
lru_unlock:
	spin_unlock_irq(&lruvec->lru_lock);

	if (!list_empty(&l_inactive))
		BUG();
	return ret;
}

static unsigned long node_free_nr_pages(pg_data_t *pg_dat)
{
	struct zone *zones = pg_dat->node_zones;
	int i;
	unsigned long count = 0;

	for (i = 0; i < MAX_NR_ZONES; i++)
		count += zone_page_state(zones + i, NR_FREE_PAGES);

	return count;
}

/*
 * demote_inactive_list()  It returns the number
 * of reclaimed pages
 * @nr_to_scan: number pages will be migrated from fast node to slow node.
 * @lurvec: lruvec
 * @lru: lru
 *
 */
static unsigned long demote_inactive_list(unsigned long nr_to_scan,
					  struct lruvec *lruvec,
					  enum lru_list lru, bool shrink_active)
{
	LIST_HEAD(folio_list);
	pg_data_t *pgdat = lruvec_pgdat(lruvec);
	unsigned long nr_reclaimed = 0, nr_taken;
	int file = is_file_lru(lru);

	tmg_lru_add_drain();
	spin_lock_irq(&lruvec->lru_lock);
	//nr_taken = isolate_lru_pages(nr_to_scan, lruvec, lru, &page_list);
	nr_taken = isolate_lru_folios(nr_to_scan, lruvec, lru, &folio_list);
	__mod_node_page_state(pgdat, NR_ISOLATED_ANON + file, nr_taken);
	spin_unlock_irq(&lruvec->lru_lock);

	if (nr_taken == 0) {
		return 0;
	}

	nr_reclaimed =
		migrate_folios_to_slow(&folio_list, nr_taken, shrink_active);

	spin_lock_irq(&lruvec->lru_lock);
	tmg_move_folios_to_lru(lruvec, &folio_list);
	__mod_node_page_state(pgdat, NR_ISOLATED_ANON + file, -nr_taken);
	spin_unlock_irq(&lruvec->lru_lock);

	/* 移除 page再memcg 得统计 ??? move_pages_to_lru 会剩下free page?*/
	tmg_mem_cgroup_uncharge_list(&folio_list);
#if LINUX_VERSION_CODE == KERNEL_VERSION(6, 6, 0)
	put_pages_list(&folio_list);
#endif
	//	tmg_free_unref_page_list(&folio_list);

	return nr_reclaimed;
}

static unsigned long demote_lruvec(unsigned long nr_to_reclaim, short priority,
				   pg_data_t *pgdat, struct lruvec *lruvec,
				   enum lru_list lru, bool shrink_active)
{
	unsigned long nr_reclaimed = 0;
	unsigned long nr_to_scan;
	if (is_file_lru(lru)) {
		nr_to_scan = tmg_lruvec_lru_size(lruvec, lru, MAX_NR_ZONES);
	} else {
		nr_to_scan = tmg_lruvec_lru_size(lruvec, lru, MAX_NR_ZONES) >>
			     priority;
	}

	if (!nr_to_scan)
		return 0;

	while (nr_to_scan > 0) {
		unsigned long scan = min(nr_to_scan, SWAP_CLUSTER_MAX);
		nr_reclaimed +=
			demote_inactive_list(scan, lruvec, lru, shrink_active);
		nr_to_scan -= (long)scan;
		if (nr_reclaimed >= nr_to_reclaim)
			break;
	}

	return nr_reclaimed;
}

static void cooling_active_list(struct lruvec *lruvec)
{
	unsigned long size, total;
	enum lru_list lru = LRU_ACTIVE_ANON;
	unsigned long nr_to_inactive = 0;
	unsigned long nr_scan = 0;
	// static unsigned long count = 0;
	unsigned long resched = 32;

	LIST_HEAD(l_inactive);

	struct list_head *src = &lruvec->lists[lru];
	total = tmg_lruvec_lru_size(lruvec, lru, MAX_NR_ZONES);
	size = total * 7 / 10; // inactive 70%

AGAIN:
	spin_lock_irq(&lruvec->lru_lock);
	while (nr_to_inactive < size && !list_empty(src) && nr_scan < total &&
	       resched--) {
		struct folio *folio;
		// unsigned long nr_pages;

		folio = lru_to_folio(src);
		nr_scan++;

		if (!tmg___isolate_lru_folio_prepare(folio, 0)) {
			list_move(&folio->lru, src);
			continue;
		}

		if (unlikely(!folio_try_get(folio))) {
			list_move(&folio->lru, src);
			continue;
		}
		if (!folio_test_clear_lru(folio)) {
			folio_put(folio);
			list_move(&folio->lru, src);
			continue;
		}

		list_move(&folio->lru, &l_inactive);
		update_lru_size(lruvec, LRU_ACTIVE_ANON, folio_zonenum(folio),
				-folio_nr_pages(folio));
		folio_clear_active(folio);
//		nr_to_inactive++;
#if LINUX_VERSION_CODE == KERNEL_VERSION(6, 6, 0)
		nr_to_inactive += folio_nr_pages(folio);
#endif
	}
	spin_unlock_irq(&lruvec->lru_lock);

	if (nr_scan < total && !resched) {
		cond_resched();
		resched = 32;
		goto AGAIN;
	}

	spin_lock_irq(&lruvec->lru_lock);
	if (!list_empty(&l_inactive))
		tmg_move_folios_to_lru(lruvec, &l_inactive);
	spin_unlock_irq(&lruvec->lru_lock);
	//pr_info("cooling  %ld done.", count++);
}

static void node_cooling(pg_data_t *pgdat)
{
	struct mem_cgroup *memcg;
	//for_each_mem_cgroup
	memcg = tmg_mem_cgroup_iter(NULL, NULL, NULL);
	do {
		struct lruvec *lruvec;
		//cond_resched();
		lruvec = tmg_mem_cgroup_lruvec(memcg, pgdat);
		cooling_active_list(lruvec);

	} while ((memcg = tmg_mem_cgroup_iter(NULL, memcg, NULL)) != NULL);
}

/*
 * move cold pages on fast node to lru inactive list
 */
static void coldness(mmap_info *info)
{
	struct mmap_meta *meta = (struct mmap_meta *)info->buffer;
	unsigned long head;
	unsigned long tail;
	unsigned long size;

	unsigned long nr_to_inactive = 0;
	unsigned long nr_inactive_failed = 0;
	unsigned long nr_to_scan = 0;
	// unsigned long nr_inactived = 0;
	// unsigned long nr_isloate_failed = 0;
	// unsigned long nr_ref_zero = 0;
	// unsigned long nr_nolru = 0;

	size = READ_ONCE(meta->size);
	head = READ_ONCE(meta->head);
	tail = READ_ONCE(meta->tail);
	/* read barrier*/
	smp_rmb();
	if (head == tail) {
		return;
	}
	tmg_lru_add_drain();

	while (head < tail) {
		pg_data_t *pgdat;
		unsigned long addr;
		struct page *page;
		int ret;
		unsigned long pfn;
		// enum lru_list lru;
		cond_resched();

		ret = -EBUSY;
		addr = READ_ONCE(meta->pglist[head % size]);
		WRITE_ONCE(meta->head, ++head);
		nr_to_scan++;
		smp_mb();
#if ENABLE_VADDR
		ret = get_va_page(*info->user_mm_ptr, addr, &page);
		if (ret) {
			//pr_err("Failed get page for vaddr %lx, errno %d", addr, ret);
			continue;
		}
#else
		/* 物理地址处理*/
		pfn = PHYS_PFN(addr);

		if (!pfn_valid(pfn))
			continue;
		page = pfn_to_page(pfn);
#endif
		/* TODO: vaddr validate */
		if (!PageLRU(page)) {
			continue;
			/*
            if (unlikely(!get_page_unless_zero(page))){
                continue;
            }
            if (PageActive(page))
                ClearPageActive(page);
            continue;*/
		}
		pgdat = page_pgdat(page);
		ret = move_page_to_inactive_lru(page_folio(page));
		if (ret)
			goto skipped;
		/*
        switch (ret){
            case DONE:
                break;
            case INACTIVED:
                nr_inactived++;
                goto skipped;
            case ISOLATE_FAILED:
                nr_isloate_failed++;
                goto skipped;
            case REF_ZERO:
                nr_ref_zero++;
                goto skipped;
            case NOLRU:
                nr_nolru++;
                goto skipped;
            default:
                goto skipped;
        }*/
		nr_to_inactive++;
		continue;
skipped:
		nr_inactive_failed++;
	}
	g_nr_to_inactive += nr_to_inactive;
	/*
    pr_info("nr_to_scan %ld nr_to_inactive %ld nr_inactive_failed %ld nr_inactived %ld nr_isloate_failed %ld nr_ref_zero %ld nr_nolru %ld", nr_to_scan, nr_to_inactive, nr_inactive_failed,
                            nr_inactived, nr_isloate_failed, nr_ref_zero, nr_nolru);*/
}

/* TODO*/
static bool need_direct_demotion(void)
{
	return READ_ONCE(need_direct_demote);
}

static unsigned long demote_node_memcgs(pg_data_t *pgdat,
					unsigned long nr_to_demote)
{
	struct mem_cgroup *memcg;
	short priority = DEF_PRIORITY;
	bool shrink_active = false;
	unsigned long nr_demoted = 0;
	unsigned long nr_free = 0;
	nr_free = node_free_nr_pages(pgdat);
	if (nr_to_demote > nr_free && need_direct_demotion())
		shrink_active = true;
	//pr_info("demote_node_memcgs demote %ld", nr_to_demote);
	do {
		/* we need to scan file lrus first */
		/* enum lru_list {
        LRU_INACTIVE_ANON = LRU_BASE,
        LRU_ACTIVE_ANON = LRU_BASE + LRU_ACTIVE,
        LRU_INACTIVE_FILE = LRU_BASE + LRU_FILE,
        LRU_ACTIVE_FILE = LRU_BASE + LRU_FILE + LRU_ACTIVE,
        LRU_UNEVICTABLE,
        NR_LRU_LISTS
        };
        */
		enum lru_list lru, tmp;

		for_each_evictable_lru(tmp) {
			lru = (tmp + 2) % 4;

			if (!shrink_active && !is_file_lru(lru) &&
			    is_active_lru(lru))
				continue;

			//for_each_mem_cgroup
			memcg = tmg_mem_cgroup_iter(NULL, NULL, NULL);
			do {
				struct lruvec *lruvec;
				tmg_mem_cgroup_calculate_protection(NULL,
								    memcg);

				if (tmg_mem_cgroup_below_min(memcg)) {
					/*
                    * Hard protection.
                    * If there is no reclaimable memory, OOM.
                    */
					continue;
				}

				lruvec = tmg_mem_cgroup_lruvec(memcg, pgdat);
				nr_demoted += demote_lruvec(
					nr_to_demote - nr_demoted, priority,
					pgdat, lruvec, lru, shrink_active);
				if (nr_demoted >= nr_to_demote)
					break;

			} while ((memcg = tmg_mem_cgroup_iter(NULL, memcg,
							      NULL)) != NULL);

			if (nr_demoted >= nr_to_demote)
				break;
		}

		if (nr_demoted >= nr_to_demote)
			break;
		priority--;
	} while (priority);

	if (shrink_active)
		pr_err("Done === shrink_active: nr_to_demote: %ld nr_demoted %ld",
		       nr_to_demote, nr_demoted);

	return nr_demoted;
}

static unsigned long promote_page_list(struct list_head *page_list)
{
	LIST_HEAD(promote_pages);
	LIST_HEAD(skip_pages);
	unsigned long nr_promoted = 0;
	unsigned long nr_succeeded = 0;
	unsigned long nr_to_promote = 0;
	unsigned long nr_skiped = 0;

	while (!list_empty(page_list)) {
		//cond_resched();
		struct folio *folio;

		folio = lru_to_folio(page_list);
		list_del(&folio->lru);

		if (!folio_trylock(folio))
			goto __keep;

		if (folio_test_unevictable(folio))
			goto __keep_locked;
		if (folio_test_writeback(folio))
			goto __keep_locked;
		//if (PageTransHuge(page))
		//	goto __keep_locked;

		nr_to_promote++;
		list_add(&folio->lru, &promote_pages);
		folio_unlock(folio);
		continue;
__keep_locked:
		folio_unlock(folio);
__keep:
		list_add(&folio->lru, &skip_pages);
		nr_skiped++;
	}

	nr_succeeded = migrate_page_list_to_node(&promote_pages, FASTNODE);
	if (!list_empty(&promote_pages)) {
		list_splice(&promote_pages, page_list);
	}
	list_splice(&skip_pages, page_list);

	nr_promoted = nr_succeeded;
	//pr_info("promote_page_list: nr_to_promote %ld, nr_skiped %ld, nr_promoted %ld", nr_to_promote, nr_skiped, nr_promoted);
	return nr_promoted;
}

static unsigned long need_lowertier_promotion(pg_data_t *pgdat)
{
	unsigned long lruvec_size = 0;
	struct mem_cgroup *memcg;

	//for_each_mem_cgroup
	memcg = tmg_mem_cgroup_iter(NULL, NULL, NULL);
	do {
		struct lruvec *lruvec;

		lruvec = tmg_mem_cgroup_lruvec(memcg, pgdat);
		lruvec_size += tmg_lruvec_lru_size(lruvec, LRU_ACTIVE_ANON,
						   MAX_NR_ZONES);

	} while ((memcg = tmg_mem_cgroup_iter(NULL, memcg, NULL)) != NULL);

	return lruvec_size;
}

/*
 * 物理页面的3%，最低50M，最高1500MB
*/
unsigned long get_promotion_watermark(unsigned long max_nr_pages)
{
	max_nr_pages = max_nr_pages * 3 / 100; // 3%
	if (max_nr_pages < MAX_WATERMARK_LOWER_LIMIT)
		return MIN_WATERMARK_LOWER_LIMIT;
	else if (max_nr_pages > MAX_WATERMARK_UPPER_LIMIT)
		return MIN_WATERMARK_UPPER_LIMIT;
	else
		return max_nr_pages;
}

/*
 * 物理页面的2%，最低50M，最高1000MB
*/
unsigned long get_demotion_watermark(unsigned long max_nr_pages)
{
	max_nr_pages = max_nr_pages * 2 / 100; // 2%
	if (max_nr_pages < MIN_WATERMARK_LOWER_LIMIT)
		return MIN_WATERMARK_LOWER_LIMIT;
	else if (max_nr_pages > MIN_WATERMARK_UPPER_LIMIT)
		return MIN_WATERMARK_UPPER_LIMIT;
	else
		return max_nr_pages;
}

static bool need_toptier_demotion(unsigned long *nr_exceeded)
{
	unsigned long nr_free_pages, max_nr_pages;
	unsigned long nr_need_promoted;
	unsigned long fasttier_max_watermark, fasttier_min_watermark;
	pg_data_t *fast_pgdat = NODE_DATA(FASTNODE);
	pg_data_t *slow_pgdat = NODE_DATA(SLOWNODE);

	max_nr_pages = fast_pgdat->node_present_pages;
	nr_free_pages = node_free_nr_pages(fast_pgdat);

	fasttier_max_watermark = get_promotion_watermark(max_nr_pages);
	fasttier_min_watermark = get_demotion_watermark(max_nr_pages);

	if (need_direct_demotion()) {
		if (fasttier_max_watermark <= nr_free_pages)
			goto check_nr_need_promoted;

		*nr_exceeded = fasttier_max_watermark - nr_free_pages;
		*nr_exceeded += 1U * 128 * 100; // 100 MB
		if (*nr_exceeded > 0)
			return true;
		else
			return false;
	}

check_nr_need_promoted:
	nr_need_promoted = need_lowertier_promotion(slow_pgdat);
	//pr_info("fast node max_nr_pages %ld, nr_free_pages %ld fasttier_max_watermark %ld nr_need_promoted %ld", max_nr_pages, nr_free_pages, fasttier_max_watermark, nr_need_promoted);
	if (nr_need_promoted) {
		if (nr_need_promoted + fasttier_max_watermark <= nr_free_pages)
			goto dont_need_direct_demote;
	} else {
		if (fasttier_min_watermark <= nr_free_pages)
			return false;
	}

	*nr_exceeded =
		nr_need_promoted + fasttier_max_watermark - nr_free_pages;
	return true;

dont_need_direct_demote:
	WRITE_ONCE(need_direct_demote, false);
	return false;
}

/*
 * move page from inactive to active lru.
 */
static void hotness(mmap_info *info)
{
	unsigned long head;
	unsigned long tail;
	unsigned long size;
	unsigned long nr_to_scan = 0;

	// unsigned long nr_actived = 0;
	unsigned long nr_to_active = 0;
	// unsigned long nr_unevictable = 0;
	// unsigned long nr_failed_active = 0;

	struct mmap_meta *meta = (struct mmap_meta *)info->buffer;
	size = READ_ONCE(meta->size);
	head = READ_ONCE(meta->head);
	tail = READ_ONCE(meta->tail);
	smp_rmb();

	if (head == tail) {
		return;
	}
	tmg_lru_add_drain();

	while (head < tail) {
		enum lru_list lru, new_lru;
		pg_data_t *pgdat;
		unsigned long addr;
		struct page *page;
		unsigned long pfn;
		// int ret;
		cond_resched();

		addr = READ_ONCE(meta->pglist[head % size]);

		WRITE_ONCE(meta->head, ++head);
		nr_to_scan++;
		smp_mb();

		/* Get page*/
#if ENABLE_VADDR
		ret = get_va_page(*info->user_mm_ptr, addr, &page);
		if (ret) {
			//pr_err("Failed get page for vaddr %lx, errno %d", addr, ret);
			continue;
		}
		//pr_info("get vaddr %lx struct page addr: %lx", addr, page);
#else
		/* 物理地址处理*/
		pfn = PHYS_PFN(addr);

		if (!pfn_valid(pfn))
			continue;
		page = pfn_to_page(pfn);

		/* TODO: vaddr validate */
		/* x86 没有 phys_to_page 这个函数*/
		//page = phys_to_page(addr);
#endif
		if (!PageLRU(page)) {
			// lru cache
			continue;
		}
		pgdat = page_pgdat(page);

		/* page add to active lru */
		lru = page_lru(page);
		move_page_to_active_lru(page_folio(page));
		new_lru = page_lru(page);
		if (new_lru != lru) {
			nr_to_active++;
			//pr_info("hotness: %lx, org_lru %d, new_lru %d", addr, lru, new_lru);
		}
	}

	g_nr_to_active += nr_to_active;
}

/*
 * move  cold pages to inactive lru.
*/
static int cold_kworker(mmap_info *info)
{
	for (;;) {
		if (kthread_should_stop())
			break;

		coldness(info);

		//msleep_interruptible(tmms_coldness_period_in_ms);
		schedule_timeout_interruptible(usecs_to_jiffies(100));
	}
	return 0;
}

/*
 * Move hot pages to active lru list.
*/
static int hot_kworker(mmap_info *info)
{
	for (;;) {
		if (kthread_should_stop())
			break;
		hotness(info);

		//msleep_interruptible(tmms_hotness_period_in_ms);
		schedule_timeout_interruptible(usecs_to_jiffies(100));
	}
	return 0;
}

/* Get fast node promote avaliable page number */
static bool promotion_available(unsigned long *nr_to_promote)
{
	pg_data_t *pgdat;
	unsigned long max_nr_pages, nr_free_pages;
	// unsigned long nr_isolated;
	unsigned long fasttier_max_watermark;

	pgdat = NODE_DATA(FASTNODE);

	max_nr_pages = pgdat->node_present_pages;
	nr_free_pages = node_free_nr_pages(pgdat);
	fasttier_max_watermark = get_promotion_watermark(max_nr_pages);

	if (max_nr_pages == ULONG_MAX) {
		*nr_to_promote = node_free_pages(pgdat);
		return true;
	} else if (nr_free_pages > fasttier_max_watermark) {
		*nr_to_promote = nr_free_pages - fasttier_max_watermark;
		return true;
	}
	return false;
}

/*isolate_lru_pages_promote */
static unsigned long isolate_lru_pages_promote(unsigned long nr_to_scan,
					       struct lruvec *lruvec,
					       enum lru_list lru,
					       struct list_head *dst)
{
	struct list_head *src = &lruvec->lists[lru];
	unsigned long nr_zone_taken[MAX_NR_ZONES] = { 0 };
	unsigned long scan = 0, nr_taken = 0;
	LIST_HEAD(busy_list);

	while (scan < nr_to_scan && !list_empty(src)) {
		struct folio *folio;
		unsigned long nr_pages;
		/* get page from lru head */
		//page = lru_head_to_page(src);
		folio = lru_to_folio(src);
		//nr_pages = compound_nr(page);
		nr_pages = folio_nr_pages(folio);
		scan += nr_pages;

		/* Skip compound page*/
		//if (PageCompound(page))
		//	continue;

		prefetchw_prev_lru_folio(folio, src, flags);
		VM_WARN_ON(!folio_test_lru(folio));
		/* 5.15 返回和 5.10 函数返回不同，5.10 返回0
         * returns 0 on success, -ve errno on failure.
        */
		if (!tmg___isolate_lru_folio_prepare(folio, 0)) {
			list_move_tail(&folio->lru, src);
			//pr_err("isolate_lru_page_prepare");
			continue;
		}
		if (unlikely(!folio_try_get(folio))) {
			list_move_tail(&folio->lru, src);
			//pr_err("get_page_unless_zero");

			continue;
		}
		if (!folio_test_clear_lru(folio)) {
			folio_put(folio);
			//pr_err("TestClearPageLRU");
			list_move_tail(&folio->lru, src);
			continue;
		}
		nr_taken++;
		nr_zone_taken[folio_zonenum(folio)] += 1;
		list_move(&folio->lru, dst);
	}

	update_lru_sizes(lruvec, lru, nr_zone_taken);
	return nr_taken;
}

static unsigned long promote_active_list(unsigned long nr_to_scan,
					 struct lruvec *lruvec,
					 enum lru_list lru)
{
	LIST_HEAD(page_list);
	pg_data_t *pgdat = lruvec_pgdat(lruvec);
	unsigned long nr_taken, nr_promoted;

	tmg_lru_add_drain();

	spin_lock_irq(&lruvec->lru_lock);
	nr_taken =
		isolate_lru_pages_promote(nr_to_scan, lruvec, lru, &page_list);
	__mod_node_page_state(pgdat, NR_ISOLATED_ANON, nr_taken);
	spin_unlock_irq(&lruvec->lru_lock);

	if (nr_taken == 0)
		return 0;

	nr_promoted = promote_page_list(&page_list);

	spin_lock_irq(&lruvec->lru_lock);
	tmg_move_folios_to_lru(lruvec, &page_list);
	__mod_node_page_state(pgdat, NR_ISOLATED_ANON, -nr_taken);
	spin_unlock_irq(&lruvec->lru_lock);

	tmg_mem_cgroup_uncharge_list(&page_list);
#if LINUX_VERSION_CODE == KERNEL_VERSION(6, 6, 0)
	put_pages_list(&page_list);
#endif
	//	tmg_free_unref_page_list(&page_list);

	return nr_promoted;
}

static unsigned long promote_lruvec(unsigned long nr_to_promote, short priority,
				    pg_data_t *pgdat, struct lruvec *lruvec,
				    enum lru_list lru)
{
	unsigned long nr_promoted = 0, nr;

	nr = nr_to_promote >> priority;
	if (nr)
		nr_promoted += promote_active_list(nr, lruvec, lru);

	return nr_promoted;
}

/* migrate active anon pages from slow to fast. */
static unsigned long promote_node(pg_data_t *pgdat)
{
	struct mem_cgroup *memcg;
	short priority = DEF_PRIORITY;
	unsigned long tmp, nr_to_promote = 0;
	unsigned long nr_promoted = 0;
	unsigned long nr_active_promoted = 0;
	unsigned long nr_inactive_promoted = 0;
	enum lru_list lru = LRU_ACTIVE_ANON;

	if (!promotion_available(&nr_to_promote))
		return 0;
	tmp = nr_to_promote;
	//pr_info("Start === promote_node: nr_to_promote %ld", nr_to_promote);

AGAIN:
	do {
		//for_each_mem_cgroup
		memcg = tmg_mem_cgroup_iter(NULL, NULL, NULL);
		do {
			struct lruvec *lruvec;
			unsigned long lrusize;
			unsigned long expect;

			lruvec = tmg_mem_cgroup_lruvec(memcg, pgdat);
			lrusize =
				tmg_lruvec_lru_size(lruvec, lru, MAX_NR_ZONES);
			expect = min(nr_to_promote, lrusize);
			nr_promoted += promote_lruvec(expect, priority, pgdat,
						      lruvec, lru);

			if (nr_promoted >= nr_to_promote)
				break;

		} while ((memcg = tmg_mem_cgroup_iter(NULL, memcg, NULL)) !=
			 NULL);

		if (nr_promoted >= nr_to_promote)
			break;

		priority--;
	} while (priority);

	if (lru == LRU_ACTIVE_ANON) {
		nr_active_promoted = nr_promoted;
		if (nr_promoted < nr_to_promote && lru == LRU_ACTIVE_ANON) {
			lru = LRU_INACTIVE_ANON;
			priority = DEF_PRIORITY;
			nr_to_promote -= nr_promoted;
			goto AGAIN;
		}
	}
	nr_inactive_promoted = nr_promoted - nr_active_promoted;

	//pr_info("Done === promote_node: nr_to_promote %ld nr_promoted %ld active: %ld, inactive %ld ", tmp, nr_promoted, nr_active_promoted, nr_inactive_promoted);
	g_nr_slow_to_fast += nr_promoted;
	return nr_promoted;
}

static int promotion_kthread(void *ctx)
{
	pg_data_t *pgdat = NODE_DATA(SLOWNODE);
	for (;;) {
		if (kthread_should_stop())
			break;

		if (need_lowertier_promotion(pgdat)) {
			promote_node(pgdat);
		}

		msleep_interruptible(tmms_promotion_period_in_ms);
	}

	return 0;
}

static void demote_node(unsigned long nr_exceeded)
{
	pg_data_t *pgdat = NODE_DATA(FASTNODE);
	unsigned long nr_demoted = 0;
	unsigned long max;

	nr_demoted = demote_node_memcgs(pgdat, nr_exceeded);

	max = pgdat->node_present_pages;

	if (get_demotion_watermark(max) < node_free_nr_pages(pgdat))
		WRITE_ONCE(need_direct_demote, false);

	g_nr_fast_to_slow += nr_demoted;
}

static int demotion_kthread(void *ctx)
{
	for (;;) {
		unsigned long nr_exceeded;

		if (kthread_should_stop())
			break;

		/* demotes inactive lru pages */
		if (need_toptier_demotion(&nr_exceeded)) {
			demote_node(nr_exceeded);
		}
		/* default: wait 500 ms */
		wait_event_interruptible_timeout(
			migrater->kmigraterd_wait, need_direct_demotion(),
			msecs_to_jiffies(tmms_demotion_period_in_ms));
	}

	return 0;
}

static int cooling_kthread(void *ctx)
{
	static unsigned long count = 0;
	pg_data_t *pg_dat = (pg_data_t *)ctx;
	node_cooling(pg_dat);
	pr_info("node end cooling %ld", count++);
	return 0;
}
void cooling(void)
{
	struct task_struct *fast_cooling, *slow_cooling;
	unsigned long nr_need_promoted, max_nr_pages, nr_active_anon,
		nr_inactive, fasttier_max_watermark;
	pg_data_t *fast = NODE_DATA(FASTNODE);
	pg_data_t *slow = NODE_DATA(SLOWNODE);

	max_nr_pages = fast->node_present_pages;
	nr_active_anon = tmg_node_page_state(fast, NR_ACTIVE_ANON);
	nr_inactive = tmg_node_page_state(fast, NR_INACTIVE_ANON) +
		      tmg_node_page_state(fast, NR_INACTIVE_FILE) +
		      tmg_node_page_state(fast, NR_ACTIVE_FILE);

	//fasttier_max_watermark = get_promotion_watermark(max_nr_pages);
	//fasttier_min_watermark = get_demotion_watermark(max_nr_pages);
	fasttier_max_watermark = max_nr_pages / 20;
	nr_need_promoted = need_lowertier_promotion(slow);

	/*if (nr_inactive > fasttier_max_watermark &&  nr_active_anon < (max_nr_pages * 2 / 3)  )
            return;*/

	fast_cooling =
		kthread_run(cooling_kthread, (void *)fast, "fast_cooling");
	if (IS_ERR(fast_cooling)) {
		pr_err("Fails to start fast cooling");
		return;
	}

	pr_info("cooling fast node.");
	slow_cooling =
		kthread_run(cooling_kthread, (void *)slow, "slow_cooling");
	if (IS_ERR(slow_cooling)) {
		pr_err("Fails to start slow cooling");
		return;
	}
	pr_info("cooling slow node.");
}

/*
void cooling(void)
{
    set_cooling(true);
    wake_up_interruptible(&migrater->cooling_wait);
}
*/
static void kmigrater_run(void)
{
	if (!migrater->kdemoted)
		migrater->kdemoted =
			kthread_run(demotion_kthread, NULL, "kdemoted");

	if (IS_ERR(migrater->kdemoted)) {
		pr_err("Fails to start kdemoted");
		migrater->kdemoted = NULL;
		return;
	}

	if (!migrater->kpromoted)
		migrater->kpromoted =
			kthread_run(promotion_kthread, NULL, "kpromoted");

	if (IS_ERR(migrater->kpromoted)) {
		pr_err("Fails to start kpromoted");
		migrater->kdemoted = NULL;
		return;
	}
}

static int buff_kworker(void *info)
{
	switch (((mmap_info *)info)->type) {
	case COLDBUFF:
		return cold_kworker(info);
	case HOTBUFF:
		return hot_kworker(info);
	}
	return 0;
}

static void buff_kworker_run(mmap_info *info)
{
	if (!info || info->buff_worker)
		return;
	pr_info("Start run migrate thread %d", info->type);
	info->buff_worker = kthread_run(buff_kworker, (void *)info,
					"buff_kworker%d", info->type);

	if (IS_ERR(info->buff_worker)) {
		pr_err("Fails to start kmigraterd type %d\n", info->type);
		info->buff_worker = NULL;
	} else {
		pr_info("start buff_worker%d %pK", info->type,
			info->buff_worker);
	}
}

static void get_memory_node_stat(void)
{
	/* get fast mem nodes & cold nodes id;*/
	get_kernel_nr_page();
	return;
}

static void kmigrater_wakeup(void)
{
	wake_up_interruptible(&migrater->kmigraterd_wait);
}

void buff_kworker_stop(mmap_info *info)
{
	struct task_struct *km;

	km = info->buff_worker;
	/* Stop thread*/
	if (!km)
		pr_err("Cannot get kmigraterd type  %d task.", info->type);
	else {
		pr_err("stop thread.");
		kthread_stop(km);
		pr_info("Total nr_to_active %ld, nr_to_inactive %ld, nr_promoted %ld, nr_demoted %ld",
			g_nr_to_active, g_nr_to_inactive, g_nr_slow_to_fast,
			g_nr_slow_to_fast);
	}
	info->buff_worker = NULL;
}

void kmigrater_stop(void)
{
	if (migrater->kpromoted) {
		kthread_stop(migrater->kpromoted);
	}
	if (migrater->kdemoted) {
		kthread_stop(migrater->kdemoted);
	}
	migrater->kpromoted = NULL;
	migrater->kdemoted = NULL;
	g_nr_to_active = 0;
	g_nr_to_inactive = 0;
	g_nr_slow_to_fast = 0;
	g_nr_slow_to_fast = 0;
}

void kmigrater_init(struct user_context *ctx)
{
	int idx = 0;
	get_memory_node_stat();
	pr_info("kmigraterd_init");
	for (idx = 0; idx < MAX_RINGBUFF; idx++) {
		pr_info("idx %d, ctx->ring[%d] %lx", idx, idx,
			(unsigned long)ctx->ring[idx]);
		if (ctx->ring[idx] != NULL) {
			buff_kworker_run(ctx->ring[idx]);
		}
	}
	init_waitqueue_head(&migrater->kmigraterd_wait);
	kmigrater_run();
}

int init_kallsyms(void)
{
	pr_info("kallsyms_init");

	get_by_symbol(kallsyms_lookup_name);
	if (!tmg_kallsyms_lookup_name) {
		pr_err("Cannot get kallsyms_lookup_name symbol.");
		return -1;
	}

#if LINUX_VERSION_CODE == KERNEL_VERSION(5, 10, 0)
	get_func_ptr(__isolate_lru_page_prepare);
	get_func_ptr(mem_cgroup_uncharge_list);
#endif
	get_func_ptr(mem_cgroup_iter);
	//get_func_ptr(lock_page_lruvec_irq);
	get_func_ptr(lru_add_drain);
	get_func_ptr(mem_cgroup_calculate_protection);
//	get_func_ptr(free_unref_page_list);
#if LINUX_VERSION_CODE == KERNEL_VERSION(5, 15, 0)
	get_func_ptr(__mem_cgroup_uncharge_list);
#endif
	get_func_ptr(migrate_pages);
	get_func_ptr(mem_cgroup_update_lru_size);
	get_func_ptr(follow_page);
	get_func_ptr(move_folios_to_lru);
	get_func_ptr(__mod_lruvec_state);

	get_func_ptr(vma_migratable);
	get_func_ptr(node_page_state);
	get_var_ptr(root_mem_cgroup);

#if LINUX_VERSION_CODE == KERNEL_VERSION(6, 6, 0)
	get_func_ptr(uncharge_folio);
	get_func_ptr(uncharge_batch);
#endif

	pr_info("root_mem_cgroup = %px", tmg_root_mem_cgroup);
	pr_info("kallsyms_init Done!!!\n");

	return 0;
}

void mark_direct_demotion(void)
{
	WRITE_ONCE(need_direct_demote, true);
	kmigrater_wakeup();
}

MODULE_AUTHOR("Minmin Ren");
MODULE_LICENSE("GPL");
