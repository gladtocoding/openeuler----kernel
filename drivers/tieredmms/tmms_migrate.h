#include <linux/types.h>

#define FASTNODE 0
#define SLOWNODE 2
#define is_fast_node(nid) (nid == FASTNODE)

typedef uint64_t entry_t;

struct mmap_meta {
	uint64_t head;
	uint64_t tail;
	uint64_t size;
	entry_t pglist[0];
};

#define MAX_RINGBUFF 2

/* magic: g */
#define TMG_IOC_MAGIC 'g'
/* set hot ring */
#define SETHOTRING _IOW(TMG_IOC_MAGIC, 0, unsigned long)
/* set cold ring */
#define SETCOLDRING _IOW(TMG_IOC_MAGIC, 1, unsigned long)
/* no args */
#define KICKOFF _IOW(TMG_IOC_MAGIC, 2, unsigned long)
#define DIRECTDEMOTION _IO(TMG_IOC_MAGIC, 3)
#define COOLING _IO(TMG_IOC_MAGIC, 4)
#define PRINTINFO _IO(TMG_IOC_MAGIC, 5)
#define IOC_MAXNR 6

/* User Space mmap info. */
typedef struct mmap_info {
	// hot or cold ring
	int type;
	unsigned long vma_start;
	unsigned long size;
	struct mmap_meta *buffer;
	struct mm_struct **user_mm_ptr;
	struct task_struct *buff_worker;

} mmap_info;

struct user_context {
	mmap_info *ring[MAX_RINGBUFF];

	struct mm_struct *user_mm;
};

struct mig_info {
	struct task_struct *kpromoted;
	struct task_struct *kdemoted;
	wait_queue_head_t kmigraterd_wait;
	wait_queue_head_t cooling_wait;
};

#define HOTBUFF 0
#define COLDBUFF 1

extern struct mig_info *migrater;
extern void kmigrater_init(struct user_context *ctx);
extern void kmigrater_stop(void);
extern void buff_kworker_stop(mmap_info *info);
extern int init_kallsyms(void);
extern void mark_direct_demotion(void);
extern void cooling(void);
/*extern int kmigraterd_init(void);
extern void kmigraterd_stop(void); */
//extern unsigned long get_total_pgnum(void);