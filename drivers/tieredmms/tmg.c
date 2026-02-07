#include <linux/fs.h> /* file_operations */
#include <linux/cdev.h> /*cdev*/
#include <linux/mm.h> /* alloc pages*/
#include <linux/module.h> /* module */
#include <linux/slab.h> /*kzalloc*/
#include <asm/io.h> /*virt_to_phys*/
#include <linux/ioctl.h> /*ioctl*/
#include <linux/version.h>

#include "tmms_migrate.h"

#define MG_MAJOR
#define MG_MINOR
#define DEVICE_NAME "tmg"

static int major;
static struct class *tmg_class;
struct device *tmg_device;
static const unsigned long entry_off = sizeof(struct mmap_meta);
static int open_counter = 0;

int tmg_open(struct inode *inode, struct file *filp)
{
	struct user_context *ctx;
	ctx = kzalloc(sizeof(struct user_context), GFP_KERNEL);
	filp->private_data = ctx;
	++open_counter;
	return 0;
}

int tmg_close(struct inode *inode, struct file *filp)
{
	int idx = 0;
	struct user_context *ctx;
	ctx = filp->private_data;
	pr_info("close.");
	if (ctx == NULL) {
		printk("close ctx is null.");
		return 0;
	}

	/* free user_context && mmap_info data*/
	for (; idx < MAX_RINGBUFF; idx++) {
		if (ctx->ring[idx] == NULL) {
			continue;
		}

		kfree(ctx->ring[idx]);
	}
	kfree(ctx);
	if ((--open_counter) == 0) {
		kmigrater_stop();
	}
	return 0;
}

/* free mmap memroy*/
static void tmg_mmap_close(struct vm_area_struct *vma)
{
	mmap_info *info;

	info = (mmap_info *)vma->vm_private_data;
	pr_info("stop mmap type %d", info->type);
	buff_kworker_stop(info);
	/* free mmap b uffer*/
	vfree(info->buffer);
	pr_info("tmg_mmap_close.\n");
}

static const struct vm_operations_struct tmg_mmap_vm_ops = {
	.close = tmg_mmap_close,
};

static int tmg_mmap(struct file *file, struct vm_area_struct *vma)
{
	mmap_info *info;
	int idx;
	int ret = 0;
	void *kmalloc_area;
	unsigned long nr_page;
	struct user_context *ctx = (struct user_context *)file->private_data;
	unsigned long size = vma->vm_end - vma->vm_start;
	/* mmap size check */
	if (size <= entry_off)
		return -EINVAL;
	/* pgoff is zero */
	if (vma->vm_pgoff != 0)
		return -EINVAL;

	/* max mmap ringbuffer size is MAX_RINGBUFF 2.*/
	for (idx = 0; idx < MAX_RINGBUFF; idx++)
		if (ctx->ring[idx] == NULL)
			break;

	if (idx >= MAX_RINGBUFF)
		return -ENOMEM;

	/* kmalloc memory for user context*/
	info = kzalloc(sizeof(mmap_info), GFP_KERNEL);
	if (info == NULL)
		return -EIO;

	pr_info("mmap size %ld", size);

	kmalloc_area = vmalloc_user(size);
	if (!kmalloc_area) {
		pr_err("vmalloc_user fail");
		kfree(info);
		return -ENOMEM;
	}

	/* buffer size.*/
	info->size = (size - entry_off) >> 3;

	ret = remap_vmalloc_range(vma, kmalloc_area, vma->vm_pgoff);
	if (ret < 0) {
		pr_err("could not map the address area");
		goto remaperr;
	}
	/* user space addr */
	info->vma_start = vma->vm_start;
	info->buffer = (struct mmap_meta *)kmalloc_area;
	info->user_mm_ptr = &ctx->user_mm;

	nr_page = size >> PAGE_SHIFT;
	pr_info("vmalloc %lx vma start %lx end %lx, size %ld, page num %ld",
		(unsigned long)kmalloc_area, vma->vm_start, vma->vm_end, size,
		nr_page);

	ctx->ring[idx] = (void *)info;
	pr_info("mmap ring[%d] %lx", idx, (unsigned long)info);
	vma->vm_ops = &tmg_mmap_vm_ops;
	vma->vm_private_data = info;
	return 0;
remaperr:
	vfree(kmalloc_area);
	kfree(info);
	return -EIO;
}

static mmap_info *get_mmap_info(struct file *file, unsigned long addr)
{
	struct user_context *ctx;
	int idx = 0;
	ctx = (struct user_context *)file->private_data;
	pr_info("get_mmap_info %lx", addr);
	for (; idx < MAX_RINGBUFF; idx++) {
		pr_info("get mmap_info ring[%d] %lx", idx,
			(unsigned long)ctx->ring[idx]);
		if (ctx->ring[idx] == NULL) {
			continue;
		}
		if (ctx->ring[idx]->vma_start == addr)
			return ctx->ring[idx];
	}
	return NULL;
}

static void read_phys(struct mmap_meta *meta)
{
	unsigned long idx;
	unsigned long head;
	unsigned long tail;
	head = meta->head % meta->size;
	tail = meta->tail % meta->size;
	for (idx = head; idx < tail; idx++) {
		pr_info("buffer idx:%ld, val:%lld", idx, meta->pglist[idx]);
		cond_resched();
	}
}

