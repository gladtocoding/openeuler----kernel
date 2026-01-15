// SPDX-License-Identifier: GPL-2.0
/*
 *  linux/fs/ext4/ext4_uring.c
 *
 *  ext4 io_uring cmd support
 *
 *  Copyright (C) 2024
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/pagemap.h>
#include <linux/time.h>
#include <linux/file.h>
#include <linux/falloc.h>
#include <linux/mount.h>
#include <linux/sched/signal.h>
#include <linux/blkdev.h>
#include <linux/quotaops.h>
#include <linux/highmem.h>
#include <linux/uio.h>
#include <linux/uaccess.h>
#include <linux/iomap.h>
#include <linux/io_uring/cmd.h>

#include "ext4.h"
#include "ext4_jbd2.h"
#include "ext4_uring.h"

static int ext4_uring_cmd_read(struct io_uring_cmd *cmd, unsigned int issue_flags)
{
	struct file *file = cmd->file;
	struct inode *inode = file_inode(file);
	struct ext4_uring_cmd_rw *rw;
	struct kiocb kiocb;
	struct iov_iter iter;
	ssize_t ret;

	if (!cmd->sqe)
		return -EINVAL;

	rw = (struct ext4_uring_cmd_rw *)io_uring_sqe_cmd(cmd->sqe);

	if (unlikely(ext4_forced_shutdown(inode->i_sb)))
		return -EIO;

	kiocb.ki_filp = file;
	kiocb.ki_pos = rw->offset;
	kiocb.ki_flags = 0;
	kiocb.ki_complete = NULL;

	if (rw->flags & RWF_NOWAIT)
		kiocb.ki_flags |= IOCB_NOWAIT;
	if (rw->flags & RWF_APPEND)
		kiocb.ki_flags |= IOCB_APPEND;
	if (rw->flags & RWF_DSYNC)
		kiocb.ki_flags |= IOCB_DSYNC;
	if (rw->flags & RWF_SYNC)
		kiocb.ki_flags |= IOCB_SYNC;

	ret = import_ubuf(ITER_DEST, (void __user *)rw->addr, rw->len, &iter);
	if (ret < 0)
		return ret;

	if (issue_flags & IO_URING_F_NONBLOCK) {
		if (!inode_trylock_shared(inode))
			return -EAGAIN;
	} else {
		inode_lock_shared(inode);
	}

	if (!ext4_should_use_dio(&kiocb, &iter)) {
		kiocb.ki_flags &= ~IOCB_DIRECT;
		ret = generic_file_read_iter(&kiocb, &iter);
		goto out_unlock;
	}

	ret = iomap_dio_rw(&kiocb, &iter, &ext4_iomap_ops, NULL, 0, NULL, 0);

out_unlock:
	inode_unlock_shared(inode);

	file_accessed(file);
	io_uring_cmd_done(cmd, ret, 0, issue_flags);
	return 0;
}

static int ext4_uring_cmd_write(struct io_uring_cmd *cmd, unsigned int issue_flags)
{
	struct file *file = cmd->file;
	struct inode *inode = file_inode(file);
	struct ext4_uring_cmd_rw *rw;
	struct kiocb kiocb;
	struct iov_iter iter;
	ssize_t ret;
	bool extend = false;
	bool ilock_shared = false;
	handle_t *handle;

	if (!cmd->sqe)
		return -EINVAL;

	rw = (struct ext4_uring_cmd_rw *)io_uring_sqe_cmd(cmd->sqe);

	if (unlikely(ext4_forced_shutdown(inode->i_sb)))
		return -EIO;

	kiocb.ki_filp = file;
	kiocb.ki_pos = rw->offset;
	kiocb.ki_flags = 0;
	kiocb.ki_complete = NULL;

	if (rw->flags & RWF_NOWAIT)
		kiocb.ki_flags |= IOCB_NOWAIT;
	if (rw->flags & RWF_APPEND)
		kiocb.ki_flags |= IOCB_APPEND;
	if (rw->flags & RWF_DSYNC)
		kiocb.ki_flags |= IOCB_DSYNC;
	if (rw->flags & RWF_SYNC)
		kiocb.ki_flags |= IOCB_SYNC;

	ret = import_ubuf(ITER_SOURCE, (void __user *)rw->addr, rw->len, &iter);
	if (ret < 0)
		return ret;

	kiocb.ki_flags |= IOCB_WRITE;

	if (rw->offset + rw->len > i_size_read(inode))
		ilock_shared = false;

	if (issue_flags & IO_URING_F_NONBLOCK) {
		if (ilock_shared) {
			if (!inode_trylock_shared(inode))
				return -EAGAIN;
		} else {
			if (!inode_trylock(inode))
				return -EAGAIN;
		}
	} else {
		if (ilock_shared)
			inode_lock_shared(inode);
		else
			inode_lock(inode);
	}

	if (!ext4_should_use_dio(&kiocb, &iter)) {
		ret = ext4_buffered_write_iter(&kiocb, &iter);
		goto out_unlock;
	}

	ext4_clear_inode_state(inode, EXT4_STATE_MAY_INLINE_DATA);

	if (rw->offset + rw->len > i_size_read(inode)) {
		handle = ext4_journal_start(inode, EXT4_HT_INODE, 2);
		if (IS_ERR(handle)) {
			ret = PTR_ERR(handle);
			goto out_unlock;
		}

		ret = ext4_orphan_add(handle, inode);
		if (ret) {
			ext4_journal_stop(handle);
			goto out_unlock;
		}

		extend = true;
		ext4_journal_stop(handle);
	}

	ret = iomap_dio_rw(&kiocb, &iter, &ext4_iomap_ops,
			   &ext4_dio_write_ops, 0, NULL, 0);

	if (extend) {
		if (ret >= 0) {
			ret = ext4_handle_inode_extension(inode, rw->offset,
							 ret, rw->len);
			ext4_inode_extension_cleanup(inode, ret < (ssize_t)rw->len);
		} else {
			ext4_inode_extension_cleanup(inode, true);
		}
	}

out_unlock:
	if (ilock_shared)
		inode_unlock_shared(inode);
	else
		inode_unlock(inode);

	io_uring_cmd_done(cmd, ret, 0, issue_flags);
	return 0;
}

static int ext4_uring_cmd_fsync(struct io_uring_cmd *cmd, unsigned int issue_flags)
{
	struct ext4_uring_cmd_fsync *fsync;
	struct file *file = cmd->file;
	int ret;

	if (!cmd->sqe)
		return -EINVAL;

	fsync = (struct ext4_uring_cmd_fsync *)io_uring_sqe_cmd(cmd->sqe);

	ret = vfs_fsync(file, fsync->fsync_flags & IORING_FSYNC_DATASYNC);
	io_uring_cmd_done(cmd, ret, 0, issue_flags);
	return 0;
}

static int ext4_uring_cmd_fallocate(struct io_uring_cmd *cmd,
				    unsigned int issue_flags)
{
	struct ext4_uring_cmd_fallocate *falloc;
	struct file *file = cmd->file;
	int ret;

	if (!cmd->sqe)
		return -EINVAL;

	falloc = (struct ext4_uring_cmd_fallocate *)io_uring_sqe_cmd(cmd->sqe);

	ret = vfs_fallocate(file, falloc->mode, falloc->offset, falloc->len);
	io_uring_cmd_done(cmd, ret, 0, issue_flags);
	return 0;
}

int ext4_uring_cmd(struct io_uring_cmd *cmd, unsigned int issue_flags)
{
	switch (cmd->cmd_op) {
	case EXT4_URING_CMD_READ:
		return ext4_uring_cmd_read(cmd, issue_flags);
	case EXT4_URING_CMD_WRITE:
		return ext4_uring_cmd_write(cmd, issue_flags);
	case EXT4_URING_CMD_FSYNC:
		return ext4_uring_cmd_fsync(cmd, issue_flags);
	case EXT4_URING_CMD_FALLOCATE:
		return ext4_uring_cmd_fallocate(cmd, issue_flags);
	default:
		return -EOPNOTSUPP;
	}
}
