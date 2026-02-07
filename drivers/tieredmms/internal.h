#include <linux/kallsyms.h>
//#include <linux/mm.h>

#include <linux/kprobes.h>

#define KP(name) static struct kprobe kp_##name = { .symbol_name = #name }

typedef unsigned long (*kallsyms_lookup_name_ptr)(const char *name);

//typedef struct lruvec *(*mem_cgroup_page_lruvec_ptr)(struct page *page, struct pglist_data *pgdat);  // 定义函数指针类型
//typedef unsigned long (*lruvec_lru_size_ptr)(struct lruvec *lruvec, enum lru_list lru, int zone_idx); //vmscan.c static 函数，没有在符号表？？？
typedef struct mem_cgroup *(*mem_cgroup_iter_ptr)(
	struct mem_cgroup *, struct mem_cgroup *,
	struct mem_cgroup_reclaim_cookie *);
//typedef struct lruvec *(*lock_page_lruvec_irq_ptr)(struct page *page);
typedef void (*lru_add_drain_ptr)(void);
typedef void (*mem_cgroup_calculate_protection_ptr)(struct mem_cgroup *root,
						    struct mem_cgroup *memcg);
//typedef void (*free_unref_page_list_ptr)(struct list_head *list);
#if KERNEL_VERSION(5, 10, 0) == LINUX_VERSION_CODE
typedef int (*__isolate_lru_page_prepare_ptr)(struct page *page,
					      isolate_mode_t mode);
#endif
#if KERNEL_VERSION(6, 6, 0) == LINUX_VERSION_CODE
typedef int (*__isolate_lru_folio_prepare_ptr)(struct folio *folio,
					       isolate_mode_t mode);
struct uncharge_gather {
	struct mem_cgroup *memcg;
	unsigned long nr_memory;
	unsigned long pgpgout;
	unsigned long nr_kmem;
	int nid;
};
typedef int (*uncharge_folio_ptr)(struct folio *folio,
				  struct uncharge_gather *ug);
typedef void (*uncharge_batch_ptr)(const struct uncharge_gather *ug);
void mem_cgroup_uncharge_list(struct list_head *folio_list);
#endif

#if KERNEL_VERSION(5, 10, 0) == LINUX_VERSION_CODE
typedef void (*mem_cgroup_uncharge_list_ptr)(struct list_head *page_list);
#endif
#if KERNEL_VERSION(5, 15, 0) == LINUX_VERSION_CODE
typedef void (*__mem_cgroup_uncharge_list_ptr)(struct list_head *page_list);
#endif

#if KERNEL_VERSION(6, 6, 0) == LINUX_VERSION_CODE
typedef int (*migrate_pages_ptr)(struct list_head *l, new_folio_t new,
				 free_folio_t free, unsigned long private,
				 enum migrate_mode mode, int reason,
				 unsigned int *ret_succeeded);
#else
typedef int (*migrate_pages_ptr)(struct list_head *from,
				 new_page_t get_new_page,
				 free_page_t put_new_page,
				 unsigned long private, enum migrate_mode mode,
				 int reason, unsigned int *ret_succeeded);
#endif

typedef void (*__mod_lruvec_state_ptr)(struct lruvec *lruvec,
				       enum node_stat_item idx, int val);

typedef bool (*vma_migratable_ptr)(struct vm_area_struct *vma);
typedef struct page *(*follow_page_ptr)(struct vm_area_struct *vma,
					unsigned long address,
					unsigned int foll_flags);

typedef unsigned (*move_folios_to_lru_ptr)(struct lruvec *lruvec,
					   struct list_head *list);
typedef void (*mem_cgroup_update_lru_size_ptr)(struct lruvec *lruvec,
					       enum lru_list lru, int zid,
					       int nr_pages);
typedef unsigned long (*node_page_state_ptr)(struct pglist_data *pgdat,
					     enum node_stat_item item);

typedef struct mem_cgroup **root_mem_cgroup_ptr;

#define FUNCPTR(name) static name##_ptr tmg_##name;

#define VARPTR(name) static name##_ptr tmg_##name;

/*
static mem_cgroup_page_lruvec_ptr tmg_mem_cgroup_page_lruvec = NULL;
static lruvec_lru_size_ptr tmg_lruvec_lru_size = NULL;
static mem_cgroup_iter_ptr tmg_mem_cgroup_iter = NULL;
static kallsyms_lookup_name_ptr tmg_kallsyms_lookup_name = NULL;
*/
#define get_by_symbol(name)                                  \
	do {                                                 \
		register_kprobe(&kp_##name);                 \
		tmg_##name = (name##_ptr)((kp_##name).addr); \
		unregister_kprobe(&kp_##name);               \
	} while (0)

#define get_func_ptr(name)                                                 \
	do {                                                               \
		tmg_##name = (name##_ptr)tmg_kallsyms_lookup_name(#name);  \
		if (!tmg_##name) {                                         \
			pr_err("Failed to get %s function symbol", #name); \
			return -1;                                         \
		}                                                          \
	} while (0)

#define get_var_ptr(name)                                                  \
	do {                                                               \
		tmg_##name = (name##_ptr)tmg_kallsyms_lookup_name(#name);  \
		if (!tmg_##name) {                                         \
			pr_err("Failed to get %s variable symbol", #name); \
			return -1;                                         \
		}                                                          \
	} while (0)

/**
 * folio_evictable - Test whether a folio is evictable.
 * @folio: The folio to test.
 *
 * Test whether @folio is evictable -- i.e., should be placed on
 * active/inactive lists vs unevictable list.
 *
 * Reasons folio might not be evictable:
 * 1. folio's mapping marked unevictable
 * 2. One of the pages in the folio is part of an mlocked VMA
 */
static inline bool folio_evictable(struct folio *folio)
{
	bool ret;

	/* Prevent address_space of inode and swap cache from being freed */
	rcu_read_lock();
	ret = !mapping_unevictable(folio_mapping(folio)) &&
	      !folio_test_mlocked(folio);
	rcu_read_unlock();
	return ret;
}