static int read_header(struct file *file, struct mmap_meta *meta)
{
	unsigned long head;
	unsigned long tail;
	unsigned long size;
	pr_info("vmalloc: %lx head: %lld tail: %lld buffer size %lld",
		(unsigned long)meta, smp_load_acquire(&meta->head),
		smp_load_acquire(&meta->tail), smp_load_acquire(&meta->size));

	head = meta->head % meta->size;
	tail = meta->tail % meta->size;
	size = tail - head;
	if (head > tail) {
		pr_err("head < tail Invalid.");
		return -EINVAL;
	}

	pr_info("head: %lld tail: %lld buffer size %lld data size %ld, ",
		meta->head, meta->tail, meta->size, size);
	read_phys(meta);
	return 0;
}

static int print_info(struct file *file)
{
	/* max mmap ringbuffer size is MAX_RINGBUFF.*/
	int idx = 0;
	int ret = 0;
	struct user_context *ctx = (struct user_context *)file->private_data;
	if (ctx == NULL) {
		pr_err("ctx is null");
		return -EINVAL;
	}

	for (; idx < MAX_RINGBUFF; idx++) {
		if (ctx->ring[idx] == NULL) {
			continue;
		}

		pr_info("vma start %lx", ctx->ring[idx]->vma_start);
		ret = read_header(file, ctx->ring[idx]->buffer);
		if (ret)
			return ret;
	}
	return ret;
}

static int start_migrate(struct file *file, unsigned long pid)
{
	struct user_context *ctx;
	struct pid *pid_struct;
	struct task_struct *p;
	struct mm_struct *mm;

	ctx = (struct user_context *)file->private_data;

	pr_info("user pid %ld", pid);
	if ((int)pid > 0) {
		pid_struct = find_get_pid(pid);
		p = pid_struct ? pid_task(pid_struct, PIDTYPE_PID) : NULL;
		mm = p ? p->mm : NULL;
		if (mm == NULL)
			return -EINVAL;
		ctx->user_mm = mm;
	}
	kmigrater_init(ctx);
	return 0;
}

static long tmg_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	mmap_info *info;
	int ret;

	switch (cmd) {
	case SETHOTRING:
		pr_info("call SETHOTRING");

		info = get_mmap_info(file, arg);
		if (info == NULL)
			return -EINVAL;
		info->type = HOTBUFF;
		break;
	case SETCOLDRING:

		pr_info("call SETCOLDRING");
		info = get_mmap_info(file, arg);
		if (info == NULL)
			return -EINVAL;
		info->type = COLDBUFF;
		break;
	case KICKOFF:
		pr_info("call KICKOFF");

		ret = start_migrate(file, arg);
		if (ret) {
			pr_err("kickoff failed");
			return ret;
		}
		/* Start monitor ring buffer and trigger memory migration*/
		break;
	case DIRECTDEMOTION:
		mark_direct_demotion();
		break;
	case COOLING:
		cooling();
		break;
	case PRINTINFO:
		ret = print_info(file);
		if (ret)
			return ret;
		break;
	default:
		return 0;
	}
	return 0;
}
static const struct file_operations tmg_fops = { .owner = THIS_MODULE,
						 .open = tmg_open,
						 .release = tmg_close,
						 .mmap = tmg_mmap,
						 .unlocked_ioctl = tmg_ioctl };

int tmg_init(void)
{
	int err = 0;

	pr_info("tmg mode intializing.");
	err = init_kallsyms();
	if (err)
		return err;
	major = register_chrdev(0, DEVICE_NAME, &tmg_fops);
	if (major < 0) {
		pr_err("tmg_module_init: unable to register device\n");
		return major;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0)
	tmg_class = class_create(DEVICE_NAME);
#else
	tmg_class = class_create(THIS_MODULE, DEVICE_NAME);
#endif
	err = PTR_ERR(tmg_class);
	if (IS_ERR(tmg_class))
		goto err_class_create;

	tmg_device = device_create(tmg_class, NULL, MKDEV(major, 0), NULL,
				   DEVICE_NAME);
	err = PTR_ERR(tmg_device);
	if (IS_ERR(tmg_device))
		goto err_device_create;
	migrater = kzalloc(sizeof(struct mig_info), GFP_KERNEL);
	init_waitqueue_head(&migrater->kmigraterd_wait);

	return 0;

err_device_create:
	class_destroy(tmg_class);
err_class_create:
	unregister_chrdev(major, DEVICE_NAME);
	return err;
}

void tmg_exit(void)
{
	/* TODO: Stop migration kthreads.*/
	kmigrater_stop();
	device_destroy(tmg_class, MKDEV(major, 0));
	class_destroy(tmg_class);
	unregister_chrdev(major, DEVICE_NAME);
	kfree(migrater);
	pr_info("tmg module exit.");
}

MODULE_AUTHOR("Minmin Ren");
MODULE_LICENSE("GPL");

module_init(tmg_init);
module_exit(tmg_exit);
